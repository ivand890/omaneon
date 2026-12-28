#include "daemon.h"
#include "daemonclient.h"
#include "theme.h"
#include "translator.h"
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include "virtualenumerator.h"
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QtTest>

class ProfileTests : public QObject
{
    Q_OBJECT
    QTemporaryDir root;
    QString config;
    QByteArray previous, previousTheme;
    VirtualEnumerator devices;
    std::unique_ptr<Daemon> daemon;
    QLocalSocket socket;

    QString path(const QString &id) const { return config + "/profiles/" + id + ".json"; }

    static QByteArray read(const QString &fileName)
    {
        QFile file(fileName);
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        return file.readAll();
    }

    static void write(const QString &fileName, const QByteArray &data)
    {
        QFile file(fileName);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(data), data.size());
    }

    void start()
    {
        daemon = std::make_unique<Daemon>(root.filePath("omaneon/daemon.sock"), &devices,
                                         QStringList{root.filePath("plugins")});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        socket.connectToServer(root.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"].toInt(),
                     devices.endpoints().size());
    }

    void stop()
    {
        socket.abort();
        daemon.reset();
    }

    QJsonObject call(const QString &method, const QJsonObject &params = {}, const QString &code = {})
    {
        socket.write(QJsonDocument(QJsonObject{{"method", method}, {"params", params}})
                     .toJson(QJsonDocument::Compact) + '\n');
        QElapsedTimer timer;
        timer.start();
        while (!socket.canReadLine() && timer.elapsed() < 3000) {
            QTest::qWait(1);
        }
        const auto reply = QJsonDocument::fromJson(socket.readLine()).object();
        if (reply.isEmpty() || reply["error"].toObject()["code"].toString() != code) {
            QTest::qFail(qPrintable(method + " " + QJsonDocument(reply).toJson()), __FILE__, __LINE__);
        }
        return reply["result"].toObject();
    }

    QJsonObject setup()
    {
        return {{"effect", call("effect.get")}, {"output", call("output.get")},
                {"layout", call("layout.get")}, {"zones", call("layout.zones")}};
    }

    void add(int index)
    {
        DeviceEndpoint endpoint;
        endpoint.bus = "virtual";
        endpoint.path = QString::number(index);
        devices.addEndpoint(endpoint);
    }

    void place(const QString &id)
    {
        call("layout.set", {{"id", id}, {"placement", Layout::json({.1, .3, .5, .4, 30})}});
        call("layout.split", {{"id", id}});
        call("layout.set", {{"id", id}, {"zone", "left"},
                            {"placement", Layout::json({.4, .2, .2, .3, 270})}});
        call("output.set", {{"device", id}, {"red", .6}, {"gamma", 1.4}});
    }

private slots:
    void initTestCase()
    {
        QVERIFY(root.isValid());
        QVERIFY(QDir().mkpath(root.filePath("plugins")));
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), root.filePath("plugins/virtual.js")));
    }

    void init()
    {
        previous = qgetenv("OMANEON_CONFIG_DIR");
        previousTheme = qgetenv("OMANEON_THEME_DIR");
        config = root.filePath(QUuid::createUuid().toString(QUuid::Id128));
        QVERIFY(QDir().mkpath(config));
        qputenv("OMANEON_CONFIG_DIR", config.toUtf8());
        qputenv("OMANEON_THEME_DIR", config.toUtf8());
    }

    void cleanup()
    {
        stop();
        for (const auto &endpoint : devices.endpoints()) {
            devices.removeEndpoint(endpoint.id());
        }
        qputenv("OMANEON_CONFIG_DIR", previous);
        qputenv("OMANEON_THEME_DIR", previousTheme);
    }

    void namedDeviceOnly()
    {
        add(0);
        add(1);
        start();
        const QString id = "virtual:0";
        const auto restore = [&](QJsonObject entry, const QString &name, const QString &error = {}) {
            entry.insert("customZoneNames", QJsonObject{{"left", name}});
            call("layout.restore", {{"devices", QJsonObject{{id, entry}}}}, error);
        };
        restore({}, "Top fans");
        devices.removeEndpoint(id);
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"], 1);
        QVERIFY(call("layout.zones").contains(id));
        const auto saved = call("profile.save", {{"name", "Base"}})["activeProfile"].toObject();
        QVERIFY(!read(path(saved["id"].toString())).contains(id.toUtf8()));

        // The profile never knew this device, so it cannot undo its arrangement.
        add(0);
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"], 2);
        const QJsonObject geometry{{"placement", Layout::json({.1, .2, .3, .4, 5})}, {"zones", QJsonObject{
            {"split", true}, {"placements", QJsonObject{{"left", Layout::json({.2, .3, .1, .1, 7})}}}}}};
        const auto before = call("layout.get", {{"includeZones", true}});
        restore(geometry, "a\nb", "invalid_params");
        restore({{"placement", QJsonValue::Null}}, "Half", "invalid_params");
        QCOMPARE(call("layout.get", {{"includeZones", true}}), before);
        restore(geometry, "Desk");
        const auto arranged = call("layout.get", {{"includeZones", true}});
        QCOMPARE(arranged[id].toObject()["customZoneNames"].toObject()["left"], "Desk");
        QCOMPARE(arranged[id].toObject()["rotation"], 5);
        QCOMPARE(call("status")["unsavedChanges"], false);
        call("profile.apply", {{"name", "Base"}});
        QCOMPARE(call("layout.get", {{"includeZones", true}}), arranged);

        // Without a name or a layout, an unplugged device is forgotten.
        restore({}, "");
        call("layout.reset", {{"id", id}});
        devices.removeEndpoint(id);
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"], 1);
        QVERIFY(!call("layout.zones").contains(id));
        call("layout.zones", {{"id", id}}, "device_not_found");

        stop();
        const auto file = config + "/layout.json";
        auto layout = QJsonDocument::fromJson(read(file)).object();
        QJsonObject labels;
        for (int i = 0; i < 257; ++i) {
            labels.insert(QString("zone%1").arg(i), "Name");
        }
        layout.insert("zoneNames", QJsonObject{{id, labels}});
        layout.insert("customZoneNames", QJsonObject{{id, labels}});
        write(file, QJsonDocument(layout).toJson());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Invalid saved zone names.*"));
        start();
        QCOMPARE(call("layout.get", {{"includeZones", true}})[id].toObject()["customZoneNames"].toObject().size(), 256);
    }

    void zoneNames()
    {
        add(0);
        start();
        const QString id = "virtual:0";
        const auto patch = [&](const QJsonObject &names, const QString &error = {}) {
            const QJsonObject entry{{"customZoneNames", names}};
            call("layout.restore", {{"devices", QJsonObject{{id, entry}}}}, error);
        };
        const auto zones = [&] { return call("layout.zones")[id].toObject()["zones"].toArray(); };
        const auto left = [&] { return zones().first().toObject(); };
        const auto snapshot = [&] {
            return call("layout.get", {{"includeGroups", true}, {"includeZones", true}});
        };
        call("profile.save", {{"name", "Before"}});
        const auto initial = snapshot();
        for (const auto &bad : QList<QJsonValue>{false, 42, QJsonArray{}, "   ", "a\tb", QString(65, 'x')}) {
            patch({{"left", "Valid"}, {"right", bad}}, "invalid_params");
            QCOMPARE(snapshot(), initial);
        }
        patch({{"missing", "Unknown"}}, "invalid_params");
        const QJsonObject change{{"customZoneNames", QJsonObject{{"left", "New"}}}};
        call("layout.restore", {{"devices", QJsonObject{{"unknown", change}}}}, "device_not_found");
        call("layout.restore", {{"devices", QJsonObject{{id, change}}}, {"groups", false}}, "invalid_params");
        QCOMPARE(snapshot(), initial);

        const auto original = left();
        patch({{"left", "  Top fans  "}, {"right", "Top fans"}});
        auto renamed = left();
        QCOMPARE(renamed.take("customName"), "Top fans");
        QCOMPARE(renamed, original);
        QCOMPARE(zones().at(1).toObject()["customName"], "Top fans");
        QCOMPARE(call("devices.get", {{"id", id}})["zones"].toArray().first().toObject()["customName"], "Top fans");
        QCOMPARE(call("status")["unsavedChanges"], false);
        const auto saved = call("profile.save", {{"name", "After"}})["activeProfile"].toObject();
        QVERIFY(!read(path(saved["id"].toString())).contains("customZoneNames"));
        patch({{"left", "New"}, {"right", QJsonValue::Null}});
        QCOMPARE(call("status")["unsavedChanges"], false);
        call("profile.apply", {{"name", "After"}});
        QCOMPARE(left()["customName"], "New");
        QVERIFY(!zones().at(1).toObject().contains("customName"));
        call("profile.apply", {{"name", "Before"}});
        stop();
        devices.removeEndpoint(id);
        start();
        QCOMPARE(left()["name"], "Left");
        QCOMPARE(left()["customName"], "New");
        QCOMPARE(left()["automatic"], true);
        patch({{"left", "Unplugged"}});
        stop();
        add(0);
        start();
        QCOMPARE(left()["customName"], "Unplugged");
        place(id);
        call("layout.reset", {{"id", id}, {"zone", "left"}});
        call("layout.rejoin", {{"id", id}});
        call("layout.split", {{"id", id}});
        QCOMPARE(left()["customName"], "Unplugged");
        call("layout.reset", {{"id", id}});
        QCOMPARE(left()["customName"], "Unplugged");
        call("layout.reset");
        QCOMPARE(left()["customName"], "Unplugged");

        place(id);
        const auto groups = Layout::groupsToJson({{QString(32, 'a'), {"Pair", {{id, "left"}, {id, "right"}}}}});
        call("layout.restore", {{"devices", QJsonObject{}}, {"groups", groups}});
        const auto before = snapshot();
        patch({{"left", "<b>Desk</b>"}});
        QCOMPARE(snapshot()["groups"], groups);
        patch({{"left", "Unplugged"}});
        QCOMPARE(snapshot(), before);
        stop();
        const auto file = config + "/layout.json";
        auto layout = QJsonDocument::fromJson(read(file)).object();
        auto labels = layout["customZoneNames"].toObject()[id].toObject();
        labels.insert("right", "invalid\nname");
        labels.insert("unknown", "ignored");
        layout.insert("customZoneNames", QJsonObject{{id, labels}, {"other", 12}});
        write(file, QJsonDocument(layout).toJson());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Invalid saved zone names.*"));
        start();
        QCOMPARE(snapshot(), before);
        QVERIFY(QFileInfo::exists(file + ".bad"));
        patch({{"left", ""}});
        stop();
        start();
        QVERIFY(!left().contains("customName"));
        QCOMPARE(left()["name"], "Left");
    }

    void groups()
    {
        add(0);
        add(1);
        start();
        const auto snapshot = [&] {
            return call("layout.get", {{"includeGroups", true}, {"includeZones", true}});
        };
        const auto restore = [&](const QJsonObject &groups) {
            call("layout.restore", {{"devices", QJsonObject{}}, {"groups", groups}});
        };
        const QString first(32, 'a'), second(32, 'b');
        const Layout::Target a{"virtual:0", {}}, b{"virtual:1", {}};
        const Layout::Target c{"virtual:2", {}}, d{"virtual:3", {}};
        const auto pair = Layout::groupsToJson({{first, {"Pair", {a, b}}}});
        call("profile.save", {{"name", "Legacy"}});
        const auto initial = snapshot().value("devices");
        restore(pair);
        QCOMPARE(snapshot()["devices"], initial);
        QCOMPARE(call("status")["unsavedChanges"], true);
        call("profile.save", {{"name", "Pair"}});
        QCOMPARE(call("status")["unsavedChanges"], false);
        restore(Layout::groupsToJson({{first, {"Desk", {a, b}}}}));
        QCOMPARE(call("status")["unsavedChanges"], true);
        restore(pair);
        QCOMPARE(call("status")["unsavedChanges"], false);

        stop();
        devices.removeEndpoint(b.device);
        start();
        QCOMPARE(snapshot()["groups"], pair);
        QCOMPARE(snapshot()["devices"].toObject()[b.device].toObject()["connected"], false);
        call("layout.set", {{"id", b.device}, {"placement", Layout::json({.1, .2, .4, .5, 30})}});
        QCOMPARE(snapshot()["groups"], pair);
        call("layout.reset", {{"id", b.device}});
        QCOMPARE(snapshot()["groups"], pair);
        call("layout.split", {{"id", a.device}});
        QCOMPARE(snapshot()["groups"], QJsonObject{});
        const Layout::Target left{a.device, "left"}, right{a.device, "right"};
        const auto mixed = Layout::groupsToJson({{first, {"Fans", {left, right, b}}}});
        restore(mixed);
        call("layout.reset", {{"id", a.device}, {"zone", "left"}});
        QCOMPARE(snapshot()["groups"], mixed);
        call("layout.rejoin", {{"id", a.device}});
        QCOMPARE(snapshot()["groups"], QJsonObject{});
        call("layout.split", {{"id", a.device}});
        restore(mixed);
        call("layout.reset", {{"id", a.device}});
        QCOMPARE(snapshot()["groups"], QJsonObject{});
        add(2);
        add(3);
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"], 3);
        call("layout.set", {{"id", c.device}, {"placement", Layout::json({.1, .3, .3, .5, 42})}});
        restore(Layout::groupsToJson({{second, {"New", {a, c, d}}}}));
        call("profile.apply", {{"name", "Legacy"}});
        const auto newer = Layout::groupsToJson({{second, {"New", {c, d}}}});
        QCOMPARE(snapshot()["groups"], newer);
        QCOMPARE(call("status")["unsavedChanges"], false);
        call("profile.apply", {{"name", "Pair"}});
        const auto both = Layout::groupsToJson({{first, {"Pair", {a, b}}}, {second, {"New", {c, d}}}});
        QCOMPARE(snapshot()["groups"], both);
        QCOMPARE(snapshot()["devices"].toObject()[c.device].toObject()["rotation"], 42);
        QCOMPARE(call("status")["unsavedChanges"], false);

        const auto before = snapshot();
        const QJsonObject change{{a.device, QJsonObject{{"placement", Layout::json({})},
                                                        {"zones", QJsonValue::Null}}}};
        for (const auto &bad : QList<QJsonValue>{
                 false, QJsonObject{{"bad", pair[first]}}, QJsonObject{{first, pair[first]}, {second, pair[first]}},
                 Layout::groupsToJson({{first, {"", {a, b}}}}),
                 Layout::groupsToJson({{first, {"a\nb", {a, b}}}}),
                 Layout::groupsToJson({{first, {QString(65, 'x'), {a, b}}}}),
                 Layout::groupsToJson({{first, {"Pair", {a, a}}}}),
                 Layout::groupsToJson({{first, {"Pair", {a}}}}),
                 Layout::groupsToJson({{first, {"Pair", {a, {"fake", {}}}}}}),
                 Layout::groupsToJson({{first, {"Pair", {a, left}}}})}) {
            call("layout.restore", {{"devices", change}, {"groups", bad}}, "invalid_params");
            QCOMPARE(snapshot(), before);
        }
        const auto profile = call("status")["activeProfile"].toObject()["id"].toString();
        stop();
        const auto layoutPath = config + "/layout.json";
        const auto corrupt = [&](const QString &file, bool profile) {
            auto document = QJsonDocument::fromJson(read(file)).object();
            auto layout = profile ? document["layout"].toObject() : document;
            auto groups = layout["groups"].toObject();
            groups.insert("broken", true);
            layout.insert("groups", groups);
            if (profile) {
                document.insert("layout", layout);
            }
            write(file, QJsonDocument(profile ? document : layout).toJson());
        };
        corrupt(layoutPath, false);
        corrupt(path(profile), true);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Ignoring invalid profile .*"));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Invalid saved groups.*"));
        start();
        QCOMPARE(snapshot(), before);
        QVERIFY(QFileInfo::exists(layoutPath + ".bad"));
        QVERIFY(QFileInfo::exists(path(profile) + ".bad"));
        call("profile.apply", {{"name", "Pair"}}, "profile_not_found");
    }

    void client()
    {
        add(0);
        start();
        call("effect.set", {{"id", "gradient"}});
        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        client.startMonitoring(50);
        QTRY_VERIFY(client.layout().contains("virtual:0"));
        QTRY_COMPARE(client.effect()["id"].toString(), "gradient");
        const auto active = [&] { return client.status()["activeProfile"].toMap()["name"].toString(); };
        const auto edit = [&](int angle, double brightness) {
            client.setParameter({}, "angle", angle);
            client.setOutput({}, "brightness", brightness);
            auto placement = client.layout()["virtual:0"].toMap();
            placement["rotation"] = angle;
            client.setPlacement("virtual:0", placement, false);
        };
        edit(120, .6);
        client.profile("save", "First");
        QVERIFY(client.profileBusy());
        client.profile("save", "Ignored");
        QTRY_COMPARE(active(), "First");
        QCOMPARE(client.profiles().size(), 1);
        QVERIFY(client.canUndoLayout());
        QCOMPARE(call("status")["unsavedChanges"], false);
        const auto first = setup();
        QCOMPARE(first["output"].toObject()["brightness"], .6);
        QCOMPARE(first["layout"].toObject()["virtual:0"].toObject()["rotation"], 120);
        const auto firstEffect = first["effect"].toObject();
        const auto parameters = firstEffect["parameters"].toArray();
        QVERIFY(std::any_of(parameters.cbegin(), parameters.cend(), [](const QJsonValue &spec) {
            return spec.toObject()["property"] == "angle" && spec.toObject()["value"] == 120;
        }));

        client.beginLayoutDrag();
        edit(30, .2);
        client.profile("save", "Second");
        QTRY_COMPARE(active(), "Second");
        // The mouse can still be down; the editor stops moving once the drag has ended.
        QVERIFY(!client.layoutDragging());
        client.endLayoutDrag();
        QTest::qWait(100);
        QCOMPARE(call("layout.get")["virtual:0"].toObject()["rotation"], 30);
        edit(45, .4);
        client.profile("update", "Second");
        QTRY_VERIFY(!client.profileBusy());
        QCOMPARE(call("status")["unsavedChanges"], false);
        const auto second = setup();
        client.profile("rename", "Second", "Renamed");
        QTRY_COMPARE(active(), "Renamed");
        client.profile("duplicate", "Renamed", "Copy");
        QTRY_COMPARE(client.profiles().size(), 3);
        QVERIFY(client.canUndoLayout());

        client.selectEffect("solid");
        QTRY_COMPARE(client.effect()["id"].toString(), "solid");
        client.setParameter({}, "color", "#123456");
        client.setOutput({}, "brightness", .3);
        client.setPlacement("virtual:0", Layout::json({.2, .2, .3, .3, 60}).toVariantMap(), false);
        client.profile("apply", "First");
        QTRY_COMPARE(active(), "First");
        QTRY_COMPARE(client.effect(), firstEffect.toVariantMap());
        QTRY_COMPARE(client.output(), first["output"].toObject().toVariantMap());
        QTRY_COMPARE(client.layout(), first["layout"].toObject().toVariantMap());
        QVERIFY(!client.canUndoLayout());
        QTest::qWait(120);
        QCOMPARE(setup(), first);

        edit(15, .8);
        client.undoLayout();
        QVERIFY(client.canRedoLayout());
        client.profile("apply", "First");
        QTRY_VERIFY(!client.profileBusy());
        QVERIFY(!client.canRedoLayout());
        edit(90, .7);
        QTRY_VERIFY(client.status()["unsavedChanges"].toBool());
        QVERIFY(client.canUndoLayout());
        client.beginLayoutDrag();
        client.setPlacement("virtual:0", Layout::json({.1, .2, .3, .4, 180}).toVariantMap(), false);
        call("profile.apply", {{"name", "Renamed"}});
        QTRY_COMPARE(active(), "Renamed");
        QVERIFY(!client.layoutDragging());
        client.endLayoutDrag();
        QVERIFY(!client.canUndoLayout());
        QTRY_COMPARE(client.layout(), second["layout"].toObject().toVariantMap());
        QTRY_COMPARE(client.output(), second["output"].toObject().toVariantMap());
        QTRY_COMPARE(client.effect(), second["effect"].toObject().toVariantMap());
    }

    void queuedEdits()
    {
        add(0);
        start();
        call("effect.set", {{"id", "solid"}});
        call("output.set", {{"brightness", 1}});
        call("profile.save", {{"name", "Target"}});
        const auto target = setup();
        call("effect.set", {{"id", "gradient"}});
        call("profile.save", {{"name", "Start"}});
        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        client.startMonitoring(60000);
        QTRY_COMPARE(client.status()["activeProfile"].toMap()["name"].toString(), "Start");
        QTRY_COMPARE(client.effect()["id"].toString(), "gradient");
        const auto edit = [&] {
            client.setParameter({}, "angle", 45);
            client.setOutput({}, "brightness", .3);
            client.setParameter("virtual:0", "ledCount", 6);
        };
        const auto check = [&] {
            QTRY_COMPARE(client.effect()["id"].toString(), "solid");
            QTest::qWait(150);
            QCOMPARE(call("effect.get"), target["effect"].toObject());
            QCOMPARE(call("output.get"), target["output"].toObject());
            QCOMPARE(call("status")["unsavedChanges"], false);
            QCOMPARE(call("devices.get", {{"id", "virtual:0"}})["ledCount"], 6);
        };
        // The poll sees the switch while edits of the previous setup still wait to be sent.
        call("profile.apply", {{"name", "Target"}});
        client.request("status", {}, [&](const QJsonObject &, const QString &) {});
        edit();
        check();

        call("profile.apply", {{"name", "Start"}});
        client.request("status", {}, [](const QJsonObject &, const QString &) {});
        QTRY_COMPARE(client.effect()["id"].toString(), "gradient");
        client.profile("apply", "Target");
        edit();
        check();
    }

    void failedClientRequests()
    {
        start();
        const auto id = call("profile.save", {{"name", "Broken"}})["activeProfile"].toObject()["id"].toString();
        call("profile.save", {{"name", "Current"}});
        stop();
        auto broken = QJsonDocument::fromJson(read(path(id))).object();
        broken["effect"] = "removed";
        write(path(id), QJsonDocument(broken).toJson());
        add(0);
        start();
        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        client.startMonitoring(50);
        QTRY_VERIFY(client.layout().contains("virtual:0"));
        client.setPlacement("virtual:0", Layout::json({.1, .2, .3, .4, 90}).toVariantMap());
        QString error;
        connect(&client, &DaemonClient::profileFinished, this,
                [&](const QString &, const QString &message) { error = message; });
        client.profile("apply", "Broken");
        QTRY_COMPARE(error, "Unknown effect: removed");
        QVERIFY(!client.profileBusy() && client.canUndoLayout());
        QCOMPARE(client.status()["activeProfile"].toMap()["name"].toString(), "Current");

        // Losing the daemon in the middle of a request does not leave the menu blocked.
        client.profile("apply", "Current");
        QVERIFY(client.profileBusy());
        stop();
        QTRY_VERIFY(!client.profileBusy());
        QVERIFY(!error.isEmpty());
        start();
        QTRY_VERIFY(client.connected());
        client.profile("list");
        QTRY_VERIFY(!client.profileBusy());
        QCOMPARE(client.profiles().size(), 2);
    }

    void lateReplies()
    {
        QLocalServer server;
        QVERIFY(server.listen(root.filePath("delayed.sock")));
        DaemonClient client(server.fullServerName());
        client.startMonitoring(60000);
        QTRY_VERIFY(server.hasPendingConnections());
        auto *peer = server.nextPendingConnection();
        client.renameZone({"virtual:0", "left"}, "Top fans");
        QVERIFY(client.canUndoLayout());
        client.selectEffect("solid");
        client.setOutput({}, "brightness", .2);
        client.profile("apply", "New");

        const auto readThrough = [&](const QString &last, QJsonObject &ids) {
            while (!ids.contains(last)) {
                QTRY_VERIFY(peer->canReadLine());
                const auto request = QJsonDocument::fromJson(peer->readLine()).object();
                ids.insert(request["method"].toString(), request["id"]);
            }
        };
        const auto reply = [&](const QJsonValue &id, const QJsonObject &result) {
            peer->write(QJsonDocument(QJsonObject{{"id", id}, {"result", result}})
                            .toJson(QJsonDocument::Compact) + '\n');
        };
        QJsonObject old;
        readThrough("profile.apply", old);
        QVERIFY(old.contains("effect.set") && old.contains("output.set") && old.contains("status"));
        const QJsonObject active{{"id", "new"}, {"name", "New"}};
        reply(old["profile.apply"], {{"activeProfile", active}, {"unsavedChanges", false},
                                     {"profiles", QJsonArray{active}}});
        QTRY_VERIFY(!client.profileBusy());
        bool done = false;
        client.request("ping", {}, [&](const QJsonObject &, const QString &) { done = true; });
        QJsonObject fresh;
        readThrough("ping", fresh);
        reply(fresh["effect.get"], {{"id", "gradient"}});
        reply(fresh["output.get"], {{"brightness", .7}});
        const QJsonObject labels{{"left", "Top fans"}};
        reply(fresh["layout.get"], {{"virtual:0", QJsonObject{{"rotation", 45}, {"customZoneNames", labels}}}});
        reply(old["layout.restore"], {});
        reply(old["effect.get"], {{"id", "solid"}});
        reply(old["effect.set"], {{"id", "solid"}});
        reply(old["output.get"], {{"brightness", 1}});
        reply(old["output.set"], {{"brightness", .2}});
        reply(old["layout.get"], {});
        reply(old["status"], {{"version", "1"}, {"protocol", 1}, {"pid", 1}, {"uptimeSeconds", 1},
                              {"activeProfile", QJsonValue::Null}, {"unsavedChanges", true}});
        reply(fresh["ping"], {});
        QTRY_VERIFY(done);
        QCOMPARE(client.effect()["id"].toString(), "gradient");
        QCOMPARE(client.output()["brightness"].toDouble(), .7);
        QCOMPARE(client.layout()["virtual:0"].toMap()["rotation"].toInt(), 45);
        QCOMPARE(client.layout()["virtual:0"].toMap()["customZoneNames"].toMap(), labels.toVariantMap());
        QVERIFY(!client.canUndoLayout() && !client.canRedoLayout());
        QCOMPARE(client.status()["activeProfile"].toMap(), active.toVariantMap());
        QVERIFY(!client.status()["unsavedChanges"].toBool());
    }

    void window()
    {
        add(0);
        start();
        call("effect.set", {{"id", "rainbow"}});
        QVERIFY(QDir(config).mkdir("theme"));
        write(config + "/theme/colors.toml",
              "mode = \"dark\"\naccent = \"#7aa2f7\"\nbackground = \"#1a1b26\"\n"
              "lighter_background = \"#24283b\"\nforeground = \"#a9b1d6\"\n");
        Theme theme(config, nullptr, "/nonexistent/hyprctl");
        Translator translator(config + "/language", ":/i18n");
        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        client.startMonitoring(50);
        QList<QQmlError> warnings;
        QQmlApplicationEngine engine;
        connect(&engine, &QQmlEngine::warnings, this,
                [&](const QList<QQmlError> &errors) { warnings.append(errors); });
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QTRY_VERIFY(!client.preview().isEmpty());
        const auto item = [&](const QString &name) { return window->findChild<QQuickItem *>(name); };
        auto *button = item("profileButton");
        auto *list = item("profileList");
        auto *field = item("profileNameField");
        auto *unsaved = item("profileUnsaved");
        auto *label = item("activeProfileName");
        auto *popup = window->findChild<QObject *>("profileMenu");
        QVERIFY(button && list && field && unsaved && label && popup);
        const auto key = [&](Qt::Key k) { QTest::keyClick(window, k); };
        const auto open = [&] {
            QTest::keyClick(window, Qt::Key_P, Qt::ControlModifier);
            QTRY_VERIFY(popup->property("opened").toBool() && !client.profileBusy());
        };
        const auto activate = [&](const QString &name) {
            auto *action = item(name);
            QVERIFY(action && action->isVisible() && action->isEnabled());
            for (int i = 0; i < 12 && !action->hasActiveFocus(); ++i) {
                key(Qt::Key_Tab);
            }
            QVERIFY2(action->hasActiveFocus(), qPrintable(name));
            key(Qt::Key_Return);
        };
        const auto submit = [&](const QString &name) {
            QTRY_VERIFY(field->hasActiveFocus());
            field->setProperty("text", name);
            key(Qt::Key_Return);
            QTRY_VERIFY(!client.profileBusy());
        };
        open();
        QVERIFY(item("emptyProfiles")->isVisible());
        activate("newProfile");
        QTRY_VERIFY(field->hasActiveFocus());
        key(Qt::Key_Q);
        key(Qt::Key_Question);
        QCOMPARE(field->property("text").toString(), "q?");
        QVERIFY(!window->property("helpVisible").toBool());
        submit("Evening");
        QTRY_COMPARE(label->property("text").toString(), "Evening");
        QVERIFY(!unsaved->isVisible());
        activate("newProfile");
        submit("eVENING");
        QVERIFY(item("profileError")->isVisible());
        QVERIFY(item("profileError")->property("text").toString().contains("eVENING"));
        QCOMPARE(field->property("text").toString(), "eVENING");
        key(Qt::Key_Escape);
        QTRY_VERIFY(list->hasActiveFocus());
        activate("renameProfile");
        submit("<b>Work</b>");
        QCOMPARE(label->property("text").toString(), "<b>Work</b>");
        QCOMPARE(label->property("textFormat").toInt(), int(Qt::PlainText));
        activate("duplicateProfile");
        submit("Evening");
        QCOMPARE(client.profiles().size(), 2);
        QCOMPARE(list->property("currentIndex").toInt(), 1);
        key(Qt::Key_Up);
        QCOMPARE(list->property("currentIndex").toInt(), 0);
        key(Qt::Key_Down);
        key(Qt::Key_Return);
        QTRY_VERIFY(!popup->property("visible").toBool());
        QTRY_COMPARE(label->property("text").toString(), "Evening");
        QTRY_VERIFY(button->hasActiveFocus());

        client.setOutput({}, "brightness", .5);
        open();
        QVERIFY(unsaved->isVisible());
        activate("updateProfile");
        QTRY_VERIFY(!unsaved->isVisible());
        QCOMPARE(call("status")["unsavedChanges"], false);
        activate("deleteProfile");
        QTRY_VERIFY(item("cancelProfile")->hasActiveFocus());
        key(Qt::Key_Escape);
        QTRY_VERIFY(list->hasActiveFocus());
        QCOMPARE(client.profiles().size(), 2);
        activate("deleteProfile");
        activate("cancelProfile");
        QCOMPARE(call("profile.list")["profiles"].toArray().size(), 2);
        activate("deleteProfile");
        activate("confirmProfile");
        QTRY_COMPARE(client.profiles().size(), 1);
        QCOMPARE(label->property("text").toString(), "Profiles");
        key(Qt::Key_Escape);
        QTRY_VERIFY(!popup->property("visible").toBool());

        call("profile.rename", {{"name", "<b>Work</b>"}, {"newName", "Studio"}});
        for (const auto &name : {"Dawn", "Evening", "Focus", "Late night", "Reading", "Warm white"}) {
            call("profile.duplicate", {{"name", "Studio"}, {"newName", name}});
        }
        call("profile.apply", {{"name", "Evening"}});
        QTRY_COMPARE(label->property("text").toString(), "Evening");
        call("output.set", {{"brightness", .8}});
        QTRY_VERIFY(unsaved->isVisible());

        const QString shots = QDir(QFINDTESTDATA("../build")).filePath("screenshots");
        QVERIFY(QDir().mkpath(shots));
        const QString longName(64, 'W');
        for (const auto size : {QSize(1160, 800), QSize(640, 460)}) {
            window->resize(size);
            if (size.width() == 640) {
                write(config + "/theme/colors.toml",
                      "mode = \"light\"\naccent = \"#1e66f5\"\nbackground = \"#eff1f5\"\n"
                      "lighter_background = \"#dce0e8\"\nforeground = \"#4c4f69\"\n");
                write(config + "/theme.name", "light\n");
                QTRY_VERIFY(theme.light());
                call("profile.rename", {{"name", "Evening"}, {"newName", longName}});
                QTRY_COMPARE(label->property("text").toString(), longName);
                QTRY_VERIFY(label->property("truncated").toBool());
            }
            const auto prefix = shots + QString("/profiles-%1x%2-").arg(size.width()).arg(size.height());
            QTest::qWait(150);
            QCOMPARE(window->size(), size);
            QVERIFY(unsaved->isVisible());
            QVERIFY(button->width() <= button->parentItem()->width());
            QVERIFY(window->grabWindow().save(prefix + "header.png"));
            const auto center = button->mapToScene(button->boundingRect().center());
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
            QTRY_VERIFY(popup->property("opened").toBool() && list->hasActiveFocus());
            QTest::qWait(150);
            const double row = list->property("currentIndex").toInt() * 36 - list->property("contentY").toDouble();
            QVERIFY2(row >= 0 && row + 36 <= list->height(), qPrintable(QString("%1 %2").arg(row).arg(list->height())));
            QVERIFY(window->grabWindow().save(prefix + "menu.png"));
            QVERIFY(list->property("contentHeight").toDouble() > list->height());
            auto *bottom = item("applyProfile");
            QVERIFY(bottom->mapToScene({0, bottom->height()}).y() <= size.height());
            for (int i = 0; i < client.profiles().size(); ++i) {
                key(Qt::Key_Down);
            }
            QTRY_VERIFY(list->property("contentY").toDouble() > 0);
            key(Qt::Key_Escape);
            QTRY_VERIFY(!popup->property("visible").toBool());
        }
        open();
        activate("duplicateProfile");
        submit(longName);
        QTRY_VERIFY(item("profileError")->isVisible());
        auto *confirm = item("confirmProfile");
        QTRY_VERIFY(confirm->mapToScene({0, confirm->height()}).y() <= window->height());
        key(Qt::Key_Escape);
        call("profile.apply", {{"name", "Dawn"}});
        QTRY_COMPARE(label->property("text").toString(), "Dawn");
        QTRY_VERIFY(!unsaved->isVisible());
        QTRY_COMPARE(list->property("currentIndex").toInt(), 0);
        stop();
        QTRY_VERIFY(!client.connected());
        QTRY_VERIFY(!button->isVisible() && !popup->property("visible").toBool());
        client.profile("save", "Offline");
        QVERIFY(!client.profileBusy());
        QVERIFY(warnings.isEmpty());
    }

    void roundTrip()
    {
        add(0);
        add(1);
        start();
        call("effect.set", {{"id", "gradient"}, {"parameters", QJsonObject{
            {"from", "blue"}, {"angle", 120}, {"speed", 1.5}}}});
        call("output.set", {{"brightness", .7}, {"gamma", 1.3}, {"saturation", 1.1}});
        place("virtual:0");
        const auto original = setup();
        const auto saved = call("profile.save", {{"name", "Work"}});
        const auto active = saved["activeProfile"].toObject();
        const auto file = path(active["id"].toString());
        const auto contents = read(file);
        QVERIFY(!contents.isEmpty());
        QCOMPARE(saved["unsavedChanges"], false);
        call("output.set", {{"brightness", .5}});
        QCOMPARE(call("status")["unsavedChanges"], true);
        call("output.set", {{"brightness", .7}});
        QCOMPARE(call("status")["unsavedChanges"], false);

        call("effect.set", {{"parameters", QJsonObject{{"from", "#ff0000"}, {"to", "#112233"},
                                                       {"angle", 0}, {"speed", 2}}}});
        call("color.set", {{"color", "#123456"}});
        call("output.set", {{"gamma", 2.2}, {"brightness", .4}});
        call("output.set", {{"device", "virtual:0"}, {"blue", .1}, {"red", .8}});
        call("layout.reset");
        place("virtual:1");
        call("devices.setProperty", {{"id", "virtual:0"}, {"property", "enabled"}, {"value", false}});
        QCOMPARE(call("profile.list")["unsavedChanges"], true);
        stop();
        QCOMPARE(read(file), contents);
        start();
        QCOMPARE(call("profile.list")["unsavedChanges"], true);
        QCOMPARE(call("profile.apply", {{"name", "work"}}), saved);
        QCOMPARE(setup(), original);
        stop();
        start();
        QCOMPARE(setup(), original);
        QCOMPARE(call("profile.list"), saved);
        QCOMPARE(call("status")["activeProfile"], active);
        QCOMPARE(read(file), contents);
        const auto state = QJsonDocument::fromJson(read(config + "/state.json")).object();
        QCOMPARE(state["devices"].toObject()["virtual:0"].toObject()["enabled"], false);
        QCOMPARE(state["effects"].toObject()["solid"].toObject()["color"], "#123456");
        QVERIFY(!contents.contains("enabled"));
        QVERIFY(!contents.contains("solid"));
    }

    void themeAndAutomaticPlacement()
    {
        add(0);
        QVERIFY(QDir().mkdir(config + "/theme"));
        const auto colors = config + "/theme/colors.toml";
        write(colors, "accent = '#abcdef'\n");
        start();
        const auto saved = call("profile.save", {{"name", "Linked"}});
        QCOMPARE(call("color.get")["color"], "#abcdef");
        call("color.set", {{"color", "#abcdef"}});
        QCOMPARE(call("status")["unsavedChanges"], true);
        write(colors, "accent = '#010203'\n");
        QTRY_COMPARE(call("theme.get")["accent"], "#010203");
        QCOMPARE(call("profile.apply", {{"name", "Linked"}}), saved);
        QCOMPARE(call("color.get")["color"], "#010203");
        write(colors, "accent = '#456789'\n");
        QTRY_COMPARE(call("color.get")["color"], "#456789");
        QCOMPARE(call("status")["unsavedChanges"], false);
        call("layout.split", {{"id", "virtual:0"}});
        QCOMPARE(call("status")["unsavedChanges"], true);
        call("layout.reset");
        QCOMPARE(call("status")["unsavedChanges"], false);
        call("output.set", {{"device", "virtual:0"}, {"brightness", 1}});
        QCOMPARE(call("status")["unsavedChanges"], true);
        call("output.set", {{"device", "virtual:0"}, {"brightness", QJsonValue::Null}});
        QCOMPARE(call("status")["unsavedChanges"], false);
    }

    void knownDevices()
    {
        add(0);
        start();
        place("virtual:0");
        const auto before = setup();
        devices.removeEndpoint("virtual:0");
        QTRY_COMPARE(call("status")["devices"], 0);
        call("profile.save", {{"name", "Away"}});
        add(0);
        add(1);
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"], 2);
        place("virtual:1");
        const auto both = setup();
        QCOMPARE(call("status")["unsavedChanges"], false);
        call("layout.reset", {{"id", "virtual:0"}});
        call("output.set", {{"device", "virtual:0"}, {"gamma", 3}});
        QCOMPARE(call("status")["unsavedChanges"], true);
        devices.removeEndpoint("virtual:0");
        QTRY_COMPARE(call("status")["devices"], 1);
        call("profile.apply", {{"name", "Away"}});
        QCOMPARE(call("layout.get")["virtual:0"].toObject()["connected"], false);
        QCOMPARE(call("layout.zones")["virtual:0"].toObject()["split"], true);
        QCOMPARE(call("output.get"), both["output"].toObject());
        add(0);
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"], 2);
        QCOMPARE(setup(), both);
        QCOMPARE(call("layout.get")["virtual:0"], before["layout"].toObject()["virtual:0"]);
        QCOMPARE(call("status")["unsavedChanges"], false);
    }

    void namesAndLifecycle()
    {
        start();
        for (const auto &name : QStringList{"", "   ", "a\nb", "\tx", QString(65, 'x'),
                                            QString("a") + QChar(0x7f)}) {
            call("profile.save", {{"name", name}}, "invalid_params");
        }
        call("profile.save", {{"name", 12}}, "invalid_params");
        call("profile.save", {{"name", "x"}, {"replace", 1}}, "invalid_params");
        const auto active = call("profile.save", {{"name", "  ../x  "}})["activeProfile"].toObject();
        const auto id = active["id"].toString();
        QCOMPARE(active["name"], "../x");
        QVERIFY(QFileInfo::exists(path(id)));
        QVERIFY(!QFileInfo::exists(config + "/x.json"));
        const auto original = read(path(id));
        call("color.set", {{"color", "#000000"}});
        call("profile.save", {{"name", "../X"}}, "profile_exists");
        call("profile.delete", {{"name", "../"}}, "profile_not_found");
        call("profile.duplicate", {{"name", "../X"}, {"newName", "a/b"}});
        QCOMPARE(call("profile.list")["activeProfile"], active);
        call("profile.rename", {{"name", "../x"}, {"newName", "A/B"}}, "profile_exists");
        call("profile.duplicate", {{"name", "../x"}, {"newName", "A/B"}}, "profile_exists");
        QCOMPARE(read(path(id)), original);
        QCOMPARE(call("profile.update", {{"name", "../x"}})["unsavedChanges"], false);
        QVERIFY(read(path(id)) != original);
        const auto renamed = call("profile.rename", {{"name", "../x"}, {"newName", "Work"}})
                                 ["activeProfile"].toObject();
        QCOMPARE(renamed["id"], id);
        QCOMPARE(renamed["name"], "Work");
        call("profile.apply", {{"name", "a/b"}});
        QCOMPARE(call("effect.get")["parameters"].toArray().first().toObject()["linked"], "accent");
        QCOMPARE(call("profile.save", {{"name", "work"}, {"replace", true}})["activeProfile"], renamed);
        QCOMPARE(call("profile.delete", {{"name", "a/b"}})["activeProfile"], renamed);
        call("profile.duplicate", {{"name", "work"}, {"newName", QString(64, 'x')}});
        const auto deleted = call("profile.delete", {{"name", "WORK"}});
        QCOMPARE(deleted["profiles"].toArray().size(), 1);
        QVERIFY(deleted["activeProfile"].isNull());
        QCOMPARE(deleted["unsavedChanges"], false);
        stop();
        start();
        QCOMPARE(call("profile.list"), deleted);
    }

    void badFiles()
    {
        start();
        const auto good = call("profile.save", {{"name", "Good"}});
        const auto goodPath = path(good["activeProfile"].toObject()["id"].toString());
        const auto badPath = path(call("profile.save", {{"name", "Bad"}})["activeProfile"]
                                  .toObject()["id"].toString());
        stop();
        write(badPath, "{broken");
        write(badPath + ".bad", "earlier");
        write(config + "/profiles/other.json", "ignore");
        const auto link = path(QString(32, 'a'));
        QVERIFY(QFile::link(goodPath, link));
        QTest::ignoreMessage(QtWarningMsg, qPrintable("Ignoring invalid profile " + badPath + "."));
        start();
        QCOMPARE(call("profile.list")["profiles"], good["profiles"]);
        QVERIFY(call("status")["activeProfile"].isNull());
        QCOMPARE(read(badPath + ".bad"), "earlier");
        QCOMPARE(read(badPath + ".1.bad"), "{broken");
        QVERIFY(!QFileInfo::exists(config + "/profiles/other.json.bad"));
        QVERIFY(!QFileInfo::exists(link + ".bad"));
        QCOMPARE(call("profile.apply", {{"name", "Good"}}), good);
        stop();
        QTest::ignoreMessage(QtWarningMsg, qPrintable("Ignoring invalid profile " + badPath + "."));
        start();
        QVERIFY(!QFileInfo::exists(badPath + ".2.bad"));
    }

    void fallbackKeepsRememberedValues()
    {
        const QJsonObject effects{{"solid", QJsonObject{{"color", "#abcdef"}}}};
        write(config + "/state.json", QJsonDocument(QJsonObject{
            {"version", 1}, {"activeEffect", "removed"}, {"devices", QJsonObject{}}, {"effects", effects}}).toJson());
        QTest::ignoreMessage(QtWarningMsg, "Cannot restore effect: Unknown effect: removed");
        start();
        call("effect.set", {{"id", "rainbow"}});
        call("effect.set", {{"id", "solid"}});
        QCOMPARE(call("color.get")["color"], "#abcdef");
    }

    void missingParameterUsesDefault()
    {
        start();
        call("effect.set", {{"id", "gradient"}, {"parameters", QJsonObject{{"angle", 120}, {"speed", 1.5}}}});
        const auto file = path(call("profile.save", {{"name", "Old"}})["activeProfile"]
                               .toObject()["id"].toString());
        call("effect.set", {{"id", "solid"}});
        stop();
        auto old = QJsonDocument::fromJson(read(file)).object();
        auto parameters = old["parameters"].toObject();
        parameters.remove("speed");
        old["parameters"] = parameters;
        write(file, QJsonDocument(old).toJson());
        start();
        QCOMPARE(call("profile.apply", {{"name", "Old"}})["unsavedChanges"], false);
        for (const auto &value : call("effect.get")["parameters"].toArray()) {
            const auto spec = value.toObject();
            if (spec["property"] == "angle") {
                QCOMPARE(spec["value"], 120);
            } else if (spec["property"] == "speed") {
                QCOMPARE(spec["value"], spec["default"]);
            }
        }
    }

    void editedFileMatchesAfterApply()
    {
        add(0);
        start();
        call("layout.set", {{"id", "virtual:0"}, {"placement", Layout::json({.1, .3, .5, .4, 0})}});
        call("color.set", {{"color", "#abcdef"}});
        const auto file = path(call("profile.save", {{"name", "Edited"}})["activeProfile"]
                               .toObject()["id"].toString());
        stop();
        auto edited = QJsonDocument::fromJson(read(file)).object();
        edited["parameters"] = QJsonObject{{"color", "#ABCDEF"}};
        auto layout = edited["layout"].toObject();
        layout["placements"] = QJsonObject{{"virtual:0", Layout::json({.1, .3, .5, .4, 360})}};
        layout["zones"] = QJsonObject{{"virtual:0", QJsonObject{{"split", false}, {"placements", QJsonObject{}}}}};
        edited["layout"] = layout;
        write(file, QJsonDocument(edited).toJson());
        start();
        QCOMPARE(call("status")["unsavedChanges"], false);
        QCOMPARE(call("profile.apply", {{"name", "Edited"}})["unsavedChanges"], false);
        call("color.set", {{"color", "#abcdee"}});
        QCOMPARE(call("status")["unsavedChanges"], true);
    }

    void applyReachesTheLights()
    {
        add(0);
        start();
        call("color.set", {{"color", "#ffffff"}});
        call("output.set", {{"brightness", 1}, {"gamma", 1}});
        const auto latest = [this] {
            const auto packets = devices.packets("virtual:0");
            return packets.isEmpty() ? QByteArray() : packets.last().bytes;
        };
        QTRY_VERIFY(!latest().isEmpty());
        QTest::qWait(150);
        const auto bright = latest();
        call("profile.save", {{"name", "Bright"}});
        call("output.set", {{"brightness", .2}});
        QTRY_VERIFY(latest() != bright);
        // Only the correction differs, so a stale one would leave the lights dim.
        QTest::qWait(150);
        call("profile.apply", {{"name", "Bright"}});
        QTRY_COMPARE(latest(), bright);
    }

    void failedApply()
    {
        add(0);
        start();
        place("virtual:0");
        call("effect.set", {{"id", "gradient"}});
        const auto file = path(call("profile.save", {{"name", "A"}})["activeProfile"]
                               .toObject()["id"].toString());
        call("layout.reset");
        call("color.set", {{"color", "#ab1234"}});
        const auto list = call("profile.save", {{"name", "B"}});
        const auto before = setup();
        stop();
        const auto valid = read(file);
        const auto statePath = config + "/state.json";
        const auto layoutPath = config + "/layout.json";
        const auto state = read(statePath);
        const auto layout = read(layoutPath);
        for (const auto &key : {"effect", "parameters"}) {
            auto invalid = QJsonDocument::fromJson(valid).object();
            if (QString(key) == "effect") {
                invalid["effect"] = "removed";
            } else {
                auto parameters = invalid["parameters"].toObject();
                parameters.insert("angle", -1);
                invalid["parameters"] = parameters;
            }
            write(file, QJsonDocument(invalid).toJson());
            start();
            call("profile.apply", {{"name", "A"}}, "invalid_profile");
            QCOMPARE(setup(), before);
            QCOMPARE(call("profile.list"), list);
            stop();
            QCOMPARE(read(statePath), state);
            QCOMPARE(read(layoutPath), layout);
        }
        write(file, valid);
        // Remove a temporary search path after discovery. The catalog still
        // validates, but loading the effect must roll back both file commits.
        const auto search = config + "/search";
        QVERIFY(QFile::link(QFINDTESTDATA("../effects"), search));
        const auto previousEffects = qgetenv("OMANEON_EFFECT_PATH");
        qputenv("OMANEON_EFFECT_PATH", search.toUtf8());
        start();
        if (previousEffects.isNull()) {
            qunsetenv("OMANEON_EFFECT_PATH");
        } else {
            qputenv("OMANEON_EFFECT_PATH", previousEffects);
        }
        QVERIFY(QFile::remove(search));
        call("profile.apply", {{"name", "A"}}, "invalid_profile");
        QCOMPARE(read(statePath), state);
        QCOMPARE(read(layoutPath), layout);
        QCOMPARE(setup(), before);
        QCOMPARE(call("profile.list"), list);
        for (const auto &blocked : {layoutPath, statePath}) {
            QVERIFY(QFile::rename(blocked, blocked + ".saved"));
            QVERIFY(QDir().mkdir(blocked));
            call("profile.apply", {{"name", "A"}}, "profile_io_error");
            QVERIFY(QDir().rmdir(blocked));
            QVERIFY(QFile::rename(blocked + ".saved", blocked));
            QCOMPARE(read(statePath), state);
            QCOMPARE(read(layoutPath), layout);
            QCOMPARE(setup(), before);
            QCOMPARE(call("profile.list"), list);
        }
        const auto directory = config + "/profiles";
        QVERIFY(QDir().rename(directory, directory + ".old"));
        QVERIFY(QFile::link(directory + ".old", directory));
        call("profile.save", {{"name", "new"}}, "profile_io_error");
        call("profile.delete", {{"name", "B"}}, "profile_io_error");
        call("profile.update", {{"name", "A"}}, "profile_io_error");
        QCOMPARE(call("profile.list"), list);
        QCOMPARE(read(statePath), state);
        QCOMPARE(read(file), valid);
    }

    void upgrade()
    {
        const QJsonObject effects{{"solid", QJsonObject{{"color", "#abcdef"}}}};
        const QJsonObject state{{"version", 1}, {"activeEffect", "solid"}, {"devices", QJsonObject{}},
                                {"effects", effects}, {"output", QJsonObject{{"brightness", .5}}}};
        const auto rectangle = Layout::json({.1, .2, .6, .5, 120});
        const QJsonObject layout{{"version", 1}, {"placements", QJsonObject{{"virtual:0", rectangle}}}};
        write(config + "/state.json", QJsonDocument(state).toJson());
        write(config + "/layout.json", QJsonDocument(layout).toJson());
        start();
        QVERIFY(call("profile.list")["profiles"].toArray().isEmpty());
        QVERIFY(call("status")["activeProfile"].isNull());
        QCOMPARE(call("color.get")["color"], "#abcdef");
        QCOMPARE(call("output.get")["brightness"], .5);
        const auto placement = call("layout.get")["virtual:0"].toObject();
        for (auto it = rectangle.begin(); it != rectangle.end(); ++it) {
            QCOMPARE(placement[it.key()], it.value());
        }
        stop();
        QVERIFY(!QFileInfo::exists(config + "/profiles"));
        QVERIFY(!QJsonDocument::fromJson(read(config + "/state.json")).object().contains("activeProfile"));
        QCOMPARE(QJsonDocument::fromJson(read(config + "/layout.json")).object(), layout);
    }

    void cli()
    {
        const auto binary = QFINDTESTDATA("../build/omaneon");
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("XDG_RUNTIME_DIR", root.path());
        QByteArray output, error;
        const auto run = [&](QStringList args) {
            QProcess process;
            process.setProcessEnvironment(env);
            process.start(binary, QStringList{"profile"} + args);
            QElapsedTimer timer;
            timer.start();
            while (process.state() != QProcess::NotRunning && timer.elapsed() < 5000) {
                QTest::qWait(5);
            }
            output = process.readAllStandardOutput();
            error = process.readAllStandardError();
            return process.state() == QProcess::NotRunning ? process.exitCode() : -1;
        };
        QCOMPARE(run({"list", "--json"}), 3);
        QCOMPARE(QJsonDocument::fromJson(output).object()["running"], false);
        QCOMPARE(run({"delete"}), 2);
        QCOMPARE(run({"delete", "Name", "--replace"}), 2);
        start();
        QCOMPARE(run({}), 0);
        QVERIFY(output.contains("No profiles"));
        QCOMPARE(run({"save", "My work", "--json"}), 0);
        QCOMPARE(QJsonDocument::fromJson(output).object(), call("profile.list"));
        QCOMPARE(run({"save", "my WORK"}), 1);
        QCOMPARE(run({"save", "my WORK", "--replace"}), 0);
        call("color.set", {{"color", "#112233"}});
        QCOMPARE(run({"list"}), 0);
        QCOMPARE(output, "* My work (unsaved changes)\n");
        QCOMPARE(run({"apply", "My", "--json"}), 1);
        QVERIFY(error.contains("Unknown profile: My"));
        QCOMPARE(run({"delete", "My"}), 1);
        QCOMPARE(run({"apply", "MY WORK", "--json"}), 0);
        QCOMPARE(QJsonDocument::fromJson(output).object()["unsavedChanges"], false);
        QCOMPARE(run({"update", "My work"}), 0);
        QCOMPARE(run({"duplicate", "My work", "two"}), 0);
        QCOMPARE(run({"rename", "two", "three"}), 0);
        QCOMPARE(run({"delete", "THREE", "--json"}), 0);
        QCOMPARE(QJsonDocument::fromJson(output).object()["profiles"].toArray().size(), 1);
        QCOMPARE(run({"delete", "My work"}), 0);
        QCOMPARE(run({"save", "--", "--json"}), 0);
        QCOMPARE(output, "* --json\n");
    }
};

int runProfileTests(int argc, char **argv)
{
    ProfileTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "profile_tests.moc"
