#include "cli.h"
#include "conflictdetector.h"
#include "daemon.h"
#include "daemonclient.h"
#include "doctor.h"
#include "virtualenumerator.h"
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QtTest>
#include <QXmlStreamReader>

class FakeSleep final : public SleepNotifier
{
public:
    bool held = false;
    int acquisitions = 0;
    std::function<void()> onRelease;
    void inhibit() override
    {
        held = true;
        ++acquisitions;
    }
    void release() override
    {
        if (onRelease) {
            onRelease();
        }
        held = false;
    }
    void prepare(bool value) { emit preparingForSleep(value); }
};

class InstallationTests : public QObject
{
    Q_OBJECT
    static void write(const QString &path, const QByteArray &data)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(data), data.size());
    }
private slots:
    void applicationIcon()
    {
        QFile file(QFINDTESTDATA("../pkgbuild/omaneon.svg"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto data = file.readAll();
        QXmlStreamReader xml(data);
        int shapes = 0;
        bool gradient = false;
        bool root = true;
        while (!xml.atEnd()) {
            xml.readNext();
            QVERIFY(!xml.isDTD());
            if (!xml.isStartElement()) {
                continue;
            }
            if (root) {
                QCOMPARE(xml.name(), QString("svg"));
                QCOMPARE(xml.attributes().value("viewBox"), QString("0 0 64 64"));
                root = false;
            }
            const auto name = xml.name();
            QVERIFY(name != "image" && name != "foreignObject" && name != "script"
                    && name != "style" && name != "text" && name != "use");
            shapes += name == "path" || name == "circle" || name == "rect";
            gradient |= name == "linearGradient" || name == "radialGradient";
            for (const auto &attribute : xml.attributes()) {
                const auto value = attribute.value().toString();
                QVERIFY(attribute.name() != "href");
                QVERIFY(!value.contains("data:") && !value.contains("://"));
                if (value.contains("url(")) {
                    QVERIFY(value.startsWith("url(#") && value.endsWith(')'));
                }
            }
        }
        QVERIFY2(!xml.hasError(), qPrintable(xml.errorString()));
        QVERIFY(!root);
        QVERIFY(shapes > 1);
        QVERIFY(gradient);
    }

    void parsing()
    {
        QCOMPARE(Cli::parse({"doctor"}).command, Cli::Command::Doctor);
        QVERIFY(Cli::parse({"doctor", "--json"}).json);
        QCOMPARE(Cli::parse({"doctor", "extra"}).command, Cli::Command::Error);
        QCOMPARE(Cli::parse({"doctor", "--json", "--json"}).command, Cli::Command::Error);
    }

    void conflicts()
    {
        QTemporaryDir proc;
        ConflictDetector detector(proc.path());
        QVERIFY(detector.conflicts().isEmpty());
        write(proc.filePath("12/comm"), "oPeNrGb\n");
        write(proc.filePath("13/comm"), "unrelated\n");
        QVERIFY(QFile::link("/opt/SignalRGB", proc.filePath("13/exe")));
        write(proc.filePath("14/comm"), "hypercolord\n");
        write(proc.filePath("notpid/comm"), "OpenRGB\n");
        detector.refresh();
        QCOMPARE(detector.conflicts().size(), 3);
        QCOMPARE(detector.conflicts()[0].toObject()["pid"].toInteger(), 12);
        QDir(proc.filePath("12")).removeRecursively();
        detector.refresh();
        QCOMPARE(detector.conflicts().size(), 2);
    }

    void suspendResume_data()
    {
        QTest::addColumn<bool>("slow");
        QTest::newRow("normal") << false;
        QTest::newRow("watchdog-bounded") << true;
    }

    void suspendResume()
    {
        QFETCH(bool, slow);
        QTemporaryDir root;
        QFile source(QFINDTESTDATA("../plugins/virtual.js"));
        QVERIFY(source.open(QIODevice::ReadOnly));
        auto script = source.readAll();
        script.replace("updateLayout();\n}", "device.write([0xfa], 1); updateLayout();\n}");
        script.replace("device.log(systemSuspending ?", "device.write([systemSuspending ? 0xfb : 0xfc], 1);\n"
                       "    device.log(systemSuspending ?");
        if (slow) {
            script.replace("Virtual strip stopped\");", "Virtual strip stopped\"); while (true) {}");
        }
        write(root.filePath("plugins/virtual.js"), script);
        VirtualEnumerator enumerator(2);
        FakeSleep sleep;
        Daemon daemon(root.filePath("daemon.sock"), &enumerator, {root.filePath("plugins")});
        int frames = 0;
        daemon.setFrameSource([&](const QJsonObject &) {
            ++frames;
            return QList<QRgb>(4, qRgb(1, 2, 3));
        });
        daemon.setSleepNotifier(&sleep);
        daemon.setResumePolicy(30, {});
        write(root.filePath("proc/321/comm"), "OpenRGB\n");
        daemon.setConflictProcRoot(root.filePath("proc"));
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QTRY_VERIFY(frames > 3);
        QLocalSocket socket;
        socket.connectToServer(root.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        socket.write("{\"id\":1,\"method\":\"status\"}\n");
        QTRY_VERIFY(socket.canReadLine());
        const auto status = QJsonDocument::fromJson(socket.readLine()).object()["result"].toObject();
        QCOMPARE(status["conflicts"].toArray().first().toObject()["name"].toString(), QString("OpenRGB"));
        sleep.onRelease = [&] {
            for (int i = 0; i < 2; ++i) {
                const auto packets = enumerator.packets(QString("virtual:%1").arg(i));
                QVERIFY(std::any_of(packets.begin(), packets.end(), [](const auto &packet) {
                    return packet.bytes == QByteArray(1, char(0xfb));
                }));
            }
        };
        QElapsedTimer elapsed;
        elapsed.start();
        sleep.prepare(true);
        QTRY_VERIFY_WITH_TIMEOUT(!sleep.held, 3500);
        QVERIFY(elapsed.elapsed() < 3200);
        const int stopped = frames;
        QTest::qWait(100);
        QCOMPARE(frames, stopped);
        sleep.prepare(false);
        QCOMPARE(sleep.acquisitions, 2);
        QTRY_VERIFY(frames > stopped + 3);
        for (int i = 0; i < 2; ++i) {
            int initializations = 0;
            for (const auto &packet : enumerator.packets(QString("virtual:%1").arg(i))) {
                initializations += packet.bytes == QByteArray(1, char(0xfa));
            }
            QCOMPARE(initializations, 2);
        }
    }

    void doctor()
    {
        QTemporaryDir root;
        DoctorPaths paths;
        paths.sys = root.filePath("sys");
        paths.dev = root.filePath("dev");
        paths.proc = root.filePath("proc");
        paths.config = root.filePath("config");
        QDir().mkpath(paths.config);
        auto checks = Doctor::check(paths);
        QCOMPARE(Doctor::exitCode(checks), 1);
        QCOMPARE(checks.first().toObject()["level"].toString(), QString("problem"));
        paths.plugins = {QFINDTESTDATA("../plugins")};
        paths.effects = {":/effects"};
        paths.graphical = true;
        QDir().mkpath(paths.sys + "/class/i2c-dev");
        write(paths.proc + "/123/comm", "SignalRgb\n");
        checks = Doctor::check(paths, {{"version", Cli::Version}, {"renderBackend", "opengl"}});
        QCOMPARE(checks.first().toObject()["level"].toString(), QString("ok"));
        bool conflict = false;
        for (const auto &value : checks) {
            const auto row = value.toObject();
            conflict |= row["name"] == "Conflicts" && row["level"] == "problem";
        }
        QVERIFY(conflict);
        QCOMPARE(Doctor::exitCode({QJsonObject{{"level", "ok"}}}), 0);
        QCOMPARE(Doctor::exitCode({QJsonObject{{"level", "warning"}}}), 1);
    }


    void doctorOutcomes()
    {
        QTemporaryDir root;
        DoctorPaths paths;
        paths.sys = root.filePath("sys");
        paths.dev = root.filePath("dev");
        paths.proc = root.filePath("proc");
        paths.config = root.filePath("config");
        paths.plugins = {root.filePath("plugins")};
        paths.effects = {":/effects"};
        paths.graphical = true;
        QDir().mkpath(paths.config);
        QDir().mkpath(paths.sys + "/class/i2c-dev");
        QDir().mkpath(paths.sys + "/bus/i2c/devices");
        QDir().mkpath(paths.sys + "/class/hidraw/hidraw0");
        const QString pci = paths.sys + "/devices/0000:01:00.0";
        for (const auto &field : {"vendor", "device", "subsystem_vendor", "subsystem_device"}) {
            write(pci + '/' + field, "0x1234");
        }
        write(pci + "/class", "0x030000");
        write(pci + "/i2c-4/name", "Test GPU");
        QVERIFY(QFile::link(pci + "/i2c-4", paths.sys + "/bus/i2c/devices/i2c-4"));
        const QString usb = paths.sys + "/devices/usb1/1-2/1-2:1.0";
        const QString hid = usb + "/0003:16D2:1F01.0";
        write(usb + "/bInterfaceNumber", "00");
        write(hid + "/uevent", "HID_ID=0003:000016D2:00001F01\nHID_NAME=Test\n");
        write(hid + "/report_descriptor", QByteArray::fromHex("06abff0902a101c0"));
        QVERIFY(QFile::link(hid, paths.sys + "/class/hidraw/hidraw0/device"));
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/nollie8.js"),
                            root.filePath("nollie.js")));
        QDir().mkpath(paths.plugins.first());
        QVERIFY(QFile::rename(root.filePath("nollie.js"), paths.plugins.first() + "/nollie.js"));
        const QJsonObject status{{"version", Cli::Version}, {"renderBackend", "opengl"}};
        const auto level = [](const QJsonArray &rows, const QString &name) {
            for (const auto &value : rows) {
                if (value.toObject()["name"] == name) {
                    return value.toObject()["level"].toString();
                }
            }
            return QString();
        };
        auto checks = Doctor::check(paths, status);
        QCOMPARE(level(checks, "nollie.js"), QString("problem"));
        QCOMPARE(level(checks, "Test GPU"), QString("problem"));
        write(paths.dev + "/hidraw0", "");
        write(paths.dev + "/i2c-4", "");
        qunsetenv("OMANEON_SMBUS");
        checks = Doctor::check(paths, status);
        QCOMPARE(level(checks, "nollie.js"), QString("ok"));
        QCOMPARE(level(checks, "Test GPU"), QString("ok"));
        QCOMPARE(Doctor::exitCode(checks), 0);
        write(paths.config + "/config.json", "{\"smbus\":false}");
        QCOMPARE(level(Doctor::check(paths, status), "SMBus configuration"), QString("warning"));
        qputenv("OMANEON_SMBUS", "0");
        QCOMPARE(level(Doctor::check(paths, {{"version", "old"}}), "Version"), QString("warning"));
        write(root.filePath("effects/bad.qml"), "invalid qml");
        paths.effects = {root.filePath("effects")};
        write(paths.plugins.first() + "/bad.js", "invalid javascript");
        paths.graphical = false;
        checks = Doctor::check(paths);
        QCOMPARE(level(checks, "bad"), QString("problem"));
        QCOMPARE(level(checks, "bad.js"), QString("problem"));
        QCOMPARE(level(checks, "Graphical session"), QString("warning"));
        QVERIFY(QFile::setPermissions(paths.config, QFile::ReadOwner | QFile::ExeOwner));
        QCOMPARE(level(Doctor::check(paths), "Config directory"), QString("problem"));
        QVERIFY(QFile::setPermissions(paths.config, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    }

    void startAction()
    {
        DaemonClient client("/nonexistent/omaneon.sock");
        client.setStartCommand("/bin/sh", {"-c", "echo injected-failure >&2; exit 7"});
        client.startDaemon();
        QTRY_VERIFY(client.error().contains("injected-failure"));
        DaemonClient success("/nonexistent/omaneon.sock");
        success.setStartCommand("/bin/true", {});
        QSignalSpy failed(&success, &DaemonClient::connectionFailed);
        success.startDaemon();
        QTRY_VERIFY(!failed.isEmpty());
        client.setStartCommand("/nonexistent/command", {});
        client.startDaemon();
        QTRY_VERIFY(client.error().contains("Cannot start daemon"));
    }
};

int runInstallationTests(int argc, char **argv)
{
    InstallationTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "installation_tests.moc"
