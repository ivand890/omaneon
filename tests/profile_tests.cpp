#include "daemon.h"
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
