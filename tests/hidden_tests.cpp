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

class HiddenTests : public QObject
{
    Q_OBJECT
    QTemporaryDir root;
    QString config;
    QByteArray previousConfig, previousTheme;
    VirtualEnumerator devices;
    std::unique_ptr<Daemon> daemon;
    QLocalSocket socket;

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

    void jsonValidation()
    {
        using T = Layout::Target;
        const T a{"dev0", {}}, z{"dev1", "ch1"};
        const auto encoded = Layout::hiddenToJson({z, a});
        QCOMPARE(encoded.size(), 2);
        // Canonical sorted order regardless of insertion order.
        QCOMPARE(encoded[0].toObject(), (QJsonObject{{"id", "dev0"}}));
        QCOMPARE(encoded[1].toObject(), (QJsonObject{{"id", "dev1"}, {"zone", "ch1"}}));

        Layout::Hidden parsed;
        const auto allKnown = [](const T &) { return true; };
        QVERIFY(Layout::hiddenFromJson(QJsonValue::Undefined, &parsed, allKnown));
        QVERIFY(parsed.empty());
        QVERIFY(Layout::hiddenFromJson(QJsonArray{}, &parsed, allKnown));
        QVERIFY(parsed.empty());
        QVERIFY(Layout::hiddenFromJson(encoded, &parsed, allKnown));
        QCOMPARE(parsed, (Layout::Hidden{a, z}));

        QVERIFY(!Layout::hiddenFromJson(QJsonValue::Null, &parsed, allKnown));
        QVERIFY(!Layout::hiddenFromJson(QJsonObject{}, &parsed, allKnown));
        QVERIFY(!Layout::hiddenFromJson(false, &parsed, allKnown));

        const QJsonArray mixed{
            QJsonObject{{"id", "dev1"}, {"zone", "ch1"}},
            QJsonObject{{"id", "dev0"}},
            QJsonObject{{"id", "dev0"}},
            QJsonObject{{"id", "dev0"}, {"extra", 1}},
            QJsonObject{{"id", "dev1"}, {"zone", ""}},
            QJsonObject{{"id", ""}},
            QJsonObject{{"id", "unknown"}},
            42
        };
        QVERIFY(!Layout::hiddenFromJson(mixed, &parsed, [&](const T &t) { return t == a || t == z; }));
        QCOMPARE(parsed, (Layout::Hidden{a, z}));

        Layout::removeTargets(parsed, [&](const T &t) { return t.device == "dev0"; });
        QCOMPARE(parsed, (Layout::Hidden{z}));

        QJsonArray oversized;
        for (int i = 0; i < Layout::MaxHidden + 5; ++i) {
            oversized.append(QJsonObject{{"id", QString("d%1").arg(i)}});
        }
        QVERIFY(!Layout::hiddenFromJson(oversized, &parsed, allKnown));
        QCOMPARE(int(parsed.size()), Layout::MaxHidden);
    }

    void daemonPersistenceAndProfiles()
    {
        add(0);
        add(1);
        add(2);

        // Legacy layout.json without "hidden" loads with everything visible and no .bad backup.
        const QString layoutFile = config + "/layout.json";
        write(layoutFile, QJsonDocument(QJsonObject{
            {"version", 1},
            {"placements", QJsonObject{
                {"virtual:0", Layout::json({0.1, 0.1, 0.4, 0.4, 0})},
                {"virtual:1", Layout::json({0.5, 0.5, 0.4, 0.4, 0})}
            }},
            {"names", QJsonObject{
                {"virtual:0", "Omaneon Virtual Strip"},
                {"virtual:1", "Omaneon Virtual Strip"}
            }}
        }).toJson());
        start();
        QVERIFY(!QFileInfo::exists(layoutFile + ".bad"));
        const auto snapshot = [&] {
            return call("layout.get", {{"includeZones", true}, {"includeGroups", true},
                                       {"includeOrder", true}, {"includeHidden", true}});
        };
        QCOMPARE(snapshot()["hidden"].toArray(), QJsonArray{});
        call("layout.get", {{"includeHidden", "yes"}}, "invalid_params");
        QVERIFY(!call("layout.get").contains("hidden"));

        // Hiding or showing never changes sampled LED colors sent to virtual devices.
        call("effect.set", {{"id", "gradient"}, {"parameters", QJsonObject{{"angle", 0}, {"speed", 0}}}});
        QTRY_VERIFY(daemon->m_lastFrames.size() == 3);
        QTest::qWait(80);
        const auto framesBefore = daemon->m_lastFrames;
        const auto packets = [&] { return devices.packets("virtual:0"); };
        QTRY_VERIFY(!packets().isEmpty());
        const auto colors = packets().last().bytes;
        QCOMPARE(colors.size(), 13);
        QVERIFY(colors.mid(1) != QByteArray(12, 0));
        auto count = packets().size();
        const auto hidden0 = Layout::hiddenToJson({{"virtual:0", {}}, {"virtual:2", {}}});
        call("layout.restore", {{"devices", QJsonObject{}}, {"hidden", hidden0}});
        QCOMPARE(snapshot()["hidden"].toArray(), hidden0);
        QTRY_VERIFY(packets().size() > count);
        QCOMPARE(packets().last().bytes, colors);
        QCOMPARE(daemon->m_lastFrames, framesBefore);
        count = packets().size();
        call("layout.restore", {{"devices", QJsonObject{}}, {"hidden", QJsonArray{}}});
        QTRY_VERIFY(packets().size() > count);
        QCOMPARE(packets().last().bytes, colors);
        QCOMPARE(daemon->m_lastFrames, framesBefore);
        call("layout.restore", {{"devices", QJsonObject{}}, {"hidden", hidden0}});

        // Atomic validation rejects bad hidden entries without changing state or devices.
        const auto beforeBad = snapshot();
        const QJsonObject devEdit{{"virtual:0", QJsonObject{
            {"placement", Layout::json({0.2, 0.2, 0.2, 0.2, 45})}, {"zones", QJsonValue::Null}}}};
        for (const auto &bad : QList<QJsonValue>{
                 false, QJsonValue::Null, QJsonObject{},
                 QJsonArray{QJsonObject{{"id", "virtual:0"}}, QJsonObject{{"id", "virtual:0"}}},
                 QJsonArray{QJsonObject{{"id", "missing"}}},
                 QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", "left"}}},
                 QJsonArray{QJsonObject{{"id", "virtual:0"}, {"extra", true}}}}) {
            call("layout.restore", {{"devices", devEdit}, {"hidden", bad}}, "invalid_params");
            QCOMPARE(snapshot(), beforeBad);
        }

        // Hidden state survives daemon restart and unplugging an automatic device.
        stop();
        devices.removeEndpoint("virtual:2");
        start();
        QCOMPARE(snapshot()["hidden"].toArray(), hidden0);
        QCOMPARE(snapshot()["devices"].toObject()["virtual:2"].toObject()["connected"], false);
        call("layout.set", {{"id", "virtual:2"}, {"placement", Layout::json({0.3, 0.3, 0.3, 0.3, 15})}});
        QCOMPARE(snapshot()["hidden"].toArray(), hidden0);

        // Splitting a hidden device removes its whole-device hidden entry (zones start visible).
        call("layout.split", {{"id", "virtual:0"}});
        QCOMPARE(snapshot()["hidden"].toArray(), Layout::hiddenToJson({{"virtual:2", {}}}));
        const auto splitHidden = Layout::hiddenToJson({{"virtual:0", "left"}, {"virtual:2", {}}});
        call("layout.restore", {{"devices", QJsonObject{}}, {"hidden", splitHidden}});
        QCOMPARE(snapshot()["hidden"].toArray(), splitHidden);
        // Resetting a single zone keeps its hidden state.
        call("layout.reset", {{"id", "virtual:0"}, {"zone", "left"}});
        QCOMPARE(snapshot()["hidden"].toArray(), splitHidden);
        // Rejoining drops stale zone hidden entries.
        call("layout.rejoin", {{"id", "virtual:0"}});
        QCOMPARE(snapshot()["hidden"].toArray(), Layout::hiddenToJson({{"virtual:2", {}}}));
        // Resetting a connected split device rejoins it and drops stale zone hidden entries.
        call("layout.split", {{"id", "virtual:0"}});
        call("layout.restore", {{"devices", QJsonObject{}}, {"hidden", splitHidden}});
        call("layout.reset", {{"id", "virtual:0"}});
        QCOMPARE(snapshot()["hidden"].toArray(), Layout::hiddenToJson({{"virtual:2", {}}}));

        // Profiles: save, unsavedChanges, legacy profile without hidden, apply preserving newer devices.
        call("layout.restore", {{"devices", QJsonObject{}}, {"hidden", QJsonArray{}}});
        const auto legacyId = call("profile.save", {{"name", "Legacy"}})["activeProfile"].toObject()["id"].toString();
        const auto legacyPath = config + "/profiles/" + legacyId + ".json";
        QVERIFY(!read(legacyPath).contains("\"hidden\""));

        const auto someHidden = Layout::hiddenToJson({{"virtual:0", {}}, {"virtual:1", {}}});
        call("layout.restore", {{"devices", QJsonObject{}}, {"hidden", someHidden}});
        QCOMPARE(call("status")["unsavedChanges"], true);
        const auto hiddenProfileId = call("profile.save", {{"name", "Hidden"}})["activeProfile"].toObject()["id"].toString();
        QCOMPARE(call("status")["unsavedChanges"], false);
        call("layout.restore", {{"devices", QJsonObject{}}, {"hidden", Layout::hiddenToJson({{"virtual:1", {}}})}});
        QCOMPARE(call("status")["unsavedChanges"], true);
        // Applying the same set in reverse order still matches.
        call("layout.restore", {{"devices", QJsonObject{}},
            {"hidden", QJsonArray{QJsonObject{{"id", "virtual:1"}}, QJsonObject{{"id", "virtual:0"}}}}});
        QCOMPARE(call("status")["unsavedChanges"], false);

        // Plug in a newer device unknown to both profiles and hide it.
        add(3);
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"], 3);
        const auto withNewer = Layout::hiddenToJson({{"virtual:0", {}}, {"virtual:3", {}}});
        call("layout.restore", {{"devices", QJsonObject{}}, {"hidden", withNewer}});
        call("profile.apply", {{"name", "Legacy"}});
        QCOMPARE(snapshot()["hidden"].toArray(), Layout::hiddenToJson({{"virtual:3", {}}}));
        QCOMPARE(call("status")["unsavedChanges"], false);
        call("profile.apply", {{"name", "Hidden"}});
        QCOMPARE(snapshot()["hidden"].toArray(),
                 Layout::hiddenToJson({{"virtual:0", {}}, {"virtual:1", {}}, {"virtual:3", {}}}));
        QCOMPARE(call("status")["unsavedChanges"], false);

        // Corrupt hidden in layout.json keeps valid entries and writes .bad backup;
        // corrupt hidden in profile ignores profile and writes .bad backup.
        const auto expectedAfterRecovery = snapshot()["hidden"].toArray();
        stop();
        {
            auto doc = QJsonDocument::fromJson(read(layoutFile)).object();
            auto badHidden = doc["hidden"].toArray();
            badHidden.append(QJsonObject{{"id", "nonexistent"}});
            badHidden.append(QJsonObject{{"id", "virtual:0"}});
            doc.insert("hidden", badHidden);
            write(layoutFile, QJsonDocument(doc).toJson());
        }
        const auto hiddenPath = config + "/profiles/" + hiddenProfileId + ".json";
        {
            auto doc = QJsonDocument::fromJson(read(hiddenPath)).object();
            auto layout = doc["layout"].toObject();
            layout.insert("hidden", QJsonArray{QJsonObject{{"id", "virtual:0"}}, QJsonObject{{"id", "virtual:0"}}});
            doc.insert("layout", layout);
            write(hiddenPath, QJsonDocument(doc).toJson());
        }
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Invalid saved hidden items.*"));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Ignoring invalid profile .*"));
        start();
        QCOMPARE(snapshot()["hidden"].toArray(), expectedAfterRecovery);
        QVERIFY(QFileInfo::exists(layoutFile + ".bad"));
        QVERIFY(QFileInfo::exists(hiddenPath + ".bad"));
        call("profile.apply", {{"name", "Hidden"}}, "profile_not_found");
    }

    // A remembered zone that a connected plugin no longer reports must not block visibility updates.
    void unavailableZonesKeepHiding_data()
    {
        QTest::addColumn<QByteArray>("from");
        QTest::addColumn<QByteArray>("to");
        QTest::newRow("renamed zone") << QByteArray("id: \"left\"") << QByteArray("id: \"renamed\"");
        QTest::newRow("no zones") << QByteArray("return zones;") << QByteArray("return [];");
        QTest::newRow("failed device") << QByteArray("export function Initialize() {")
                                      << QByteArray("export function Initialize() { throw new Error(\"gone\");");
    }

    void unavailableZonesKeepHiding()
    {
        QFETCH(QByteArray, from);
        QFETCH(QByteArray, to);
        const auto pluginFile = root.filePath("plugins/virtual.js");
        const auto original = read(pluginFile);
        const auto restore = qScopeGuard([&] { write(pluginFile, original); });
        add(0);
        start();
        call("layout.split", {{"id", "virtual:0"}});
        const Layout::Target left{"virtual:0", "left"}, right{"virtual:0", "right"};
        stop();
        auto changed = original;
        changed.replace(from, to);
        QVERIFY(changed != original);
        write(pluginFile, changed);
        daemon = std::make_unique<Daemon>(root.filePath("omaneon/daemon.sock"), &devices,
                                          QStringList{root.filePath("plugins")});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        socket.connectToServer(root.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["starting"].toInt(), 0);
        const auto stored = [&] { return call("layout.get", {{"includeHidden", true}})["hidden"].toArray(); };
        for (const auto &set : {Layout::Hidden{left}, Layout::Hidden{left, right}}) {
            call("layout.restore", {{"devices", QJsonObject{}}, {"hidden", Layout::hiddenToJson(set)}});
            QCOMPARE(stored(), Layout::hiddenToJson(set));
        }
        call("layout.restore", {{"devices", QJsonObject{}},
            {"hidden", Layout::hiddenToJson({{"virtual:0", "missing"}})}}, "invalid_params");
        stop();
        write(pluginFile, original);
        start();
        QCOMPARE(stored(), Layout::hiddenToJson({left, right}));
        QVERIFY(!QFileInfo::exists(config + "/layout.json.bad"));
    }

    void automaticZoneReferences_data()
    {
        QTest::addColumn<QString>("field");
        for (const auto *field : {"hidden", "order", "groups"}) {
            QTest::newRow(field) << QString(field);
        }
    }

    void automaticZoneReferences()
    {
        QFETCH(QString, field);
        const auto file = root.filePath("plugins/virtual.js");
        const auto original = read(file);
        const auto restore = qScopeGuard([&] { write(file, original); });
        add(0);
        start();
        const Layout::Target left{"virtual:0", "left"}, right{"virtual:0", "right"};
        const auto group = QUuid::createUuid().toString(QUuid::Id128);
        const QJsonObject references{
            {"hidden", Layout::hiddenToJson({left})},
            {"order", Layout::orderToJson({left, right})},
            {"groups", Layout::groupsToJson({{group, {"Pair", {left, right}}}})}};
        const QJsonObject automatic{{"split", true}, {"placements", QJsonObject{}}};
        const QJsonObject geometry{{"placement", QJsonValue::Null}, {"zones", automatic}};
        call("layout.restore", {{"devices", QJsonObject{{left.device, geometry}}},
                                {field, references.value(field)}});
        stop();
        write(file, QByteArray(original).replace("id: \"left\"", "id: \"renamed\""));
        start();
        const QJsonObject rename{{"customZoneNames", QJsonObject{{"right", "Fans"}}}};
        call("layout.restore", {{"devices", QJsonObject{{left.device, rename}}}});
        stop();
        start();
        const auto snapshot = call("layout.get", {{"includeGroups", true}, {"includeOrder", true},
                                                  {"includeHidden", true}});
        QCOMPARE(snapshot.value(field), references.value(field));
        QVERIFY(!QFileInfo::exists(config + "/layout.json.bad"));
    }

    void unavailableZoneEye_data()
    {
        QTest::addColumn<bool>("missing");
        QTest::newRow("empty") << false;
        QTest::newRow("missing") << true;
    }

    void unavailableZoneEye()
    {
        QFETCH(bool, missing);
        const auto file = root.filePath("plugins/virtual.js");
        const auto original = read(file);
        const auto restore = qScopeGuard([&] { write(file, original); });
        add(0);
        start();
        const Layout::Target left{"virtual:0", "left"};
        call("layout.split", {{"id", left.device}});
        call("layout.restore", {{"devices", QJsonObject{}}, {"hidden", Layout::hiddenToJson({left})}});
        if (missing) {
            stop();
            write(file, QByteArray(original).replace("id: \"left\"", "id: \"renamed\""));
            start();
        }

        Theme theme(config, nullptr, "/nonexistent/hyprctl");
        Translator translator(config + "/language", ":/i18n");
        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        client.startMonitoring(30);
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
        const auto item = [&](const QString &name) { return findItem(window->contentItem(), name); };
        QTRY_COMPARE(client.hidden(), Layout::Hidden{left});
        QTRY_COMPARE(client.devices().size(), 1);
        if (!missing) {
            client.setParameter(left.device, "ledCount", 1);
            QTRY_COMPARE(client.devices().first().toMap()["leds"].toList().size(), 1);
        }
        const auto parent = item("lightsDevice-virtual:0");
        QVERIFY(parent);
        QCOMPARE(parent->property("hiddenChildCount").toInt(), 1);
        QCOMPARE(parent->property("childCount").toInt(), missing ? 3 : 2);
        editor->setFolded("device:virtual:0", false);
        const auto row = item("lightsZone-virtual:0-left");
        const auto eye = item("lightsHide-virtual:0-left");
        QVERIFY(row && eye && eye->isVisible() && eye->isEnabled());
        QCOMPARE(row->property("label").toString(), "Left");
        const auto selected = editor->selectedRowKey();
        QTRY_VERIFY(row->width() > 0 && row->height() > 0);
        QTest::mouseClick(window, Qt::LeftButton, {}, row->mapToScene(row->boundingRect().center()).toPoint());
        QCOMPARE(editor->selectedRowKey(), selected);
        const auto parentEye = item("lightsHide-virtual:0");
        QVERIFY(parentEye);
        parentEye->forceActiveFocus(Qt::TabFocusReason);
        for (int i = 0; i < 6 && !eye->hasActiveFocus(); ++i) {
            QTest::keyClick(window, Qt::Key_Tab);
        }
        QVERIFY(eye->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(client.hidden().empty());
        QCOMPARE(parent->property("hiddenChildCount").toInt(), 0);
        QCOMPARE(parent->property("childCount").toInt(), 2);
        QCOMPARE(bool(item("lightsZone-virtual:0-left")), !missing);
        if (!missing) {
            QVERIFY(!row->isEnabled());
        }
        client.undoLayout();
        QTRY_COMPARE(client.m_layoutPending, 0);
        const auto restored = item("lightsHide-virtual:0-left");
        QVERIFY(restored && restored->isEnabled());
        QTRY_VERIFY(restored->width() > 0 && restored->height() > 0);
        QTest::mouseClick(window, Qt::LeftButton, {},
                          restored->mapToScene(restored->boundingRect().center()).toPoint());
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(call("layout.get", {{"includeHidden", true}})["hidden"].toArray(), QJsonArray{});
        QCOMPARE(editor->selectedRowKey(), selected);
        QVERIFY(warnings.isEmpty());
    }

    void groupVisibilityWithMissingMember()
    {
        const auto file = root.filePath("plugins/virtual.js");
        const auto original = read(file);
        const auto restore = qScopeGuard([&] { write(file, original); });
        add(0);
        add(1);
        start();
        const Layout::Target device{"virtual:0", {}}, left{"virtual:1", "left"};
        const auto group = QUuid::createUuid().toString(QUuid::Id128);
        const Layout::Hidden both{device, left};
        call("layout.split", {{"id", left.device}});
        call("layout.restore", {{"devices", QJsonObject{}},
            {"groups", Layout::groupsToJson({{group, {"Pair", {left, device}}}})},
            {"hidden", Layout::hiddenToJson(both)}});
        stop();
        write(file, QByteArray(original).replace("id: \"left\"", "id: \"renamed\""));
        start();
        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        client.startMonitoring(30);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_COMPARE(client.devices().size(), 2);
        QTRY_COMPARE(client.hidden(), both);
        editor.selectGroup(group);
        editor.toggleSelectionVisibility();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(client.hidden().empty());
        editor.toggleSelectionVisibility();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.hidden(), both);
        editor.isolate();
        editor.toggleSelectionVisibility();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.hidden(), Layout::Hidden{left});
        editor.selectGroup(group);
        QVERIFY(editor.selectionAnyHidden());
        QVERIFY(!editor.selectionAllHidden());
        editor.selectMember(device.device, {});
        editor.toggleSelectionVisibility();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.hidden(), both);
        QVERIFY(client.error().isEmpty());
    }

    void concurrentVisibilityUndo_data()
    {
        QTest::addColumn<QString>("action");
        for (const auto *action : {"hide", "split", "rejoin", "reset"}) {
            QTest::newRow(action) << QString(action);
        }
    }

    void concurrentVisibilityUndo()
    {
        QFETCH(QString, action);
        add(0);
        add(1);
        start();
        const bool split = action == "rejoin" || action == "reset";
        const Layout::Target a{"virtual:0", split ? "left" : ""}, b{"virtual:1", {}};
        if (split) {
            call("layout.split", {{"id", a.device}});
        }
        const Layout::Hidden before = action == "hide" ? Layout::Hidden{} : Layout::Hidden{a};
        auto after = before.empty() ? Layout::Hidden{a} : Layout::Hidden{};
        call("layout.restore", {{"devices", QJsonObject{}}, {"hidden", Layout::hiddenToJson(before)}});
        DaemonClient first(root.filePath("omaneon/daemon.sock")), second(root.filePath("omaneon/daemon.sock"));
        first.startMonitoring(30);
        second.startMonitoring(30);
        QTRY_COMPARE(first.layout().size(), 2);
        QTRY_COMPARE(second.layout().size(), 2);
        QTRY_COMPARE(first.devices().size(), 2);
        if (action == "hide") {
            first.setHidden(after);
        } else if (action == "reset") {
            first.resetPlacement(a.device);
        } else {
            first.toggleSplit(a.device);
        }
        QTRY_COMPARE(first.m_layoutPending, 0);
        QTRY_COMPARE(second.hidden(), after);
        after.insert(b);
        second.setHidden(after);
        QTRY_COMPARE(first.hidden(), after);
        first.undoLayout();
        QTRY_COMPARE(first.m_layoutPending, 0);
        auto undone = before;
        undone.insert(b);
        QTRY_COMPARE_WITH_TIMEOUT(second.hidden(), undone, 1000);
        first.redoLayout();
        QTRY_COMPARE(first.m_layoutPending, 0);
        QTRY_COMPARE(second.hidden(), after);
        QVERIFY(first.error().isEmpty());
    }

    void shapeThenHide_data()
    {
        QTest::addColumn<bool>("reject");
        QTest::newRow("accepted") << false;
        QTest::newRow("rejected") << true;
    }

    void shapeThenHide()
    {
        QFETCH(bool, reject);
        add(0);
        start();
        call("layout.split", {{"id", "virtual:0"}});
        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        client.startMonitoring(30);
        QTRY_COMPARE(client.layout().size(), 1);
        LayoutEditor editor;
        editor.setSize({640, 400});
        const auto paint = [&] {
            QImage image(editor.size().toSize(), QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            editor.paint(&painter);
            painter.end();
            return image;
        };
        const auto blank = paint();
        editor.setClient(&client);
        editor.select("virtual:0", "left");
        if (reject) {
            auto &restore = daemon->m_methods["layout.restore"];
            restore = [original = restore, first = true](const QJsonObject &params, Daemon::Reply reply) mutable {
                if (first) {
                    first = false;
                    reply({{}, "layout_io_error", "Write failed"});
                } else {
                    original(params, reply);
                }
            };
        }
        editor.setShapeKind("ring");
        QVERIFY(!client.canUndoLayout());
        editor.toggleSelectionVisibility();
        const Layout::Target left{"virtual:0", "left"}, right{"virtual:0", "right"};
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.m_undo.size(), reject ? 1 : 2);
        QCOMPARE(client.hidden(), Layout::Hidden{left});
        const auto rightOnly = paint();
        QVERIFY(rightOnly != blank);
        editor.setSelected({});
        QCOMPARE(paint(), rightOnly);
        editor.select("virtual:0", "left");
        client.setHidden({left, right});
        // Neither the selected ring's frame, dots, arrow, label nor handles may survive.
        QCOMPARE(paint(), blank);
        QTRY_COMPARE(client.m_layoutPending, 0);
        client.undoLayout();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.hidden(), Layout::Hidden{left});
        client.undoLayout();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(client.hidden().empty());
        QCOMPARE(editor.shape().value("type").toString(), reject ? "line" : "ring");
        if (!reject) {
            client.undoLayout();
            QTRY_COMPARE(client.m_layoutPending, 0);
            QCOMPARE(editor.shape().value("type").toString(), "line");
        }
        QVERIFY(!client.canUndoLayout());
    }

    void hiddenMemberLimits()
    {
        add(0);
        add(1);
        start();
        const Layout::Target a{"virtual:0", {}}, b{"virtual:1", {}};
        const QString group = QUuid::createUuid().toString(QUuid::Id128);
        call("layout.restore", {{"devices", QJsonObject{}},
            {"groups", Layout::groupsToJson({{group, {"Pair", {b, a}}}})},
            {"hidden", Layout::hiddenToJson({b})}});
        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        client.startMonitoring(30);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_COMPARE(client.groups().size(), 1);
        editor.selectGroup(group);
        QCOMPARE(editor.selected(), a.device);
        // Only the hidden member touches the right edge. Clockwise rotation
        // about the visible member would immediately move it out of bounds.
        client.setItems({{a, {.2, .5, .2, .2, 0}}, {b, {.9, .1, .2, .2, 0}}}, true);
        QTRY_COMPARE(client.m_layoutPending, 0);
        const auto before = client.layout();
        editor.manipulate("move", .2, 0, false);
        editor.manipulate("scale", 1.2, 0, false);
        editor.manipulate("rotate", 30, 0, false);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.layout(), before);
        QVERIFY(client.error().isEmpty());
    }

    void arrangeSkipsHiddenItems()
    {
        for (int i = 0; i < 4; ++i) {
            add(i);
        }
        start();
        const Layout::Target a{"virtual:0", {}}, b{"virtual:1", {}}, c{"virtual:2", {}}, d{"virtual:3", {}};
        const QString group = QUuid::createUuid().toString(QUuid::Id128);
        call("layout.restore", {{"devices", QJsonObject{}},
            {"groups", Layout::groupsToJson({{group, {"Pair", {a, b}}}})},
            {"hidden", Layout::hiddenToJson({b, d})}});
        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        client.startMonitoring(30);
        LayoutEditor editor;
        editor.setClient(&client);
        QTRY_COMPARE(client.groups().size(), 1);
        // b follows its group; d is alone, so it neither moves nor takes room.
        const Placement alone{.3, .3, .2, .2, 0};
        client.setItems({{a, {.2, .2, .2, .2, 0}}, {b, {.2, .45, .2, .2, 0}},
                         {c, {.25, .25, .2, .2, 0}}, {d, alone}}, true);
        QTRY_COMPARE(client.m_layoutPending, 0);
        const auto placed = [&](const Layout::Target &target) {
            Placement p;
            Layout::placementFromJson(Layout::geometry(client.layout().value(target.device).toMap()), &p, nullptr);
            return p;
        };
        QVERIFY(editor.canArrange());
        editor.arrange();
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(client.error().isEmpty());
        QVERIFY(!Layout::overlaps(placed(a), placed(c)));
        QVERIFY(!Layout::overlaps(placed(b), placed(c)));
        QVERIFY(qAbs(placed(b).y - placed(a).y - .25) < 1e-9);
        QVERIFY(qAbs(placed(b).x - placed(a).x) < 1e-9);
        QCOMPARE(placed(d), alone);
        QVERIFY(!editor.canArrange());

        // With everything hidden there is nothing to arrange.
        client.setHidden({a, b, c, d});
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(!editor.canArrange());
    }

    void windowAndEditor()
    {
        add(0);
        add(1);
        add(2);
        add(3);
        start();
        call("effect.set", {{"id", "gradient"}, {"parameters", QJsonObject{{"angle", 0}, {"speed", 0}}}});
        // Place virtual:0, virtual:1, virtual:2 overlapping on left half; virtual:3 overhanging off-canvas for Fit.
        call("layout.set", {{"id", "virtual:0"}, {"placement", Layout::json({0.10, 0.15, 0.35, 0.30, 0})}});
        call("layout.set", {{"id", "virtual:1"}, {"placement", Layout::json({0.15, 0.20, 0.35, 0.30, 0})}});
        call("layout.set", {{"id", "virtual:2"}, {"placement", Layout::json({0.20, 0.25, 0.35, 0.30, 0})}});
        call("layout.set", {{"id", "virtual:3"}, {"placement", Layout::json({0.70, 0.55, 0.60, 0.40, 0})}});

        QVERIFY(QDir(config).mkdir("theme"));
        write(config + "/theme/colors.toml",
              "mode = \"dark\"\naccent = \"#7aa2f7\"\nbackground = \"#1a1b26\"\n"
              "lighter_background = \"#24283b\"\nforeground = \"#a9b1d6\"\n");
        Theme theme(config, nullptr, "/nonexistent/hyprctl");
        Translator translator(config + "/language", ":/i18n");
        DaemonClient client(root.filePath("omaneon/daemon.sock"));
        client.startMonitoring(50);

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
        const auto item = [&](const QString &name) { return findItem(window->contentItem(), name); };
        const auto point = [&](double x, double y) {
            return editor->mapToScene(QPointF(x * editor->width(), y * editor->height())).toPoint();
        };
        const auto clickCanvas = [&](double x, double y, Qt::KeyboardModifiers mods = {}) {
            QTest::mouseClick(window, Qt::LeftButton, mods, point(x, y));
        };
        const auto clickItem = [&](const QString &name, Qt::KeyboardModifiers mods = {}) {
            // A newly visible button can still have the previous layout's coordinates.
            QSignalSpy rendered(window, &QQuickWindow::frameSwapped);
            window->update();
            QVERIFY(rendered.wait(2000));
            auto *target = item(name);
            QVERIFY2(target && target->isVisible() && target->isEnabled(), qPrintable(name));
            QTest::mouseClick(window, Qt::LeftButton, mods,
                              target->mapToScene(target->boundingRect().center()).toPoint());
        };
        const auto key = [&](Qt::Key k, Qt::KeyboardModifiers mods = {}) {
            editor->forceActiveFocus();
            QTest::keyClick(window, k, mods);
        };
        const auto daemonHidden = [&] {
            return call("layout.get", {{"includeHidden", true}})["hidden"].toArray();
        };
        const auto daemonOrder = [&] {
            return call("layout.get", {{"includeOrder", true}})["order"].toArray();
        };

        QTRY_VERIFY(!client.previewImage().isNull() && client.devices().size() == 4
                    && client.layout().size() == 4);
        QTRY_VERIFY(editor->width() > 100 && editor->height() > 100);

        // Initially nothing hidden: Show all button is hidden, Shift+V is a no-op.
        QVERIFY(!editor->hasHidden());
        QVERIFY(!item("showAllButton")->isVisible());
        const auto revBeforeNoOp = client.m_layoutRevision;
        key(Qt::Key_V, Qt::ShiftModifier);
        QCOMPARE(client.m_layoutRevision, revBeforeNoOp);

        editor->setSelected("virtual:3");
        QCOMPARE(editor->selected(), QString("virtual:3"));
        editor->fit();
        const double zoomWithOverhang = editor->canvasRect().width() / editor->width();
        QVERIFY(zoomWithOverhang < 0.99);

        const int undoBeforeHide = client.m_undo.size();
        key(Qt::Key_V);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.m_undo.size(), undoBeforeHide + 1);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:3", {}}}));
        // Selection stays on virtual:3 so V can toggle back.
        QCOMPARE(editor->selected(), QString("virtual:3"));
        QVERIFY(editor->selectionAllHidden());
        QVERIFY(editor->hasHidden());
        QVERIFY(item("showAllButton")->isVisible());
        QVERIFY(item("inspectorHiddenNotice")->isVisible());
        QCOMPARE(item("inspectorHiddenLabel")->property("text").toString(), QString("Hidden on canvas"));
        QVERIFY(!editor->canBringToFront() && !editor->canBringForward()
                && !editor->canSendBackward() && !editor->canSendToBack());

        // The overhanging device should no longer affect Fit.
        editor->fit();
        QVERIFY(std::abs(editor->canvasRect().width() / editor->width() - 1.0) < 0.01);

        const auto hiddenPlacementBefore = client.layout()["virtual:3"].toMap();
        QTest::mouseMove(window, point(0.85, 0.65));
        QCOMPARE(editor->hoverName(), QString());
        // Dragging from a hidden handle should start a rectangle instead.
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, point(0.70, 0.55));
        QTest::mouseMove(window, point(0.95, 0.85));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, point(0.95, 0.85));
        QCOMPARE(client.layout()["virtual:3"].toMap(), hiddenPlacementBefore);
        QCOMPARE(editor->selectionCount(), 0);

        clickCanvas(0.85, 0.65);
        QCOMPARE(editor->selectionCount(), 0);

        for (int i = 0; i < 6; ++i) {
            key(Qt::Key_Tab);
            QVERIFY(editor->selected() != QString("virtual:3"));
        }

        clickItem("lightsDevice-virtual:3");
        QCOMPARE(editor->selected(), QString("virtual:3"));
        QVERIFY(editor->selectionAllHidden());
        QVERIFY(item("inspectorHiddenNotice")->isVisible());
        QVERIFY(item("lightsHiddenBadge-virtual:3")->isVisible());
        QVERIFY(item("lightsDevice-virtual:3")->property("accessibleRowName").toString().contains("Hidden"));
        const int undoBeforeShow = client.m_undo.size();
        clickItem("inspectorShowButton");
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.m_undo.size(), undoBeforeShow + 1);
        QCOMPARE(daemonHidden(), QJsonArray{});
        QVERIFY(!item("inspectorHiddenNotice")->isVisible());
        key(Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:3", {}}}));
        key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), QJsonArray{});

        // Order is [virtual:0, virtual:1, virtual:2, virtual:3]; hide middle virtual:1.
        editor->setSelected("virtual:1");
        key(Qt::Key_V);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:1", {}}}));
        editor->setSelected("virtual:0");
        QVERIFY(editor->canBringForward());
        key(Qt::Key_BracketRight, Qt::ControlModifier);
        QTRY_COMPARE(client.m_layoutPending, 0);
        const auto afterForward = daemonOrder();
        QCOMPARE(afterForward, Layout::orderToJson({{"virtual:2", {}}, {"virtual:1", {}},
                                                    {"virtual:0", {}}, {"virtual:3", {}}}));
        key(Qt::Key_BracketLeft, Qt::ControlModifier);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonOrder(), Layout::orderToJson({{"virtual:0", {}}, {"virtual:1", {}},
                                                     {"virtual:2", {}}, {"virtual:3", {}}}));
        key(Qt::Key_V, Qt::ShiftModifier);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), QJsonArray{});

        clickItem("lightsDevice-virtual:0");
        clickItem("lightsDevice-virtual:1", Qt::ShiftModifier);
        QCOMPARE(editor->selectionCount(), 2);
        const auto beforeMulti = client.m_undo.size();
        QTRY_VERIFY(item("hideSelectionButton")->height() > 0);
        clickItem("hideSelectionButton");
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.m_undo.size(), beforeMulti + 1);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:0", {}}, {"virtual:1", {}}}));
        key(Qt::Key_V);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), QJsonArray{});
        key(Qt::Key_G, Qt::ControlModifier);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->groupName(), QString("Group 1"));
        const QString groupId = client.groups().firstKey();

        key(Qt::Key_V);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:0", {}}, {"virtual:1", {}}}));
        key(Qt::Key_V);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), QJsonArray{});

        editor->select("virtual:1", {});
        key(Qt::Key_I);
        QCOMPARE(editor->selectionCount(), 1);
        QCOMPARE(editor->selected(), QString("virtual:1"));
        key(Qt::Key_V);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:1", {}}}));

        editor->selectGroup(groupId);
        QCOMPARE(editor->selectionCount(), 2);
        QVERIFY(editor->selectionAnyHidden());
        QVERIFY(!editor->selectionAllHidden());
        QCOMPARE(item("inspectorHiddenLabel")->property("text").toString(),
                 QString("Some items hidden on canvas"));

        // Mouse and keyboard transforms must include the hidden member.
        const double v0x0 = client.layout()["virtual:0"].toMap()["x"].toDouble();
        const double v1x0 = client.layout()["virtual:1"].toMap()["x"].toDouble();
        const double v1w0 = client.layout()["virtual:1"].toMap()["width"].toDouble();
        const double v1r0 = client.layout()["virtual:1"].toMap()["rotation"].toDouble();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, point(0.25, 0.30));
        QTest::mouseMove(window, point(0.35, 0.30));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, point(0.35, 0.30));
        QTRY_COMPARE(client.m_layoutPending, 0);
        const double dx0 = client.layout()["virtual:0"].toMap()["x"].toDouble() - v0x0;
        const double dx1 = client.layout()["virtual:1"].toMap()["x"].toDouble() - v1x0;
        QVERIFY(dx0 > 0.05);
        QVERIFY2(std::abs(dx0 - dx1) < 1e-6, "Hidden group member must move with visible member");

        key(Qt::Key_Plus);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(client.layout()["virtual:1"].toMap()["width"].toDouble() > v1w0 + 1e-4);
        key(Qt::Key_BracketRight);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(std::abs(client.layout()["virtual:1"].toMap()["rotation"].toDouble() - v1r0) > 5.0);

        key(Qt::Key_V);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:0", {}}, {"virtual:1", {}}}));
        key(Qt::Key_V);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), QJsonArray{});

        // A row toggle must preserve the selection, delegate, focus and scroll position.
        editor->setSelected("virtual:2");
        key(Qt::Key_S);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(editor->split());

        editor->select("virtual:2", "left");
        key(Qt::Key_V);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:2", "left"}}));
        key(Qt::Key_V);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), QJsonArray{});

        clickItem("lightsDevice-virtual:3");
        QCOMPARE(editor->selected(), QString("virtual:3"));

        QPointer<QQuickItem> dev2RowPtr(item("lightsDevice-virtual:2"));
        auto *zoneLeftHide = item("lightsHide-virtual:2-left");
        QVERIFY(zoneLeftHide && zoneLeftHide->isVisible());
        auto *scroll = item("lightsDevicesScroll");
        auto *flickable = scroll->property("contentItem").value<QQuickItem *>();
        const double scrollBefore = flickable ? flickable->property("contentY").toDouble() : 0.0;
        clickItem("lightsHide-virtual:2-left");
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->selected(), QString("virtual:3"));
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:2", "left"}}));
        QCOMPARE(item("lightsDevice-virtual:2"), dev2RowPtr.data());
        QVERIFY(zoneLeftHide->hasActiveFocus());
        if (flickable) {
            QCOMPARE(flickable->property("contentY").toDouble(), scrollBefore);
        }
        QVERIFY(item("lightsHiddenBadge-virtual:2")->isVisible());
        QVERIFY(item("lightsHiddenBadge-virtual:2-left")->isVisible());
        clickItem("lightsFold-virtual:2");
        QVERIFY(!item("lightsZone-virtual:2-left"));
        QVERIFY(item("lightsHiddenBadge-virtual:2")->isVisible());
        auto *dev2Hide = item("lightsHide-virtual:2");
        QVERIFY(dev2Hide && dev2Hide->isVisible());
        dev2Hide->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->selected(), QString("virtual:3"));
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:2", "left"}, {"virtual:2", "right"}}));
        QVERIFY(dev2Hide->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), QJsonArray{});

        // Folded groups summarize hidden members without selecting the group.
        clickItem("lightsViewGroups");
        QCOMPARE(editor->listView(), QString("groups"));
        auto *groupHide = item("lightsHideGroup-" + groupId);
        QVERIFY(groupHide);
        QTRY_VERIFY(groupHide->isVisible() && item("lightsGroup-" + groupId)->width() > 0);
        clickItem("lightsHideGroup-" + groupId);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(editor->selected(), QString("virtual:3"));
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:0", {}}, {"virtual:1", {}}}));
        QVERIFY(item("lightsHiddenBadgeGroup-" + groupId)->isVisible());
        clickItem("lightsFoldGroup-" + groupId);
        QTRY_VERIFY(item("lightsHide-virtual:0") && item("lightsHide-virtual:1")
                    && item("lightsDevice-virtual:1")->y() > item("lightsDevice-virtual:0")->y());
        clickItem("lightsHide-virtual:0");
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:1", {}}}));
        QVERIFY(item("lightsHiddenBadgeGroup-" + groupId)->isVisible());
        QVERIFY(item("lightsHiddenBadge-virtual:1")->isVisible());
        clickItem("lightsFoldGroup-" + groupId);
        QVERIFY(item("lightsHiddenBadgeGroup-" + groupId)->isVisible());

        window->setProperty("helpVisible", true);
        QTest::keyClick(window, Qt::Key_V, Qt::ShiftModifier);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:1", {}}}));
        window->setProperty("helpVisible", false);
        // Typing in group name field:
        clickItem("lightsGroup-" + groupId);
        QCOMPARE(editor->groupName(), QString("Group 1"));
        auto *groupField = item("groupName");
        QVERIFY(groupField && groupField->isVisible());
        groupField->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_V);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:1", {}}}));
        QTest::keyClick(window, Qt::Key_V, Qt::ShiftModifier);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:1", {}}}));
        QTest::keyClick(window, Qt::Key_Escape);
        clickItem("profileButton");
        auto *profileMenu = window->findChild<QObject *>("profileMenu");
        QVERIFY(profileMenu);
        QTRY_VERIFY(profileMenu->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_V, Qt::ShiftModifier);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:1", {}}}));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!profileMenu->property("visible").toBool());

        // Show all button clears all hidden items in 1 undo step.
        const int undoBeforeShowAll = client.m_undo.size();
        clickItem("showAllButton");
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(client.m_undo.size(), undoBeforeShowAll + 1);
        QCOMPARE(daemonHidden(), QJsonArray{});
        QVERIFY(!item("showAllButton")->isVisible());

        // Splitting a hidden device starts its zones visible and undo restores the hidden device.
        editor->setSelected("virtual:2");
        key(Qt::Key_S); // rejoin virtual:2
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(!editor->split());
        key(Qt::Key_V);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:2", {}}}));
        key(Qt::Key_S);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(editor->split());
        QCOMPARE(daemonHidden(), QJsonArray{});
        key(Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(!editor->split());
        QCOMPARE(daemonHidden(), Layout::hiddenToJson({{"virtual:2", {}}}));

        // Optional offscreen screenshot capture for visual verification.
        const QString shotDir = qEnvironmentVariable("OMANEON_HIDE_SHOT_DIR");
        if (!shotDir.isEmpty()) {
            QVERIFY(QDir().mkpath(shotDir));
            const auto capture = [&](const QString &name) {
                QTest::qWait(150);
                QVERIFY(window->grabWindow().save(shotDir + "/" + name + ".png"));
            };
            call("layout.set", {{"id", "virtual:0"}, {"placement", Layout::json({0.08, 0.12, 0.35, 0.28, 0})}});
            call("layout.set", {{"id", "virtual:1"}, {"placement", Layout::json({0.52, 0.12, 0.35, 0.28, 0})}});
            call("layout.set", {{"id", "virtual:2"}, {"placement", Layout::json({0.08, 0.56, 0.42, 0.28, 0})}});
            call("layout.set", {{"id", "virtual:3"}, {"placement", Layout::json({0.58, 0.56, 0.34, 0.28, 0})}});
            QTest::qWait(100);
            editor->setSelected("virtual:2");
            key(Qt::Key_S);
            QTRY_COMPARE(client.m_layoutPending, 0);
            QVERIFY(editor->split());
            client.setItems({{{"virtual:2", "right"}, {.58, .56, .28, .28, 0}}}, true);
            client.setHidden({{"virtual:1", {}}, {"virtual:2", "left"}, {"virtual:3", {}}});
            QTRY_COMPARE(client.m_layoutPending, 0);
            editor->fit();
            QTest::mouseMove(window, {1, 1});

            editor->setListView("devices");
            editor->setFolded("device:virtual:2", false);
            editor->select("virtual:0", {});
            capture("01-devices-unfolded-1160x800");

            editor->setFolded("device:virtual:2", true);
            capture("02-devices-folded-1160x800");

            editor->setListView("groups");
            editor->setFolded("group:" + groupId, true);
            editor->setFolded("device:virtual:2", true);
            capture("03-groups-folded-1160x800");

            editor->setFolded("group:" + groupId, false);
            editor->setFolded("device:virtual:2", false);
            capture("04-groups-unfolded-1160x800");

            editor->setListView("devices");
            editor->select("virtual:3", {});
            capture("05-inspector-hidden-1160x800");

            window->resize(640, 460);
            window->setProperty("compactTab", "devices");
            editor->setFolded("device:virtual:2", false);
            capture("06-compact-devices-640x460");
            editor->select("virtual:2", "left");
            capture("12-compact-zone-640x460");
            editor->select("virtual:3", {});
            window->setProperty("compactTab", "inspector");
            capture("07-compact-inspector-640x460");

            editor->setListView("groups");
            editor->setFolded("group:" + groupId, true);
            editor->selectGroup(groupId);
            editor->setSelectionHidden(true);
            QTRY_COMPARE(client.m_layoutPending, 0);
            window->setProperty("compactTab", "devices");
            capture("10-compact-groups-640x460");
            window->resize(1160, 800);
            capture("11-groups-hidden-1160x800");

            QGuiApplication::setLayoutDirection(Qt::RightToLeft);
            editor->setListView("devices");
            editor->setFolded("device:virtual:2", false);
            capture("08-rtl-devices-1160x800");
            editor->setListView("groups");
            editor->setFolded("group:" + groupId, false);
            capture("09-rtl-groups-1160x800");
            QGuiApplication::setLayoutDirection(Qt::LeftToRight);
            QTest::qWait(100);
        }

        QVERIFY(warnings.isEmpty());
    }
};

int runHiddenTests(int argc, char **argv)
{
    HiddenTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "hidden_tests.moc"
