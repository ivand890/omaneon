#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>
#include <QQuickStyle>

#include "cli.h"
#include "daemon.h"
#include "virtualenumerator.h"
#include "daemonclient.h"
#include <QLocalSocket>
#include <QJsonDocument>
#include <QJsonArray>
#include <QSignalSpy>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "theme.h"
#include "translator.h"

class OmaneonTests : public QObject {
    Q_OBJECT
    VirtualEnumerator m_enumerator;

    QTemporaryDir m_stateDirectory;
private slots:
    void init()
    {
        const auto path = m_stateDirectory.filePath(QUuid::createUuid().toString());
        qputenv("OMANEON_CONFIG_DIR", path.toUtf8());
    }

    void cliParsing()
    {
        using C = Cli::Command;
        QCOMPARE(Cli::parse({}).command, C::Window);
        QCOMPARE(Cli::parse({"daemon"}).command, C::Daemon);
        QCOMPARE(Cli::parse({"status"}).command, C::Status);
        QVERIFY(Cli::parse({"status", "--json"}).json);
        QCOMPARE(Cli::parse({"--help"}).command, C::Help);
        QCOMPARE(Cli::parse({"--version"}).command, C::Version);
        for (const auto &args : QList<QStringList>{{"unknown"}, {"--bad"}, {"daemon", "--json"}, {"status", "--bad"}, {"status", "--json", "--json"}, {"--help", "status"}, {"status", "extra"}}) {
            QCOMPARE(Cli::parse(args).command, C::Error);
            QVERIFY(!Cli::parse(args).error.isEmpty());
        }
    }

    void socketRoundTrips()
    {
        QTemporaryDir dir;
        Daemon daemon(dir.filePath("daemon.sock"), &m_enumerator, {}); QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket first, second;
        first.connectToServer(dir.filePath("daemon.sock"));
        second.connectToServer(dir.filePath("daemon.sock"));
        QTRY_COMPARE(first.state(), QLocalSocket::ConnectedState);
        QTRY_COMPARE(second.state(), QLocalSocket::ConnectedState);
        first.write("{\"id\":[1,true],\"method\":\"ping\"}\n{\"id\":2,\"method\":\"status\"}\n");
        second.write("{\"id\":null,\"method\":\"ping\"}\n");
        QTRY_VERIFY(first.canReadLine());
        auto ping = QJsonDocument::fromJson(first.readLine()).object();
        QCOMPARE(ping.value("id"), QJsonDocument::fromJson("[1,true]").array());
        QVERIFY(ping.value("result").toObject().isEmpty());
        QTRY_VERIFY(first.canReadLine());
        auto status = QJsonDocument::fromJson(first.readLine()).object().value("result").toObject();
        QCOMPARE(status.value("version").toString(), QString(Cli::Version));
        QCOMPARE(status.value("protocol").toInt(), 1);
        QCOMPARE(status.value("pid").toInteger(), QCoreApplication::applicationPid());
        QVERIFY(status.value("uptimeSeconds").toInteger() >= 0);
        QTRY_VERIFY(second.canReadLine());
        QVERIFY(QJsonDocument::fromJson(second.readLine()).object().value("id").isNull());
        Daemon duplicate(dir.filePath("daemon.sock"), &m_enumerator, {});
        QVERIFY(!duplicate.start(&error));
        QVERIFY(QFile::exists(dir.filePath("daemon.sock")));
        first.write("{\"method\":\"ping\"}\n");
        QTRY_VERIFY(first.canReadLine());
    }

    void protocolErrors_data()
    {
        QTest::addColumn<QByteArray>("line"); QTest::addColumn<QString>("code");
        QTest::newRow("malformed") << QByteArray("{bad\n") << QString("malformed_json");
        QTest::newRow("non-object") << QByteArray("[]\n") << QString("non_object");
        QTest::newRow("scalar") << QByteArray("42\n") << QString("non_object");
        QTest::newRow("missing") << QByteArray("{\"id\":false}\n") << QString("missing_method");
        QTest::newRow("invalid-method") << QByteArray("{\"method\":4}\n") << QString("missing_method");
        QTest::newRow("unknown") << QByteArray("{\"method\":\"nope\"}\n") << QString("unknown_method");
        QTest::newRow("oversize") << QByteArray(Daemon::MaxLine + 1, 'x') << QString("line_too_long");
    }
    void protocolErrors()
    {
        QFETCH(QByteArray, line); QFETCH(QString, code);
        QTemporaryDir dir; Daemon daemon(dir.filePath("daemon.sock"), &m_enumerator, {}); QString error;
        QVERIFY(daemon.start(&error));
        QLocalSocket socket, healthy;
        socket.connectToServer(dir.filePath("daemon.sock"));
        healthy.connectToServer(dir.filePath("daemon.sock"));
        QTRY_COMPARE(socket.state(), QLocalSocket::ConnectedState);
        QTRY_COMPARE(healthy.state(), QLocalSocket::ConnectedState);
        socket.write(line);
        QTRY_VERIFY(socket.canReadLine());
        QCOMPARE(QJsonDocument::fromJson(socket.readLine()).object().value("error").toObject().value("code").toString(), code);
        if (code == "line_too_long") QTRY_COMPARE(socket.state(), QLocalSocket::UnconnectedState);
        else {
            socket.write("{\"method\":\"ping\"}\n");
            QTRY_VERIFY(socket.canReadLine());
            QVERIFY(QJsonDocument::fromJson(socket.readLine()).object().contains("result"));
        }
        healthy.write("{\"method\":\"ping\"}\n");
        QTRY_VERIFY(healthy.canReadLine());
        QVERIFY(QJsonDocument::fromJson(healthy.readLine()).object().contains("result"));
    }
    void staleSocketAndLiveListener()
    {
        QTemporaryDir dir; const auto path = dir.filePath("daemon.sock");
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0); QVERIFY(fd >= 0);
        sockaddr_un address {}; address.sun_family = AF_UNIX;
        const auto encoded = QFile::encodeName(path);
        QVERIFY(encoded.size() < int(sizeof(address.sun_path)));
        std::copy(encoded.begin(), encoded.end(), address.sun_path);
        QCOMPARE(::bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)), 0);
        ::close(fd);
        QString error;
        { Daemon daemon(path, &m_enumerator, {}); QVERIFY2(daemon.start(&error), qPrintable(error)); }
        QVERIFY(!QFile::exists(path));
        QLocalServer listener; QVERIFY(listener.listen(path));
        Daemon daemon(path, &m_enumerator, {}); QVERIFY(!daemon.start(&error));
        QVERIFY(QFile::exists(path));
        QLocalSocket client; client.connectToServer(path);
        QTRY_COMPARE(client.state(), QLocalSocket::ConnectedState);
    }
    void clientReconnects()
    {
        QTemporaryDir dir; const auto path = dir.filePath("daemon.sock");
        DaemonClient client(path);
        QSignalSpy failures(&client, &DaemonClient::connectionFailed);
        client.startMonitoring(25);
        QTRY_VERIFY(!failures.isEmpty());
        QVERIFY(!client.connected());
        bool failed = false;
        client.request("ping", {}, [&](const QJsonObject &, const QString &error) { failed = !error.isEmpty(); });
        QVERIFY(failed);
        auto daemon = std::make_unique<Daemon>(path, &m_enumerator, QStringList{}); QString error;
        QVERIFY(daemon->start(&error));
        QTRY_VERIFY(client.connected());
        QTRY_COMPARE(client.status().value("protocol").toInt(), 1);
        bool replied = false;
        client.request("ping", {}, [&](const QJsonObject &result, const QString &error) { replied = error.isEmpty() && result.isEmpty(); });
        QTRY_VERIFY(replied);
        daemon.reset();
        QTRY_VERIFY(!client.connected());
        QVERIFY(client.status().isEmpty());
        daemon = std::make_unique<Daemon>(path, &m_enumerator, QStringList{}); QVERIFY(daemon->start(&error));
        QTRY_VERIFY(client.connected());
    }

    void fragmentedAndMaximumLine()
    {
        QTemporaryDir dir; const auto path = dir.filePath("daemon.sock");
        Daemon daemon(path, &m_enumerator, {}); QString error; QVERIFY(daemon.start(&error));
        QLocalSocket socket; socket.connectToServer(path);
        QTRY_COMPARE(socket.state(), QLocalSocket::ConnectedState);
        const QByteArray prefix = "{\"method\":\"ping\",\"params\":{\"padding\":\"";
        const QByteArray suffix = "\"}}";
        const QByteArray line = prefix + QByteArray(Daemon::MaxLine - prefix.size() - suffix.size(), 'x') + suffix;
        QCOMPARE(line.size(), Daemon::MaxLine);
        socket.write(line.left(100));
        QTest::qWait(10);
        QVERIFY(!socket.canReadLine());
        socket.write(line.mid(100) + '\n');
        QTRY_VERIFY(socket.canReadLine());
        QVERIFY(QJsonDocument::fromJson(socket.readLine()).object().contains("result"));
    }
    void clientTimeoutAndProtocolError()
    {
        QTemporaryDir dir; const auto path = dir.filePath("daemon.sock");
        QLocalServer server; QVERIFY(server.listen(path));
        DaemonClient client(path); client.connectToDaemon();
        QTRY_VERIFY(server.hasPendingConnections());
        auto *socket = server.nextPendingConnection();
        QTRY_VERIFY(client.connected());
        QString timeoutError, protocolError;
        client.request("ping", {}, [&](const QJsonObject &, const QString &error) { timeoutError = error; }, 25);
        QTRY_VERIFY(!timeoutError.isEmpty());
        client.request("status", {}, [&](const QJsonObject &, const QString &error) { protocolError = error; });
        socket->write("not-json\n");
        QTRY_VERIFY(!protocolError.isEmpty());
        QTRY_VERIFY(!client.connected());
    }

    void themeFallsBack()
    {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QString("#ffd60a"));
        QCOMPARE(theme.accentForeground(), QString("black"));
        QVERIFY(Theme::readAccent(dir.filePath("missing"), {}).isEmpty());
    }

    void themeReadsAccent()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("theme");
        QFile colors(dir.path() + "/theme/colors.toml");
        QVERIFY(colors.open(QIODevice::WriteOnly));
        colors.write("accent = \"#112233\"\n");
        colors.close();

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QString("#112233"));
        QCOMPARE(theme.accentForeground(), QString("white"));
    }

    void themeFollowsHyprlandRounding()
    {
        QTemporaryDir dir;
        const QString response = dir.filePath("response.json"), command = dir.filePath("hyprctl");
        auto write = [](const QString &path, const QByteArray &data) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
        };
        QVERIFY(write(command, "#!/bin/sh\ncat '" + response.toUtf8() + "'\n"));
        QVERIFY(QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QVERIFY(write(response, "{\"int\":0}"));

        Theme theme(dir.path(), nullptr, command);
        QCOMPARE(theme.radius(), 0);
        QVERIFY(write(response, "{\"int\":6}"));
        QTRY_COMPARE(theme.radius(), 6);
    }

    void translatorFallsBackToEnglish()
    {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile()
    {
        QTemporaryDir dir;
        write(dir.path() + "/language", "pt-BR\n");
        write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})");
        write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})");

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorPicksPluralForms()
    {
        QTemporaryDir dir;
        write(dir.path() + "/language", "ru\n");
        write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"}})");
        write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})");

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        QCOMPARE(Translator::pluralCategory("ar", 11), QString("many"));
        QCOMPARE(Translator::pluralCategory("ja", 1), QString("other"));
    }

    void cliDeviceStatesFormatting()
    {
        QCOMPARE(Cli::deviceStateLabel("running"), QString("running"));
        QCOMPARE(Cli::deviceStateLabel("starting"), QString("starting"));
        QCOMPARE(Cli::deviceStateLabel("failed"), QString("failed"));
        QCOMPARE(Cli::deviceStateLabel("absent"), QString("device off (receiver connected)"));
        QCOMPARE(Cli::deviceStateLabel("custom"), QString("custom"));

        const QJsonArray devices{
            QJsonObject{{"id", "virtual:0"}, {"name", "Headset"}, {"state", "absent"},
                        {"ledCount", 2}, {"error", ""}},
            QJsonObject{{"id", "virtual:1"}, {"name", "Strip"}, {"state", "running"},
                        {"ledCount", 4}, {"error", ""}},
            QJsonObject{{"id", "virtual:2"}, {"name", "Booting"}, {"state", "starting"},
                        {"ledCount", 1}, {"error", ""}},
            QJsonObject{{"id", "virtual:3"}, {"name", "Broken"}, {"state", "failed"},
                        {"ledCount", 1}, {"error", "Write error"}},
            QJsonObject{{"id", "virtual:4"}, {"name", "Other"}, {"state", "custom"},
                        {"ledCount", 3}, {"error", ""}}
        };
        const auto devicesLines = Cli::humanDevices(devices).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(devicesLines.size(), 6);
        QCOMPARE(devicesLines[0], QString("ID\tNAME\tSTATE\tLEDS\tERROR"));
        QCOMPARE(devicesLines[1], QString("virtual:0\tHeadset\tdevice off (receiver connected)\t2\t"));
        QCOMPARE(devicesLines[2], QString("virtual:1\tStrip\trunning\t4\t"));
        QCOMPARE(devicesLines[3], QString("virtual:2\tBooting\tstarting\t1\t"));
        QCOMPARE(devicesLines[4], QString("virtual:3\tBroken\tfailed\t1\tWrite error"));
        QCOMPARE(devicesLines[5], QString("virtual:4\tOther\tcustom\t3\t"));

        const auto absentDevice = Cli::humanDevice(devices.first().toObject());
        QVERIFY(absentDevice.contains("State: device off (receiver connected)\n"));
        QVERIFY(absentDevice.contains("Error: \n"));
        QVERIFY(!absentDevice.contains("running"));
        QVERIFY(!absentDevice.contains("failed"));

        const auto baseStatus = QJsonObject{
            {"version", Cli::Version}, {"pid", 123}, {"uptimeSeconds", 5},
            {"fps", 30}, {"measuredFps", 30.0}, {"idle", false},
            {"renderMs", 0.25}, {"theme", "default"}, {"effect", "solid"},
            {"renderBackend", "software"},
            {"audio", QJsonObject{{"state", "inactive"}}},
            {"screen", QJsonObject{{"state", "inactive"}}}
        };
        auto emptyStatus = baseStatus;
        emptyStatus.insert("devices", 0);
        emptyStatus.insert("deviceStates", QJsonObject{});
        QVERIFY(Cli::humanStatus(emptyStatus).contains("\nDevices: none\n"));

        auto mixedStatus = baseStatus;
        mixedStatus.insert("devices", 3);
        mixedStatus.insert("deviceStates", QJsonObject{{"absent", 1}, {"running", 2}});
        QVERIFY(Cli::humanStatus(mixedStatus).contains(
            "\nDevices: 2 running, 1 device off (receiver connected)\n"));

        auto absentOnly = baseStatus;
        absentOnly.insert("devices", 1);
        absentOnly.insert("deviceStates", QJsonObject{{"absent", 1}});
        const auto absentStatusText = Cli::humanStatus(absentOnly);
        QVERIFY(absentStatusText.contains("\nDevices: 1 device off (receiver connected)\n"));
        QVERIFY(!absentStatusText.contains("1 running"));
        QVERIFY(!absentStatusText.contains("failed"));

        QTemporaryDir dir;
        write(dir.path() + "/language", "fr\n");
        write(dir.path() + "/fr.json", R"JSON({
            "device off (receiver connected)": "appareil eteint (recepteur connecte)",
            "Devices: %1": "Appareils : %1",
            "Devices: none": "Appareils : aucun"
        })JSON");
        Translator translator(dir.path() + "/language", dir.path());
        qApp->installTranslator(&translator);
        QCOMPARE(Cli::deviceStateLabel("absent"), QString("appareil eteint (recepteur connecte)"));
        QVERIFY(Cli::humanDevices(QJsonArray{devices.first()}).contains(
            "virtual:0\tHeadset\tappareil eteint (recepteur connecte)\t2\t"));
        QVERIFY(Cli::humanStatus(absentOnly).contains(
            "\nAppareils : 1 appareil eteint (recepteur connecte)\n"));
        QVERIFY(Cli::humanStatus(emptyStatus).contains("\nAppareils : aucun\n"));
        qApp->removeTranslator(&translator);
    }

private:
    static void write(const QString &path, const QByteArray &contents)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(contents);
    }
};

int runPluginTests(int argc, char **argv);
int runDeviceTests(int argc, char **argv);
int runSmbusTests(int argc, char **argv);
int runHidrawTests(int argc, char **argv);

int runNollieTests(int argc, char **argv);
int runMsiTests(int argc, char **argv);
int runLogitechTests(int argc, char **argv);
int runAulaTests(int argc, char **argv);
int runAsusTests(int argc, char **argv);
int runLogitechG733Tests(int argc, char **argv);

int runEffectTests(int argc, char **argv);
int runEffectFileTests(int argc, char **argv);
int runEffectWindowTests(int argc, char **argv);
int runAudioTests(int argc, char **argv);
int runScreenTests(int argc, char **argv);

int runProfileTests(int argc, char **argv);
int runShapeTests(int argc, char **argv);
int runOrderTests(int argc, char **argv);
int runHiddenTests(int argc, char **argv);
int runGroupTests(int argc, char **argv);
int runArrangeTests(int argc, char **argv);
int runCopySizeTests(int argc, char **argv);
int runProductTests(int argc, char **argv);

int runInstallationTests(int argc, char **argv);

int main(int argc, char **argv)
{
    qputenv("OMANEON_SMBUS", "0");
    QTemporaryDir theme;
    qputenv("OMANEON_THEME_DIR", theme.path().toUtf8());
    QTemporaryDir config;
    qputenv("OMANEON_CONFIG_DIR", config.path().toUtf8());
    QQuickStyle::setStyle("Material");
    QGuiApplication app(argc, argv);
    const QString testClass = argc >= 3 && QString::fromLocal8Bit(argv[1]) == "--class"
        ? QString::fromLocal8Bit(argv[2]) : QString();
    if (!testClass.isEmpty()) {
        for (int i = 1; i + 2 < argc; ++i) {
            argv[i] = argv[i + 2];
        }
        argc -= 2;
        argv[argc] = nullptr;
    }
    OmaneonTests tests;
    const QMap<QString, std::function<int(int, char **)>> suites{
        {"OmaneonTests", [&](int count, char **args) { return QTest::qExec(&tests, count, args); }},
        {"PluginTests", runPluginTests}, {"DeviceTests", runDeviceTests},
        {"HidrawTests", runHidrawTests}, {"SmbusTests", runSmbusTests},
        {"LogitechTests", runLogitechTests}, {"NollieTests", runNollieTests}, {"MsiTests", runMsiTests}, {"AulaTests", runAulaTests}, {"AsusTests", runAsusTests},
        {"LogitechG733Tests", runLogitechG733Tests},
        {"AudioTests", runAudioTests}, {"ScreenTests", runScreenTests}, {"EffectTests", runEffectTests},
        {"EffectFileTests", runEffectFileTests},
        {"EffectWindowTests", runEffectWindowTests},
        {"ProfileTests", runProfileTests}, {"ShapeTests", runShapeTests}, {"OrderTests", runOrderTests},
        {"HiddenTests", runHiddenTests}, {"GroupTests", runGroupTests},
        {"ArrangeTests", runArrangeTests}, {"CopySizeTests", runCopySizeTests},
        {"InstallationTests", runInstallationTests}, {"ProductTests", runProductTests}
    };
    if (!testClass.isEmpty()) {
        if (!suites.contains(testClass)) {
            qCritical().noquote() << QObject::tr("Unknown test class: %1").arg(testClass);
            return 1;
        }
        return suites.value(testClass)(argc, argv);
    }
    int result = QTest::qExec(&tests, argc, argv);
    result |= runPluginTests(argc, argv);
    result |= runDeviceTests(argc, argv);
    result |= runHidrawTests(argc, argv);
    result |= runSmbusTests(argc, argv);
    result |= runNollieTests(argc, argv);
    result |= runMsiTests(argc, argv);
    result |= runLogitechTests(argc, argv);
    result |= runAulaTests(argc, argv);
    result |= runAsusTests(argc, argv);
    result |= runLogitechG733Tests(argc, argv);
    result |= runEffectTests(argc, argv);
    result |= runEffectFileTests(argc, argv);
    result |= runEffectWindowTests(argc, argv);
    result |= runAudioTests(argc, argv);
    result |= runScreenTests(argc, argv);
    result |= runInstallationTests(argc, argv);
    result |= runProfileTests(argc, argv);
    result |= runShapeTests(argc, argv);
    result |= runOrderTests(argc, argv);
    result |= runHiddenTests(argc, argv);
    result |= runGroupTests(argc, argv);
    result |= runArrangeTests(argc, argv);
    result |= runCopySizeTests(argc, argv);
    return result | runProductTests(argc, argv);
}
#include "omaneon_tests.moc"
