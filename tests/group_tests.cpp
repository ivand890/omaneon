#include "daemon.h"
#include "daemonclient.h"
#include "layout.h"
#include "layouteditor.h"
#include "theme.h"
#include "translator.h"
#include "virtualenumerator.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QPainter>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>
#include <cmath>

class GroupTests : public QObject
{
    Q_OBJECT
    QTemporaryDir root;
    QString config;
    QByteArray previousConfig, previousTheme;
    VirtualEnumerator devices;
    std::unique_ptr<Daemon> daemon;
    QLocalSocket socket;
    const QString first = QString(32, 'a'), second = QString(32, 'b');
    const Layout::Target a{"virtual:0", {}}, b{"virtual:1", {}}, c{"virtual:2", {}}, d{"virtual:3", {}};
    const Layout::Group pair{"Cooler", {c, a}};
    const Layout::Items initial{
        {a, {.17, .4, .18, .18}}, {b, {.72, .65, .18, .16}}, {c, {.43, .4, .18, .18}}
    };

    QString path() const { return root.filePath("omaneon/daemon.sock"); }

    QJsonObject snapshot()
    {
        return call("layout.get", {{"includeGroups", true}, {"includeZones", true},
                                   {"includeHidden", true}, {"includeOrder", true}});
    }

    void prepare(int count = 3)
    {
        for (int i = 0; i < count; ++i) {
            add(i);
        }
        start();
        call("effect.set", {{"id", "gradient"}, {"parameters", QJsonObject{{"angle", 0}, {"speed", 0}}}});
        for (auto it = initial.begin(); it != initial.end(); ++it) {
            call("layout.set", {{"id", it.key().device}, {"placement", Layout::json(it.value())}});
        }
        restore({{first, pair}});
    }

    void restore(const Layout::Groups &groups)
    {
        call("layout.restore", {{"devices", QJsonObject{}}, {"groups", Layout::groupsToJson(groups)}});
    }

    static void settle(DaemonClient &client)
    {
        QElapsedTimer timer;
        timer.start();
        while (client.m_layoutPending && timer.elapsed() < 3000) {
            QTest::qWait(1);
        }
        QCOMPARE(client.m_layoutPending, 0);
        QVERIFY2(client.error().isEmpty(), qPrintable(client.error()));
    }

    void action(DaemonClient &client, const std::function<void()> &edit)
    {
        settle(client);
        const auto before = snapshot();
        const auto count = client.m_undo.size();
        edit();
        settle(client);
        QCOMPARE(client.m_undo.size(), count + 1);
        const auto after = snapshot();
        QVERIFY(before != after);
        client.undoLayout();
        settle(client);
        QCOMPARE(snapshot(), before);
        client.redoLayout();
        settle(client);
        QCOMPARE(snapshot(), after);
    }

    static void compareBox(const Placement &actual, const Placement &expected)
    {
        QVERIFY(qAbs(actual.x - expected.x) < 1e-10);
        QVERIFY(qAbs(actual.y - expected.y) < 1e-10);
        QVERIFY(qAbs(actual.width - expected.width) < 1e-10);
        QVERIFY(qAbs(actual.height - expected.height) < 1e-10);
        QVERIFY(qAbs(std::remainder(actual.rotation - expected.rotation, 360.)) < 1e-10);
    }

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

    void add(int index)
    {
        DeviceEndpoint endpoint;
        endpoint.bus = "virtual";
        endpoint.path = QString::number(index);
        devices.addEndpoint(endpoint);
    }

    void start()
    {
        daemon = std::make_unique<Daemon>(path(), &devices,
                                          QStringList{root.filePath("plugins")});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        socket.connectToServer(path());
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

    static QQuickItem *findItem(QQuickItem *item, const QString &name)
    {
        if (item->objectName() == name) {
            return item;
        }
        for (auto *child : item->childItems()) {
            if (auto *found = findItem(child, name)) {
                return found;
            }
        }
        return nullptr;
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
        previousConfig = qgetenv("OMANEON_CONFIG_DIR");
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
        qputenv("OMANEON_CONFIG_DIR", previousConfig);
        qputenv("OMANEON_THEME_DIR", previousTheme);
    }

    void persistenceProfilesAndColors()
    {
        prepare(4);
        const auto legacy = Layout::groupsToJson({{first, pair}});
        QCOMPARE(snapshot()["groups"], legacy);
        QVERIFY(!legacy[first].toObject().contains("rotation"));
        call("profile.save", {{"name", "Legacy"}});
        stop();
        start();
        QCOMPARE(snapshot()["groups"], legacy);
        QVERIFY(!QFileInfo::exists(config + "/layout.json.bad"));
        QTRY_COMPARE(daemon->m_lastFrames.size(), 4);
        const auto frames = daemon->m_lastFrames;
        const auto devicesBefore = snapshot().value("devices");
        for (const auto &groups : {Layout::Groups{}, Layout::Groups{{first, pair}},
                                   Layout::Groups{{first, {"Cooler", {c, a}, -330}}}}) {
            const auto count = devices.packets(a.device).size();
            restore(groups);
            QTRY_VERIFY(devices.packets(a.device).size() > count);
            QCOMPARE(daemon->m_lastFrames, frames);
            QCOMPARE(snapshot()["devices"], devicesBefore);
        }
        const auto rotated = snapshot()["groups"].toObject();
        QCOMPARE(rotated[first].toObject()["rotation"], 30);
        QCOMPARE(call("status")["unsavedChanges"], true);
        const auto id = call("profile.save", {{"name", "Turned"}})["activeProfile"].toObject()["id"].toString();
        const auto file = config + "/profiles/" + id + ".json";
        const auto layoutFile = config + "/layout.json";
        stop();
        QCOMPARE(QJsonDocument::fromJson(read(layoutFile)).object()["groups"], rotated);
        QCOMPARE(QJsonDocument::fromJson(read(file)).object()["layout"].toObject()["groups"], rotated);
        start();
        QCOMPARE(snapshot()["groups"], rotated);
        QCOMPARE(call("status")["unsavedChanges"], false);
        call("profile.apply", {{"name", "Legacy"}});
        QCOMPARE(snapshot()["groups"], legacy);
        call("profile.apply", {{"name", "Turned"}});
        QCOMPARE(snapshot()["groups"], rotated);
        QCOMPARE(call("status")["unsavedChanges"], false);

        const auto unchanged = snapshot();
        const auto invalid = [&](QJsonValue value) {
            auto group = rotated[first].toObject();
            group.insert("rotation", value);
            return QJsonObject{{first, group}};
        };
        for (const auto &bad : QList<QJsonValue>{"30", true, QJsonValue::Null, QJsonArray{}}) {
            const QJsonObject changes{{a.device, QJsonObject{{"placement", Layout::json({})},
                                                             {"zones", QJsonValue::Null}}}};
            call("layout.restore", {{"devices", changes}, {"groups", invalid(bad)}}, "invalid_params");
            QCOMPARE(snapshot(), unchanged);
        }
        restore({{first, pair}, {second, {"Desk", {b, d}, 10}}});
        stop();
        auto layout = QJsonDocument::fromJson(read(layoutFile)).object();
        auto groups = layout["groups"].toObject();
        groups.insert(first, invalid("bad")[first]);
        layout.insert("groups", groups);
        write(layoutFile, QJsonDocument(layout).toJson());
        auto profile = QJsonDocument::fromJson(read(file)).object();
        layout = profile["layout"].toObject();
        layout.insert("groups", invalid("bad"));
        profile.insert("layout", layout);
        write(file, QJsonDocument(profile).toJson());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Invalid saved groups.*"));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Ignoring invalid profile .*"));
        start();
        groups.remove(first);
        QCOMPARE(snapshot()["groups"], groups);
        QVERIFY(QFileInfo::exists(layoutFile + ".bad"));
        QVERIFY(QFileInfo::exists(file + ".bad"));
        call("profile.apply", {{"name", "Turned"}}, "profile_not_found");
    }

    void fieldsAndLimits()
    {
        prepare();
        DaemonClient client(path());
        client.startMonitoring(30);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_COMPARE(client.groups().size(), 1);
        editor.selectGroup(first);
        const auto original = editor.selectionBox();
        compareBox(original, {.17, .4, .44, .18});
        action(client, [&] { editor.edit("rotation", -47); });
        compareBox(editor.selectionBox(), {.17, .4, .44, .18, 313});
        action(client, [&] { editor.edit("rotation", 0); });
        for (const auto &target : pair.members) {
            compareBox(editor.m_placements[target], initial[target]);
        }
        action(client, [&] { editor.edit("rotation", 30); });
        action(client, [&] { editor.edit("x", .2); });
        action(client, [&] { editor.edit("y", .35); });
        compareBox(editor.selectionBox(), {.2, .35, .44, .18, 30});
        action(client, [&] { editor.edit("width", .66); });
        compareBox(editor.selectionBox(), {.09, .305, .66, .27, 30});
        action(client, [&] { editor.edit("height", .18); });
        compareBox(editor.selectionBox(), {.2, .35, .44, .18, 30});
        const auto before = client.layout();
        const auto count = client.m_undo.size();
        editor.edit("x", -2);
        editor.edit("y", 2);
        editor.edit("width", .001);
        editor.edit("height", 6);
        editor.edit("width", -1);
        editor.edit("rotation", qInf());
        QCOMPARE(client.layout(), before);
        QCOMPARE(client.m_undo.size(), count);
        action(client, [&] { editor.resetSelection(); });
        QCOMPARE(client.groups()[first].rotation, 0.);
        client.undoLayout();
        settle(client);
        editor.selectMember(a.device, {});
        action(client, [&] { editor.edit("rotation", 65); });
        QCOMPARE(client.groups()[first].rotation, 30.);
        editor.selectGroup(first);
        QVERIFY(editor.selectionBox().height > .18);

        client.setGroups({{first, pair}});
        client.setItems({{a, {-.04, -.04, .1, .1}}, {c, {.94, .94, .1, .1}}}, true);
        action(client, [&] { editor.manipulate("rotate", 90, 0, false); });
        const auto stopped = client.groups()[first].rotation;
        QVERIFY(stopped > 0 && stopped < 5);
        QCOMPARE(editor.m_placements[a].rotation, stopped);
        QCOMPARE(editor.m_placements[c].rotation, stopped);
        action(client, [&] { client.resetPlacement(); });
        QCOMPARE(client.groups()[first].rotation, 0.);
    }

    void mixedSelectionAndHistory()
    {
        prepare(4);
        restore({{first, pair}, {second, {"Desk", {d, b}, 20}}});
        DaemonClient client(path());
        client.startMonitoring(25);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_COMPARE(client.groups().size(), 2);
        editor.selectGroup(first);
        editor.extend(false);
        QCOMPARE(editor.selectionCount(), 4);
        action(client, [&] { editor.manipulate("rotate", 15, 0); });
        QCOMPARE(editor.selectionBox().rotation, 0.);
        QCOMPARE(client.groups()[first].rotation, 15.);
        QCOMPARE(client.groups()[second].rotation, 35.);
        QVERIFY(!editor.addingToGroup());
        action(client, [&] { editor.group(); });
        QCOMPARE(client.groups().size(), 1);
        QCOMPARE(client.groups().first().rotation, 0.);
        client.undoLayout();
        settle(client);
        editor.selectGroup(first);
        action(client, [&] { editor.arrange(); });
        QCOMPARE(client.groups()[first].rotation, 15.);
        QCOMPARE(client.groups()[second].rotation, 35.);
        action(client, [&] { editor.bringToFront(); });
        QCOMPARE(client.groups()[first].rotation, 15.);
        action(client, [&] { editor.edit("rotation", 25); });
        auto remote = client.groups();
        remote[second].rotation = 123;
        restore(remote);
        QTRY_COMPARE(client.groups(), remote);
        client.undoLayout();
        settle(client);
        QCOMPARE(client.groups()[first].rotation, 15.);
        QCOMPARE(client.groups()[second].rotation, 123.);
        client.redoLayout();
        settle(client);
        QCOMPARE(snapshot()["groups"], Layout::groupsToJson(remote));
    }

    void fitShowsTurnedOutline()
    {
        prepare();
        restore({{first, {"Corners", {a, b, c}, 45}}});
        DaemonClient client(path());
        client.startMonitoring(25);
        LayoutEditor editor;
        editor.setSize({800, 500});
        editor.setClient(&client);
        QTRY_COMPARE(client.groups().size(), 1);
        // The members stay inside the canvas, but the turned box reaches past its edges.
        client.setItems({{a, {0, 0, .2, .2, 0}}, {b, {.8, 0, .2, .2, 0}}, {c, {0, .8, .2, .2, 0}}}, true);
        settle(client);
        editor.fit();
        for (const auto &corner : Layout::polygon(editor.m_groupBoxes.value(first))) {
            QVERIFY(QRectF(0, 0, 800, 500).contains(editor.pixel(corner)));
        }
    }

    void groupsSharingController()
    {
        prepare();
        call("layout.split", {{"id", a.device}});
        const Layout::Target left{a.device, "left"}, right{a.device, "right"};
        restore({{first, {"One", {left, b}}}, {second, {"Two", {right, c}}}});
        DaemonClient local(path()), remote(path());
        local.startMonitoring(25);
        remote.startMonitoring(25);
        LayoutEditor one, two;
        one.setClient(&local);
        two.setClient(&remote);
        QTRY_COMPARE(local.groups().size(), 2);
        QTRY_COMPARE(remote.groups().size(), 2);
        one.selectGroup(first);
        two.selectGroup(second);
        one.edit("rotation", 15);
        settle(local);
        QTRY_COMPARE(remote.groups()[first].rotation, 15.);
        two.edit("rotation", 30);
        settle(remote);
        QTRY_COMPARE(local.groups()[second].rotation, 30.);
        const auto turned = two.m_placements[right];
        QCOMPARE(turned.rotation, 30.);
        local.undoLayout();
        settle(local);
        QTRY_COMPARE(remote.groups()[first].rotation, 0.);
        QCOMPARE(remote.groups()[second].rotation, 30.);
        QCOMPARE(two.m_placements[right], turned);
        local.redoLayout();
        settle(local);
        QTRY_COMPARE(remote.groups()[first].rotation, 15.);
        QCOMPARE(remote.groups()[second].rotation, 30.);
        QCOMPARE(two.m_placements[right], turned);
    }

    void concurrentTransforms()
    {
        prepare();
        call("layout.split", {{"id", a.device}});
        const Layout::Target left{a.device, "left"}, right{a.device, "right"};
        restore({{first, {"One", {left, b}}}, {second, {"Two", {right, c}}}});
        DaemonClient local(path()), remote(path());
        local.startMonitoring(60000);
        remote.startMonitoring(60000);
        LayoutEditor one, two;
        one.setClient(&local);
        two.setClient(&remote);
        QTRY_COMPARE(local.devices().size(), 3);
        QTRY_COMPARE(remote.devices().size(), 3);
        one.selectGroup(first);
        two.selectGroup(second);
        local.beginLayoutDrag();
        one.rotateSelection(one.selectedItems(), one.selectionBox(), 15, false, LayoutEditor::Rotation::Drag);
        two.edit("rotation", 30);
        settle(remote);
        const auto turned = daemon->m_layout.zones[a.device].placements[right.zone];
        QCOMPARE(turned.rotation, 30.);
        local.endLayoutDrag();
        settle(local);
        const auto check = [&] {
            QCOMPARE(daemon->m_layout.groups[second].rotation, 30.);
            QCOMPARE(daemon->m_layout.zones[a.device].placements[right.zone], turned);
        };
        check();
        local.undoLayout();
        settle(local);
        check();
        local.redoLayout();
        settle(local);
        check();
        one.resetSelection();
        settle(local);
        check();
    }

    void queuedRotations()
    {
        prepare();
        call("layout.split", {{"id", a.device}});
        const Layout::Target left{a.device, "left"}, right{a.device, "right"};
        restore({{first, {"One", {left, b}}}, {second, {"Two", {right, c}}}});
        DaemonClient client(path());
        client.startMonitoring(60000);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_COMPARE(client.devices().size(), 3);
        const auto before = snapshot();
        int writes = 0;
        auto &restoreMethod = daemon->m_methods["layout.restore"];
        restoreMethod = [&, original = restoreMethod](const QJsonObject &params, Daemon::Reply reply) {
            if (++writes == 1) {
                reply({{}, "layout_io_error", "Rejected"});
            } else {
                original(params, reply);
            }
        };
        editor.selectGroup(first);
        editor.edit("rotation", 15);
        editor.selectGroup(second);
        editor.edit("rotation", 30);
        settle(client);
        QCOMPARE(writes, 2);
        QCOMPARE(daemon->m_layout.groups[first].rotation, 0.);
        QCOMPARE(daemon->m_layout.groups[second].rotation, 30.);
        QCOMPARE(editor.m_placements[left].rotation, 0.);
        QCOMPARE(editor.m_placements[right].rotation, 30.);
        QCOMPARE(client.m_undo.size(), 1);
        client.undoLayout();
        settle(client);
        QCOMPARE(snapshot(), before);
    }

    void restorePatches()
    {
        prepare();
        call("layout.split", {{"id", a.device}});
        const Layout::Target left{a.device, "left"};
        restore({{first, {"One", {left, b}}}});
        const QJsonObject zone{{"id", a.device}, {"zone", left.zone}, {"placement", QJsonValue::Null}};
        const QJsonObject whole{{"id", b.device}, {"placement", QJsonValue::Null}};
        const QJsonObject angles{{first, -330}};
        const QJsonObject patch{{"placements", QJsonArray{zone, whole}}, {"groupRotations", angles}};
        call("layout.restore", patch);
        QCOMPARE(daemon->m_layout.groups[first].rotation, 30.);
        QVERIFY(!daemon->m_layout.placements.contains(b.device));
        QVERIFY(!daemon->m_layout.zones[a.device].placements.contains(left.zone));
        QVERIFY(daemon->m_layout.zones[a.device].placements.contains("right"));
        const auto before = snapshot();
        const auto reject = [&](const QJsonObject &bad) {
            auto params = patch;
            params["groupRotations"] = QJsonObject{{first, 60}};
            for (auto it = bad.begin(); it != bad.end(); ++it) {
                params[it.key()] = it.value();
            }
            call("layout.restore", params, "invalid_params");
            QCOMPARE(snapshot(), before);
        };
        for (const auto &bad : QList<QJsonValue>{false, QJsonValue::Null, QJsonObject{}, QJsonArray{},
                 QJsonArray{zone, zone}, QJsonArray{QJsonObject{{"id", b.device}}},
                 QJsonArray{QJsonObject{{"id", "unknown"}, {"placement", QJsonValue::Null}}},
                 QJsonArray{QJsonObject{{"id", a.device}, {"zone", "unknown"}, {"placement", QJsonValue::Null}}},
                 QJsonArray{QJsonObject{{"id", b.device}, {"placement", Layout::json({2, 2, .2, .2})}}}}) {
            reject({{"placements", bad}});
        }
        for (const auto &bad : QList<QJsonValue>{false, QJsonArray{}, QJsonObject{},
                 QJsonObject{{first, "30"}}, QJsonObject{{second, 42}}}) {
            reject({{"groupRotations", bad}});
        }
        reject({{"groups", before["groups"]}});
        reject({{"devices", QJsonObject{{b.device, QJsonObject{{"placement", Layout::json({})},
                                                               {"zones", QJsonValue::Null}}}}}});
        QJsonArray tooMany;
        for (int i = 0; i <= Layout::MaxMembers; ++i) {
            tooMany.append(whole);
        }
        reject({{"placements", tooMany}});
        const auto file = config + "/layout.json";
        QVERIFY(QFile::rename(file, file + ".saved"));
        QVERIFY(QDir().mkdir(file));
        call("layout.restore", {{"groupRotations", QJsonObject{{first, 20}}}}, "layout_io_error");
        QCOMPARE(snapshot(), before);
        QVERIFY(QDir().rmdir(file));
        QVERIFY(QFile::rename(file + ".saved", file));
    }

    void reapplyDuringDrag()
    {
        prepare();
        call("profile.save", {{"name", "Work"}});
        const auto before = snapshot();
        DaemonClient client(path());
        client.startMonitoring(25);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_COMPARE(client.devices().size(), 3);
        for (const bool group : {true, false}) {
            editor.setSelected(group ? a.device : b.device);
            editor.manipulate("move", .03, 0, false);
            settle(client);
            QVERIFY(client.canUndoLayout());
            client.beginLayoutDrag();
            client.setItems(Layout::moveItems(editor.selectedItems(), {.1, 0}, false), false);
            call("profile.apply", {{"name", "Work"}});
            bool polled = false;
            client.request("status", {}, [&](const QJsonObject &, const QString &) { polled = true; });
            QTRY_VERIFY(polled);
            client.endLayoutDrag();
            settle(client);
            QCOMPARE(snapshot(), before);
            QVERIFY(!client.canUndoLayout());
            QTRY_COMPARE(editor.m_placements, initial);
        }
    }

    void dragAfterOwnApply()
    {
        prepare();
        call("profile.save", {{"name", "Work"}});
        DaemonClient client(path());
        client.startMonitoring(60000);
        QTRY_VERIFY(client.m_status.contains("profileApplyCount"));
        QTRY_COMPARE(client.devices().size(), 3);
        // Another client applies between two polls, so the client's last count is stale.
        call("profile.apply", {{"name", "Work"}});
        bool polled = false;
        connect(&client, &DaemonClient::profileFinished, &client, [&] {
            client.beginLayoutDrag();
            client.request("status", {}, [&](const QJsonObject &, const QString &) { polled = true; });
        });
        client.profile("apply", "Work");
        QTRY_VERIFY(polled);
        QVERIFY(client.layoutDragging());
        client.cancelLayoutDrag();
    }

    void automaticPatchKeepsReferences()
    {
        // Older files may know an unplugged zone only by its saved placement.
        const Layout::Target left{"gone", "left"}, right{"gone", "right"};
        const auto box = Layout::json({.1, .1, .2, .2});
        write(config + "/layout.json", QJsonDocument(QJsonObject{{"version", 1},
            {"placements", QJsonObject{}}, {"names", QJsonObject{}},
            {"zones", QJsonObject{{"gone", QJsonObject{{"split", true},
                {"placements", QJsonObject{{"left", box}, {"right", box}}}}}}},
            {"groups", Layout::groupsToJson({{first, {"Gone", {left, right}}}})},
            {"order", Layout::orderToJson({left, right})},
            {"hidden", Layout::hiddenToJson({left})}}).toJson());
        start();
        QCOMPARE(daemon->m_layout.groups.size(), 1);
        call("layout.restore", {{"placements", QJsonArray{
            QJsonObject{{"id", "gone"}, {"zone", "left"}, {"placement", QJsonValue::Null}}}}});
        const auto live = daemon->m_layout;
        stop();
        start();
        QCOMPARE(daemon->m_layout.groups, live.groups);
        QCOMPARE(daemon->m_layout.order, live.order);
        QVERIFY(daemon->m_layout.hidden == live.hidden);
        QCOMPARE(live.groups.size(), 1);
    }

    void rotationOfDissolvedGroup()
    {
        prepare();
        restore({{first, {"Pair", {a, b}}}});
        const auto before = snapshot();
        const QJsonObject split{{"placement", QJsonValue::Null},
                                {"zones", QJsonObject{{"split", true}, {"placements", QJsonObject{}}}}};
        call("layout.restore", {{"devices", QJsonObject{{a.device, split}}},
                                {"groupRotations", QJsonObject{{first, 30}}}}, "invalid_params");
        QCOMPARE(snapshot(), before);
    }

    void redoAfterRejectedRing()
    {
        prepare();
        call("layout.split", {{"id", a.device}});
        const Layout::Target left{a.device, "left"};
        DaemonClient client(path());
        client.startMonitoring(60000);
        QTRY_COMPARE(client.devices().size(), 3);
        QTRY_VERIFY(client.layout().contains(a.device));
        const auto stored = [&] {
            return client.layout().value(a.device).toMap().value("zoneLayout").toMap()
                .value("placements").toMap().value(left.zone).toMap();
        };
        const auto rectangle = stored();
        QVERIFY(!rectangle.isEmpty());
        const auto accept = daemon->m_methods["layout.restore"];
        daemon->m_methods["layout.restore"] = [](const QJsonObject &, Daemon::Reply reply) {
            reply({{}, "layout_io_error", "Rejected"});
        };
        Shape ring;
        ring.kind = Shape::Kind::Ring;
        client.setShape(left, ring);
        QVERIFY(stored() != rectangle);
        client.toggleSplit(a.device);
        QTRY_COMPARE(client.m_layoutPending, 0);
        daemon->m_methods["layout.restore"] = accept;
        client.undoLayout();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(stored(), rectangle);
        client.redoLayout();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(stored(), rectangle);
    }

    void transformDuringDrag()
    {
        prepare();
        DaemonClient client(path());
        client.startMonitoring(25);
        QQuickWindow window;
        window.resize(800, 500);
        LayoutEditor editor(window.contentItem());
        editor.setSize(window.size());
        editor.setClient(&client);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTRY_COMPARE(client.groups().size(), 1);
        editor.selectGroup(first);
        const auto box = editor.selectionBox();
        const auto start = editor.handlePixel(box, editor.rotationHandle(box)).toPoint();
        const auto end = editor.pixel(Layout::map(box, {1, .5})).toPoint();
        QTest::mousePress(&window, Qt::LeftButton, {}, start);
        QTest::mouseMove(&window, end);
        QVERIFY(client.layoutDragging());
        QCOMPARE(editor.selectionBox().rotation, 90.);
        const auto preview = client.layout();
        editor.manipulate("rotate", 15, 0);
        const auto angleAfterKey = editor.selectionBox().rotation;
        editor.manipulate("move", .02, 0);
        editor.manipulate("scale", 1.1, 0);
        editor.edit("rotation", 60);
        editor.arrange();
        QWheelEvent wheel(end, window.mapToGlobal(end), {}, {0, 120}, Qt::LeftButton,
                          Qt::ShiftModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&window, &wheel);
        QTest::mouseRelease(&window, Qt::LeftButton, {}, end);
        settle(client);
        QCOMPARE(angleAfterKey, 90.);
        QCOMPARE(daemon->m_layout.groups[first].rotation, 90.);
        QCOMPARE(daemon->m_layout.placements[a.device].rotation, 90.);
        QCOMPARE(client.layout(), preview);
        QCOMPARE(client.m_undo.size(), 1);
    }

    void reverseLimitedArc()
    {
        prepare();
        DaemonClient client(path());
        client.startMonitoring(25);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_COMPARE(client.groups().size(), 1);
        const Layout::Items items{{a, {.15, .75, .10, .10}}, {c, {.15, .15, .10, .50}}};
        client.setItems(items, true);
        settle(client);
        editor.selectGroup(first);
        action(client, [&] { editor.edit("rotation", -180); });
        QCOMPARE(editor.selectionBox().rotation, 180.);
        action(client, [&] { editor.edit("rotation", 0); });
        QCOMPARE(editor.selectionBox().rotation, 0.);
        for (const auto &member : pair.members) {
            compareBox(editor.m_placements[member], items[member]);
        }
    }

    void rejectedTransforms()
    {
        prepare();
        DaemonClient client(path());
        client.startMonitoring(60000);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_COMPARE(client.devices().size(), 3);
        editor.selectGroup(first);
        const auto before = client.layout();
        daemon->m_methods["layout.restore"] = [](const QJsonObject &, Daemon::Reply reply) {
            reply({{}, "layout_io_error", "Rejected"});
        };
        const auto reject = [&](const std::function<void()> &edit) {
            edit();
            QVERIFY(client.m_layoutPending);
            QTRY_COMPARE(client.m_layoutPending, 0);
            QCOMPARE(client.error(), "Rejected");
            QVERIFY(!client.canUndoLayout());
            QCOMPARE(client.layout(), before);
        };
        reject([&] { editor.edit("x", .2); });
        reject([&] { editor.edit("height", .22); });
        reject([&] { editor.manipulate("move", .01, 0, false); });
        reject([&] { editor.manipulate("scale", 1.1, 0); });
        reject([&] { editor.arrange(); });
        reject([&] { editor.resetSelection(); });
    }

    void extendPartialGroup()
    {
        prepare();
        DaemonClient client(path());
        client.startMonitoring(25);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_COMPARE(client.groups().size(), 1);
        editor.selectMember(a.device, {});
        editor.selectTarget(b, true, false);
        QCOMPARE(editor.selectionCount(), 2);
        editor.extend(false);
        QCOMPARE(editor.selectionCount(), 3);
        QVERIFY(editor.m_selection.contains(c));
    }

    void handlesAndRejection()
    {
        prepare();
        DaemonClient client(path());
        client.startMonitoring(50);
        QQuickWindow window;
        window.resize(800, 500);
        LayoutEditor editor(window.contentItem());
        editor.setSize(window.size());
        editor.setClient(&client);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTRY_COMPARE(client.groups().size(), 1);
        editor.selectGroup(first);
        const auto original = editor.selectionBox();
        const auto before = snapshot();
        const auto start = editor.handlePixel(original, editor.rotationHandle(original)).toPoint();
        const auto end = editor.pixel(Layout::map(original, {1, .5})).toPoint();
        int writes = 0;
        bool reject = false;
        auto &method = daemon->m_methods["layout.restore"];
        method = [&, originalMethod = method](const QJsonObject &params, Daemon::Reply reply) {
            ++writes;
            if (reject) {
                reply({{}, "layout_io_error", "Rejected"});
            } else {
                originalMethod(params, reply);
            }
        };
        const auto rotate = [&] {
            QTest::mousePress(&window, Qt::LeftButton, {}, start);
            QTest::mouseMove(&window, start + QPoint(50, 0));
            QTest::mouseMove(&window, end);
            QVERIFY(client.layoutDragging());
            QCOMPARE(editor.selectionBox().rotation, 90.);
            QCOMPARE(editor.m_placements[a].rotation, 90.);
            QCOMPARE(editor.selectionBox().width, original.width);
            QCOMPARE(snapshot(), before);
        };
        rotate();
        editor.isolate();
        QTest::mouseRelease(&window, Qt::LeftButton, {}, end);
        QCOMPARE(writes, 0);
        QCOMPARE(client.groups()[first].rotation, 0.);
        QCOMPARE(editor.m_placements[a], initial[a]);
        QVERIFY(!client.canUndoLayout());
        editor.selectGroup(first);
        reject = true;
        rotate();
        QTest::mouseRelease(&window, Qt::LeftButton, {}, end);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(writes, 1);
        QCOMPARE(client.groups()[first].rotation, 0.);
        QCOMPARE(editor.m_placements[a], initial[a]);
        QCOMPARE(snapshot(), before);
        QVERIFY(!client.canUndoLayout());
        reject = false;
        rotate();
        QTest::mouseRelease(&window, Qt::LeftButton, {}, end);
        settle(client);
        QCOMPARE(writes, 2);
        QCOMPARE(client.m_undo.size(), 1);
        const auto turned = snapshot();
        QCOMPARE(turned["groups"].toObject()[first].toObject()["rotation"], 90);
        reject = true;
        client.undoLayout();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(snapshot(), turned);
        QCOMPARE(client.groups()[first].rotation, 90.);
        QVERIFY(client.canUndoLayout() && !client.canRedoLayout());
        reject = false;
        client.undoLayout();
        settle(client);
        QCOMPARE(snapshot(), before);
        client.redoLayout();
        settle(client);
        QCOMPARE(snapshot(), turned);
        const auto box = editor.selectionBox();
        const auto fixed = Layout::map(box, {0, 0});
        const auto corner = Layout::map(box, {1, 1});
        const auto to = editor.pixel(fixed + (corner - fixed) * 1.25).toPoint();
        action(client, [&] {
            QTest::mousePress(&window, Qt::LeftButton, {}, editor.pixel(corner).toPoint());
            QTest::mouseMove(&window, to);
            QTest::mouseRelease(&window, Qt::LeftButton, {}, to);
        });
        const auto resized = editor.selectionBox();
        QCOMPARE(resized.rotation, 90.);
        QVERIFY(resized.width > box.width);
        QCOMPARE(resized.width / box.width, resized.height / box.height);
        QVERIFY(QLineF(Layout::map(resized, {0, 0}), fixed).length() < 1e-10);
        action(client, [&] {
            QWheelEvent event(end, window.mapToGlobal(end), {}, {0, 120}, Qt::NoButton,
                              Qt::ShiftModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(&window, &event);
            QVERIFY(event.isAccepted());
        });
        QCOMPARE(editor.selectionBox().rotation, 105.);
        QCOMPARE(editor.m_placements[a].rotation, 105.);
    }

    void unavailableMembers()
    {
        prepare();
        call("layout.split", {{"id", a.device}});
        const Layout::Target left{a.device, "left"}, right{a.device, "right"};
        restore({{first, {"Cooler", {left, right, c}}}});
        stop();
        devices.removeEndpoint(c.device);
        const auto file = root.filePath("plugins/virtual.js");
        const auto original = read(file);
        const auto cleanupPlugin = qScopeGuard([&] { write(file, original); });
        auto changed = original;
        changed.replace("id: \"left\"", "id: \"renamed\"");
        write(file, changed);
        start();
        // Refresh the controller's labels before comparing complete layout snapshots.
        call("layout.split", {{"id", a.device}});
        DaemonClient client(path());
        client.startMonitoring(25);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_COMPARE(client.devices().size(), 2);
        QTRY_COMPARE(client.groups().size(), 1);
        editor.selectGroup(first);
        QCOMPARE(editor.selectionCount(), 3);
        QVERIFY(!editor.m_placements.contains(left));
        QVERIFY(editor.m_visible.contains(c));
        const auto stored = [&] {
            return client.layout()[a.device].toMap()["zoneLayout"].toMap()["placements"].toMap()[left.zone];
        };
        const auto missing = stored();
        QVERIFY(missing.isValid());
        action(client, [&] { editor.edit("rotation", 15); });
        QCOMPARE(stored(), missing);
        QCOMPARE(editor.m_placements[c].rotation, 15.);
        action(client, [&] { client.setHidden({c}); });
        compareBox(editor.selectionBox(), editor.m_placements[right]);
        action(client, [&] { editor.manipulate("rotate", 15, 0); });
        QCOMPARE(editor.m_placements[c].rotation, 30.);
        QCOMPARE(client.groups()[first].rotation, 30.);
        action(client, [&] { client.setHidden({c, right}); });
        editor.setSelected({});
        editor.cycle(1);
        QVERIFY(editor.selectedZone() != right.zone);
        editor.cycle(1);
        QCOMPARE(editor.selected(), b.device);
        editor.selectGroup(first);
        QCOMPARE(editor.selectionBox().rotation, 30.);
        QVERIFY(!editor.hasVisibleSelection());
        // An unreported zone may be carried through unchanged, never edited.
        auto zones = client.layout()[a.device].toMap()["zoneLayout"].toMap();
        auto placements = zones["placements"].toMap();
        placements[left.zone] = Layout::json({}).toVariantMap();
        zones["placements"] = placements;
        call("layout.restore", {{"devices", QJsonObject{{a.device, QJsonObject{
            {"placement", Layout::json(initial[a])}, {"zones", QJsonObject::fromVariantMap(zones)}}}}}},
            "invalid_params");
        editor.selectMember(left.device, left.zone);
        QCOMPARE(editor.selectionCount(), 1);
        QCOMPARE(editor.selectedZone(), left.zone);
        QVERIFY(editor.selectedName().endsWith("Left"));
        QVERIFY(!editor.placement().contains("width") && !editor.canShape());
        action(client, [&] { editor.toggleSelectionVisibility(); });
        QCOMPARE(editor.selectedZone(), left.zone);
        action(client, [&] { editor.ungroup(); });
        QCOMPARE(client.groups()[first].members, (QList<Layout::Target>{right, c}));
    }

    void ringsEmptyZonesAndLimits()
    {
        const Layout::Items items{{a, {.2, .3, .2, .32, 80}}, {b, {.55, .4, .2, .12, 0}}};
        const auto ring = [&](const Layout::Target &t) { return t == a; };
        const auto box = Layout::bounds(items, 0, ring);
        compareBox(box, {.2, .3, .55, .32});
        const auto pivot = Layout::map(box, {.5, .5});
        const auto turned = Layout::rotateItems(items, 43, false, &pivot);
        compareBox(Layout::bounds(turned, 43, ring), {.2, .3, .55, .32, 43});
        QCOMPARE(turned[a].rotation, 123.);

        prepare();
        call("layout.split", {{"id", a.device}});
        const Layout::Target left{a.device, "left"};
        restore({{first, {"Cooler", {left, c}}}});
        call("devices.setProperty", {{"id", a.device}, {"property", "ledCount"}, {"value", 1}});
        DaemonClient client(path());
        client.startMonitoring(25);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_VERIFY(editor.m_inactive.contains(left));
        editor.selectGroup(first);
        compareBox(editor.selectionBox(), initial[c]);
        action(client, [&] { editor.edit("rotation", 30); });
        QCOMPARE(editor.m_inactive[left].rotation, 30.);
        editor.setSelected(b.device);
        editor.cycle(1);
        QCOMPARE(editor.selected(), c.device);

        Layout::Group full{"Full", {}};
        for (int i = 0; i < Layout::MaxGroupSize; ++i) {
            full.members.append({QString::number(i), {}});
        }
        client.m_groups = {{first, full}};
        emit client.changed();
        auto selection = full.members;
        selection.append(b);
        editor.setSelection(selection, b);
        QVERIFY(editor.addingToGroup());
        QVERIFY(!editor.canGroup());
        editor.group();
        QCOMPARE(client.groups().value(first), full);
    }

    void window()
    {
        prepare();
        QVERIFY(QDir(config).mkdir("theme"));
        write(config + "/theme/colors.toml",
              "mode = \"dark\"\naccent = \"#7aa2f7\"\nbackground = \"#1a1b26\"\n"
              "lighter_background = \"#24283b\"\nforeground = \"#a9b1d6\"\n");
        Theme theme(config, nullptr, "/nonexistent/hyprctl");
        Translator translator(config + "/language", ":/i18n");
        DaemonClient client(path());
        client.startMonitoring(40);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1160, 800);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *editor = window->findChild<LayoutEditor *>("layoutEditor");
        QVERIFY(editor);
        QTRY_VERIFY(!client.previewImage().isNull() && client.devices().size() == 3 && client.groups().size() == 1);
        const auto item = [&](const QString &name) { return findItem(window->contentItem(), name); };
        const auto key = [&](Qt::Key k, Qt::KeyboardModifiers mods = {}) {
            editor->forceActiveFocus();
            QTest::keyClick(window, k, mods);
        };
        const auto click = [&](const QString &name) {
            QSignalSpy rendered(window, &QQuickWindow::frameSwapped);
            window->update();
            QVERIFY(rendered.wait(2000));
            auto *button = item(name);
            QVERIFY(button && button->isVisible() && button->isEnabled());
            QTest::mouseClick(window, Qt::LeftButton, {}, button->mapToScene(button->boundingRect().center()).toPoint());
        };
        const auto capture = [&](const QString &name) {
            const auto dir = qEnvironmentVariable("OMANEON_GROUP_SHOT_DIR");
            if (dir.isEmpty()) {
                return;
            }
            QVERIFY(QDir().mkpath(dir));
            QTest::mouseMove(window, {1, 1});
            for (const auto &size : {QSize(1160, 800), QSize(640, 460)}) {
                window->resize(size);
                window->setProperty("compactTab", "inspector");
                QTest::qWait(100);
                QCOMPARE(window->size(), size);
                QVERIFY(window->grabWindow().save(dir + QString("/%1-%2x%3.png")
                    .arg(name).arg(size.width()).arg(size.height())));
            }
            window->resize(1160, 800);
            QTest::qWait(60);
        };
        key(Qt::Key_Tab);
        QCOMPARE(editor->selected(), a.device);
        QCOMPARE(editor->selectionCount(), 2);
        key(Qt::Key_Tab);
        QCOMPARE(editor->selected(), b.device);
        key(Qt::Key_Tab);
        QCOMPARE(editor->selected(), a.device);
        key(Qt::Key_Tab, Qt::ShiftModifier);
        QCOMPARE(editor->selected(), b.device);
        key(Qt::Key_N);
        QCOMPARE(editor->selected(), a.device);
        QCOMPARE(editor->selectionCount(), 3);
        editor->selectGroup(first);
        QCOMPARE(editor->selected(), c.device);
        key(Qt::Key_N, Qt::ShiftModifier);
        QCOMPARE(editor->selected(), b.device);
        QCOMPARE(editor->selectionCount(), 1);
        key(Qt::Key_Tab);
        for (const auto &size : {QSize(640, 460), QSize(1160, 800)}) {
            window->resize(size);
            window->setProperty("compactTab", "inspector");
            QTRY_COMPARE(editor->compact(), size.width() == 640);
            for (const auto &field : {"x", "y", "width", "height", "rotation"}) {
                auto *control = item(QString("placement-") + field);
                QVERIFY(control && control->isVisible() && control->isEnabled());
            }
        }
        action(client, [&] {
            item("placement-rotation")->forceActiveFocus();
            QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
            QTest::keyClick(window, Qt::Key_3);
            QTest::keyClick(window, Qt::Key_0);
            QTest::keyClick(window, Qt::Key_Return);
        });
        QCOMPARE(client.groups()[first].rotation, 30.);
        editor->forceActiveFocus();
        const auto checkLabels = [&] {
            const auto render = [&] {
                QImage canvas(editor->size().toSize(), QImage::Format_ARGB32_Premultiplied);
                canvas.fill(Qt::transparent);
                QPainter painter(&canvas);
                editor->paint(&painter);
                painter.end();
                return canvas;
            };
            const auto original = render();
            const auto entries = editor->m_entries;
            auto entry = entries.value(a.device).toMap();
            entry.insert("name", "Changed member");
            editor->m_entries.insert(a.device, entry);
            QCOMPARE(render(), original);
            editor->m_entries = entries;
            editor->m_groups[first].name = "Changed group";
            QVERIFY(render() != original);
            editor->m_groups[first].name = pair.name;
        };
        QCOMPARE(editor->handlesFor(editor->selectionBox()).size(), 5);
        checkLabels();
        capture("selected");
        const auto point = [&](const QPointF &p) { return editor->mapToScene(editor->pixel(p)).toPoint(); };
        QTest::mouseClick(window, Qt::LeftButton, {}, point(Layout::map(editor->selectionBox(), {.5, .5})));
        QCOMPARE(editor->selectionCount(), 0);
        checkLabels();
        capture("unselected");
        const auto center = point(Layout::map(editor->m_placements[c], {.5, .5}));
        QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier, center);
        QCOMPARE(editor->selectionCount(), 1);
        QCOMPARE(editor->selected(), c.device);
        capture("isolated");
        const auto placements = snapshot().value("devices");
        editor->selectGroup(first);
        key(Qt::Key_N);
        QCOMPARE(item("groupButton")->property("text").toString(), "Add to group");
        capture("add");
        const auto extended = Layout::Group{"Cooler", {c, a, b}, 30};
        action(client, [&] { click("groupButton"); });
        QCOMPARE(client.groups().value(first), extended);
        editor->setSelected(b.device);
        key(Qt::Key_I);
        QCOMPARE(editor->selectionCount(), 1);
        action(client, [&] { click("removeFromGroupButton"); });
        QCOMPARE(client.groups().value(first).members, pair.members);
        editor->selectGroup(first);
        key(Qt::Key_N);
        action(client, [&] { key(Qt::Key_G, Qt::ControlModifier); });
        QCOMPARE(client.groups().value(first), extended);
        editor->setSelected(b.device);
        key(Qt::Key_I);
        action(client, [&] { key(Qt::Key_G, Qt::ControlModifier | Qt::ShiftModifier); });
        QCOMPARE(client.groups().value(first).members, pair.members);
        QCOMPARE(client.groups().value(first).rotation, 30.);
        editor->setSelected(c.device);
        key(Qt::Key_I);
        QCOMPARE(editor->selected(), c.device);
        QCOMPARE(editor->selectionCount(), 1);
        QVERIFY(editor->canUngroup());
        action(client, [&] { key(Qt::Key_G, Qt::ControlModifier | Qt::ShiftModifier); });
        QVERIFY(client.groups().isEmpty());
        QCOMPARE(snapshot()["devices"], placements);

        call("layout.split", {{"id", a.device}});
        const Layout::Target left{a.device, "left"}, right{a.device, "right"};
        restore({{first, {"Cooler", {left, right, c}}}});
        call("devices.setProperty", {{"id", a.device}, {"property", "ledCount"}, {"value", 1}});
        QTRY_VERIFY(editor->m_inactive.contains(left));
        editor->setListView("devices");
        editor->setFolded("device:virtual:0", false);
        const auto row = item("lightsZone-virtual:0-left");
        QTRY_VERIFY(row && row->isEnabled() && row->width() > 0 && row->height() > 0);
        QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier,
                          row->mapToScene(row->boundingRect().center()).toPoint());
        QCOMPARE(editor->selectionCount(), 1);
        QCOMPARE(editor->selectedZone(), left.zone);
        QCOMPARE(editor->selectedName(), "Omaneon Virtual Strip · Left");
        call("layout.set", {{"id", b.device}, {"placement", Layout::json({})}});
        QTRY_COMPARE(editor->m_placements[b], Placement{});
        QCOMPARE(editor->selectedZone(), left.zone);
        action(client, [&] { click("removeFromGroupButton"); });
        QCOMPARE(client.groups()[first].members, (QList<Layout::Target>{right, c}));
        editor->selectMember(left.device, left.zone);
        QVERIFY(editor->selectedZone().isEmpty());
        QVERIFY(warnings.isEmpty());
    }
};

int runGroupTests(int argc, char **argv)
{
    GroupTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "group_tests.moc"
