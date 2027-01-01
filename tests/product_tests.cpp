#include "cli.h"
#include "pluginhost.h"
#include "daemon.h"
#include "daemonclient.h"
#include "settings.h"
#include "layouteditor.h"
#include "sampler.h"
#include "samplingreference.h"
#include <random>
#include <cmath>
#include "theme.h"
#include "translator.h"
#include "virtualenumerator.h"
#include <QAccessible>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QPainter>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QStyleHints>
#include <QtTest>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
QJsonObject call(QLocalSocket &socket, const QString &method, const QJsonObject &params = {})
{
    socket.write(QJsonDocument(QJsonObject{{"id", 1}, {"method", method}, {"params", params}})
                     .toJson(QJsonDocument::Compact) + '\n');
    QElapsedTimer timer;
    timer.start();
    while (!socket.canReadLine() && timer.elapsed() < 3000) {
        QTest::qWait(1);
    }
    return QJsonDocument::fromJson(socket.readLine()).object();
}

QJsonValue parameter(const QJsonObject &state, const QString &name)
{
    for (const auto &value : state.value("parameters").toArray()) {
        const auto spec = value.toObject();
        if (spec.value("property") == name) {
            return spec.value("value");
        }
    }
    return {};
}

void write(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}
}

class ProductTests : public QObject
{
    Q_OBJECT
    QTemporaryDir m_config;
    QByteArray m_previousConfig;
private slots:
    void init()
    {
        m_previousConfig = qgetenv("OMANEON_CONFIG_DIR");
        qputenv("OMANEON_CONFIG_DIR", m_config.filePath(QUuid::createUuid().toString()).toUtf8());
    }

    void cleanup()
    {
        qputenv("OMANEON_CONFIG_DIR", m_previousConfig);
    }

    void paletteFormats()
    {
        QTemporaryDir directory;
        const auto path = directory.filePath("colors.toml");
        write(path, "");
        const auto defaults = Theme::readPalette(path);
        QCOMPARE(defaults.value("orange").toString(), QString("#ffaa55"));
        QByteArray numbered;
        for (int i = 0; i < 16; ++i) {
            numbered += "color" + QByteArray::number(i) + " = \"#"
                + QByteArray::number(i * 0x101010, 16).rightJustified(6, '0') + "\"\n";
        }
        write(path, numbered);
        const auto ansi = Theme::readPalette(path);
        QCOMPARE(ansi.value("red").toString(), QString("#101010"));
        QCOMPARE(ansi.value("green").toString(), QString("#202020"));
        QCOMPARE(ansi.value("yellow").toString(), QString("#303030"));
        QCOMPARE(ansi.value("blue").toString(), QString("#404040"));
        QCOMPARE(ansi.value("magenta").toString(), QString("#505050"));
        QCOMPARE(ansi.value("cyan").toString(), QString("#606060"));
        QCOMPARE(ansi.value("orange").toString(), QString("#202020"));
        QCOMPARE(ansi.value("accent"), ansi.value("blue"));
        QCOMPARE(ansi.value("background").toString(), QString("#000000"));
        QCOMPARE(ansi.value("foreground").toString(), QString("#707070"));
        const QByteArray named = "accent = '#abcdef'\nbackground = '#123456'\n"
            "foreground = '#fedcba'\nred = '#100000'\nyellow = '#300000'\n"
            "orange = '#aa5500'\ngreen = '#003300'\ncyan = '#003333'\n"
            "blue = '#000033'\nmagenta = '#330033'\nbright_red = '#ff0000'\n";
        write(path, named);
        const auto native = Theme::readPalette(path);
        QCOMPARE(native.value("orange").toString(), QString("#aa5500"));
        QCOMPARE(native.value("red").toString(), QString("#100000"));
        write(path, numbered + named);
        QCOMPARE(Theme::readPalette(path), native);
        write(path, numbered + "background = '#112233'\nforeground = '#ddeeff'\naccent = '#abcdef'\n");
        const auto explicitAnsi = Theme::readPalette(path);
        QCOMPARE(explicitAnsi.value("accent").toString(), QString("#abcdef"));
        QCOMPARE(explicitAnsi.value("background").toString(), QString("#112233"));
        QCOMPARE(explicitAnsi.value("foreground").toString(), QString("#ddeeff"));
    }

    void layoutLimits_data()
    {
        QTest::addColumn<int>("count");
        QTest::addColumn<int>("nameBytes");
        QTest::addColumn<bool>("accepted");
        QTest::newRow("maximum") << 8192 << 64 << true;
        QTest::newRow("too many LEDs") << 8193 << 64 << false;
        QTest::newRow("name too long") << 1 << 65 << false;
        QTest::newRow("multibyte name too long") << 1 << 66 << false;
    }

    void layoutLimits()
    {
        QFETCH(int, count);
        QFETCH(int, nameBytes);
        QFETCH(bool, accepted);
        QTemporaryDir directory;
        const auto name = nameBytes == 66 ? QString(33, QChar(0x00e9)) : QString(nameBytes, 'x');
        write(directory.filePath("layout.js"), QString(
            "export function Name() { return 'Layout'; }\n"
            "export function Type() { return 'virtual'; }\n"
            "export function Size() { return [%1,1]; }\n"
            "export function LedNames() { return Array(%1).fill('%2'); }\n"
            "export function LedPositions() { return Array.from({length:%1}, (_,i) => [i,0]); }\n"
            "export function Initialize() {}\nexport function Render() {}\n"
            "export function Shutdown() {}\n")
            .arg(count).arg(name).toUtf8());
        PluginHost host;
        const bool loaded = host.load(directory.filePath("layout.js"));
        QVERIFY2(loaded == accepted, qPrintable(host.error()));
        if (!accepted) {
            QVERIFY(host.error().contains(count > 8192 ? "8192" : "64 UTF-8 bytes"));
        }
    }

    void maximumDeviceReplies()
    {
        QTemporaryDir runtime("/tmp/oml.XXXXXX");
        QTemporaryDir plugins;
        write(plugins.filePath("large.js"),
            "export function Name() { return 'Large'; }\n"
            "export function Type() { return 'virtual'; }\n"
            "export function Size() { return [8192, 1]; }\n"
            "export function LedNames() { return Array(8192).fill('\\u0001'.repeat(64)); }\n"
            "export function LedPositions() { return Array.from({length:8192}, (_,i) => [i,0]); }\n"
            "export function Initialize() {}\nexport function Render() {}\n"
            "export function Shutdown() {}\n");
        VirtualEnumerator enumerator(64);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        daemon.setFrameSource([](const QJsonObject &) { return QList<QRgb>(); });
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        DaemonClient client(runtime.filePath("daemon.sock"));
        client.connectToDaemon();
        QTRY_VERIFY(client.connected());
        auto list = [&] {
            QJsonArray result;
            bool done = false;
            client.requestValue("devices.list", {}, [&](const QJsonValue &value, const QString &failure) {
                error = failure;
                result = value.toArray();
                done = true;
            });
            QElapsedTimer timer;
            timer.start();
            while (!done && timer.elapsed() < 10000) {
                QTest::qWait(1);
            }
            return result;
        };
        QJsonArray summaries;
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            summaries = list();
            return summaries.size() == 64 && std::all_of(summaries.begin(), summaries.end(),
                [](const QJsonValue &v) { return v.toObject().value("ledCount").toInt() == 8192; });
        })(), 30000);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        for (const auto &summary : summaries) {
            QVERIFY(!summary.toObject().contains("leds"));
        }
        bool done = false;
        QJsonObject device;
        client.request("devices.get", {{"id", "virtual:0"}},
            [&](const QJsonObject &value, const QString &failure) {
                device = value;
                error = failure;
                done = true;
            });
        QTRY_VERIFY_WITH_TIMEOUT(done, 10000);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(device.value("leds").toArray().size(), 8192);
        QCOMPARE(device.value("ledCount").toInt(), 8192);
        QVERIFY(QJsonDocument(device).toJson(QJsonDocument::Compact).size() > 1024 * 1024);
    }

    void interruptedRestore_data()
    {
        QTest::addColumn<QString>("outcome");
        QTest::newRow("unplug") << QString("unplug");
        QTest::newRow("shutdown") << QString("shutdown");
        QTest::newRow("invalid") << QString("invalid");
    }

    void interruptedRestore()
    {
        QFETCH(QString, outcome);
        QTemporaryDir runtime("/tmp/omr.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        const QJsonObject saved{{"ledCount", outcome == "invalid" ? 100 : 7}, {"enabled", false}};
        {
            Settings settings;
            settings.setState({{"version", 1}, {"activeEffect", "solid"},
                {"effects", QJsonObject{}}, {"devices", QJsonObject{{"virtual:0", saved}}}});
        }
        VirtualEnumerator enumerator(1);
        auto daemon = std::make_unique<Daemon>(runtime.filePath("daemon.sock"), &enumerator,
                                                QStringList{plugins.path()});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        auto *manager = daemon->m_devices.get();
        // The restore slot was connected first: interrupt synchronously after it queues values,
        // before queued worker acknowledgments can be delivered to the manager.
        bool interrupted = false;
        connect(manager, &DeviceManager::changed, this, [&] {
            if (interrupted || manager->devices().isEmpty()
                || manager->devices().first().toObject().value("state") != "running") {
                return;
            }
            interrupted = true;
            if (outcome == "unplug") {
                enumerator.removeEndpoint("virtual:0");
            } else if (outcome == "shutdown") {
                manager->shutdown();
            }
        });
        QTRY_VERIFY(interrupted);
        QTest::qWait(100);
        daemon.reset();
        Settings restored;
        const auto values = restored.state().value("devices").toObject().value("virtual:0").toObject();
        if (outcome == "invalid") {
            QVERIFY(!values.contains("ledCount"));
            QCOMPARE(values.value("enabled"), QJsonValue(false));
        } else {
            QCOMPARE(values, saved);
        }
    }

    void rejectedSolidStartup_data()
    {
        QTest::addColumn<QString>("saved");
        QTest::addColumn<bool>("syntaxError");
        QTest::newRow("healthy saved gradient") << QString("gradient") << true;
        QTest::newRow("rejected override") << QString("solid") << true;
        QTest::newRow("missing saved effect") << QString("missing") << true;
        QTest::newRow("validation rejection") << QString("solid") << false;
    }

    void rejectedSolidStartup()
    {
        QFETCH(QString, saved);
        QFETCH(bool, syntaxError);
        QTemporaryDir runtime("/tmp/ome.XXXXXX");
        QTemporaryDir effects;
        const auto previous = qgetenv("OMANEON_EFFECT_PATH");
        struct RestorePath {
            QByteArray value;
            ~RestorePath() { qputenv("OMANEON_EFFECT_PATH", value); }
        } restore{previous};
        write(effects.filePath("solid.qml"), syntaxError
            ? "import QtQuick\nItem { broken syntax }"
            : "import QtQuick\nItem { readonly property string name: 'Bad'; "
              "readonly property var parameters: [{property:'missing',type:'number',default:1}] }");
        qputenv("OMANEON_EFFECT_PATH", effects.path().toUtf8());
        {
            Settings settings;
            settings.setState({{"version", 1}, {"activeEffect", saved},
                {"effects", QJsonObject{}}, {"devices", QJsonObject{}}});
        }
        VirtualEnumerator enumerator;
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QCOMPARE(call(socket, "effect.get").value("result").toObject().value("id").toString(),
                 saved == "gradient" ? saved : QString("solid"));
        int healthy = 0;
        int rejected = 0;
        for (const auto &entry : call(socket, "effects.list").value("result").toArray()) {
            const auto effect = entry.toObject();
            if (effect.value("id") == "solid") {
                if (effect.value("error").toString().isEmpty()) {
                    ++healthy;
                } else {
                    ++rejected;
                }
            }
        }
        QCOMPARE(healthy, 1);
        QCOMPARE(rejected, 1);
        QVERIFY(call(socket, "ping").contains("result"));
    }

    void outputMath()
    {
        OutputCorrection correction;
        correction.configure({{"gamma", 1}, {"saturation", 1}, {"brightness", 1}});
        for (int i = 0; i < 256; ++i) {
            QCOMPARE(correction.apply(qRgb(i, 255 - i, i / 2)), qRgb(i, 255 - i, i / 2));
        }
        for (int step = 0; step <= 200; ++step) {
            correction.configure({{"gamma", 1 + step / 100.0}});
            QCOMPARE(correction.apply(qRgb(0, 255, 0)), qRgb(0, 255, 0));
            int previous = -1;
            for (int i = 0; i < 256; ++i) {
                const int value = qRed(correction.apply(qRgb(i, i, i)));
                QVERIFY(value >= previous);
                previous = value;
            }
        }
        correction.configure({{"gamma", 2.2}});
        const auto pastel = correction.apply(qRgb(122, 162, 247));
        QVERIFY(qAbs(qRed(pastel) - 50) <= 1);
        QVERIFY(qAbs(qGreen(pastel) - 94) <= 1);
        QVERIFY(qAbs(qBlue(pastel) - 238) <= 1);
        correction.configure({{"gamma", 1}, {"saturation", 0}});
        QCOMPARE(correction.apply(qRgb(255, 0, 0)), qRgb(54, 54, 54));
        QCOMPARE(correction.apply(qRgb(0, 255, 0)), qRgb(182, 182, 182));
        QCOMPARE(correction.apply(qRgb(0, 0, 255)), qRgb(18, 18, 18));
        correction.configure({{"gamma", 1}, {"saturation", 2}});
        const auto saturated = correction.apply(qRgb(80, 120, 160));
        QVERIFY(qRed(saturated) < qGreen(saturated));
        QVERIFY(qGreen(saturated) < qBlue(saturated));
        QVERIFY(qBlue(saturated) - qRed(saturated) > 80);
        QCOMPARE(correction.apply(qRgb(0, 128, 255)), qRgb(0, 146, 255));
        correction.configure({{"gamma", 1}, {"brightness", .5}});
        QCOMPARE(correction.apply(qRgb(100, 200, 0)), qRgb(50, 100, 0));
        correction.configure({{"brightness", 0}});
        QCOMPARE(correction.apply(qRgb(255, 128, 99)), qRgb(0, 0, 0));
        correction.configure({{"gamma", 2}, {"saturation", 0}, {"brightness", .5}});
        // Gray rounds to 54, gamma rounds to 11, final half intensity rounds to 6.
        QCOMPARE(correction.apply(qRgb(255, 0, 0)), qRgb(6, 6, 6));
    }

    void whiteBalanceMath()
    {
        OutputCorrection correction;
        for (int i = 0; i < 256; ++i) {
            correction.configure({{"gamma", 1}, {"red", 1}, {"green", 1}, {"blue", 1}});
            QCOMPARE(correction.apply(qRgb(i, 255 - i, i)), qRgb(i, 255 - i, i));
            correction.configure({{"gamma", 1}, {"brightness", .5},
                                  {"red", .5}, {"green", .25}, {"blue", 0}});
            QCOMPARE(correction.apply(qRgb(i, i, i)),
                     qRgb(qRound(qRound(i * .5) * .5), qRound(qRound(i * .5) * .25), 0));
        }
        correction.configure({{"gamma", 2}, {"saturation", 0}, {"brightness", .5},
                              {"red", .5}, {"green", .25}, {"blue", 1}});
        // Saturation: 54; gamma: 11; brightness: 6; gains: 3, 2, 6.
        QCOMPARE(correction.apply(qRgb(255, 0, 0)), qRgb(3, 2, 6));
        correction.configure({{"gamma", 1}, {"brightness", .5},
                              {"red", .5}, {"green", .5}, {"blue", .5}});
        QCOMPARE(correction.apply(qRgb(1, 3, 5)), qRgb(1, 1, 2));
        correction.configure({{"gamma", 1}});
        QCOMPARE(correction.apply(qRgb(1, 3, 5)), qRgb(1, 3, 5));
    }

    void whiteBalanceValidation_data()
    {
        QTest::addColumn<QString>("key");
        QTest::addColumn<QJsonValue>("value");
        for (const auto &key : {"red", "green", "blue"}) {
            const QList<QJsonValue> invalid{-0.01, 1.01, "0.5", true, QJsonValue::Null};
            for (int i = 0; i < invalid.size(); ++i) {
                QTest::newRow(qPrintable(QString("%1-%2").arg(key).arg(i))) << QString(key) << invalid[i];
            }
        }
    }

    void whiteBalanceValidation()
    {
        QFETCH(QString, key);
        QFETCH(QJsonValue, value);
        QTemporaryDir runtime("/tmp/omw.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(1);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QTRY_COMPARE(call(socket, "devices.list")["result"].toArray().size(), 1);
        const QJsonValue before = call(socket, "output.get")["result"];
        QCOMPARE(call(socket, "output.set", {{key, value}})["error"].toObject()["code"],
                 QJsonValue("invalid_params"));
        QCOMPARE(call(socket, "output.get")["result"], before);
        if (!value.isNull()) {
            QCOMPARE(call(socket, "output.set", {{"device", "virtual:0"}, {key, value}})
                         ["error"].toObject()["code"], QJsonValue("invalid_params"));
            QCOMPARE(call(socket, "output.get")["result"], before);
        }
    }

    void outputCli()
    {
        QCOMPARE(Cli::parse({"output"}).command, Cli::Command::Output);
        auto options = Cli::parse({"output", "--device", "virtual:0", "gamma=inherit", "--json"});
        QCOMPARE(options.command, Cli::Command::Output);
        QVERIFY(options.json);
        QCOMPARE(options.device, QString("virtual:0"));
        QJsonObject values;
        QString error;
        QVERIFY(Cli::outputValues(options, &values, &error));
        QVERIFY(values.value("gamma").isNull());
        QCOMPARE(Cli::parse({"output", "gamma=2.2", "saturation=1.2", "brightness=0.8"}).command,
                 Cli::Command::Output);
        options = Cli::parse({"output", "--device", "virtual:0", "red=inherit", "green=0.5", "blue=0"});
        QCOMPARE(options.command, Cli::Command::Output);
        values = {};
        QVERIFY(Cli::outputValues(options, &values, &error));
        QCOMPARE(values, (QJsonObject{{"red", QJsonValue::Null}, {"green", .5}, {"blue", 0}}));
        QCOMPARE(Cli::parse({"output", "red=1", "green=0.5", "blue=0"}).command, Cli::Command::Output);
        auto output = OutputCorrection::defaults();
        output.insert("devices", QJsonObject{{"virtual:0", QJsonObject{{"red", .5}}}});
        QCOMPARE(Cli::humanOutput(output), QString(
            "DEVICE\tBRIGHTNESS\tGAMMA\tSATURATION\tRED\tGREEN\tBLUE\n"
            "Global\t1.00\t2.20\t1.00\t1.00\t1.00\t1.00\n"
            "virtual:0\t-\t-\t-\t0.50\t-\t-\n"));
        for (const auto &args : QList<QStringList>{{"red=-0.1"}, {"green=1.1"}, {"blue=no"},
                 {"red=inherit"}, {"--device"}, {"--device", "--json"},
                 {"gamma=inherit"}, {"gamma=nan"}, {"gamma=0.9"}, {"gamma=3.1"},
                 {"saturation=-1"}, {"saturation=2.1"}, {"brightness=1.1"},
                 {"brightness=-0.1"}, {"other=1"}, {"gamma=2=3"}, {"--device", "x", "--device", "y"}}) {
            QCOMPARE(Cli::parse(QStringList{"output"} + args).command, Cli::Command::Error);
        }
    }

    void outputCliProcess()
    {
        QTemporaryDir runtime(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/cli.XXXXXX");
        QVERIFY(runtime.isValid());
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(1);
        Daemon daemon(runtime.filePath("omaneon/daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QTRY_COMPARE(call(socket, "devices.list")["result"].toArray().size(), 1);
        QProcess process;
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("XDG_RUNTIME_DIR", runtime.path());
        process.setProcessEnvironment(environment);
        const auto binary = QFINDTESTDATA("../build/omaneon");
        const QString expected =
            "DEVICE\tBRIGHTNESS\tGAMMA\tSATURATION\tRED\tGREEN\tBLUE\n"
            "Global\t1.00\t2.20\t1.00\t1.00\t1.00\t1.00\n"
            "virtual:0\t-\t-\t-\t0.50\t-\t-\n";
        process.start(binary, {"output", "--device", "virtual:0", "red=0.5"});
        QTRY_COMPARE(process.state(), QProcess::NotRunning);
        QCOMPARE(process.exitCode(), 0);
        QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()), expected);
        process.start(binary, {"output"});
        QTRY_COMPARE(process.state(), QProcess::NotRunning);
        QCOMPARE(process.exitCode(), 0);
        QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()), expected);
        process.start(binary, {"output", "--json"});
        QTRY_COMPARE(process.state(), QProcess::NotRunning);
        QCOMPARE(process.exitCode(), 0);
        QCOMPARE(QJsonDocument::fromJson(process.readAllStandardOutput()).object(),
                 call(socket, "output.get")["result"].toObject());
    }

    void outputRoundTrip()
    {
        QTemporaryDir runtime("/tmp/omo.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        QJsonObject saved;
        {
            VirtualEnumerator enumerator(2);
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
            daemon.setFrameSource([](const QJsonObject &device) {
                return QList<QRgb>(device.value("leds").toArray().size(), qRgb(122, 162, 247));
            });
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QTRY_COMPARE(call(socket, "devices.list")["result"].toArray().size(), 2);
            auto defaults = OutputCorrection::defaults();
            defaults.insert("devices", QJsonObject{});
            QCOMPARE(call(socket, "output.get")["result"].toObject(), defaults);
            QVERIFY(!call(socket, "output.set", {{"gamma", 1.0}}).contains("error"));
            QVERIFY(!call(socket, "output.set", {{"device", "virtual:1"}, {"gamma", 2.2}})
                         .contains("error"));
            QByteArray raw(1, char(0xa5));
            QByteArray corrected(1, char(0xa5));
            for (int i = 0; i < 4; ++i) {
                raw.append(QByteArray::fromHex("7aa2f7"));
                corrected.append(QByteArray::fromHex("325eee"));
            }
            QTRY_VERIFY(!enumerator.packets("virtual:0").isEmpty()
                && enumerator.packets("virtual:0").last().bytes == raw);
            QTRY_VERIFY(!enumerator.packets("virtual:1").isEmpty()
                && enumerator.packets("virtual:1").last().bytes == corrected);
            QVERIFY(!call(socket, "output.set", {{"red", .5}, {"green", .5}, {"blue", .5}})
                         .contains("error"));
            QVERIFY(!call(socket, "output.set", {{"device", "virtual:1"}, {"red", 1}, {"green", 0},
                                                 {"blue", .25}}).contains("error"));
            QByteArray balanced0(1, char(0xa5));
            QByteArray balanced1(1, char(0xa5));
            for (int i = 0; i < 4; ++i) {
                balanced0.append(QByteArray::fromHex("3d517c"));
                balanced1.append(QByteArray::fromHex("32003c"));
            }
            QTRY_COMPARE(enumerator.packets("virtual:0").last().bytes, balanced0);
            QTRY_COMPARE(enumerator.packets("virtual:1").last().bytes, balanced1);
            const QJsonValue before = call(socket, "output.get").value("result");
            for (const auto &params : QList<QJsonObject>{ {}, {{"device", "virtual:0"}},
                     {{"device", 1}, {"gamma", 2}}, {{"device", "missing"}, {"gamma", 2}},
                     {{"gamma", QJsonValue::Null}}, {{"gamma", "2"}}, {{"gamma", true}},
                     {{"gamma", .9}}, {{"gamma", 3.1}}, {{"saturation", -.1}},
                     {{"saturation", 2.1}}, {{"brightness", -.1}}, {{"brightness", 1.1}},
                     {{"other", 1}}, {{"gamma", 2}, {"brightness", false}},
                     {{"device", "virtual:0"}, {"other", QJsonValue::Null}}}) {
                QCOMPARE(call(socket, "output.set", params)["error"].toObject()["code"],
                         QJsonValue("invalid_params"));
                QCOMPARE(call(socket, "output.get")["result"], before);
            }
            QVERIFY(!call(socket, "output.set", {{"device", "virtual:1"}, {"gamma", QJsonValue::Null},
                {"red", QJsonValue::Null}, {"green", QJsonValue::Null}, {"blue", QJsonValue::Null}})
                         .contains("error"));
            QVERIFY(call(socket, "output.get")["result"].toObject()["devices"].toObject().isEmpty());
            QTRY_COMPARE(enumerator.packets("virtual:1").last().bytes, balanced0);
            QVERIFY(!call(socket, "output.set", {{"gamma", 2}, {"saturation", 1.2}, {"brightness", .8}})
                         .contains("error"));
            QVERIFY(!call(socket, "output.set", {{"device", "virtual:0"}, {"brightness", .3},
                {"red", .8}, {"green", .7}, {"blue", .6}})
                         .contains("error"));
            saved = call(socket, "output.get")["result"].toObject();
        }
        VirtualEnumerator enumerator(2);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QCOMPARE(call(socket, "output.get")["result"].toObject(), saved);
    }

    void backendDecision()
    {
        QString error;
        int probes = 0;
        const auto yes = [&] { ++probes; return true; };
        const auto no = [&] { ++probes; return false; };
        QCOMPARE(EffectRenderer::chooseBackend({}, false, yes, &error), QString("opengl"));
        QTest::ignoreMessage(QtWarningMsg, "OpenGL unavailable; using software rendering.");
        QCOMPARE(EffectRenderer::chooseBackend({}, false, no, &error), QString("software"));
        QVERIFY(EffectRenderer::chooseBackend("opengl", false, no, &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QCOMPARE(EffectRenderer::chooseBackend("software", false, no, &error), QString("software"));
        QCOMPARE(EffectRenderer::chooseBackend({}, true, no, &error), QString("software"));
        QCOMPARE(probes, 3);
    }

    void settings()
    {
        QJsonObject final;
        {
            Settings settings;
            for (int i = 0; i < 50; ++i) {
                final = {{"version", 1}, {"activeEffect", "rainbow"},
                         {"effects", QJsonObject{{"rainbow", QJsonObject{{"speed", i}}}}},
                         {"devices", QJsonObject{}}};
                settings.setState(final);
            }
            QCOMPARE(settings.writes(), 0);
            QTest::qWait(650);
            QCOMPARE(settings.writes(), 1);
            final.insert("activeEffect", "solid");
            settings.setState(final);
        }
        Settings restored;
        QCOMPARE(restored.state(), final);
    }

    void invalidState_data()
    {
        QTest::addColumn<QByteArray>("data");
        QTest::newRow("corrupt") << QByteArray("broken JSON");
        QTest::newRow("version") << QByteArray("{\"version\":9000}");
    }

    void invalidState()
    {
        QFETCH(QByteArray, data);
        const auto path = qEnvironmentVariable("OMANEON_CONFIG_DIR");
        QVERIFY(QDir().mkpath(path));
        write(path + "/state.json", data);
        QTest::ignoreMessage(QtWarningMsg, "Invalid saved state; using defaults.");
        Settings settings;
        QVERIFY(settings.state().isEmpty());
        QVERIFY(QFile::exists(path + "/state.json.bad"));
    }

    void unwritableState()
    {
        // A regular file used as the parent fails even when tests run with elevated permissions.
        QTemporaryDir dir;
        write(dir.filePath("blocked"), "x");
        qputenv("OMANEON_CONFIG_DIR", dir.filePath("blocked/config").toUtf8());
        Settings settings;
        QTest::ignoreMessage(QtWarningMsg, "Cannot save state; changes remain in memory.");
        for (int i = 0; i < 3; ++i) {
            settings.setState({{"value", i}});
            settings.flush();
        }
        QCOMPARE(settings.state().value("value").toInt(), 2);
        QCOMPARE(settings.writes(), 0);
    }

    void cli()
    {
        QCOMPARE(Cli::parse({"effects", "--json"}).command, Cli::Command::Effects);
        const auto options = Cli::parse({"effect", "rainbow", "speed=2", "--json"});
        QCOMPARE(options.command, Cli::Command::Effect);
        QCOMPARE(options.effect, QString("rainbow"));
        QCOMPARE(options.assignments, QStringList{"speed=2"});
        QCOMPARE(Cli::parse({"effect", "speed=2"}).effect, QString());
        EffectRenderer renderer;
        QString error;
        QVERIFY(renderer.initialize(&error));
        const auto entries = renderer.discover({":/effects"});
        QJsonArray specs;
        for (const auto &value : entries) {
            if (value.toObject().value("id") == "rainbow") {
                specs = value.toObject().value("parameters").toArray();
            }
        }
        QJsonObject values;
        QVERIFY(Cli::typedValues({"speed=2", "direction=vertical"}, specs, &values, &error));
        QCOMPARE(values.value("speed"), QJsonValue(2));
        for (const auto &bad : {"speed=notanumber", "speed=inf", "speed=100", "direction=diagonal",
                                "missing=1", "speed=true"}) {
            QVERIFY(!Cli::typedValues({bad}, specs, &values, &error));
        }
        QJsonArray extra{QJsonObject{{"property", "enabled"}, {"type", "boolean"}},
                         QJsonObject{{"property", "color"}, {"type", "color"}}};
        QVERIFY(Cli::typedValues({"enabled=false", "color=#123456"}, extra, &values, &error));
        QCOMPARE(values.value("enabled"), QJsonValue(false));
        QVERIFY(!Cli::typedValues({"enabled=yes"}, extra, &values, &error));
        QVERIFY(!Cli::typedValues({"color=unknown"}, extra, &values, &error));
        for (const auto &args : QList<QStringList>{{"effects", "extra"}, {"effect", "--bogus"},
                 {"effect", "rainbow", "extra"}, {"effects", "--json", "--json"}}) {
            QCOMPARE(Cli::parse(args).command, Cli::Command::Error);
        }
    }

    void daemonRoundTrip()
    {
        QTemporaryDir runtime("/tmp/omp.XXXXXX");
        QTemporaryDir plugins;
        QTemporaryDir effects;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        write(effects.filePath("rejected.qml"), "import QtQuick\nItem { invalid syntax }");
        qputenv("OMANEON_EFFECT_PATH", effects.path().toUtf8());
        VirtualEnumerator enumerator(1);
        QString error;
        {
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            const auto entries = call(socket, "effects.list").value("result").toArray();
            QCOMPARE(entries.size(), 8);
            QVERIFY(!entries.first().toObject().value("error").toString().isEmpty());
            QTRY_COMPARE(call(socket, "devices.list").value("result").toArray().first()
                             .toObject().value("state").toString(), QString("running"));
            auto state = call(socket, "effect.set", {{"id", "rainbow"},
                {"parameters", QJsonObject{{"speed", 2}, {"brightness", 0.5}}}}).value("result").toObject();
            QCOMPARE(parameter(state, "speed"), QJsonValue(2));
            state = call(socket, "effect.set", {{"parameters", QJsonObject{{"speed", 3}}}})
                .value("result").toObject();
            QCOMPARE(parameter(state, "brightness"), QJsonValue(0.5));
            QVERIFY(!call(socket, "color.set", {{"color", "#123456"}}).contains("error"));
            QTest::qWait(80);
            const auto canvas = call(socket, "canvas.get").value("result").toObject();
            const auto image = QImage::fromData(QByteArray::fromBase64(canvas.value("data").toString()
                                                                       .toLatin1()), "PNG");
            QCOMPARE(image.size(), QSize(320, 200));
            QCOMPARE(image.pixelColor(120, 100).name(), QString("#123456"));
            QCOMPARE(canvas.value("format").toString(), QString("png"));
            const auto layout = call(socket, "layout.get").value("result").toObject();
            QCOMPARE(layout.value("virtual:0").toObject().value("width"), QJsonValue(0.5));
            state = call(socket, "effect.set", {{"id", "rainbow"}}).value("result").toObject();
            QCOMPARE(parameter(state, "speed"), QJsonValue(3));
            QCOMPARE(parameter(state, "brightness"), QJsonValue(0.5));
            QVERIFY(!call(socket, "devices.setProperty", {{"id", "virtual:0"},
                {"property", "ledCount"}, {"value", 7}}).contains("error"));
        }
        {
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            const auto state = call(socket, "effect.get").value("result").toObject();
            QCOMPARE(state.value("id").toString(), QString("rainbow"));
            QCOMPARE(parameter(state, "speed"), QJsonValue(3));
            QTRY_COMPARE(parameter(call(socket, "devices.list").value("result").toArray().first()
                                       .toObject(), "ledCount"), QJsonValue(7));
            const auto endpoint = enumerator.endpoints().first();
            enumerator.removeEndpoint("virtual:0");
            QTRY_VERIFY(call(socket, "devices.list").value("result").toArray().isEmpty());
            enumerator.addEndpoint(endpoint);
            QTRY_COMPARE(parameter(call(socket, "devices.list").value("result").toArray().first()
                                       .toObject(), "ledCount"), QJsonValue(7));
        }
        qunsetenv("OMANEON_EFFECT_PATH");
    }

    void deviceCliParsing()
    {
        const auto show = Cli::parse({"device", "virtual:0", "--json"});
        QCOMPARE(show.command, Cli::Command::Device);
        QCOMPARE(show.device, QString("virtual:0"));
        QVERIFY(show.json);
        QVERIFY(show.assignments.isEmpty());
        const auto edit = Cli::parse({"device", "--json", "virtual:", "ledCount=7", "enabled=false"});
        QCOMPARE(edit.command, Cli::Command::Device);
        QCOMPARE(edit.device, QString("virtual:"));
        QCOMPARE(edit.assignments, (QStringList{"ledCount=7", "enabled=false"}));
        for (const auto &args : QList<QStringList>{{"device"}, {"device", "--json"},
                 {"device", "ledCount=7"}, {"device", "a", "b"}, {"device", "a", "--bogus"},
                 {"device", "a", "--json", "--json"}}) {
            const auto invalid = Cli::parse(args);
            QCOMPARE(invalid.command, Cli::Command::Error);
            QVERIFY(!invalid.error.isEmpty());
        }
    }

    void deviceCliRoundTrip()
    {
        QTemporaryDir runtime("/tmp/omp.XXXXXX");
        QTemporaryDir plugins;
        QFile original(QFINDTESTDATA("../plugins/virtual.js"));
        QVERIFY(original.open(QIODevice::ReadOnly));
        auto source = original.readAll();
        source.replace("    return [\n",
            "    return [\n"
            "        {property: 'tint', label: 'Tint', type: 'color', default: '#ffffff'},\n"
            "        {property: 'mode', label: 'Mode', type: 'combobox', default: 'solid', "
            "values: ['solid', 'wave']},\n");
        write(plugins.filePath("virtual.js"), source);
        VirtualEnumerator enumerator(1);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        DaemonClient client(runtime.filePath("daemon.sock"));
        client.startMonitoring(25);
        QTRY_COMPARE(client.devices().size(), 1);
        QTRY_COMPARE(client.devices().first().toMap().value("state").toString(), QString("running"));
        QJsonObject result;
        QString failure;
        const auto run = [&](const QStringList &arguments) {
            bool done = false;
            Cli::requestDevice(&client, Cli::parse(arguments),
                [&](const QJsonObject &device, const QString &error) {
                    result = device;
                    failure = error;
                    done = true;
                });
            QTRY_VERIFY(done);
        };
        run({"device", "virtual:"});
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QCOMPARE(result.value("id").toString(), QString("virtual:0"));
        QCOMPARE(parameter(result, "ledCount"), QJsonValue(4));
        const auto text = Cli::humanDevice(result);
        QVERIFY(text.contains("Omaneon Virtual Strip"));
        QVERIFY(text.contains("running"));
        QVERIFY(text.contains("ledCount = 4 [1, 16] (step 1)"));
        QVERIFY(text.contains("mode = solid [solid, wave]"));
        run({"device", "virtual:0", "ledCount=7", "enabled=false", "tint=#aAbBcC", "mode=wave"});
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QCOMPARE(parameter(result, "ledCount"), QJsonValue(7));
        QCOMPARE(parameter(result, "enabled"), QJsonValue(false));
        QCOMPARE(parameter(result, "tint"), QJsonValue("#aAbBcC"));
        QCOMPARE(parameter(result, "mode"), QJsonValue("wave"));
        for (const auto &bad : {"ledCount=0", "ledCount=33", "ledCount=1.5", "ledCount=nan",
                                "ledCount=true", "enabled=yes", "mode=unknown", "tint=accent",
                                "tint=invalid", "unknown=1", "=1"}) {
            run({"device", "virtual:0", "ledCount=9", bad});
            QVERIFY2(!failure.isEmpty(), bad);
            run({"device", "virtual:0", "--json"});
            QVERIFY(failure.isEmpty());
            // The valid assignment must not be sent if any later assignment fails validation.
            QCOMPARE(parameter(result, "ledCount"), QJsonValue(7));
        }
        run({"device", "absent"});
        QVERIFY(failure.contains("unknown or ambiguous"));
        // Use a second enumerator endpoint with a distinct ID to exercise ambiguous prefixes.
        const auto endpoints = VirtualEnumerator(2).endpoints();
        enumerator.addEndpoint(endpoints.last());
        QTRY_COMPARE(client.devices().size(), 2);
        run({"device", "virtual:"});
        QVERIFY(failure.contains("unknown or ambiguous"));
        run({"device", "virtual:0"});
        QVERIFY(failure.isEmpty());
        QCOMPARE(result.value("id").toString(), QString("virtual:0"));
        enumerator.removeEndpoint("virtual:0");
        QTRY_COMPARE(client.devices().size(), 1);
        run({"device", "virtual:0"});
        QVERIFY(!failure.isEmpty());
    }

    void layoutGeometry()
    {
        const QJsonObject device{{"size", QJsonArray{4, 2}},
            {"leds", QJsonArray{QJsonObject{{"x", 0}, {"y", 0}},
                               QJsonObject{{"x", 3}, {"y", 1}}}}};
        for (const double degrees : {0.0, 90.0, 180.0, 37.0}) {
            const Placement p{0.3, 0.3, 0.4, 0.2, degrees};
            const double a = degrees * std::acos(-1) / 180;
            const auto expected = [&](double x, double y) {
                return QPointF(0.5 + x * std::cos(a) - y * std::sin(a),
                               0.4 + x * std::sin(a) + y * std::cos(a));
            };
            const auto polygon = Layout::polygon(p);
            const QList<QPointF> corners{{-0.2, -0.1}, {0.2, -0.1}, {0.2, 0.1}, {-0.2, 0.1}};
            for (int i = 0; i < 4; ++i) {
                QVERIFY(QLineF(polygon[i], expected(corners[i].x(), corners[i].y())).length() < 1e-12);
            }
            QVERIFY(QLineF(Layout::ledPoint(device, {{"x", 0}, {"y", 0}}, p),
                           expected(-0.15, -0.05)).length() < 1e-12);
            QVERIFY(QLineF(Layout::ledPoint(device, {{"x", 3}, {"y", 1}}, p),
                           expected(0.15, 0.05)).length() < 1e-12);
            QCOMPARE(Layout::hit({{"a", p}, {"z", p}}, {0.5, 0.4}), QString("z"));
            QVERIFY(Layout::hit({{"a", p}}, {0, 0}).isEmpty());
            const auto corner = polygon[0] * 0.99 + QPointF(0.5, 0.4) * 0.01;
            QCOMPARE(Layout::hit({{"a", p}}, corner), QString("a"));
            for (const auto &edges : {QPointF(-1, -1), QPointF(0, -1), QPointF(1, -1),
                                      QPointF(1, 0), QPointF(1, 1), QPointF(0, 1),
                                      QPointF(-1, 1), QPointF(-1, 0)}) {
                const auto opposite = QPointF((1 - edges.x()) / 2, (1 - edges.y()) / 2);
                const auto resized = Layout::resize(p, edges, {0.02, 0.03}, false, false);
                QVERIFY(QLineF(Layout::map(resized, opposite), Layout::map(p, opposite)).length() < 1e-12);
                const auto locked = Layout::resize(p, edges, {0.02, 0.03}, true, true);
                QVERIFY(std::abs(locked.width / locked.height - 2) < 1e-12);
            }
        }
        const Placement p{0.2, 0.2, 0.4, 0.2, 0};
        QCOMPARE(Layout::move(p, {0.011, 0.013}, true).x, 0.2);
        QCOMPARE(Layout::move(p, {0.011, 0.013}, false).x, 0.211);
        QCOMPARE(Layout::rotate(p, 37, true).rotation, 30.0);
        QCOMPARE(Layout::rotate(p, 37, false).rotation, 37.0);
        QCOMPARE(Layout::rotate(p, -1, false).rotation, 359.0);
        QCOMPARE(Layout::rotate(p, 721, false).rotation, 1.0);
        const auto snapped = Layout::resize(p, {1, 1}, {0.012, 0.012}, false, true);
        QCOMPARE(snapped.width, 0.4);
        const auto fine = Layout::resize(p, {1, 1}, {0.012, 0.012}, false, false);
        QCOMPARE(fine.width, 0.41200000000000003);
        for (auto delta : {QPointF(-10, 0), QPointF(10, 0), QPointF(0, -10), QPointF(0, 10)}) {
            for (auto changed : {Layout::move(p, delta, false),
                                Layout::resize(p, {1, 1}, delta, false, false)}) {
                const auto center = Layout::map(changed, {0.5, 0.5});
                QVERIFY(center.x() >= 0 && center.x() <= 1);
                QVERIFY(center.y() >= 0 && center.y() <= 1);
                QVERIFY(changed.width >= 0.02 && changed.width <= 4);
                QVERIFY(changed.height >= 0.02 && changed.height <= 4);
            }
        }
        for (const double factor : {0.001, 0.5, 2.0, 100.0}) {
            const auto scaled = Layout::scale(p, factor);
            QVERIFY(QLineF(Layout::map(p, {0.5, 0.5}),
                           Layout::map(scaled, {0.5, 0.5})).length() < 1e-12);
            QVERIFY(scaled.width >= 0.02 && scaled.width <= 4);
            QVERIFY(scaled.height >= 0.02 && scaled.height <= 4);
        }
        std::mt19937 rng(739);
        std::uniform_real_distribution<double> unit(0, 1);
        QImage image(320, 200, QImage::Format_RGB32);
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                image.setPixel(x, y, qRgb(x % 256, y, (x + y) % 256));
            }
        }
        for (int i = 0; i < 500; ++i) {
            Placement random{unit(rng), unit(rng), 0.02 + unit(rng) * 3.98,
                             0.02 + unit(rng) * 3.98, unit(rng) * 360};
            random = Layout::constrained(random);
            const auto colors = Sampler::sample(image, device, random);
            int index = 0;
            for (const auto &led : device.value("leds").toArray()) {
                QCOMPARE(colors[index++], referenceSample(image, device, led.toObject(), random));
            }
        }
    }

    void layoutHistory()
    {
        QTemporaryDir runtime("/tmp/omh.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(1);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        DaemonClient client(runtime.filePath("daemon.sock"));
        client.startMonitoring(20);
        QTRY_VERIFY(client.layout().contains("virtual:0"));
        // Client history needs no window: numeric edits, reset and drag share this path.
        for (const auto &field : {QString("x"), QString("rotation"), QString("width")}) {
            const auto before = client.layout().value("virtual:0").toMap();
            auto after = before;
            after[field] = before[field].toDouble() + (field == "rotation" ? 15 : 0.025);
            client.setPlacement("virtual:0", after);
            const auto edited = client.layout().value("virtual:0");
            client.undoLayout();
            QCOMPARE(client.layout().value("virtual:0"), QVariant(before));
            client.redoLayout();
            QCOMPARE(client.layout().value("virtual:0"), edited);
        }
        const auto beforeReset = client.layout().value("virtual:0");
        client.resetPlacement("virtual:0");
        const auto reset = client.layout().value("virtual:0");
        client.undoLayout();
        QCOMPARE(client.layout().value("virtual:0"), beforeReset);
        client.redoLayout();
        QCOMPARE(client.layout().value("virtual:0"), reset);
        const auto beforeDrag = client.layout().value("virtual:0");
        client.beginLayoutDrag();
        for (int angle : {15, 30, 45}) {
            auto placement = client.layout().value("virtual:0").toMap();
            placement["rotation"] = angle;
            client.setPlacement("virtual:0", placement, false);
        }
        client.endLayoutDrag();
        client.undoLayout();
        QCOMPARE(client.layout().value("virtual:0"), beforeDrag);
        QVERIFY(client.canRedoLayout());
        auto fresh = client.layout().value("virtual:0").toMap();
        fresh["rotation"] = 60;
        client.setPlacement("virtual:0", fresh);
        QVERIFY(!client.canRedoLayout());

        const auto beforeResetAll = client.layout();
        client.resetPlacement();
        const auto resetAll = client.layout();
        client.undoLayout();
        QCOMPARE(client.layout(), beforeResetAll);
        client.redoLayout();
        QCOMPARE(client.layout(), resetAll);
        // The bound retains the most recent hundred edits.
        for (int angle = 0; angle < 105; ++angle) {
            fresh["rotation"] = angle;
            client.setPlacement("virtual:0", fresh);
        }
        int undone = 0;
        while (client.canUndoLayout()) {
            client.undoLayout();
            ++undone;
        }
        QCOMPARE(undone, 100);
    }

    void automaticWorkspace()
    {
        for (int strip : {21, 126}) {
            // Nollie 8, MSI Mystic Light, ASUS Aura, Aula F75, G502 and G733, plus
            // extreme aspect ratios and a partially filled last row.
            const QList<QSize> grids{{strip, 8}, {6, 3}, {19, 1}, {15, 6}, {2, 1}, {1, 2},
                                     {1, 1}, {1, 200}, {300, 1}, {6, 1}, {16, 9}, {3, 17}};
            QJsonArray devices, reversed;
            for (const auto &grid : grids) {
                const QJsonObject device{{"id", QString::number(devices.size())},
                                         {"size", QJsonArray{grid.width(), grid.height()}}};
                devices.append(device);
                reversed.prepend(device);
                Layout layout;
                QList<QRectF> occupied;
                for (const auto &value : devices) {
                    const auto id = value.toObject()["id"].toString();
                    const auto size = grids[id.toInt()];
                    const auto p = layout.placement(id, devices);
                    QCOMPARE(layout.placement(id, reversed), p);
                    const QRectF box(p.x, p.y, p.width, p.height);
                    QVERIFY(QRectF(0, 0, 1, 1).contains(box));
                    QVERIFY(p.width >= 0.02 && p.height >= 0.02);
                    QVERIFY(p.width <= 0.125 * size.width());
                    QVERIFY(p.width <= 0.5 && p.height <= 0.4);
                    if (p.width > 0.02 && p.height > 0.02) {
                        QCOMPARE(p.width * 320 / size.width(), p.height * 200 / size.height());
                    }
                    for (const auto &other : occupied) {
                        QVERIFY(!box.adjusted(-0.01, -0.01, 0.01, 0.01).intersects(other));
                    }
                    occupied.append(box);
                    // Saving one box leaves the others in their original slots.
                    const Placement saved{-0.2, 0.3, 0.7, 0.4, 45};
                    layout.placements.insert(id, saved);
                    QCOMPARE(layout.placement(id, reversed), saved);
                }
            }
        }
    }

    void groupGeometry()
    {
        const Layout::Target device{"a", {}}, zone{"b", "left"};
        const Layout::Items items{{device, {.1, .4, .2, .2, 30}}, {zone, {.75, .45, .1, .1, 30}}};
        const auto center = [](const Placement &p) { return Layout::map(p, {.5, .5}); };
        const auto valid = [](const Layout::Items &result) {
            for (auto it = result.begin(); it != result.end(); ++it) {
                Placement p;
                QVERIFY(Layout::placementFromJson(Layout::json(it.value()), &p, nullptr, !it.key().zone.isEmpty()));
            }
        };
        const auto moved = Layout::moveItems(items, {-5, 5}, true);
        valid(moved);
        QCOMPARE(center(moved[device]), QPointF(0, 1));
        QCOMPARE(center(moved[zone]), QPointF(.6, 1));
        const auto snapped = Layout::moveItems(items, {.033, .019}, true);
        const auto box = Layout::bounds(snapped);
        QCOMPARE(box.x * 40, std::round(box.x * 40));
        QCOMPARE(center(snapped[zone]) - center(snapped[device]), QPointF(.6, 0));
        const auto anchored = Layout::resizeItems(items, {1, 1}, {.1, .05}, true);
        valid(anchored);
        const auto originalBox = Layout::bounds(items);
        const auto newBox = Layout::bounds(anchored);
        QCOMPARE(newBox.x, originalBox.x);
        QCOMPARE(newBox.y, originalBox.y);
        QCOMPARE(newBox.width * 40, std::round(newBox.width * 40));
        QCOMPARE(newBox.width / newBox.height, originalBox.width / originalBox.height);
        const auto small = Layout::scaleItems(items, 0, {.5, .5});
        valid(small);
        QCOMPARE(small[device].width, .02);
        QCOMPARE(small[zone].width, .01);
        QCOMPARE(center(small[zone]).x() - center(small[device]).x(), .06);
        const auto large = Layout::scaleItems(items, 100, {.8, .5});
        valid(large);
        QCOMPARE(center(large[device]).x(), 0.);
        QCOMPARE(large[zone].width * 2, large[device].width);
        auto equal = items;
        equal[zone] = {.7, .4, .2, .2, 30};
        const auto rotated = Layout::rotateItems(equal, 88, true);
        valid(rotated);
        QCOMPARE(center(rotated[device]), QPointF(.5, .2));
        QCOMPARE(center(rotated[zone]), QPointF(.5, .8));
        QCOMPARE(rotated[device].rotation, 120.);
        QCOMPARE(rotated[zone].rotation, 120.);
        const Layout::Items wide{{device, {.1, .4, .2, .2, 0}}, {zone, {1.7, .4, .2, .2, 0}}};
        for (const double sign : {-1., 1.}) {
            const auto limited = Layout::rotateItems(wide, sign * 180, false);
            valid(limited);
            QCOMPARE(center(limited[device]).y(), sign > 0 ? 0. : 1.);
            QCOMPARE(limited[device].rotation, limited[zone].rotation);
            QCOMPARE(QLineF(center(limited[device]), center(limited[zone])).length(), 1.6);
        }
        auto tiny = items;
        tiny[zone] = {3.99, -3., 1e-7, .01, 45};
        const auto edge = Layout::moveItems(tiny, {2, -1}, false);
        valid(edge);
        QCOMPARE(center(edge[zone]), QPointF(4, -3));
        QCOMPARE(center(edge[device]) - center(tiny[device]), center(edge[zone]) - center(tiny[zone]));
        QCOMPARE(Layout::scaleItems(tiny, .5, {.5, .5}), tiny);
        auto broad = items;
        broad[zone] = {.1, .1, 2.8502492658857532, 2.8502492658857532, 0};
        valid(Layout::moveItems({{zone, broad[zone]}}, {-10, -10}, false));
        const auto huge = Layout::scaleItems(items, 100, {.2, .5});
        valid(huge);
        QCOMPARE(center(huge[zone]).x(), 4.);
    }

    void workspaceTransform()
    {
        QTemporaryDir runtime;
        DaemonClient client(runtime.filePath("unused"));
        client.m_layout["a"] = Layout::json({0.3, 0.3, 0.2, 0.2, 0}).toVariantMap();
        QQuickWindow window;
        window.resize(800, 500);
        LayoutEditor editor(window.contentItem());
        editor.setSize(window.size());
        editor.setClient(&client);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto wheel = [&](const QPoint &point, Qt::KeyboardModifiers modifiers) {
            QWheelEvent event(point, window.mapToGlobal(point), {}, {0, 120}, Qt::NoButton,
                              modifiers, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(&window, &event);
            QVERIFY(event.isAccepted());
        };
        auto drag = [&](Qt::MouseButton button, QPoint start, QPoint end) {
            QTest::mousePress(&window, button, Qt::NoModifier, start);
            QTest::mouseMove(&window, end);
            QTest::mouseRelease(&window, button, Qt::NoModifier, end);
        };

        // (200,125) is still a quarter of the way across and down after zoom.
        wheel({200, 125}, Qt::NoModifier);
        QCOMPARE(editor.canvasRect(), QRectF(-40, -25, 960, 600));
        drag(Qt::MiddleButton, {320, 200}, {336, 210});
        QCOMPARE(editor.canvasRect(), QRectF(-24, -15, 960, 600));
        drag(Qt::LeftButton, {520, 400}, {580, 430});
        QCOMPARE(editor.canvasRect(), QRectF(-24, -15, 960, 600));
        QVERIFY(editor.selected().isEmpty());
        QCOMPARE(client.m_layoutRevision, 0);
        QVERIFY(!client.canUndoLayout());

        // Beyond the right edge at 1x, but inside the zoomed device.
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, {445, 225});
        QCOMPARE(editor.selected(), QString("a"));
        drag(Qt::LeftButton, {360, 225}, {408, 255});
        QCOMPARE(editor.placement()["x"].toDouble(), 0.35);
        QCOMPARE(editor.placement()["y"].toDouble(), 0.35);
        drag(Qt::LeftButton, {504, 315}, {552, 345});
        QCOMPARE(editor.placement()["width"].toDouble(), 0.25);
        QCOMPARE(editor.placement()["height"].toDouble(), 0.25);
        QCOMPARE(editor.placement()["x"].toDouble(), 0.35);
        QCOMPARE(editor.placement()["y"].toDouble(), 0.35);
        drag(Qt::LeftButton, {432, 173}, {570, 270});
        QCOMPARE(editor.placement()["rotation"].toDouble(), 90.0);
        wheel({432, 270}, Qt::ControlModifier);
        QCOMPARE(editor.placement()["width"].toDouble(), 0.25 * 1.05);
        QCOMPARE(editor.canvasRect(), QRectF(-24, -15, 960, 600));
        editor.fit();
        QCOMPARE(editor.canvasRect(), editor.boundingRect());

        // At a non-unit zoom the rotation handle still flips 18 screen pixels
        // below a thin box whose top lies against the viewport edge.
        client.setPlacement("a", Layout::json({0.3, 0.025, 0.2, 0.02, 0}).toVariantMap());
        wheel({200, 125}, Qt::NoModifier);
        editor.pan(16, 10);
        drag(Qt::LeftButton, {360, 30}, {300, 6});
        QCOMPARE(editor.placement()["rotation"].toDouble(), 90.0);
        client.setPlacement("a", Layout::json({0.3, 0.4, 0.2, 0.02, 0}).toVariantMap());
        drag(Qt::LeftButton, {360, 231}, {408, 231});
        QCOMPARE(editor.placement()["x"].toDouble(), 0.35);
        QCOMPARE(editor.placement()["height"].toDouble(), 0.02);
        const Placement outside{-1.9, -1.5, 4, 4, 45};
        client.setPlacement("a", Layout::json(outside).toVariantMap());
        const auto revision = client.m_layoutRevision;
        const auto undo = client.m_undo.size();
        for (const double factor : {1e6, 1e-9}) {
            editor.zoom(factor);
            QVERIFY(editor.canvasRect().width() <= 16 * editor.width());
            QVERIFY(editor.canvasRect().width() >= editor.width() / 8);
            for (const int delta : {-1000000, 1000000}) {
                editor.pan(delta, -delta);
                QVERIFY(editor.canvasRect().intersects(editor.boundingRect()));
            }
        }
        editor.fit();
        const auto canvas = editor.canvasRect();
        QVERIFY(editor.boundingRect().contains(canvas));
        for (const auto &corner : Layout::polygon(outside)) {
            QVERIFY(editor.boundingRect().contains(canvas.topLeft()
                + QPointF(canvas.width() * corner.x(), canvas.height() * corner.y())));
        }
        QCOMPARE(client.m_layoutRevision, revision);
        QCOMPARE(client.m_undo.size(), undo);
    }

    void workspaceGestures()
    {
        QTemporaryDir runtime;
        DaemonClient client(runtime.filePath("unused"));
        client.m_layout["a"] = Layout::json({0.1, 0.1, 0.2, 0.2, 0}).toVariantMap();
        const auto other = Layout::json({0.6, 0.6, 0.2, 0.2, 45}).toVariantMap();
        client.m_layout["b"] = other;
        QQuickWindow window;
        window.resize(800, 500);
        LayoutEditor editor(window.contentItem());
        editor.setSize(window.size());
        editor.setClient(&client);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const auto press = [&](Qt::MouseButton button, QPoint point) {
            QTest::mousePress(&window, button, Qt::NoModifier, point);
        };
        const auto release = [&](Qt::MouseButton button, QPoint point) {
            QTest::mouseRelease(&window, button, Qt::NoModifier, point);
        };
        const auto x = [&] { return client.layout()["a"].toMap()["x"].toDouble(); };
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, {160, 100});
        QCOMPARE(editor.selected(), QString("a"));
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 20);

        // A middle click in the middle of a drag neither ends nor reverts it.
        press(Qt::LeftButton, {160, 100});
        QTest::mouseMove(&window, {200, 100});
        press(Qt::MiddleButton, {200, 100});
        release(Qt::MiddleButton, {200, 100});
        QVERIFY(client.layoutDragging());
        QTest::mouseMove(&window, {240, 100});
        release(Qt::LeftButton, {240, 100});
        QVERIFY(!client.layoutDragging());
        QCOMPARE(x(), 0.2);
        QCOMPARE(client.m_undo.size(), 1);

        // A left click during a pan neither ends it nor touches a device.
        const auto canvas = editor.canvasRect();
        press(Qt::MiddleButton, {400, 50});
        press(Qt::LeftButton, {560, 350});
        release(Qt::LeftButton, {560, 350});
        QCOMPARE(editor.selected(), QString("a"));
        QTest::mouseMove(&window, {420, 60});
        release(Qt::MiddleButton, {420, 60});
        QVERIFY(editor.canvasRect() != canvas);
        editor.fit();
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 20);

        // Selecting another device mid-drag cancels the drag instead of moving that device.
        press(Qt::LeftButton, {240, 100});
        QTest::mouseMove(&window, {280, 100});
        editor.cycle(1);
        QCOMPARE(editor.selected(), QString("b"));
        QTest::mouseMove(&window, {320, 100});
        release(Qt::LeftButton, {320, 100});
        QCOMPARE(client.layout()["b"].toMap(), other);
        QCOMPARE(x(), 0.2);
        QCOMPARE(client.m_undo.size(), 1);
        editor.setSelected("a");
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 20);

        // A reset mid-drag holds, with one undo step.
        press(Qt::LeftButton, {240, 100});
        QTest::mouseMove(&window, {280, 100});
        client.resetPlacement("a");
        const auto reset = client.layout()["a"];
        const auto beforeZoom = editor.canvasRect();
        editor.zoom(1.2);
        QVERIFY(editor.canvasRect() != beforeZoom);
        editor.fit();
        for (int i = 0; i < 4; ++i) {
            QTest::mouseMove(&window, {300 + 10 * i, 100});
        }
        release(Qt::LeftButton, {330, 100});
        QCOMPARE(client.layout()["a"], reset);
        QCOMPARE(client.m_undo.size(), 2);

        // The second press of a double click can start a pan.
        client.setPlacement("a", Layout::json({0.2, 0.1, 0.2, 0.2, 0}).toVariantMap());
        editor.setProperty("spaceHeld", false);
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, {240, 100});
        editor.setProperty("spaceHeld", true);
        QTest::mouseDClick(&window, Qt::LeftButton, Qt::NoModifier, {240, 100});
        editor.setProperty("spaceHeld", false);
        QCOMPARE(x(), 0.2);
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 20);

        // Changing the client releases its drag.
        press(Qt::LeftButton, {240, 100});
        QTest::mouseMove(&window, {280, 100});
        QVERIFY(client.layoutDragging());
        editor.setClient(nullptr);
        QVERIFY(!client.layoutDragging());
        release(Qt::LeftButton, {280, 100});
    }

    void workspaceHover()
    {
        QTemporaryDir runtime;
        DaemonClient client(runtime.filePath("unused"));
        const QString name = "MSI MPG Z690 CARBON WIFI (Mystic Light)";
        auto entry = Layout::json({0.25, 0.25, 0.5, 0.5, 0}).toVariantMap();
        entry["name"] = name;
        client.m_layout["a"] = entry;
        QQuickWindow window;
        window.resize(320, 200);
        LayoutEditor editor(window.contentItem());
        editor.setSize(window.size());
        editor.setClient(&client);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const auto render = [&] {
            QImage image(window.size(), QImage::Format_RGB32);
            image.fill(Qt::red);
            QPainter painter(&image);
            editor.paint(&painter);
            painter.end();
            return image;
        };
        QTest::mouseMove(&window, {10, 10});
        const auto plain = render();
        QCOMPARE(plain.pixelColor(100, 50), QColor(Qt::white));
        QCOMPARE(plain.pixelColor(100, 48), QColor(Qt::red));
        QTest::mouseMove(&window, {160, 100});
        QCOMPARE(editor.hoverName(), name);
        const auto hovered = render();
        QVERIFY(hovered.pixelColor(100, 48) != Qt::red);
        QCOMPARE(hovered.pixelColor(160, 32), QColor(Qt::red));
        editor.setSelected("a");
        const auto selected = render();
        QCOMPARE(selected.pixelColor(160, 32), QColor(Qt::cyan));
        QCOMPARE(selected.pixelColor(100, 50), QColor(Qt::cyan));
        QTest::mouseMove(&window, {10, 10});
        QVERIFY(editor.hoverName().isEmpty());
        editor.setSelected({});
        QTest::mouseMove(&window, {160, 100});
        editor.zoom(0.8);
        QTest::mouseMove(&window, {10, 10});
        // The smaller box puts the label above it, with identical text and dimensions.
        QCOMPARE(render().copy(84, 32, 152, 24), plain.copy(84, 76, 152, 24));
        editor.fit();

        // Compare the rendered pill with the explicitly elided string.
        const QFontMetricsF metrics(QGuiApplication::font());
        const auto shortName = metrics.elidedText(name, Qt::ElideRight, 168);
        QVERIFY(shortName.endsWith(QChar(0x2026)));
        entry["name"] = shortName;
        client.m_layout["a"] = entry;
        emit client.changed();
        QCOMPARE(render(), plain);
    }

    void workspaceOverlap()
    {
        QTemporaryDir runtime;
        DaemonClient client(runtime.filePath("unused"));
        const auto original = Layout::json({0.2, 0.2, 0.6, 0.6, 0}).toVariantMap();
        for (const auto id : {"a", "b", "c"}) {
            client.m_layout[id] = original;
            client.m_devices.append(QVariantMap{{"id", id}, {"size", QVariantList{2, 1}}});
        }
        QQuickWindow window;
        window.resize(640, 400);
        LayoutEditor editor(window.contentItem());
        editor.setSize(window.size());
        editor.setClient(&client);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const QPoint point(320, 200);
        for (const auto id : {"c", "b", "a", "c", "b"}) {
            QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, point);
            QCOMPARE(editor.selected(), QString(id));
        }
        QVERIFY(!client.canUndoLayout());
        QTest::mousePress(&window, Qt::LeftButton, Qt::NoModifier, point);
        QTest::mouseMove(&window, point + QPoint(64, 0));
        QTest::mouseRelease(&window, Qt::LeftButton, Qt::NoModifier, point + QPoint(64, 0));
        QCOMPARE(editor.selected(), QString("b"));
        QCOMPARE(editor.placement()["x"].toDouble(), 0.3);
        QCOMPARE(client.m_layout["c"].toMap(), original);
        QTest::mouseDClick(&window, Qt::LeftButton, Qt::NoModifier, point);
        QCOMPARE(editor.selected(), QString("b"));
        QVERIFY(editor.placement()["automatic"].toBool());
        QCOMPARE(client.m_layout["a"].toMap(), original);
        QCOMPARE(client.m_layout["c"].toMap(), original);

        // With a previous click in the cycle, the first click of a double click
        // reaches the next device. The second must reset that one and no other.
        editor.setSelected({});
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, point);
        QCOMPARE(editor.selected(), QString("c"));
        QTest::mouseDClick(&window, Qt::LeftButton, Qt::NoModifier, point);
        QCOMPARE(editor.selected(), QString("a"));
        QVERIFY(editor.placement()["automatic"].toBool());
        QCOMPARE(client.m_layout["c"].toMap(), original);
    }

    void layoutShortcutDocumentation()
    {
        QFile readme(QFINDTESTDATA("../README.md"));
        QVERIFY(readme.open(QIODevice::ReadOnly));
        const auto text = QString::fromUtf8(readme.readAll());
        QFile qml(QFINDTESTDATA("../src/ShortcutsOverlay.qml"));
        QVERIFY(qml.open(QIODevice::ReadOnly));
        const auto source = QString::fromUtf8(qml.readAll());
        QFile catalogFile(QFINDTESTDATA("../src/i18n/en.json"));
        QVERIFY(catalogFile.open(QIODevice::ReadOnly));
        const auto catalog = QJsonDocument::fromJson(catalogFile.readAll()).object();

        const QRegularExpression entryRe(QStringLiteral(
            "\\{section:\\s*qsTr\\(\"([^\"]+)\"\\),\\s*keys:\\s*qsTr\\(\"([^\"]+)\"\\),\\s*action:\\s*qsTr\\(\"([^\"]+)\"\\)\\}"));
        auto matches = entryRe.globalMatch(source);
        QSet<QString> overlayRows;
        QSet<QString> sections;
        while (matches.hasNext()) {
            const auto m = matches.next();
            const QString section = m.captured(1);
            const QString keys = m.captured(2);
            const QString action = m.captured(3);
            sections.insert(section);
            const QString row = QStringLiteral("| %1 | %2 | %3 |").arg(section, keys, action);
            QVERIFY2(text.contains(row), qPrintable("Missing from README: " + row));
            overlayRows.insert(row);
            QVERIFY2(catalog.contains(section), qPrintable("Missing section in en.json: " + section));
            QVERIFY2(catalog.contains(keys), qPrintable("Missing keys in en.json: " + keys));
            QVERIFY2(catalog.contains(action), qPrintable("Missing action in en.json: " + action));
        }
        QVERIFY(overlayRows.size() >= 40);
        for (const auto &required : {QString("Selection"), QString("View"), QString("Arrange"),
                                     QString("Effects"), QString("General")}) {
            QVERIFY2(sections.contains(required), qPrintable("Missing section: " + required));
        }
        const auto headerPos = text.indexOf(QStringLiteral("| Section | Shortcut | Action |"));
        QVERIFY(headerPos >= 0);
        const auto tableEnd = text.indexOf(QStringLiteral("\n\n"), headerPos);
        QVERIFY(tableEnd > headerPos);
        const auto lines = text.mid(headerPos, tableEnd - headerPos).split('\n', Qt::SkipEmptyParts);
        QVERIFY(lines.size() > 2);
        for (int i = 2; i < lines.size(); ++i) {
            QVERIFY2(overlayRows.contains(lines[i]), qPrintable("README row missing from overlay: " + lines[i]));
        }
    }

    void layoutProtocol()
    {
        QTemporaryDir runtime("/tmp/oml.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(2);
        QString error;
        const auto p = Layout::json({0.1, 0.1, 0.3, 0.2, -315});
        {
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QTRY_COMPARE(call(socket, "layout.get").value("result").toObject().size(), 2);
            const auto set = [&](const QJsonObject &placement) {
                return call(socket, "layout.set", {{"id", "virtual:0"}, {"placement", placement}});
            };
            for (const auto &field : {"x", "y", "width", "height", "rotation"}) {
                for (const auto &bad : {QJsonValue(), QJsonValue("bad"), QJsonValue(true)}) {
                    auto invalid = p;
                    invalid.insert(field, bad);
                    QCOMPARE(set(invalid).value("error").toObject().value("code"),
                             QJsonValue("invalid_params"));
                }
                auto missing = p;
                missing.remove(field);
                QVERIFY(set(missing).contains("error"));
            }
            for (const auto &field : {"width", "height"}) {
                for (const double bad : {-1.0, 0.019, 4.001}) {
                    auto invalid = p;
                    invalid.insert(field, bad);
                    QVERIFY(set(invalid).contains("error"));
                }
            }
            for (const auto &field : {"x", "y"}) {
                for (const double bad : {-3.0, 1.01}) {
                    auto invalid = p;
                    invalid.insert(field, bad);
                    QVERIFY(set(invalid).contains("error"));
                }
            }
            QVERIFY(call(socket, "layout.set", {{"id", "absent"}, {"placement", p}}).contains("error"));
            QVERIFY(call(socket, "layout.set", {{"id", 2}, {"placement", p}}).contains("error"));
            for (const double rotation : {-720.0, -1.0, 360.0, 721.0}) {
                auto valid = p;
                valid.insert("rotation", rotation);
                const double expected = std::fmod(std::fmod(rotation, 360) + 360, 360);
                QCOMPARE(set(valid).value("result").toObject()["rotation"], QJsonValue(expected));
            }
            for (const double dimension : {0.02, 4.0}) {
                for (const auto &center : {QPointF(0, 0.5), QPointF(1, 0.5),
                                           QPointF(0.5, 0), QPointF(0.5, 1)}) {
                    const auto valid = Layout::json({center.x() - dimension / 2,
                        center.y() - dimension / 2, dimension, dimension, 37});
                    QVERIFY(!set(valid).contains("error"));
                }
            }
            QCOMPARE(set(p).value("result").toObject().value("rotation"), QJsonValue(45));
            QVERIFY(!call(socket, "layout.set", {{"id", "virtual:1"}, {"placement", p}}).contains("error"));
            QVERIFY(!call(socket, "layout.reset", {{"id", "virtual:0"}}).contains("error"));
            auto all = call(socket, "layout.get").value("result").toObject();
            QVERIFY(all["virtual:0"].toObject()["automatic"].toBool());
            QVERIFY(!all["virtual:1"].toObject()["automatic"].toBool());
            QVERIFY(call(socket, "layout.reset", {{"id", 2}}).contains("error"));
        }
        enumerator.removeEndpoint("virtual:1");
        const auto absentPackets = enumerator.packets("virtual:1").size();
        {
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QTRY_COMPARE(call(socket, "layout.get").value("result").toObject().size(), 2);
            const auto absent = call(socket, "layout.get").value("result").toObject()["virtual:1"].toObject();
            QCOMPARE(absent["connected"], QJsonValue(false));
            QCOMPARE(absent["rotation"], QJsonValue(45));
            QVERIFY(!absent["name"].toString().isEmpty());
            DaemonClient client(runtime.filePath("daemon.sock"));
            client.startMonitoring(20);
            QTRY_VERIFY(client.layout().contains("virtual:1"));
            LayoutEditor editor;
            editor.setWidth(320);
            editor.setHeight(200);
            editor.setClient(&client);
            editor.setSelected("virtual:1");
            QVERIFY(editor.absent());
            QImage image(320, 200, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            const auto blank = image.copy();
            QPainter painter(&image);
            editor.paint(&painter);
            painter.end();
            QVERIFY(image != blank);
            editor.manipulate("move", 0.025, 0, false);
            QTRY_COMPARE(call(socket, "layout.get").value("result").toObject()["virtual:1"]
                             .toObject()["x"].toDouble(), 0.125);
            client.undoLayout();
            QTRY_COMPARE(call(socket, "layout.get").value("result").toObject()["virtual:1"]
                             .toObject()["x"].toDouble(), 0.1);
            QFile file(qEnvironmentVariable("OMANEON_CONFIG_DIR") + "/layout.json");
            QVERIFY(file.open(QIODevice::ReadOnly));
            const auto saved = QJsonDocument::fromJson(file.readAll()).object()["placements"].toObject();
            QVERIFY(saved.contains("virtual:1"));
            QCOMPARE(saved["virtual:1"].toObject()["rotation"], QJsonValue(45));
            client.resetPlacement("virtual:1");
            QTRY_COMPARE(call(socket, "layout.get").value("result").toObject()["virtual:1"]
                             .toObject()["rotation"].toDouble(), 0.0);
            QVERIFY(editor.absent());
            QCOMPARE(enumerator.packets("virtual:1").size(), absentPackets);
            client.undoLayout();
            QTRY_COMPARE(call(socket, "layout.get").value("result").toObject()["virtual:1"]
                             .toObject()["rotation"].toDouble(), 45.0);
            DeviceEndpoint endpoint;
            endpoint.bus = "virtual";
            endpoint.path = "1";
            enumerator.addEndpoint(endpoint);
            QTRY_VERIFY(call(socket, "layout.get").value("result").toObject()["virtual:1"].toObject()["connected"].toBool());
            const auto restored = call(socket, "layout.get").value("result").toObject();
            QCOMPARE(restored["virtual:1"].toObject()["rotation"], QJsonValue(45));
            QVERIFY(!restored["virtual:1"].toObject()["automatic"].toBool());
            QVERIFY(!call(socket, "layout.reset").contains("error"));
        }
        {
            Settings saved(nullptr, "layout.json");
            QVERIFY(saved.state()["placements"].toObject().isEmpty());
        }
        const auto path = qEnvironmentVariable("OMANEON_CONFIG_DIR") + "/layout.json";
        for (const auto &bad : {QByteArray("broken"), QByteArray("{\"version\":2}"),
                 QByteArray("{\"version\":1,\"placements\":{\"a\":{}}}")}) {
            write(path, bad);
            QTest::ignoreMessage(QtWarningMsg, "Invalid saved state; using defaults.");
            Settings saved(nullptr, "layout.json");
            QVERIFY(saved.state().isEmpty());
            QVERIFY(QFile::exists(path + ".bad"));
        }
    }

    void layoutCli()
    {
        QCOMPARE(Cli::parse({"layout", "--json"}).command, Cli::Command::Layout);
        const auto edit = Cli::parse({"layout", "virtual:0", "x=0.1", "rotation=45"});
        QCOMPARE(edit.device, QString("virtual:0"));
        QCOMPARE(edit.assignments, QStringList({"x=0.1", "rotation=45"}));
        QVERIFY(Cli::parse({"layout", "reset"}).reset);
        QCOMPARE(Cli::parse({"layout", "reset", "virtual:0"}).device, QString("virtual:0"));
        for (const auto &args : QList<QStringList>{{"layout", "x=1"}, {"layout", "reset", "x=1"},
                 {"layout", "a", "b"}, {"layout", "--json", "--json"},
                 {"layout", "split"}, {"layout", "rejoin"},
                 {"layout", "split", "a", "x=1"}, {"layout", "rejoin", "a", "x=1"},
                 {"layout", "zones", "a", "x=1"}, {"layout", "zones", "a", "b"},
                 {"layout", "--zone"}, {"layout", "--zone", "ch1"},
                 {"layout", "reset", "--zone", "ch1"},
                 {"layout", "split", "--zone", "ch1", "a"},
                 {"layout", "a", "--zone", "ch1", "--zone", "ch2"},
                 {"layout", "reset", "a", "--zone", ""},
                 {"layout", "a", "--name", "Desk"},
                 {"layout", "a", "--zone", "left", "--name"},
                 {"layout", "a", "--zone", "left", "--name", "--json"},
                 {"layout", "a", "--zone", "left", "--name", "Desk", "x=1"},
                 {"layout", "reset", "a", "--zone", "left", "--name", "Desk"},
                 {"layout", "a", "--zone", "", "x=1"}}) {
            QCOMPARE(Cli::parse(args).command, Cli::Command::Error);
        }
        const auto zones = Cli::parse({"layout", "zones", "virtual:0", "--json"});
        QCOMPARE(zones.command, Cli::Command::Layout);
        QCOMPARE(zones.layoutAction, Cli::LayoutAction::Zones);
        QCOMPARE(zones.device, QString("virtual:0"));
        QVERIFY(zones.json);
        const auto split = Cli::parse({"layout", "split", "virtual:0"});
        QCOMPARE(split.layoutAction, Cli::LayoutAction::Split);
        QCOMPARE(split.device, QString("virtual:0"));
        const auto rejoin = Cli::parse({"layout", "rejoin", "virtual:0", "--json"});
        QCOMPARE(rejoin.layoutAction, Cli::LayoutAction::Rejoin);
        QCOMPARE(rejoin.device, QString("virtual:0"));
        const auto placeZone = Cli::parse({"layout", "virtual:0", "--zone", "left", "x=0.1", "y=0.2"});
        QCOMPARE(placeZone.layoutAction, Cli::LayoutAction::Default);
        QCOMPARE(placeZone.device, QString("virtual:0"));
        QCOMPARE(placeZone.zone, QString("left"));
        QCOMPARE(placeZone.assignments, QStringList({"x=0.1", "y=0.2"}));
        const auto resetZone = Cli::parse({"layout", "reset", "virtual:0", "--zone", "left"});
        QVERIFY(resetZone.reset);
        QCOMPARE(resetZone.device, QString("virtual:0"));
        QCOMPARE(resetZone.zone, QString("left"));
        const auto formattedZones = Cli::humanLayoutZones({
            {"virtual:0", QJsonObject{
                {"split", true},
                {"zones", QJsonArray{QJsonObject{
                    {"id", "left"}, {"name", "Left"}, {"ledCount", 2},
                    {"x", 0.25}, {"y", 0}, {"width", 0.25}, {"height", 1}, {"rotation", 0}
                }}}
            }}
        });
        QCOMPARE(formattedZones, QString(
            "DEVICE\tZONE\tNAME\tSPLIT\tLEDS\tX\tY\tWIDTH\tHEIGHT\tROTATION\n"
            "virtual:0\tleft\tLeft\tyes\t2\t0.25\t0\t0.25\t1\t0\n"));
        QString error;
        QCOMPARE(Cli::resolveDevice("virtual:0", {"virtual:0", "virtual:01"}, &error), QString("virtual:0"));
        QCOMPARE(Cli::resolveDevice("virtual:1", {"virtual:0", "virtual:1"}, &error), QString("virtual:1"));
        QVERIFY(Cli::resolveDevice("virtual", {"virtual:0", "virtual:1"}, &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QVERIFY(Cli::resolveDevice("missing", {"virtual:0"}, &error).isEmpty());
        const QJsonObject state{{"id", "gradient"}, {"parameters", QJsonArray{QJsonObject{
            {"property", "speed"}, {"value", 2}, {"min", -10}, {"max", 10}}}}};
        QCOMPARE(Cli::humanEffect(state), QString("gradient\nspeed = 2 [-10, 10]\n"));
        QVERIFY(Cli::humanEffect(QJsonArray{QJsonObject{{"id", "bad"}, {"name", "Bad"},
            {"parameters", QJsonArray{}}, {"error", "Rejected"}}}).contains("bad\tBad\t0\tRejected"));
    }

    void zoneSplitPreservesExactColors()
    {
        QImage image(320, 200, QImage::Format_RGB32);
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                image.setPixel(x, y, qRgb((x * 7 + y * 3) % 256,
                                          (y * 11 + x * 5) % 256,
                                          ((x ^ y) * 13) % 256));
            }
        }
        // Nollie-like device: 8 rows, uneven short channels and an empty channel.
        const auto makeNollieLike = [](const QList<int> &counts) {
            int maxCols = 1;
            for (int c : counts) {
                maxCols = qMax(maxCols, c);
            }
            QJsonArray leds;
            QJsonArray zones;
            int offset = 0;
            for (int row = 0; row < counts.size(); ++row) {
                QJsonArray zLeds;
                QJsonArray zPos;
                for (int i = 0; i < counts[row]; ++i) {
                    leds.append(QJsonObject{{"name", QString("Ch%1-%2").arg(row + 1).arg(i)},
                                            {"x", i}, {"y", row}});
                    zLeds.append(offset++);
                    zPos.append(QJsonArray{i, 0});
                }
                zones.append(QJsonObject{
                    {"id", QString("ch%1").arg(row + 1)},
                    {"name", QString("Channel %1").arg(row + 1)},
                    {"size", QJsonArray{qMax(1, counts[row]), 1}},
                    {"leds", zLeds}, {"positions", zPos}
                });
            }
            return QJsonObject{{"id", "virtual:0"},
                               {"size", QJsonArray{maxCols, int(counts.size())}},
                               {"leds", leds}, {"zones", zones}};
        };
        // MSI-like device: grid skips empty headers.
        const auto makeMsiLike = [] {
            const QList<QPair<QString, int>> headers{
                {"onboard", 6}, {"pipe1", 6}, {"jrgb1", 1},
                {"jrainbow1", 0}, {"jrainbow2", 0}, {"jcorsair", 0}
            };
            QJsonArray leds;
            QJsonArray zones;
            int row = 0;
            int offset = 0;
            for (const auto &h : headers) {
                QJsonArray zLeds;
                QJsonArray zPos;
                if (h.second > 0) {
                    for (int i = 0; i < h.second; ++i) {
                        leds.append(QJsonObject{{"name", h.first + QString::number(i)},
                                                {"x", i}, {"y", row}});
                        zLeds.append(offset++);
                        zPos.append(QJsonArray{i, 0});
                    }
                    ++row;
                }
                zones.append(QJsonObject{
                    {"id", h.first}, {"name", h.first},
                    {"size", QJsonArray{qMax(1, h.second), 1}},
                    {"leds", zLeds}, {"positions", zPos}
                });
            }
            return QJsonObject{{"id", "virtual:msi"},
                               {"size", QJsonArray{6, row}},
                               {"leds", leds}, {"zones", zones}};
        };

        const auto verifySplit = [&](const QJsonObject &device, const Placement &whole,
                                     QMap<QString, Placement> *outZones = nullptr) {
            const auto before = Sampler::sample(image, device, whole);
            Layout layout;
            auto &zLayout = layout.zones[device.value("id").toString()];
            zLayout.split = true;
            for (const auto &zVal : device.value("zones").toArray()) {
                const auto zone = zVal.toObject();
                zLayout.placements.insert(
                    zone.value("id").toString(),
                    Layout::zonePlacementFromWhole(device, zone, whole));
            }
            // Zone placements produced by split must round-trip through JSON without clamping.
            QMap<QString, ZoneLayout> decoded;
            QString error;
            QVERIFY2(Layout::zonesFromJson(layout.zonesToJson(), &decoded, &error), qPrintable(error));
            const auto after = Sampler::sampleZones(
                image, device, decoded[device.value("id").toString()].placements, whole);
            QCOMPARE(after, before);
            if (outZones) {
                *outZones = decoded[device.value("id").toString()].placements;
            }
        };

        const auto nollie = makeNollieLike({21, 5, 0, 12, 1, 8, 17, 3});
        // Size limit trap: whole height under 0.16 (down to 0.02 -> row height 0.0025 < 0.02).
        for (double height : {0.15, 0.08, 0.02}) {
            QMap<QString, Placement> zp;
            verifySplit(nollie, {0.1, 0.2, 0.8, height, 0}, &zp);
            QVERIFY(zp["ch1"].height < 0.02);
            QVERIFY(std::abs(zp["ch2"].width - 0.8 * 5.0 / 21.0) < 1e-12);
            QVERIFY(std::abs(zp["ch5"].width - 0.8 * 1.0 / 21.0) < 1e-12);
        }
        // Center limit trap: edge-hanging whole device with outer zone centers outside [0, 1].
        for (const Placement &edge : QList<Placement>{
                 {-1.5, -1.5, 3.0, 3.0, 0},
                 {-1.5, -1.5, 3.0, 3.0, 45},
                 {-0.5, -0.5, 3.0, 3.0, 37},
                 {-2.0, -2.0, 4.0, 4.0, 45}}) {
            QMap<QString, Placement> zp;
            verifySplit(nollie, edge, &zp);
            bool hasOutsideCenter = false;
            for (const auto &p : zp) {
                const double cx = p.x + p.width / 2;
                const double cy = p.y + p.height / 2;
                hasOutsideCenter |= (cx < 0 || cx > 1 || cy < 0 || cy > 1);
            }
            QVERIFY(hasOutsideCenter);
        }
        // Rotation trap: every angle rotates zones and moves their centers.
        for (double angle : {0.0, 37.0, 90.0, 135.0, 180.0, 243.0, 270.0, 315.0}) {
            verifySplit(nollie, {0.15, 0.25, 0.6, 0.12, angle});
        }
        // Exact half-pixel boundary trap.
        verifySplit(makeNollieLike({3, 2, 1}), {0.0, 0.0025, 0.3, 0.3, 0});

        // MSI rows trap: empty headers receive whole rectangle and affect no LED.
        const auto msi = makeMsiLike();
        const Placement msiWhole{0.2, 0.1, 0.5, 0.09, 27};
        QMap<QString, Placement> msiZones;
        verifySplit(msi, msiWhole, &msiZones);
        for (const auto *emptyId : {"jrainbow1", "jrainbow2", "jcorsair"}) {
            QCOMPARE(msiZones[emptyId].x, msiWhole.x);
            QCOMPARE(msiZones[emptyId].y, msiWhole.y);
            QCOMPARE(msiZones[emptyId].width, msiWhole.width);
            QCOMPARE(msiZones[emptyId].height, msiWhole.height);
            QCOMPARE(msiZones[emptyId].rotation, msiWhole.rotation);
        }

        // Random stress test across 100 valid whole placements (including tiny, rotated, edge-hanging).
        std::mt19937 rng(4242);
        std::uniform_real_distribution<double> unit(0, 1);
        for (int i = 0; i < 100; ++i) {
            Placement whole{unit(rng), unit(rng), 0.02 + unit(rng) * 3.98,
                            0.02 + unit(rng) * 3.98, unit(rng) * 360};
            whole = Layout::constrained(whole);
            verifySplit(nollie, whole);
            verifySplit(msi, whole);
        }

        // Failed JSON load must not lose existing placements or zones.
        Layout preserved;
        preserved.placements.insert("dev", {0.1, 0.2, 0.3, 0.4, 15});
        preserved.zones["dev"] = {true, {{"ch1", {0.1, 0.2, 0.1, 0.005, 15}}}};
        QString error;
        QVERIFY(!Layout::fromJson({{"bad", QJsonObject{{"x", 0}}}}, &preserved, &error));
        QCOMPARE(preserved.placements.value("dev").rotation, 15.0);
        QVERIFY(preserved.zones.value("dev").split);
        QCOMPARE(preserved.zones.value("dev").placements.value("ch1").height, 0.005);
        // Corrupt zone entries are reported and skipped without dropping their valid neighbors.
        const QJsonObject valid{{"split", true},
            {"placements", QJsonObject{{"ch1", Layout::json({0, 0, 0.5, 0.1, 0})}}}};
        const QJsonObject partly{{"split", true},
            {"placements", QJsonObject{{"ch1", Layout::json({0, 0, 0, 0.1, 0})},
                                       {"ch2", Layout::json({0, 0, 0.25, 0.1, 0})}}}};
        QMap<QString, ZoneLayout> recovered;
        QVERIFY(!Layout::zonesFromJson({{"dev", valid}, {"bad", QJsonObject{{"split", "yes"}}},
                                        {"partly", partly}}, &recovered, &error));
        QCOMPARE(recovered.keys(), QStringList({"dev", "partly"}));
        QCOMPARE(recovered["dev"].placements.value("ch1").width, 0.5);
        QCOMPARE(recovered["partly"].placements.keys(), QStringList({"ch2"}));

        // A cell edge through a pixel center: the zone's own arithmetic would round it away.
        QImage ramp(320, 200, QImage::Format_RGB32);
        for (int y = 0; y < ramp.height(); ++y) {
            for (int x = 0; x < ramp.width(); ++x) {
                ramp.setPixel(x, y, qRgb((19 * x + 23 * y) % 256, 0, 0));
            }
        }
        const QJsonObject edgeDevice{{"id", "edge"}, {"size", QJsonArray{9, 8}},
            {"leds", QJsonArray{QJsonObject{{"x", 0}, {"y", 0}}, QJsonObject{{"x", 1}, {"y", 0}},
                                QJsonObject{{"x", 2}, {"y", 0}}}},
            {"zones", QJsonArray{QJsonObject{{"id", "a"}, {"size", QJsonArray{3, 1}},
                {"leds", QJsonArray{0, 1, 2}},
                {"positions", QJsonArray{QJsonArray{0, 0}, QJsonArray{1, 0}, QJsonArray{2, 0}}}}}}};
        const Placement edgeWhole{0.49206856507008934, 0.024673330455434066, 0.039, 0.09,
                                  9.090276920822305};
        const auto edgeZone = Layout::zonePlacementFromWhole(
            edgeDevice, edgeDevice["zones"].toArray()[0].toObject(), edgeWhole);
        QCOMPARE(Sampler::sampleZones(ramp, edgeDevice, {{"a", edgeZone}}, edgeWhole),
                 Sampler::sample(ramp, edgeDevice, edgeWhole));

        // Whole devices keep the sampling they had before zones existed.
        QImage row(8, 8, QImage::Format_RGB32);
        row.fill(Qt::black);
        for (int x = 0; x < 8; ++x) {
            row.setPixel(x, 2, qRgb(255, 0, 0));
        }
        const QJsonObject single{{"size", QJsonArray{1, 1}},
                                 {"leds", QJsonArray{QJsonObject{{"x", 0}, {"y", 0}}}}};
        QCOMPARE(qRed(Sampler::sample(row, single, {0, (2.5 + 5e-11) / 8, 1, 0.5, 0})[0]), 0);
    }

    void layoutZonesProtocol()
    {
        QTemporaryDir runtime("/tmp/omz.XXXXXX");
        QTemporaryDir plugins;
        QTemporaryDir effects;
        // Two-color spatial static effect: left half pure red, right half pure blue.
        write(effects.filePath("halves.qml"),
              "import QtQuick\nItem {\n"
              "  readonly property string name: qsTr(\"Halves\")\n"
              "  Rectangle { width: parent.width / 2; height: parent.height; color: \"#ff0000\" }\n"
              "  Rectangle { x: parent.width / 2; width: parent.width / 2; height: parent.height; color: \"#0000ff\" }\n"
              "}\n");
        const auto previousEffects = qgetenv("OMANEON_EFFECT_PATH");
        struct RestoreEffects {
            QByteArray value;
            ~RestoreEffects()
            {
                if (value.isNull()) qunsetenv("OMANEON_EFFECT_PATH");
                else qputenv("OMANEON_EFFECT_PATH", value);
            }
        } restoreEffects{previousEffects};
        qputenv("OMANEON_EFFECT_PATH", effects.path().toUtf8());

        // 3-channel virtual plugin supporting 0 LEDs on any channel and runtime LED count changes.
        const QByteArray multiZonePlugin = R"JS(
// Source: original test plugin for Omaneon; no external protocol.
let counts = [4, 2, 0];
export function Name() { return "Virtual Multi-Zone"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [Math.max(1, ...counts), 3]; }
export function LedNames() {
    const names = [];
    for (let c = 0; c < 3; ++c) {
        for (let i = 0; i < counts[c]; ++i) names.push("Ch" + (c + 1) + " LED " + (i + 1));
    }
    return names;
}
export function LedPositions() {
    const pos = [];
    for (let c = 0; c < 3; ++c) {
        for (let i = 0; i < counts[c]; ++i) pos.push([i, c]);
    }
    return pos;
}
export function Zones() {
    const out = [];
    let offset = 0;
    for (let c = 0; c < 3; ++c) {
        const leds = [], positions = [];
        for (let i = 0; i < counts[c]; ++i) {
            leds.push(offset + i);
            positions.push([i, 0]);
        }
        offset += counts[c];
        out.push({id: "ch" + (c + 1), name: "Channel " + (c + 1),
                  size: [Math.max(1, counts[c]), 1], leds, positions});
    }
    return out;
}
export function ControllableParameters() {
    return [
        {property: "ch1Leds", label: "Channel 1 LEDs", type: "number", default: 4, min: 0, max: 16, step: 1},
        {property: "ch2Leds", label: "Channel 2 LEDs", type: "number", default: 2, min: 0, max: 16, step: 1},
        {property: "ch3Leds", label: "Channel 3 LEDs", type: "number", default: 0, min: 0, max: 16, step: 1}
    ];
}
function sync() {
    const next = [ch1Leds, ch2Leds, ch3Leds];
    if (next[0] === counts[0] && next[1] === counts[1] && next[2] === counts[2]) return;
    counts = next;
    device.setLeds([], []);
    device.setSize(Size());
    device.setLeds(LedNames(), LedPositions());
    device.setZones(Zones());
}
export function Initialize() { sync(); }
export function Render() {
    sync();
    const rgb = device.colors();
    device.write([0xa5].concat(rgb), rgb.length + 1);
}
export function Shutdown() {}
)JS";
        write(plugins.filePath("zoned.js"), multiZonePlugin);

        // 1. Existing legacy layout.json (without "zones") loads without loss; device starts whole.
        const QString layoutPath = qEnvironmentVariable("OMANEON_CONFIG_DIR") + "/layout.json";
        QVERIFY(QDir().mkpath(qEnvironmentVariable("OMANEON_CONFIG_DIR")));
        const Placement initialWhole{-0.2, 0.1, 0.8, 0.09, 37};
        write(layoutPath, QJsonDocument(QJsonObject{
            {"version", 1},
            {"placements", QJsonObject{{"virtual:0", Layout::json(initialWhole)}}},
            {"names", QJsonObject{{"virtual:0", "Legacy Name"}}}
        }).toJson());

        VirtualEnumerator enumerator(2);
        QString error;
        const auto findZone = [](const QJsonObject &deviceZones, const QString &zoneId) {
            for (const auto &v : deviceZones.value("zones").toArray()) {
                if (v.toObject().value("id") == zoneId) return v.toObject();
            }
            return QJsonObject{};
        };

        QJsonObject savedCh1;
        QJsonObject savedCh2;
        {
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QTRY_VERIFY(([&] {
                const auto list = call(socket, "devices.list")["result"].toArray();
                return list.size() == 2 && list[0].toObject()["state"] == "running"
                    && list[1].toObject()["state"] == "running";
            })());
            // Compact zones in devices.list, full zones in devices.get.
            const auto summary = call(socket, "devices.list")["result"].toArray()[0].toObject();
            QCOMPARE(summary["zones"].toArray().size(), 3);
            QVERIFY(!summary["zones"].toArray()[0].toObject().contains("leds"));
            QCOMPARE(summary["zones"].toArray()[0].toObject()["ledCount"].toInt(), 4);
            const auto detail = call(socket, "devices.get", {{"id", "virtual:0"}})["result"].toObject();
            QCOMPARE(detail["zones"].toArray()[0].toObject()["leds"].toArray().size(), 4);

            // Legacy placement preserved; both devices start whole.
            const auto beforeLayout = call(socket, "layout.get")["result"].toObject();
            QCOMPARE(beforeLayout["virtual:0"].toObject()["rotation"].toDouble(), 37.0);
            QVERIFY(!beforeLayout["virtual:0"].toObject()["automatic"].toBool());
            QVERIFY(beforeLayout["virtual:1"].toObject()["automatic"].toBool());
            const auto initialZones = call(socket, "layout.zones")["result"].toObject();
            QCOMPARE(initialZones["virtual:0"].toObject()["split"], QJsonValue(false));
            QCOMPARE(initialZones["virtual:1"].toObject()["split"], QJsonValue(false));

            // Use spatial effect with gamma=1 so packets reflect exact sampled RGB.
            QVERIFY(!call(socket, "output.set", {{"gamma", 1.0}}).contains("error"));
            QVERIFY(!call(socket, "effect.set", {{"id", "halves"}}).contains("error"));
            QTest::qWait(120);
            const auto packetsBefore0 = enumerator.packets("virtual:0");
            const auto packetsBefore1 = enumerator.packets("virtual:1");
            QVERIFY(!packetsBefore0.isEmpty() && !packetsBefore1.isEmpty());
            const QByteArray wholePacket0 = packetsBefore0.last().bytes;
            const QByteArray wholePacket1 = packetsBefore1.last().bytes;

            // Split virtual:0 (small height 0.09, rotated 37°, edge-hanging) and virtual:1 (automatic):
            // NO LED changes color on the first split!
            const auto split0 = call(socket, "layout.split", {{"id", "virtual:0"}})["result"].toObject();
            QCOMPARE(split0["split"], QJsonValue(true));
            const auto split1 = call(socket, "layout.split", {{"id", "virtual:1"}})["result"].toObject();
            QCOMPARE(split1["split"], QJsonValue(true));
            const qsizetype countAfterSplit0 = enumerator.packets("virtual:0").size();
            const qsizetype countAfterSplit1 = enumerator.packets("virtual:1").size();
            QTRY_VERIFY(enumerator.packets("virtual:0").size() > countAfterSplit0 + 2);
            QTRY_VERIFY(enumerator.packets("virtual:1").size() > countAfterSplit1 + 2);
            QCOMPARE(enumerator.packets("virtual:0").last().bytes, wholePacket0);
            QCOMPARE(enumerator.packets("virtual:1").last().bytes, wholePacket1);

            // Automatic device stays automatic when rejoined; stored device restores stored whole placement.
            QVERIFY(call(socket, "layout.get")["result"].toObject()["virtual:1"].toObject()["automatic"].toBool());
            const auto rejoined1 = call(socket, "layout.rejoin", {{"id", "virtual:1"}})["result"].toObject();
            QVERIFY(rejoined1["automatic"].toBool());

            // Move both ch1 and ch2 of split virtual:0 onto the red left half, then move ONLY ch2 to blue right half.
            const QJsonObject redSpot = Layout::json({0.05, 0.1, 0.2, 0.005, 0});
            const QJsonObject blueSpot = Layout::json({0.7, 0.6, 0.2, 0.005, 0});
            QVERIFY(!call(socket, "layout.set", {{"id", "virtual:0"}, {"zone", "ch1"},
                {"placement", redSpot}}).contains("error"));
            QVERIFY(!call(socket, "layout.set", {{"id", "virtual:0"}, {"zone", "ch2"},
                {"placement", redSpot}}).contains("error"));
            QByteArray allRed(1, char(0xa5));
            for (int i = 0; i < 6; ++i) allRed.append(QByteArray::fromHex("ff0000"));
            QTRY_VERIFY(!enumerator.packets("virtual:0").isEmpty()
                        && enumerator.packets("virtual:0").last().bytes == allRed);

            QVERIFY(!call(socket, "layout.set", {{"id", "virtual:0"}, {"zone", "ch2"},
                {"placement", blueSpot}}).contains("error"));
            QByteArray ch1RedCh2Blue(1, char(0xa5));
            for (int i = 0; i < 4; ++i) ch1RedCh2Blue.append(QByteArray::fromHex("ff0000"));
            for (int i = 0; i < 2; ++i) ch1RedCh2Blue.append(QByteArray::fromHex("0000ff"));
            QTRY_VERIFY(!enumerator.packets("virtual:0").isEmpty()
                        && enumerator.packets("virtual:0").last().bytes == ch1RedCh2Blue);

            // Zone placement limits: accept tiny height & edge-hanging center; reject out-of-range.
            const QJsonObject edgeZone = Layout::json({-1.6, -1.6, 0.2, 0.0025, 15});
            QVERIFY(!call(socket, "layout.set", {{"id", "virtual:0"}, {"zone", "ch3"},
                {"placement", edgeZone}}).contains("error"));
            QCOMPARE(call(socket, "layout.set", {{"id", "virtual:0"}, {"zone", "ch3"},
                {"placement", Layout::json({0, 0, 0, 0.1, 0})}})["error"].toObject()["code"],
                QJsonValue("invalid_params"));
            QCOMPARE(call(socket, "layout.set", {{"id", "virtual:0"}, {"zone", "ch3"},
                {"placement", Layout::json({-4.0, 0, 0.1, 0.1, 0})}})["error"].toObject()["code"],
                QJsonValue("invalid_params"));
            QCOMPARE(call(socket, "layout.set", {{"id", "virtual:0"}, {"zone", "nope"},
                {"placement", redSpot}})["error"].toObject()["code"],
                QJsonValue("invalid_params"));

            // Changing ch1 LED count to 0 and back to 6 keeps EVERY zone's placement!
            const auto zonesBeforeResize = call(socket, "layout.zones", {{"id", "virtual:0"}})["result"]
                .toObject()["virtual:0"].toObject();
            savedCh1 = findZone(zonesBeforeResize, "ch1");
            savedCh2 = findZone(zonesBeforeResize, "ch2");
            const auto savedCh3 = findZone(zonesBeforeResize, "ch3");

            QVERIFY(!call(socket, "devices.setProperty", {{"id", "virtual:0"},
                {"property", "ch1Leds"}, {"value", 0}}).contains("error"));
            QTRY_COMPARE(findZone(call(socket, "layout.zones", {{"id", "virtual:0"}})["result"]
                .toObject()["virtual:0"].toObject(), "ch1")["ledCount"].toInt(), 0);
            const auto zonesAtZero = call(socket, "layout.zones", {{"id", "virtual:0"}})["result"]
                .toObject()["virtual:0"].toObject();
            for (const auto &field : {"x", "y", "width", "height", "rotation"}) {
                QCOMPARE(findZone(zonesAtZero, "ch1")[field], savedCh1[field]);
                QCOMPARE(findZone(zonesAtZero, "ch2")[field], savedCh2[field]);
                QCOMPARE(findZone(zonesAtZero, "ch3")[field], savedCh3[field]);
            }

            QVERIFY(!call(socket, "devices.setProperty", {{"id", "virtual:0"},
                {"property", "ch1Leds"}, {"value", 6}}).contains("error"));
            QTRY_COMPARE(findZone(call(socket, "layout.zones", {{"id", "virtual:0"}})["result"]
                .toObject()["virtual:0"].toObject(), "ch1")["ledCount"].toInt(), 6);
            const auto zonesAfterRegrow = call(socket, "layout.zones", {{"id", "virtual:0"}})["result"]
                .toObject()["virtual:0"].toObject();
            for (const auto &field : {"x", "y", "width", "height", "rotation"}) {
                QCOMPARE(findZone(zonesAfterRegrow, "ch1")[field], savedCh1[field]);
                QCOMPARE(findZone(zonesAfterRegrow, "ch2")[field], savedCh2[field]);
                QCOMPARE(findZone(zonesAfterRegrow, "ch3")[field], savedCh3[field]);
            }
            // All 6 new LEDs of ch1 sample red from ch1's preserved placement, ch2 stays blue.
            QByteArray ch1SixRedCh2Blue(1, char(0xa5));
            for (int i = 0; i < 6; ++i) ch1SixRedCh2Blue.append(QByteArray::fromHex("ff0000"));
            for (int i = 0; i < 2; ++i) ch1SixRedCh2Blue.append(QByteArray::fromHex("0000ff"));
            QTRY_VERIFY(!enumerator.packets("virtual:0").isEmpty()
                        && enumerator.packets("virtual:0").last().bytes == ch1SixRedCh2Blue);

            // Resetting ch3 alone leaves ch1 and ch2 untouched.
            QVERIFY(!call(socket, "layout.reset", {{"id", "virtual:0"}, {"zone", "ch3"}}).contains("error"));
            const auto afterResetCh3 = call(socket, "layout.zones", {{"id", "virtual:0"}})["result"]
                .toObject()["virtual:0"].toObject();
            QCOMPARE(findZone(afterResetCh3, "ch1")["x"], savedCh1["x"]);
            QCOMPARE(findZone(afterResetCh3, "ch2")["x"], savedCh2["x"]);
            QCOMPARE(findZone(afterResetCh3, "ch3")["rotation"], QJsonValue(37.0));

            // Rejoin restores whole placement (37°); re-split keeps saved zone placements!
            const auto rejoined0 = call(socket, "layout.rejoin", {{"id", "virtual:0"}})["result"].toObject();
            QCOMPARE(rejoined0["rotation"].toDouble(), 37.0);
            QVERIFY(!rejoined0["automatic"].toBool());
            QVERIFY(!call(socket, "layout.split", {{"id", "virtual:0"}}).contains("error"));
        }

        // 2. Restart daemon with virtual:0 UNPLUGGED: zone placements survive!
        enumerator.removeEndpoint("virtual:0");
        {
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            const auto zones = call(socket, "layout.zones")["result"].toObject();
            QVERIFY(zones.contains("virtual:0"));
            const auto unplugged = zones["virtual:0"].toObject();
            QCOMPARE(unplugged["connected"], QJsonValue(false));
            QCOMPARE(unplugged["split"], QJsonValue(true));
            QCOMPARE(findZone(unplugged, "ch1")["x"], savedCh1["x"]);
            QCOMPARE(findZone(unplugged, "ch2")["x"], savedCh2["x"]);
        }

        // 3. Replug virtual:0 and restart daemon: split state and zone placements restored and active!
        DeviceEndpoint replugged;
        replugged.bus = "virtual";
        replugged.path = "0";
        enumerator.addEndpoint(replugged);
        {
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QTRY_COMPARE(call(socket, "layout.zones", {{"id", "virtual:0"}})["result"]
                .toObject()["virtual:0"].toObject()["connected"], QJsonValue(true));
            const auto restored = call(socket, "layout.zones", {{"id", "virtual:0"}})["result"]
                .toObject()["virtual:0"].toObject();
            QCOMPARE(restored["split"], QJsonValue(true));
            QCOMPARE(findZone(restored, "ch1")["x"], savedCh1["x"]);
            QCOMPARE(findZone(restored, "ch2")["x"], savedCh2["x"]);
            QByteArray ch1SixRedCh2Blue(1, char(0xa5));
            for (int i = 0; i < 6; ++i) ch1SixRedCh2Blue.append(QByteArray::fromHex("ff0000"));
            for (int i = 0; i < 2; ++i) ch1SixRedCh2Blue.append(QByteArray::fromHex("0000ff"));
            QTRY_VERIFY(!enumerator.packets("virtual:0").isEmpty()
                        && enumerator.packets("virtual:0").last().bytes == ch1SixRedCh2Blue);
        }

        // 4. Failed plugin load (and unzoned plugin split rejection) must not lose placements.
        {
            QTemporaryDir brokenPlugins;
            write(brokenPlugins.filePath("broken.js"), R"JS(
export function Name() { return "Broken"; }
export function Type() { return "virtual"; }
export function Size() { return [1, 1]; }
export function LedNames() { return ["A"]; }
export function LedPositions() { return [[0, 0]]; }
export function Initialize() { throw new Error("boom"); }
export function Render() {}
export function Shutdown() {}
)JS");
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {brokenPlugins.path()});
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QTRY_COMPARE(call(socket, "devices.list")["result"].toArray()[0].toObject()["state"],
                         QJsonValue("failed"));
            QCOMPARE(call(socket, "layout.get")["result"].toObject()["virtual:0"]
                         .toObject()["rotation"].toDouble(), 37.0);
            const auto stillSaved = call(socket, "layout.zones", {{"id", "virtual:0"}})["result"]
                .toObject()["virtual:0"].toObject();
            QCOMPARE(stillSaved["split"], QJsonValue(true));
        }

        // 5. Device without zones rejects layout.split cleanly.
        {
            QTemporaryDir unzonedPlugins;
            write(unzonedPlugins.filePath("plain.js"), R"JS(
export function Name() { return "Plain"; }
export function Type() { return "virtual"; }
export function Size() { return [2, 1]; }
export function LedNames() { return ["A", "B"]; }
export function LedPositions() { return [[0, 0], [1, 0]]; }
export function Initialize() {}
export function Render() {}
export function Shutdown() {}
)JS");
            VirtualEnumerator plainEnum(1);
            Daemon daemon(runtime.filePath("daemon.sock"), &plainEnum, {unzonedPlugins.path()});
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QTRY_COMPARE(call(socket, "devices.list")["result"].toArray()[0].toObject()["state"],
                         QJsonValue("running"));
            QCOMPARE(call(socket, "layout.split", {{"id", "virtual:0"}})["error"].toObject()["code"],
                     QJsonValue("invalid_params"));
        }

        // 6. Corrupt "zones" section in layout.json logs a warning and keeps valid whole placements.
        write(layoutPath, QJsonDocument(QJsonObject{
            {"version", 1},
            {"placements", QJsonObject{{"virtual:0", Layout::json(initialWhole)}}},
            {"zones", QJsonObject{{"virtual:0", QJsonObject{{"split", "corrupt"}}},
                {"virtual:9", QJsonObject{{"split", true}, {"placements", QJsonObject{
                    {"ch1", Layout::json({0.1, 0.2, 0.3, 0.01, 0})}}}}}}}
        }).toJson());
        QFile corruptFile(layoutPath);
        QVERIFY(corruptFile.open(QIODevice::ReadOnly));
        const auto corruptBytes = corruptFile.readAll();
        corruptFile.close();
        {
            QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Invalid saved zone layout.*"));
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QLocalSocket socket;
            socket.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(socket.waitForConnected());
            QCOMPARE(call(socket, "layout.get")["result"].toObject()["virtual:0"]
                         .toObject()["rotation"].toDouble(), 37.0);
            // The next save keeps the other device's zones, and the original file is still around.
            QVERIFY(!call(socket, "layout.set", {{"id", "virtual:0"},
                {"placement", Layout::json(initialWhole)}}).contains("error"));
            QCOMPARE(daemon.m_layoutSettings.state()["zones"].toObject()["virtual:9"].toObject()
                         ["placements"].toObject()["ch1"].toObject()["height"].toDouble(), 0.01);
            QFile backup(layoutPath + ".bad");
            QVERIFY(backup.open(QIODevice::ReadOnly));
            QCOMPARE(backup.readAll(), corruptBytes);
        }
    }

    void layoutZonesCliProcess()
    {
        QTemporaryDir runtime(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/cliz.XXXXXX");
        QVERIFY(runtime.isValid());
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(1);
        Daemon daemon(runtime.filePath("omaneon/daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QTRY_COMPARE(call(socket, "devices.list")["result"].toArray().size(), 1);
        QTRY_COMPARE(call(socket, "devices.list")["result"].toArray()[0].toObject()["state"],
                     QJsonValue("running"));

        const auto binary = QFINDTESTDATA("../build/omaneon");
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("XDG_RUNTIME_DIR", runtime.path());
        const auto runCli = [&](const QStringList &args) {
            QProcess process;
            process.setProcessEnvironment(environment);
            process.start(binary, args);
            QElapsedTimer timer;
            timer.start();
            while (process.state() != QProcess::NotRunning && timer.elapsed() < 5000) {
                QTest::qWait(5);
            }
            if (process.state() != QProcess::NotRunning) {
                process.kill();
                process.waitForFinished();
                return QPair<int, QByteArray>(-1, process.readAllStandardError());
            }
            return QPair<int, QByteArray>(process.exitCode(), process.readAllStandardOutput());
        };

        auto res = runCli({"layout", "zones", "--json"});
        QCOMPARE(res.first, 0);
        auto zonesObj = QJsonDocument::fromJson(res.second).object();
        QCOMPARE(zonesObj["virtual:0"].toObject()["split"], QJsonValue(false));
        QCOMPARE(zonesObj["virtual:0"].toObject()["zones"].toArray().size(), 2);

        res = runCli({"layout", "zones"});
        QCOMPARE(res.first, 0);
        QVERIFY(QString::fromUtf8(res.second).contains("virtual:0\tleft\tLeft\tno\t2"));

        res = runCli({"layout", "virtual:", "--zone", "left", "--name", " Top fans ", "--json"});
        QCOMPARE(res.first, 0);
        const auto named = QJsonDocument::fromJson(res.second).object()["virtual:0"].toObject();
        QCOMPARE(named["split"], false);
        QCOMPARE(named["zones"].toArray().first().toObject()["customName"], "Top fans");
        QCOMPARE(named["zones"].toArray().first().toObject()["name"], "Left");
        res = runCli({"layout", "zones"});
        QCOMPARE(res.first, 0);
        QVERIFY(res.second.contains("virtual:0\tleft\tTop fans\tno\t2"));
        const auto summary = call(socket, "devices.list")["result"].toArray().first().toObject();
        QCOMPARE(summary["zones"].toArray().first().toObject()["customName"], "Top fans");
        const auto setCount = [&](int n) {
            QVERIFY(call(socket, "devices.setProperty", {{"id", "virtual:0"}, {"property", "ledCount"},
                                                        {"value", n}}).contains("result"));
            QTRY_COMPARE(call(socket, "devices.list")["result"].toArray().first().toObject()["ledCount"], n);
        };
        setCount(1);
        res = runCli({"layout", "virtual:0", "--zone", "left", "--name", "Empty header"});
        QCOMPARE(res.first, 0);
        QVERIFY(res.second.contains("virtual:0\tleft\tEmpty header\tno\t0"));
        setCount(4);
        res = runCli({"layout", "virtual:0", "--zone", "left"});
        QCOMPARE(res.first, 0);
        QVERIFY(res.second.contains("virtual:0\tleft\tEmpty header\tno\t2"));
        res = runCli({"layout", "virtual:0", "--zone", "left", "--name", ""});
        QCOMPARE(res.first, 0);
        QVERIFY(res.second.contains("virtual:0\tleft\tLeft\tno\t2"));

        // Prefix resolution works for split, place, reset, rejoin.
        res = runCli({"layout", "split", "virtual:", "--json"});
        QCOMPARE(res.first, 0);
        zonesObj = QJsonDocument::fromJson(res.second).object();
        QCOMPARE(zonesObj["virtual:0"].toObject()["split"], QJsonValue(true));

        res = runCli({"layout", "virtual:", "--zone", "left", "x=0.05", "y=0.1", "rotation=15", "--json"});
        QCOMPARE(res.first, 0);
        zonesObj = QJsonDocument::fromJson(res.second).object();
        const auto leftMoved = zonesObj["virtual:0"].toObject()["zones"].toArray()[0].toObject();
        QCOMPARE(leftMoved["x"].toDouble(), 0.05);
        QCOMPARE(leftMoved["y"].toDouble(), 0.1);
        QCOMPARE(leftMoved["rotation"].toDouble(), 15.0);

        res = runCli({"layout", "virtual:0", "--zone", "left", "--json"});
        QCOMPARE(res.first, 0);
        zonesObj = QJsonDocument::fromJson(res.second).object();
        QCOMPARE(zonesObj["virtual:0"].toObject()["zones"].toArray().size(), 1);
        QCOMPARE(zonesObj["virtual:0"].toObject()["zones"].toArray()[0].toObject()["x"].toDouble(), 0.05);

        res = runCli({"layout", "reset", "virtual:0", "--zone", "left", "--json"});
        QCOMPARE(res.first, 0);
        zonesObj = QJsonDocument::fromJson(res.second).object();
        QCOMPARE(zonesObj["virtual:0"].toObject()["zones"].toArray()[0].toObject()["rotation"].toDouble(), 0.0);

        res = runCli({"layout", "rejoin", "virtual:0", "--json"});
        QCOMPARE(res.first, 0);
        const auto rejoined = QJsonDocument::fromJson(res.second).object();
        QVERIFY(rejoined["virtual:0"].toObject()["automatic"].toBool());
        QCOMPARE(call(socket, "layout.zones", {{"id", "virtual:0"}})["result"]
                     .toObject()["virtual:0"].toObject()["split"], QJsonValue(false));
    }

    void restoreLayouts()
    {
        QTemporaryDir runtime("/tmp/omz.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(2);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        const auto snapshot = [&] {
            return call(socket, "layout.get", {{"includeZones", true}})["result"].toObject();
        };
        QTRY_COMPARE(call(socket, "layout.zones")["result"].toObject().size(), 2);
        const auto initial = snapshot();
        const QJsonObject whole{{"placement", Layout::json({.1, .2, .3, .4, 45})},
                                {"zones", QJsonValue::Null}};
        const auto zone = [](const QString &key, const QJsonObject &placement) {
            return QJsonObject{{"placement", QJsonValue::Null}, {"zones", QJsonObject{
                {"split", true}, {"placements", QJsonObject{{key, placement}}}}}};
        };
        const auto valid = zone("right", Layout::json({-2, 3, 1e-7, .001, 725}));
        const auto restore = [&](const QJsonObject &entry, const QString &id = "virtual:1") {
            return call(socket, "layout.restore", {{"devices", QJsonObject{
                {"virtual:0", whole}, {id, entry}}}});
        };
        QVERIFY(call(socket, "layout.restore").contains("error"));
        QVERIFY(call(socket, "layout.get", {{"includeZones", "yes"}}).contains("error"));
        QCOMPARE(restore(valid, "virtual:9")["error"].toObject()["code"], "device_not_found");
        for (const auto &bad : QList<QJsonObject>{
                 {}, {{"placement", QJsonValue::Null}}, {{"zones", false}, {"placement", QJsonValue::Null}},
                 {{"placement", Layout::json({0, 0, .01, .2, 0})}, {"zones", QJsonValue::Null}},
                 {{"placement", QJsonValue::Null}, {"zones", QJsonObject{
                    {"split", "yes"}, {"placements", QJsonObject{}}}}},
                 zone("missing", Layout::json({})), zone("left", Layout::json({0, 0, 1e-8, .1, 0})),
                 zone("left", Layout::json({4, 0, .1, .1, 0}))}) {
            QCOMPARE(restore(bad)["error"].toObject()["code"], "invalid_params");
            QCOMPARE(snapshot(), initial);
        }
        QVERIFY(restore(valid).contains("result"));
        QCOMPARE(snapshot()["virtual:0"].toObject()["rotation"], 45);
        const auto zones = call(socket, "layout.zones")["result"].toObject()["virtual:1"]
            .toObject()["zones"].toArray();
        QCOMPARE(zones.at(0).toObject()["automatic"], true);
        QCOMPARE(zones.at(1).toObject()["rotation"], 5);
        QVERIFY(!call(socket, "layout.get")["result"].toObject()["virtual:1"].toObject().contains("zoneLayout"));

        DaemonClient client(runtime.filePath("daemon.sock"));
        client.startMonitoring(40);
        LayoutEditor editor;
        QSignalSpy changes(&editor, &LayoutEditor::changed);
        editor.setClient(&client);
        QVERIFY(!changes.isEmpty());
        editor.setSelected("virtual:1");
        QTRY_VERIFY(editor.split() && client.devices().size() == 2);
        editor.select("virtual:1", "left");
        QVERIFY(editor.placement()["automatic"].toBool());
        const auto partial = snapshot();
        editor.manipulate("rotate", 15, 0);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(snapshot() != partial);
        client.undoLayout();
        QTRY_COMPARE(snapshot(), partial);
        client.resetPlacement();
        QTRY_COMPARE(snapshot(), initial);
        client.undoLayout();
        QTRY_COMPARE(snapshot(), partial);
        client.redoLayout();
        QTRY_COMPARE(snapshot(), initial);
        client.undoLayout();
        QTRY_COMPARE(snapshot(), partial);
        // No whole placement exists for this unplugged controller.
        enumerator.removeEndpoint("virtual:1");
        QTRY_VERIFY(editor.absent() && editor.split());
        QVERIFY(editor.selectedZone().isEmpty());
        QCOMPARE(editor.selectedName(), QString("Omaneon Virtual Strip"));
        const auto unplugged = snapshot();
        QCOMPARE(unplugged["virtual:1"].toObject()["zoneNames"].toObject()["right"], "Right");
        editor.toggleSplit();
        QTRY_COMPARE(call(socket, "layout.zones")["result"].toObject()["virtual:1"].toObject()["split"], false);
        client.undoLayout();
        QTRY_COMPARE(snapshot(), unplugged);
        // The zone with a saved placement stays on the canvas and can be edited.
        editor.select("virtual:1", "right");
        QCOMPARE(editor.selectedZone(), "right");
        QCOMPARE(editor.selectedName(), "Omaneon Virtual Strip · Right");
        bool foundRight = false;
        for (const auto &value : editor.rows()) {
            const auto row = value.toMap();
            if (row["zone"] == "right") {
                QCOMPARE(row["empty"], false);
                foundRight = true;
            }
        }
        QVERIFY(foundRight);
        editor.manipulate("rotate", 15, 0);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QCOMPARE(call(socket, "layout.zones")["result"].toObject()["virtual:1"].toObject()["zones"]
            .toArray().last().toObject()["rotation"], 15);

        const QJsonObject nothing{{"placement", QJsonValue::Null}, {"zones", QJsonObject{
            {"split", false}, {"placements", QJsonObject{}}}}};
        QVERIFY(call(socket, "layout.restore", {{"devices", QJsonObject{{"virtual:1", nothing}}}}).contains("result"));
        QVERIFY(!daemon.m_layout.zones.contains("virtual:1"));

        // A device plugged in later takes its place in the daemon's order at once.
        DeviceEndpoint endpoint;
        endpoint.bus = "virtual";
        endpoint.path = "1";
        enumerator.addEndpoint(endpoint);
        QTRY_COMPARE(client.devices().size(), 2);
        enumerator.removeEndpoint("virtual:0");
        QTRY_COMPARE(client.devices().size(), 1);
        bool ordered = true;
        connect(&client, &DaemonClient::changed, &editor, [&] {
            ordered &= client.devices().size() < 2 || client.devices().first().toMap()["id"] == "virtual:0";
        });
        endpoint.path = "0";
        enumerator.addEndpoint(endpoint);
        QTRY_COMPARE(client.devices().size(), 2);
        QVERIFY(ordered);
    }

    void windowGroups() { windowLayout(true); }
    void windowZones() { windowLayout(false); }

private:
    void windowLayout(bool groups)
    {
        QTemporaryDir runtime("/tmp/omz.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(groups ? 3 : 1);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QVERIFY(call(socket, "effect.set", {{"id", "gradient"}}).contains("result"));
        QVERIFY(call(socket, "output.set", {{"gamma", 1}}).contains("result"));
        const QString id = "virtual:0";
        const auto snapshot = [&] {
            return call(socket, "layout.get", {{"includeZones", true}, {"includeGroups", groups}})["result"].toObject();
        };
        const auto zones = [&] {
            return call(socket, "layout.zones")["result"].toObject()[id].toObject();
        };
        Theme theme(runtime.path(), nullptr, "/nonexistent/hyprctl");
        // Only metadata is translated, even if user text is also a catalog key.
        write(runtime.filePath("en.json"), R"({"Top fans":"Translated","Left":"Left side"})");
        Translator translator(runtime.filePath("language"), runtime.path());
        DaemonClient client(runtime.filePath("daemon.sock"));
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
        auto *editor = window->findChild<LayoutEditor *>("layoutEditor");
        QVERIFY(editor);
        std::function<QQuickItem *(QQuickItem *, const QString &)> find =
            [&](QQuickItem *item, const QString &name) -> QQuickItem * {
            if (item->objectName() == name) {
                return item;
            }
            for (auto *child : item->childItems()) {
                if (auto *found = find(child, name)) {
                    return found;
                }
            }
            return nullptr;
        };
        const auto item = [&](const QString &name) { return find(window->contentItem(), name); };
        const auto click = [&](const QString &name) {
            QTRY_VERIFY2(item(name) && item(name)->isVisible(), qPrintable(name));
            auto *button = item(name);
            QTest::qWait(50);
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                              button->mapToScene(button->boundingRect().center()).toPoint());
        };
        const auto point = [&](double x, double y) {
            return editor->mapToScene(QPointF(x * editor->width(), y * editor->height())).toPoint();
        };
        const auto key = [&](Qt::Key key, Qt::KeyboardModifiers mods = {}) {
            editor->forceActiveFocus();
            QTest::keyClick(window, key, mods);
        };
        const auto action = [&](const std::function<void()> &run) {
            QTRY_COMPARE(client.m_layoutPending, 0);
            const auto before = snapshot();
            const auto count = client.m_undo.size();
            run();
            QTRY_COMPARE(client.m_layoutPending, 0);
            QCOMPARE(client.m_undo.size(), count + 1);
            const auto after = snapshot();
            QVERIFY(before != after);
            key(Qt::Key_Z, Qt::ControlModifier);
            QTRY_COMPARE(snapshot(), before);
            key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
            QTRY_COMPARE(snapshot(), after);
            QCOMPARE(client.m_undo.size(), count + 1);
        };
        QTRY_VERIFY(!client.previewImage().isNull() && client.devices().size() == (groups ? 3 : 1));
        if (groups) {
            const auto mouse = [&](double x, double y, Qt::KeyboardModifiers mods = {}) {
                QTest::mouseClick(window, Qt::LeftButton, mods, point(x, y));
            };
            const auto dir = QDir(QFINDTESTDATA("../build")).filePath("screenshots");
            QVERIFY(QDir().mkpath(dir));
            const auto capture = [&](const QString &state) {
                QTest::mouseMove(window, {1, 1});
                for (const auto &size : {QSize(1160, 800), QSize(640, 460)}) {
                    window->resize(size);
                    if (size.width() == 640) {
                        window->setProperty("compactTab", "inspector");
                    }
                    QTest::qWait(120);
                    QCOMPARE(window->size(), size);
                    QVERIFY(window->grabWindow().save(dir + QString("/%1-%2x%3.png")
                        .arg(state).arg(size.width()).arg(size.height())));
                }
                window->resize(1160, 800);
                QTest::qWait(80);
            };
            QTRY_COMPARE(client.layout().size(), 3);
            mouse(.25, .25);
            mouse(.75, .25, Qt::ShiftModifier);
            QCOMPARE(editor->selectionCount(), 2);
            mouse(.25, .25, Qt::ShiftModifier);
            QCOMPARE(editor->selectionCount(), 1);
            mouse(.5, .1);
            QCOMPARE(editor->selectionCount(), 0);
            QTest::mousePress(window, Qt::LeftButton, {}, point(.03, .05));
            QTest::mouseMove(window, point(.95, .4));
            QTest::mouseRelease(window, Qt::LeftButton, {}, point(.95, .4));
            QCOMPARE(editor->selectionCount(), 2);
            QVERIFY(item("lightsDevice-virtual:0")->property("selected").toBool());
            QVERIFY(item("lightsDevice-virtual:1")->property("selected").toBool());
            QVERIFY(!item("inspectorDeviceSection")->isVisible());
            capture("multi-selection");
            action([&] { key(Qt::Key_Down); });
            key(Qt::Key_Escape);
            key(Qt::Key_Tab);
            key(Qt::Key_N);
            QCOMPARE(editor->selectionCount(), 2);
            key(Qt::Key_N, Qt::ShiftModifier);
            QCOMPARE(editor->selected(), "virtual:2");
            QCOMPARE(editor->selectionCount(), 2);
            const auto beforeGroup = snapshot().value("devices");
            action([&] { key(Qt::Key_G, Qt::ControlModifier); });
            QCOMPARE(snapshot()["devices"], beforeGroup);
            QCOMPARE(editor->groupName(), "Group 1");
            action([&] {
                item("groupName")->forceActiveFocus();
                QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
                for (const auto c : QByteArray("case fans")) {
                    QTest::keyClick(window, c);
                }
                QTest::keyClick(window, Qt::Key_Return);
            });
            QCOMPARE(editor->groupName(), "case fans");
            key(Qt::Key_Escape);
            click("lightsDevice-virtual:0");
            QCOMPARE(editor->selectionCount(), 2);
            capture("group");
            const auto dragStart = snapshot();
            QTest::mousePress(window, Qt::LeftButton, {}, point(.25, .275));
            QTest::mouseMove(window, point(.3, .3));
            QVERIFY(client.layoutDragging());
            key(Qt::Key_I);
            QVERIFY(!client.layoutDragging());
            QTest::mouseRelease(window, Qt::LeftButton, {}, point(.3, .3));
            QCOMPARE(snapshot(), dragStart);
            click("lightsDevice-virtual:0");
            action([&] {
                const auto before = snapshot();
                QTest::mousePress(window, Qt::LeftButton, {}, point(.25, .275));
                QTest::mouseMove(window, point(.98, .98));
                QTest::mouseMove(window, point(.35, .35));
                QVERIFY(client.layoutDragging());
                QTest::qWait(120);
                QCOMPARE(snapshot(), before);
                QTest::mouseRelease(window, Qt::LeftButton, {}, point(.35, .35));
            });
            const auto moved = snapshot()["devices"].toObject();
            QCOMPARE(moved[id].toObject()["x"].toDouble(), .15);
            QCOMPARE(moved["virtual:2"].toObject()["x"].toDouble(), .4);
            // Save while the pointer is still down. Later motion cannot alter the snapshot.
            QTest::mousePress(window, Qt::LeftButton, {}, point(.35, .35));
            QTest::mouseMove(window, point(.4, .35));
            QVERIFY(client.layoutDragging());
            client.profile("save", "Grouped");
            QVERIFY(!client.layoutDragging());
            QTest::mouseMove(window, point(.6, .35));
            QTest::mouseRelease(window, Qt::LeftButton, {}, point(.6, .35));
            QTRY_VERIFY(!client.profileBusy());
            const auto saved = snapshot();
            QCOMPARE(saved["devices"].toObject()[id].toObject()["x"].toDouble(), .2);
            QCOMPARE(saved["devices"].toObject()["virtual:2"].toObject()["x"].toDouble(), .45);
            key(Qt::Key_G, Qt::ControlModifier | Qt::ShiftModifier);
            client.profile("apply", "Grouped");
            QTRY_VERIFY(!client.profileBusy() && !client.groups().isEmpty());
            QCOMPARE(snapshot(), saved);
            QVERIFY(!client.canUndoLayout() && !client.canRedoLayout());
            action([&] { key(Qt::Key_Plus); });
            action([&] { key(Qt::Key_BracketRight); });
            action([&] { key(Qt::Key_0); });
            QCOMPARE(editor->groupName(), "case fans");
            mouse(.5, .75, Qt::ControlModifier);
            QCOMPARE(editor->selectionCount(), 1);
            QCOMPARE(editor->selected(), "virtual:2");
            capture("group-member");
            key(Qt::Key_Escape);
            mouse(.25, .25);
            QCOMPARE(editor->selectionCount(), 2);
            key(Qt::Key_I);
            QCOMPARE(editor->selectionCount(), 1);
            QCOMPARE(editor->selected(), id);
            action([&] { key(Qt::Key_S); });
            QVERIFY(client.groups().isEmpty());
            key(Qt::Key_Tab);
            key(Qt::Key_N);
            key(Qt::Key_N);
            QCOMPARE(editor->selectionCount(), 3);
            action([&] { click("groupButton"); });
            action([&] { key(Qt::Key_Right); });
            action([&] { key(Qt::Key_0); });
            action([&] { click("ungroupButton"); });
            action([&] { key(Qt::Key_G, Qt::ControlModifier); });
            action([&] { key(Qt::Key_G, Qt::ControlModifier | Qt::ShiftModifier); });
            key(Qt::Key_G, Qt::ControlModifier);
            click("lightsDevice-virtual:0");
            action([&] { key(Qt::Key_S); });
            QVERIFY(client.groups().isEmpty());
            client.undoLayout();
            QTRY_COMPARE(client.groups().size(), 1);
            action([&] { click("resetPlacementButton"); });
            QVERIFY(client.groups().isEmpty());

            key(Qt::Key_N);
            key(Qt::Key_N);
            key(Qt::Key_G, Qt::ControlModifier);
            QCOMPARE(editor->selectionCount(), 3);
            action([&] {
                Layout::Items items;
                const auto entries = client.layout();
                for (auto it = entries.begin(); it != entries.end(); ++it) {
                    Placement p;
                    QVERIFY(Layout::placementFromJson(Layout::geometry(it.value().toMap()), &p, nullptr));
                    items.insert({it.key(), {}}, p);
                }
                const auto box = Layout::bounds(items);
                QTest::mousePress(window, Qt::LeftButton, {}, point(box.x, box.y));
                QTest::mouseMove(window, point(box.x + .1, box.y + .1));
                QTest::mouseRelease(window, Qt::LeftButton, {}, point(box.x + .1, box.y + .1));
            });
            key(Qt::Key_0);
            item("groupName")->forceActiveFocus();
            QTest::keyClick(window, Qt::Key_X);
            QTest::keyClick(window, Qt::Key_G, Qt::ControlModifier | Qt::ShiftModifier);
            QCOMPARE(client.groups().size(), 1);
            QTest::keyClick(window, Qt::Key_Escape);
            editor->forceActiveFocus();
            mouse(.25, .25, Qt::ControlModifier);
            mouse(.75, .25, Qt::ControlModifier | Qt::ShiftModifier);
            QCOMPARE(editor->selectionCount(), 2);
            QVERIFY(editor->groupName().isEmpty() && editor->canGroup());

            // Changes made by another client while the window holds older edits.
            const auto external = [&](const Layout::Groups &groups) {
                QVERIFY(call(socket, "layout.restore", {{"devices", QJsonObject{}},
                    {"groups", Layout::groupsToJson(groups)}}).contains("result"));
                QTRY_COMPARE(client.groups(), groups);
            };
            mouse(.25, .25, Qt::ControlModifier);
            const auto whole = client.groups().first();
            external({{QString(32, 'a'), whole}});
            QCOMPARE(editor->selectionCount(), 1);
            key(Qt::Key_G, Qt::ControlModifier | Qt::ShiftModifier);
            QTRY_COMPARE(client.m_layoutPending, 0);
            QVERIFY(call(socket, "layout.split", {{"id", id}}).contains("result"));
            QTRY_VERIFY(editor->split());
            client.undoLayout();
            QTRY_COMPARE(client.m_layoutPending, 0);
            QCOMPARE(client.groups().first().members.size(), 2);
            QCOMPARE(snapshot()["groups"].toObject(), Layout::groupsToJson(client.groups()));
            client.toggleSplit(id);
            client.toggleSplit(id);
            QTRY_COMPARE(client.m_layoutPending, 0);
            external({{QString(32, 'b'), {"Mixed", {{id, "left"}, {"virtual:1", {}}}}}});
            client.undoLayout();
            QVERIFY(client.groups().isEmpty());
            QTRY_COMPARE(client.m_layoutPending, 0);
            QVERIFY(snapshot()["groups"].toObject().isEmpty());
            window->resize(640, 460);
            window->setProperty("helpVisible", true);
            QTest::qWait(100);
            auto *help = item("shortcutHelp");
            auto *search = item("shortcutSearch");
            auto *list = item("shortcutList");
            QVERIFY(help && help->isVisible());
            QVERIFY(window->contentItem()->boundingRect().contains(help->mapRectToScene(help->boundingRect())));
            QVERIFY(search && search->hasActiveFocus());
            QVERIFY(list && list->isVisible() && list->property("count").toInt() > 0);
            QVERIFY(list->height() > 0 && list->property("contentHeight").toReal() > list->height());
            QCOMPARE(warnings.size(), 0);
            return;
        }

        click("lightsDevice-virtual:0");
        QCOMPARE(editor->selected(), id);
        QTRY_VERIFY(editor->canSplit());
        action([&] { click("splitButton"); });
        QVERIFY(editor->split());
        QCOMPARE(zones()["split"], true);
        // action() ends with redo, which starts folded; unfold through the row arrow.
        QCOMPARE(editor->rows().size(), 1);
        click("lightsFold-virtual:0");
        QCOMPARE(editor->rows().size(), 3);
        QVERIFY(item("inspectorDeviceBrightness")->isVisible());
        QVERIFY(item("setupDeviceButton")->isVisible());
        key(Qt::Key_Tab);
        QCOMPARE(editor->selectedZone(), "left");
        QCOMPARE(editor->selectedName(), "Omaneon Virtual Strip · Left side");
        click("lightsZone-virtual:0-right");
        QCOMPARE(editor->selectedZone(), "right");
        QCOMPARE(item("inspectorTitle")->property("text").toString(), "Omaneon Virtual Strip · Right");
        auto *field = item("zoneName");
        QVERIFY(field && field->isVisible());
        QVERIFY(field->property("text").toString().isEmpty());
        key(Qt::Key_F2);
        QVERIFY(field->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Q);
        QTest::keyClick(window, Qt::Key_P, Qt::ControlModifier);
        QVERIFY(field->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(editor->split());
        QTest::keyClick(window, Qt::Key_X);
        const QJsonObject patch{{"customZoneNames", QJsonObject{{"right", "External"}}}};
        QVERIFY(call(socket, "layout.restore", {{"devices", QJsonObject{{id, patch}}}}).contains("result"));
        QTRY_COMPARE(editor->customZoneName(), "External");
        QCOMPARE(field->property("text").toString(), "x");
        editor->select(id, "left");
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(editor->customZoneName().isEmpty());
        QCOMPARE(zones()["zones"].toArray().at(1).toObject()["customName"], "External");
        editor->select(id, "right");
        action([&] {
            click("zoneName");
            QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
            QTest::keyClick(window, Qt::Key_Backspace);
            QTest::keyClick(window, Qt::Key_Return);
        });
        QCOMPARE(editor->selectedName(), "Omaneon Virtual Strip · Right");
        QVERIFY(!zones()["zones"].toArray().at(1).toObject().contains("customName"));

        // Undo works right after Enter, while the field still has the focus.
        QTRY_COMPARE(client.m_layoutPending, 0);
        const auto placed = snapshot();
        auto *x = item("placement-x");
        x->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_1);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(snapshot() != placed);
        QVERIFY(x->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(snapshot(), placed);
        const auto right = zones()["zones"].toArray().at(1);
        const auto start = point(.375, .5);
        const auto end = point(.2, .25);
        action([&] {
            QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
            QTest::mouseMove(window, point(.3, .35));
            QTest::mouseMove(window, end);
            QVERIFY(client.layoutDragging());
            QTest::qWait(100);
            QCOMPARE(zones()["zones"].toArray()[0].toObject()["x"], .25);
            QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, end);
        });
        QCOMPARE(editor->selectedZone(), "left");
        QVERIFY(item("lightsZone-virtual:0-left")->property("selected").toBool());
        const auto moved = zones()["zones"].toArray();
        QCOMPARE(moved[1], right);
        QCOMPARE(moved[0].toObject()["x"], .075);
        QCOMPARE(moved[0].toObject()["y"], .15);
        const auto device = QJsonObject::fromVariantMap(client.devices().first().toMap());
        const auto image = client.previewImage();
        const auto colors = Sampler::sampleZones(image, device, {{"left", {.075, .15, .25, .2, 0}}},
                                                {.25, .4, .5, .2, 0});
        QByteArray packet(1, char(0xa5));
        for (const auto color : colors) {
            packet += char(qRed(color));
            packet += char(qGreen(color));
            packet += char(qBlue(color));
        }
        QTRY_VERIFY(!enumerator.packets(id).isEmpty() && enumerator.packets(id).last().bytes == packet);
        action([&] { key(Qt::Key_W, Qt::ShiftModifier); });
        action([&] { key(Qt::Key_BracketRight); });
        action([&] { key(Qt::Key_Plus); });
        action([&] {
            QWheelEvent event(end, window->mapToGlobal(end), {}, {0, 120}, Qt::NoButton,
                              Qt::ControlModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(window, &event);
            QVERIFY(event.isAccepted());
        });
        action([&] { key(Qt::Key_0); });
        QCOMPARE(zones()["zones"].toArray()[1], right);
        action([&] { key(Qt::Key_Down); });
        action([&] { QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, start); });
        QCOMPARE(zones()["zones"].toArray()[1], right);
        action([&] { key(Qt::Key_Down); });
        action([&] { key(Qt::Key_S); });
        QVERIFY(!editor->split());
        action([&] { key(Qt::Key_S); });
        click("lightsDevice-virtual:0");
        QVERIFY(editor->selectedZone().isEmpty());
        action([&] { click("resetPlacementButton"); });
        QVERIFY(!editor->split());
        client.undoLayout();
        QTRY_VERIFY(editor->split());
        action([&] { click("resetAllPlacementButton"); });
        client.undoLayout();
        QTRY_VERIFY(editor->split());

        // Save commits a live drag before the profile snapshot, even before mouse release.
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, point(.625, .5));
        QTest::mouseMove(window, point(.7, .7));
        QVERIFY(client.layoutDragging());
        client.profile("save", "Zones");
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, point(.7, .7));
        QTRY_VERIFY(!client.profileBusy());
        QCOMPARE(zones()["zones"].toArray()[1].toObject()["x"], .575);
        client.setPlacement(id, Layout::json({.6, .6, .25, .2, 15}).toVariantMap(), false, "right");
        client.profile("update", "Zones");
        QTRY_VERIFY(!client.profileBusy());
        const auto saved = snapshot();
        QCOMPARE(zones()["zones"].toArray()[1].toObject()["rotation"], 15);
        key(Qt::Key_S);
        client.profile("apply", "Zones");
        QTRY_VERIFY(!client.profileBusy() && editor->split());
        QCOMPARE(snapshot(), saved);
        QVERIFY(!client.canUndoLayout() && !client.canRedoLayout());

        const auto dir = QDir(QFINDTESTDATA("../build")).filePath("screenshots");
        QVERIFY(QDir().mkpath(dir));
        key(Qt::Key_Tab);
        QTest::mouseMove(window, {1, 1});
        QTest::qWait(150);
        QVERIFY(window->grabWindow().save(dir + "/zones-both-1160x800.png"));

        const auto overlap = Layout::json({.6, .6, .25, .2, 15});
        QVERIFY(call(socket, "layout.set", {{"id", id}, {"zone", "left"}, {"placement", overlap}})
                    .contains("result"));
        QTRY_COMPARE(editor->placement()["x"].toDouble(), .6);
        const auto center = point(.725, .7);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center);
        QCOMPARE(editor->selectedZone(), "right");
        const auto overlapping = snapshot();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, center);
        QTest::mouseMove(window, point(.5, .5));
        QVERIFY(client.layoutDragging());
        key(Qt::Key_Tab);
        QVERIFY(!client.layoutDragging());
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, point(.5, .5));
        QCOMPARE(editor->selectedZone(), "left");
        QCOMPARE(snapshot(), overlapping);

        const auto tiny = Layout::json({-2, 3, 1e-7, .001, 15});
        QVERIFY(call(socket, "layout.set", {{"id", id}, {"zone", "left"}, {"placement", tiny}})
                    .contains("result"));
        QTRY_COMPARE(editor->placement()["width"].toDouble(), 1e-7);
        QCOMPARE(item("placement-width")->property("text").toDouble(), 1e-7);
        action([&] {
            item("placement-height")->forceActiveFocus();
            QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
            for (const auto digit : QByteArray("0.0002")) {
                QTest::keyClick(window, digit);
            }
            QTest::keyClick(window, Qt::Key_Return);
        });
        QCOMPARE(editor->placement()["height"].toDouble(), .0002);
        action([&] { key(Qt::Key_Right, Qt::AltModifier); });
        QCOMPARE(editor->placement()["x"].toDouble(), -1.9975);
        QCOMPARE(editor->placement()["width"].toDouble(), 1e-7);
        QCOMPARE(editor->placement()["y"].toDouble(), 3.);
        action([&] { key(Qt::Key_H, Qt::ShiftModifier); });
        QCOMPARE(editor->placement()["width"].toDouble(), 1e-7);
        const auto beforeEmpty = zones()["zones"].toArray()[0].toObject();
        client.setParameter(id, "ledCount", 1);
        QTRY_VERIFY(editor->selectedZone().isEmpty());
        QTRY_VERIFY(!item("lightsZone-virtual:0-left")->isEnabled());
        key(Qt::Key_Tab);
        QCOMPARE(editor->selectedZone(), "right");
        key(Qt::Key_Tab);
        QCOMPARE(editor->selectedZone(), "right");
        QCOMPARE(zones()["zones"].toArray()[0].toObject()["width"], beforeEmpty["width"]);
        client.profile("update", "Zones");
        QTRY_VERIFY(!client.profileBusy());
        QTest::mouseMove(window, point(.725, .7));
        action([&] {
            key(Qt::Key_F2);
            QVERIFY(field->hasActiveFocus());
            for (const auto c : QByteArray("Top fans")) {
                QTest::keyClick(window, c);
            }
            QTest::keyClick(window, Qt::Key_Return);
        });
        QCOMPARE(call(socket, "status")["result"].toObject()["unsavedChanges"], false);
        QCOMPARE(editor->selectedName(), "Omaneon Virtual Strip · Top fans");
        QCOMPARE(editor->hoverName(), editor->selectedName());
        QCOMPARE(item("inspectorTitle")->property("text").toString(), editor->selectedName());
        QCOMPARE(item("lightsZone-virtual:0-right")->property("label").toString(), "Top fans");
        QCOMPARE(field->property("text").toString(), "Top fans");
        QTest::mouseMove(window, {1, 1});
        QTest::qWait(150);
        QVERIFY(window->grabWindow().save(dir + "/zones-1160x800.png"));
        window->resize(640, 460);
        QTest::qWait(150);
        QCOMPARE(window->size(), QSize(640, 460));
        click("compactTabInspector");
        QTest::qWait(150);
        QVERIFY(window->grabWindow().save(dir + "/zones-640x460-inspector.png"));
        click("compactTabDevices");
        QTest::qWait(150);
        QVERIFY(window->grabWindow().save(dir + "/zones-640x460.png"));
        click("lightsDevice-virtual:0");
        click("splitButton");
        QVERIFY(!editor->split());
        key(Qt::Key_S);
        key(Qt::Key_Tab);
        QCOMPARE(editor->selectedZone(), "right");
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(call(socket, "layout.rejoin", {{"id", id}}).contains("result"));
        QTRY_VERIFY(!editor->split() && editor->selectedZone().isEmpty());
        QCOMPARE(warnings.size(), 0);
    }

private slots:
    void window()
    {
        QTemporaryDir runtime("/tmp/omp.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        QFile plugin(plugins.filePath("virtual.js"));
        QVERIFY(plugin.open(QIODevice::ReadOnly));
        auto source = plugin.readAll();
        plugin.close();
        source.replace("export function Render() {", "export function Render() {\n"
            "if (!enabled) throw new Error(\"Mystic Light short feature write\");");
        write(plugins.filePath("virtual.js"), source);
        VirtualEnumerator enumerator(2);
        auto daemon = std::make_unique<Daemon>(runtime.filePath("daemon.sock"), &enumerator,
                                               QStringList{plugins.path()});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        Theme theme(runtime.path(), nullptr, "/nonexistent/hyprctl");
        QVERIFY(QFile::copy(QFINDTESTDATA("../src/i18n/en.json"), runtime.filePath("en.json")));
        Translator translator(runtime.filePath("language"), runtime.path());
        qApp->installTranslator(&translator);
        DaemonClient client(runtime.filePath("daemon.sock"));
        client.startMonitoring(100);
        QQmlApplicationEngine engine;
        connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        QList<QQmlError> warnings;
        connect(&engine, &QQmlEngine::warnings, this,
                [&](const QList<QQmlError> &errors) { warnings.append(errors); });
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QTRY_COMPARE(client.effects().size(), 7);
        QTRY_VERIFY(!client.preview().isEmpty());
        QTRY_COMPARE(client.devices().size(), 2);
        QTest::qWait(200);
        window->setHeight(1100);
        QTest::qWait(150);
        std::function<QQuickItem *(QQuickItem *, const QString &)> findItem =
            [&](QQuickItem *item, const QString &name) -> QQuickItem * {
            if (item->objectName() == name) {
                return item;
            }
            for (auto *child : item->childItems()) {
                if (auto *found = findItem(child, name)) {
                    return found;
                }
            }
            return nullptr;
        };
        auto clickItem = [&](const QString &name) {
            auto *item = findItem(window->contentItem(), name);
            QVERIFY2(item, qPrintable("Missing item: " + name));
            QTRY_VERIFY2(item->isVisible(), qPrintable("Hidden item: " + name));
            const auto pt = item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pt.toPoint());
        };
        auto *toggle = findItem(window->contentItem(), "themeToggle");
        QVERIFY(toggle);
        QVERIFY(toggle->property("checked").toBool());
        const auto togglePoint = toggle->mapToScene(QPointF(toggle->width() / 2, toggle->height() / 2));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, togglePoint.toPoint());
        QTRY_VERIFY(!client.effect().value("parameters").toList().first().toMap().contains("linked"));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, togglePoint.toPoint());
        QTRY_COMPARE(client.effect().value("parameters").toList().first().toMap().value("linked").toString(),
                     QString("accent"));
        QTest::qWait(150);
        QCOMPARE(window->grabWindow().pixelColor(35, 12), QColor(theme.background()));
        QVERIFY(window->grabWindow().save(QFINDTESTDATA("../build/tests") + "/window-theme.png"));

        // Global output and per-device output correction live on the Devices page.
        clickItem("navDevices");
        QTest::qWait(150);
        auto *saturation = findItem(window->contentItem(), "output--saturation");
        QVERIFY(saturation);
        QVERIFY(saturation->isVisible());
        client.setOutput({}, "red", .8);
        client.setOutput({}, "green", .7);
        client.setOutput({}, "blue", .6);
        QTRY_COMPARE(client.output().value("blue").toDouble(), .6);
        client.resetWhiteBalance();
        QTRY_COMPARE(client.output().value("red").toDouble(), 1.0);
        QCOMPARE(client.output().value("green").toDouble(), 1.0);
        QCOMPARE(client.output().value("blue").toDouble(), 1.0);
        QCOMPARE(client.output().value("gamma").toDouble(), 2.2);
        QVERIFY(window->grabWindow().save(QFINDTESTDATA("../build/tests") + "/window-output.png"));

        clickItem("deviceList-virtual:0");
        QTest::qWait(150);
        client.setOutput("virtual:0", "red", .75);
        QTRY_COMPARE(client.output().value("devices").toMap().value("virtual:0")
                         .toMap().value("red").toDouble(), .75);
        QTest::qWait(150);
        QVERIFY(window->grabWindow().save(QFINDTESTDATA("../build/tests") + "/window-advanced.png"));
        auto *redSlider = findItem(window->contentItem(), "output-virtual:0-red");
        QVERIFY(redSlider);
        QVERIFY(redSlider->isEnabled());
        redSlider->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Right);
        QTRY_COMPARE(client.output().value("devices").toMap().value("virtual:0")
                         .toMap().value("red").toDouble(), .76);
        client.setOutput("virtual:0", "red", QVariant());
        QTRY_VERIFY(client.output().value("devices").toMap().isEmpty());
        clickItem("navLights");
        window->setHeight(800);
        QTest::qWait(150);

        client.selectEffect("rainbow");
        QTRY_COMPARE(client.effect().value("id").toString(), QString("rainbow"));
        client.setParameter({}, "speed", 2);
        QTRY_COMPARE(parameter(QJsonObject::fromVariantMap(client.effect()), "speed"), QJsonValue(2));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        // Layout dots and packets are compared to the uncorrected sampled canvas here.
        QVERIFY(!call(socket, "output.set", {{"gamma", 1.0}}).contains("error"));
        QCOMPARE(parameter(call(socket, "effect.get").value("result").toObject(), "speed"), QJsonValue(2));
        auto *editor = window->findChild<LayoutEditor *>("layoutEditor");
        QVERIFY(editor);
        editor->setSelected("virtual:0");
        QTest::qWait(150);
        auto *xField = findItem(window->contentItem(), "placement-x");
        QVERIFY(xField);
        xField->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        for (const auto key : QByteArray("0.1234")) {
            QTest::keyClick(window, key);
        }
        QTest::qWait(350);
        QCOMPARE(xField->property("text").toString(), QString("0.1234"));
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(editor->placement()["x"].toDouble(), .1234);
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        for (const auto key : QByteArray("0.9")) {
            QTest::keyClick(window, key);
        }
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(xField->property("text").toString(), QString("0.1234"));
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_Backspace);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(xField->property("text").toString(), QString("0.1234"));
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        for (const auto key : QByteArray("0.2")) {
            QTest::keyClick(window, key);
        }
        editor->forceActiveFocus();
        QTRY_COMPARE(editor->placement()["x"].toDouble(), .2);
        auto *widthField = findItem(window->contentItem(), "placement-width");
        QVERIFY(widthField);
        const auto width = editor->placement()["width"];
        widthField->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_Minus);
        QTest::keyClick(window, Qt::Key_1);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(editor->placement()["width"], width);
        QCOMPARE(widthField->property("text").toString(), QString::number(width.toDouble(), 'f', 4));
        client.resetPlacement("virtual:0");
        QTRY_VERIFY(editor->placement()["automatic"].toBool());
        const auto image = window->grabWindow();
        QVERIFY(!image.isNull());
        QVERIFY(image.save(QFINDTESTDATA("../build/tests") + "/window.png"));
        editor->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Right);
        QTRY_COMPARE(editor->placement().value("x").toDouble(), 0.075);
        QTest::keyClick(window, Qt::Key_BracketRight);
        QTRY_COMPARE(editor->placement().value("rotation").toDouble(), 15.0);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor->placement().value("rotation").toDouble(), 0.0);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor->placement().value("x").toDouble(), 0.05);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(editor->placement().value("x").toDouble(), 0.075);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(editor->placement().value("rotation").toDouble(), 15.0);
        QTest::keyClick(window, Qt::Key_0);
        QTRY_VERIFY(editor->placement().value("automatic").toBool());
        QTest::keyClick(window, Qt::Key_Tab, Qt::ControlModifier);
        QVERIFY(!editor->hasActiveFocus());
        editor->manipulate("move", 0.1, 0.1, true);
        editor->manipulate("rotate", 30, 0, true);
        editor->manipulate("resize", -0.3, -0.1, false);
        QTRY_COMPARE(call(socket, "layout.get").value("result").toObject()["virtual:0"]
                         .toObject()["rotation"], QJsonValue(30));
        // Undo may already have committed a file while the last layout.set is waiting to flush.
        const auto savedRotation = [] {
            QFile file(qEnvironmentVariable("OMANEON_CONFIG_DIR") + "/layout.json");
            if (!file.open(QIODevice::ReadOnly)) {
                return QJsonValue{};
            }
            const auto saved = QJsonDocument::fromJson(file.readAll()).object()["placements"].toObject();
            return saved.value("virtual:0").toObject().value("rotation");
        };
        QTRY_COMPARE(savedRotation(), QJsonValue(30));
        client.selectEffect("gradient");
        QTRY_COMPARE(client.effect().value("id").toString(), QString("gradient"));
        QTest::qWait(150);
        const auto canvas = call(socket, "canvas.get").value("result").toObject();
        const auto gradient = QImage::fromData(QByteArray::fromBase64(canvas["data"].toString().toLatin1()));
        Layout decoded;
        auto placed = QJsonObject::fromVariantMap(editor->placement());
        placed.remove("automatic");
        placed.remove("name");
        placed.remove("connected");
        QVERIFY(Layout::fromJson({{"virtual:0", placed}}, &decoded, &error));
        const auto device = QJsonObject::fromVariantMap(client.devices()[0].toMap());
        const auto colors = Sampler::sample(gradient, device, decoded.placements["virtual:0"]);
        QByteArray packet(1, char(0xa5));
        for (const auto rgb : colors) {
            packet.append(char(qRed(rgb)));
            packet.append(char(qGreen(rgb)));
            packet.append(char(qBlue(rgb)));
        }
        QTRY_VERIFY(!enumerator.packets("virtual:0").isEmpty()
                     && enumerator.packets("virtual:0").last().bytes == packet);
        QTest::qWait(150);
        QVERIFY(window->grabWindow().save(QFINDTESTDATA("../build/tests") + "/window-layout.png"));
        window->resize(640, 460);
        editor->forceActiveFocus();
        QTest::qWait(150);
        QCOMPARE(window->size(), QSize(640, 460));
        QVERIFY(window->grabWindow().save(QFINDTESTDATA("../build/tests") + "/window-small.png"));
        window->resize(1160, 800);
        // A temporary catalog is deliberately never shipped with the application.
        write(runtime.filePath("fr.json"), R"({"LED count":"Nombre de LED",
            "Mystic Light short feature write":"Ecriture incomplete",
            "Device error: %1":"Erreur appareil : %1",
            "Omaneon Virtual Strip":"Bande virtuelle",
            "Rainbow wave":"Vague arc-en-ciel"})");
        write(runtime.filePath("language"), "fr\n");
        QTRY_COMPARE(translator.language(), QString("fr"));
        auto *effectName = findItem(window->contentItem(), "effectName-rainbow");
        QVERIFY(effectName);
        QTRY_COMPARE(effectName->property("text").toString(), QString("Vague arc-en-ciel"));
        clickItem("navDevices");
        clickItem("deviceList-virtual:0");
        QTest::qWait(150);
        auto *parameterLabel = findItem(window->contentItem(), "parameterLabel-virtual:0-ledCount");
        QVERIFY(parameterLabel);
        QTRY_COMPARE(parameterLabel->property("text").toString(), QString("Nombre de LED"));
        auto *deviceName = findItem(window->contentItem(), "deviceName-virtual:0");
        QVERIFY(deviceName);
        QTRY_VERIFY(deviceName->property("text").toString().startsWith("Bande virtuelle"));
        client.setParameter("virtual:0", "enabled", false);
        auto *deviceError = findItem(window->contentItem(), "deviceError-virtual:0");
        QVERIFY(deviceError);
        QTRY_VERIFY2(deviceError->property("text").toString()
                         .startsWith("Erreur appareil : Ecriture incomplete"),
                     qPrintable(deviceError->property("text").toString()));
        QTest::qWait(150);
        QVERIFY(window->grabWindow().save(QFINDTESTDATA("../build/tests") + "/window-i18n.png"));
        write(runtime.filePath("language"), "en\n");
        QTRY_COMPARE(parameterLabel->property("text").toString(), QString("LED count"));
        QTRY_COMPARE(effectName->property("text").toString(), QString("Rainbow wave"));
        QTRY_VERIFY(deviceError->property("text").toString().contains("Mystic Light short feature write"));
        clickItem("navLights");
        QTest::qWait(150);

        const auto original = editor->placement();
        for (int cancellation = 0; cancellation < 3; ++cancellation) {
            const auto center = editor->mapToScene(QPointF(editor->width() / 2, editor->height() / 2));
            QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
            editor->setSelected("virtual:0");
            client.beginLayoutDrag();
            auto preview = original;
            preview["rotation"] = 75;
            client.setPlacement("virtual:0", preview, false);
            QTest::qWait(100);
            QCOMPARE(call(socket, "layout.get").value("result").toObject()["virtual:0"]
                         .toObject()["rotation"].toDouble(), original["rotation"].toDouble());
            if (cancellation == 0) {
                editor->ungrabMouse();
            } else if (cancellation == 1) {
                editor->setVisible(false);
            } else {
                editor->setEnabled(false);
            }
            QTRY_COMPARE(editor->placement()["rotation"], original["rotation"]);
            editor->setVisible(true);
            editor->setEnabled(true);
            QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
        }
        client.beginLayoutDrag();
        auto preview = original;
        preview["rotation"] = 90;
        client.setPlacement("virtual:0", preview, false);
        daemon.reset();
        QTRY_VERIFY(!client.connected());
        QTest::qWait(150);
        QVERIFY(window->grabWindow().save(QFINDTESTDATA("../build/tests") + "/window-offline.png"));
        daemon = std::make_unique<Daemon>(runtime.filePath("daemon.sock"), &enumerator,
                                          QStringList{plugins.path()});
        QVERIFY2(daemon->start(&error), qPrintable(error));
        QTRY_VERIFY(client.connected());
        QTRY_VERIFY(!client.layout().isEmpty());
        QTRY_COMPARE(editor->placement()["rotation"], original["rotation"]);
        QLocalSocket reconnected;
        reconnected.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(reconnected.waitForConnected());
        auto external = QJsonObject::fromVariantMap(original);
        external.remove("automatic");
        external.remove("name");
        external.remove("connected");
        external["rotation"] = 105;
        QVERIFY(!call(reconnected, "layout.set", {{"id", "virtual:0"}, {"placement", external}})
                     .contains("error"));
        QTRY_COMPARE(editor->placement()["rotation"].toDouble(), 105.0);
        for (const auto &warning : warnings) {
            qDebug().noquote() << warning.toString();
        }
        QVERIFY(warnings.isEmpty());
    }

    void windowScrollBar_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<Qt::LayoutDirection>("direction");
        for (const auto &size : {QSize(640, 460), QSize(1160, 800)}) {
            for (const auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
                QTest::addRow("%dx%d %s", size.width(), size.height(),
                              direction == Qt::LeftToRight ? "ltr" : "rtl") << size << direction;
            }
        }
    }

    void windowScrollBar()
    {
        QFETCH(QSize, size);
        QFETCH(Qt::LayoutDirection, direction);
        const auto previousDirection = QGuiApplication::layoutDirection();
        const auto restoreDirection = qScopeGuard([&] { QGuiApplication::setLayoutDirection(previousDirection); });
        QTemporaryDir runtime("/tmp/oms.XXXXXX");
        QTemporaryDir plugins;
        write(plugins.filePath("many.js"), R"JS(
// Source: original test protocol for Omaneon; no external protocol.
export function Name() { return "Omaneon Scroll Test Controller"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [4, 1]; }
export function LedNames() { return ["LED 1", "LED 2", "LED 3", "LED 4"]; }
export function LedPositions() { return [[0, 0], [1, 0], [2, 0], [3, 0]]; }
export function ControllableParameters() {
    const params = [];
    for (let c = 1; c <= 12; ++c) {
        params.push({property: "channel" + c + "Leds", label: "Channel " + c + " LEDs",
                     type: "number", default: -1, min: -1, max: 126, step: 1});
    }
    params.push({property: "idleColor", label: "Idle color", type: "color", default: '#000000'});
    return params;
}
export function Initialize() {}
export function Render() {}
export function Shutdown() {}
)JS");
        VirtualEnumerator enumerator(16);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        Theme theme(runtime.path(), nullptr, "/nonexistent/hyprctl");
        Translator translator(runtime.filePath("language"), runtime.path());
        // After the translator, which applies its own language's direction.
        QGuiApplication::setLayoutDirection(direction);
        DaemonClient client(runtime.filePath("daemon.sock"));
        client.startMonitoring(100);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(size);
        QTRY_COMPARE(client.devices().size(), 16);

        std::function<QQuickItem *(QQuickItem *, const QString &)> findItem =
            [&](QQuickItem *item, const QString &name) -> QQuickItem * {
            if (item->objectName() == name) {
                return item;
            }
            for (auto *child : item->childItems()) {
                if (auto *found = findItem(child, name)) {
                    return found;
                }
            }
            return nullptr;
        };
        auto clickItem = [&](const QString &name) {
            auto *item = findItem(window->contentItem(), name);
            QVERIFY2(item, qPrintable("Missing item: " + name));
            QTRY_VERIFY2(item->isVisible(), qPrintable("Hidden item: " + name));
            const auto pt = item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pt.toPoint());
        };

        auto checkScrollPanel = [&](const QString &panelName, int minChecked) {
            auto *panel = findItem(window->contentItem(), panelName);
            QVERIFY2(panel, qPrintable("Missing scroll panel: " + panelName));
            QTRY_VERIFY2(panel->isVisible(), qPrintable("Hidden scroll panel: " + panelName));
            QQuickItem *bar = nullptr;
            for (auto *child : panel->childItems()) {
                if (child->inherits("QQuickScrollBar")
                    && child->property("orientation").toInt() == Qt::Vertical) {
                    bar = child;
                }
            }
            QVERIFY2(bar, qPrintable("Missing vertical bar in: " + panelName));
            QTRY_VERIFY2(bar->isVisible() && bar->property("size").toReal() < 1.0,
                         qPrintable("Bar not scrolling in: " + panelName));
            QTest::qWait(100);

            const auto panelRect = panel->mapRectToScene(panel->boundingRect());
            const auto barRect = bar->mapRectToScene(bar->boundingRect());
            QCOMPARE(barRect.center().x() < panelRect.center().x(), direction == Qt::RightToLeft);
            QVERIFY2(barRect.left() >= panelRect.left() - 0.5
                         && barRect.right() <= panelRect.right() + 0.5,
                     qPrintable(QString("%1 bar %2..%3 outside panel %4..%5")
                         .arg(panelName).arg(barRect.left()).arg(barRect.right())
                         .arg(panelRect.left()).arg(panelRect.right())));
            int checked = 0;
            std::function<void(QQuickItem *)> check = [&](QQuickItem *item) {
                if (!item->isVisible()) {
                    return;
                }
                const auto rect = item->mapRectToScene(item->boundingRect());
                // Material's shadow textures reach far beyond the buttons that own them, unseen.
                const bool shown = item->inherits("QQuickControl") || item->inherits("QQuickText")
                    || item->inherits("QQuickTextInput") || item->inherits("LayoutEditor");
                if (shown && !rect.isEmpty()) {
                    ++checked;
                    // Compare columns only: any row can be scrolled next to the bar.
                    QVERIFY2(rect.right() <= barRect.left() + .5 || rect.left() >= barRect.right() - .5,
                             qPrintable(QString("%1: %2 %3 (%4..%5) under bar (%6..%7)")
                                 .arg(panelName, item->metaObject()->className(), item->objectName())
                                 .arg(rect.left()).arg(rect.right()).arg(barRect.left()).arg(barRect.right())));
                }
                for (auto *child : item->childItems()) {
                    check(child);
                    if (QTest::currentTestFailed()) {
                        return;
                    }
                }
            };
            auto *flickable = panel->property("contentItem").value<QQuickItem *>();
            QVERIFY(flickable);
            const auto content = flickable->property("contentItem").value<QQuickItem *>()->childItems();
            for (auto *item : content) {
                check(item);
                if (QTest::currentTestFailed()) {
                    return;
                }
            }
            QVERIFY2(checked >= minChecked,
                     qPrintable(QString("%1 checked only %2 items").arg(panelName).arg(checked)));
        };

        auto *editor = window->findChild<LayoutEditor *>("layoutEditor");
        QVERIFY(editor);
        // Lights page: device list scrolls with 16 devices.
        if (size.width() < 820) {
            clickItem("compactTabDevices");
        }
        checkScrollPanel("lightsDevicesScroll", 16);

        // Lights page inspector: at 640x460, selected device placement + brightness scrolls.
        editor->setSelected("virtual:0");
        if (size.width() < 820) {
            clickItem("compactTabInspector");
            checkScrollPanel("inspectorScroll", 8);
        }

        // Devices page: both master list (16 devices) and detail pane (12 SpinBoxes + output) scroll.
        clickItem("navDevices");
        checkScrollPanel("devicesListScroll", 16);
        clickItem("deviceList-virtual:0");
        checkScrollPanel("devicesDetailScroll", 20);
    }

    void windowAbsentDevice()
    {
        QTemporaryDir runtime("/tmp/oma.XXXXXX");
        QTemporaryDir plugins;
        write(plugins.filePath("absent.js"), R"JS(
// Source: original test protocol for Omaneon; no external protocol.
export function Name() { return "Omaneon Virtual Strip"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [4, 1]; }
export function LedNames() { return ["LED 1", "LED 2", "LED 3", "LED 4"]; }
export function LedPositions() { return [[0, 0], [1, 0], [2, 0], [3, 0]]; }
export function RefreshInterval() { return 100; }
export function ControllableParameters() {
    return [
        {property: "ledCount", label: "LED count", type: "number", default: 4, min: 1, max: 16, step: 1},
        {property: "enabled", label: "Enabled", type: "boolean", default: true},
        {property: "accent", label: "Accent", type: "color", default: '#ff4040'},
        {property: "mode", label: "Mode", type: "combobox", default: "Direct", values: ["Direct", "Hardware"]}
    ];
}
let present = false;
export function Initialize() {
    device.setAbsent(true);
}
export function Render() {
    const reply = device.read(1, 0);
    if (reply.length > 0) {
        if (reply[0] === 1) {
            present = true;
            device.setAbsent(false);
        } else if (reply[0] === 2) {
            present = false;
            device.setAbsent(true);
        }
    }
    if (present) {
        const rgb = device.colors();
        device.write([0xa5].concat(rgb), rgb.length + 1);
    }
}
export function Shutdown() {}
)JS");
        VirtualEnumerator enumerator(1);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        Theme theme(runtime.path(), nullptr, "/nonexistent/hyprctl");
        QVERIFY(QFile::copy(QFINDTESTDATA("../src/i18n/en.json"), runtime.filePath("en.json")));
        Translator translator(runtime.filePath("language"), runtime.path());
        qApp->installTranslator(&translator);
        DaemonClient client(runtime.filePath("daemon.sock"));
        client.startMonitoring(100);
        QQmlApplicationEngine engine;
        connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        QList<QQmlError> warnings;
        connect(&engine, &QQmlEngine::warnings, this,
                [&](const QList<QQmlError> &errors) { warnings.append(errors); });
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(client.devices().size() == 1
            && client.devices().first().toMap().value("state") == "absent", 10000);

        std::function<QQuickItem *(QQuickItem *, const QString &)> findItem =
            [&](QQuickItem *item, const QString &name) -> QQuickItem * {
            if (item->objectName() == name) {
                return item;
            }
            for (auto *child : item->childItems()) {
                if (auto *found = findItem(child, name)) {
                    return found;
                }
            }
            return nullptr;
        };

        // Verify absent device is greyed out on Lights page, then navigate to Devices page.
        auto *lightsRow = findItem(window->contentItem(), "lightsDevice-virtual:0");
        QVERIFY(lightsRow);
        QTRY_VERIFY(qFuzzyCompare(lightsRow->opacity(), 0.6));
        auto clickItem = [&](const QString &name) {
            auto *item = findItem(window->contentItem(), name);
            QVERIFY2(item, qPrintable("Missing item: " + name));
            QTRY_VERIFY2(item->isVisible(), qPrintable("Hidden item: " + name));
            const auto pt = item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pt.toPoint());
        };
        clickItem("navDevices");
        clickItem("deviceList-virtual:0");
        QTest::qWait(150);

        auto *card = findItem(window->contentItem(), "deviceCard-virtual:0");
        auto *name = findItem(window->contentItem(), "deviceState-virtual:0");
        auto *deviceError = findItem(window->contentItem(), "deviceError-virtual:0");
        auto *parameters = findItem(window->contentItem(), "deviceParameters-virtual:0");
        auto *ledLabel = findItem(window->contentItem(), "parameterLabel-virtual:0-ledCount");
        QVERIFY(card);
        QVERIFY(name);
        QVERIFY(deviceError);
        QVERIFY(parameters);
        QVERIFY(ledLabel);

        // Absent state: explicit label, greyed out, controls disabled, error hidden.
        QTRY_VERIFY_WITH_TIMEOUT(
            name->property("text").toString().contains("Device off (receiver connected)"), 10000);
        QVERIFY(!name->property("text").toString().contains("Running"));
        QVERIFY(!name->property("text").toString().contains("Failed"));
        QVERIFY(!deviceError->isVisible());
        QVERIFY(qFuzzyCompare(card->opacity(), 0.55));
        QVERIFY(!parameters->isEnabled());
        QVERIFY(!ledLabel->isEnabled());

        // Live translation of the absent state label.
        write(runtime.filePath("fr.json"), R"JSON({
            "Device off (receiver connected)": "Appareil eteint (recepteur connecte)"
        })JSON");
        write(runtime.filePath("language"), "fr\n");
        QTRY_COMPARE_WITH_TIMEOUT(translator.language(), QString("fr"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(
            name->property("text").toString().contains("Appareil eteint (recepteur connecte)"), 10000);
        write(runtime.filePath("language"), "en\n");
        QTRY_COMPARE_WITH_TIMEOUT(translator.language(), QString("en"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(
            name->property("text").toString().contains("Device off (receiver connected)"), 10000);

        // Absent -> present: normal label, full opacity, controls re-enabled.
        QVERIFY(enumerator.queueReadReply("virtual:0", QByteArray::fromHex("01")));
        QTRY_VERIFY_WITH_TIMEOUT(name->property("text").toString().contains("Running"), 10000);
        QVERIFY(!name->property("text").toString().contains("Device off"));
        QVERIFY(!name->property("text").toString().contains("Failed"));
        QVERIFY(!deviceError->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(qFuzzyCompare(card->opacity(), 1.0), 10000);
        QVERIFY(parameters->isEnabled());
        QVERIFY(ledLabel->isEnabled());

        // Present -> absent with color picker open and an uncommitted valid hex edit:
        // closing the picker on disable must discard the pending edit instead of submitting it.
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        auto deviceParam = [&](const QString &property) -> QJsonValue {
            const auto devices = call(socket, "devices.list").value("result").toArray();
            for (const auto &entry : devices) {
                const auto dev = entry.toObject();
                if (dev.value("id").toString() == "virtual:0") {
                    return parameter(dev, property);
                }
            }
            return {};
        };
        QCOMPARE(deviceParam("accent").toString(), QString("#ff4040"));
        QCOMPARE(deviceParam("mode").toString(), QString("Direct"));

        window->setHeight(1500);
        QTest::qWait(150);
        auto *daemonError = findItem(window->contentItem(), "daemonError");
        auto *colorControl = findItem(window->contentItem(), "parameterControl-virtual:0-accent");
        auto *colorButton = findItem(window->contentItem(), "parameterColor-virtual:0-accent");
        auto *picker = colorControl ? colorControl->findChild<QObject *>("parameterPicker-virtual:0-accent") : nullptr;
        auto *pickerContent = picker ? picker->property("contentItem").value<QQuickItem *>() : nullptr;
        auto *hexField = pickerContent ? findItem(pickerContent, "parameterHex-virtual:0-accent") : nullptr;
        auto *comboControl = findItem(window->contentItem(), "parameterControl-virtual:0-mode");
        auto *comboBox = findItem(window->contentItem(), "parameterCombo-virtual:0-mode");
        auto *comboPopup = comboBox ? comboBox->property("popup").value<QObject *>() : nullptr;
        QVERIFY(daemonError);
        QVERIFY(colorControl);
        QVERIFY(colorButton);
        QVERIFY(picker);
        QVERIFY(hexField);
        QVERIFY(comboControl);
        QVERIFY(comboBox);
        QVERIFY(comboPopup);

        const auto colorPoint = colorButton->mapToScene(QPointF(colorButton->width() / 2, colorButton->height() / 2));
        QVERIFY(colorPoint.y() > 0 && colorPoint.y() < window->height());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, colorPoint.toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(picker->property("opened").toBool(), 10000);
        hexField->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(hexField->hasActiveFocus(), 10000);
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        for (const auto ch : QByteArray("#00ff00")) {
            QTest::keyClick(window, ch);
        }
        QCOMPARE(hexField->property("text").toString(), QString("#00ff00"));
        QVERIFY(hexField->property("dirty").toBool());
        QVERIFY(hexField->property("acceptableInput").toBool());

        // Present -> absent: greyed out, picker closed, pending hex discarded, no daemon error.
        QVERIFY(enumerator.queueReadReply("virtual:0", QByteArray::fromHex("02")));
        QTRY_VERIFY_WITH_TIMEOUT(
            name->property("text").toString().contains("Device off (receiver connected)"), 10000);
        QVERIFY(!name->property("text").toString().contains("Running"));
        QVERIFY(!name->property("text").toString().contains("Failed"));
        QVERIFY(!deviceError->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(qFuzzyCompare(card->opacity(), 0.55), 10000);
        QVERIFY(!parameters->isEnabled());
        QVERIFY(!ledLabel->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(!picker->property("opened").toBool(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!picker->property("visible").toBool(), 10000);
        QCOMPARE(hexField->property("text").toString(), QString("#ff4040"));
        QVERIFY(!hexField->property("dirty").toBool());
        // Direct apply() while disabled must also be ignored.
        QVERIFY(QMetaObject::invokeMethod(colorControl, "apply", Q_ARG(QVariant, QString("#00ff00"))));
        // Wait past DaemonClient's 60 ms edit debounce to be sure no request reached the daemon.
        QTest::qWait(250);
        QVERIFY2(client.error().isEmpty(), qPrintable(client.error()));
        QVERIFY(!daemonError->isVisible());
        QVERIFY(daemonError->property("text").toString().isEmpty());

        // Absent -> present: picker stays closed and nothing is submitted on return.
        QVERIFY(enumerator.queueReadReply("virtual:0", QByteArray::fromHex("01")));
        QTRY_VERIFY_WITH_TIMEOUT(name->property("text").toString().contains("Running"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(parameters->isEnabled(), 10000);
        QTest::qWait(250);
        QVERIFY(!picker->property("opened").toBool());
        QVERIFY(!picker->property("visible").toBool());
        QVERIFY2(client.error().isEmpty(), qPrintable(client.error()));
        QVERIFY(!daemonError->isVisible());
        QCOMPARE(deviceParam("accent").toString(), QString("#ff4040"));
        QCOMPARE(hexField->property("text").toString(), QString("#ff4040"));

        // Present -> absent with combo box popup open: popup must close and submit nothing.
        const auto comboPoint = comboBox->mapToScene(QPointF(comboBox->width() / 2, comboBox->height() / 2));
        QVERIFY(comboPoint.y() > 0 && comboPoint.y() < window->height());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, comboPoint.toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(comboPopup->property("opened").toBool(), 10000);
        QVERIFY(comboPopup->property("visible").toBool());

        QVERIFY(enumerator.queueReadReply("virtual:0", QByteArray::fromHex("02")));
        QTRY_VERIFY_WITH_TIMEOUT(
            name->property("text").toString().contains("Device off (receiver connected)"), 10000);
        QVERIFY(!parameters->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(!comboPopup->property("opened").toBool(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!comboPopup->property("visible").toBool(), 10000);
        // Guarded apply() must ignore late activations while disabled.
        QVERIFY(QMetaObject::invokeMethod(comboControl, "apply", Q_ARG(QVariant, QString("Hardware"))));
        QVERIFY(QMetaObject::invokeMethod(comboBox, "activated", Q_ARG(int, 1)));
        QTest::qWait(250);
        QVERIFY2(client.error().isEmpty(), qPrintable(client.error()));
        QVERIFY(!daemonError->isVisible());
        QVERIFY(daemonError->property("text").toString().isEmpty());
        QVERIFY(!deviceError->isVisible());

        // Absent -> present: combo popup stays closed and parameter values remain unchanged.
        QVERIFY(enumerator.queueReadReply("virtual:0", QByteArray::fromHex("01")));
        QTRY_VERIFY_WITH_TIMEOUT(name->property("text").toString().contains("Running"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(parameters->isEnabled(), 10000);
        QTest::qWait(250);
        QVERIFY(!comboPopup->property("opened").toBool());
        QVERIFY(!comboPopup->property("visible").toBool());
        QVERIFY2(client.error().isEmpty(), qPrintable(client.error()));
        QVERIFY(!daemonError->isVisible());
        QCOMPARE(deviceParam("mode").toString(), QString("Direct"));
        QCOMPARE(deviceParam("accent").toString(), QString("#ff4040"));
        QCOMPARE(comboBox->property("currentIndex").toInt(), 0);

        // Controls still submit edits normally while the device is present.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, colorPoint.toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(picker->property("opened").toBool(), 10000);
        hexField->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(hexField->hasActiveFocus(), 10000);
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        for (const auto ch : QByteArray("#112233")) {
            QTest::keyClick(window, ch);
        }
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(deviceParam("accent").toString(), QString("#112233"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!picker->property("opened").toBool(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!picker->property("visible").toBool(), 10000);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, comboPoint.toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(comboPopup->property("opened").toBool(), 10000);
        QTest::keyClick(window, Qt::Key_Down);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(deviceParam("mode").toString(), QString("Hardware"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!comboPopup->property("opened").toBool(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!comboPopup->property("visible").toBool(), 10000);
        QVERIFY2(client.error().isEmpty(), qPrintable(client.error()));
        QVERIFY(!daemonError->isVisible());

        qApp->removeTranslator(&translator);
        for (const auto &warning : warnings) {
            qDebug().noquote() << warning.toString();
        }
        QVERIFY(warnings.isEmpty());
    }

    void themeInterfacePalette()
    {
        auto wcagContrast = [](const QColor &a, const QColor &b) {
            auto lum = [](const QColor &c) {
                auto lin = [](double v) {
                    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
                };
                return 0.2126 * lin(c.redF()) + 0.7152 * lin(c.greenF()) + 0.0722 * lin(c.blueF());
            };
            const double la = lum(a);
            const double lb = lum(b);
            return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
        };
        QVERIFY(std::abs(Theme::contrastRatio(Qt::black, Qt::white) - 21.0) < 1e-6);
        QVERIFY(std::abs(Theme::contrastRatio(QColor("#767676"), Qt::white) - 4.54) < 0.02);

        auto verifyReadable = [&](const Theme &theme, const char *label) {
            const QColor bg(theme.background());
            const QColor surf(theme.surface());
            const QColor sel(theme.selection());
            const QColor fg(theme.foreground());
            const QColor sec(theme.secondaryText());
            const QColor acc(theme.accent());
            const QColor accFg(theme.accentForeground());
            const QColor accText(theme.accentText());
            const QColor warn(theme.warning());
            const QColor err(theme.error());
            for (const QColor &s : {bg, surf, sel}) {
                QVERIFY2(wcagContrast(fg, s) >= 4.5, qPrintable(QString("%1 fg on %2: %3")
                    .arg(label, s.name()).arg(wcagContrast(fg, s))));
                QVERIFY2(wcagContrast(sec, s) >= 4.5, qPrintable(QString("%1 sec on %2: %3")
                    .arg(label, s.name()).arg(wcagContrast(sec, s))));
                QVERIFY2(wcagContrast(accText, s) >= 4.5, qPrintable(QString("%1 accText on %2: %3")
                    .arg(label, s.name()).arg(wcagContrast(accText, s))));
                QVERIFY2(wcagContrast(err, s) >= 4.5, qPrintable(QString("%1 err on %2: %3")
                    .arg(label, s.name()).arg(wcagContrast(err, s))));
            }
            for (const QColor &s : {bg, surf}) {
                QVERIFY2(wcagContrast(warn, s) >= 4.5, qPrintable(QString("%1 warn on %2: %3")
                    .arg(label, s.name()).arg(wcagContrast(warn, s))));
            }
            QVERIFY2(wcagContrast(accFg, acc) >= 4.5, qPrintable(QString("%1 accFg on acc: %2")
                .arg(label).arg(wcagContrast(accFg, acc))));
        };

        // No theme / no Omarchy directory at all: falls back to documented readable dark palette.
        QTemporaryDir root;
        const QString missingDir = root.filePath("does-not-exist");
        const QJsonObject expectedEffectFallback{
            {"mode", "dark"}, {"accent", "#ffd60a"}, {"background", "#000000"},
            {"foreground", "#ffffff"}, {"red", "#ff5555"}, {"yellow", "#ffff55"},
            {"orange", "#ffaa55"}, {"green", "#55ff55"}, {"cyan", "#55ffff"},
            {"blue", "#5555ff"}, {"magenta", "#ff55ff"}};
        {
            Theme theme(missingDir, nullptr, "/nonexistent/hyprctl");
            QVERIFY(!theme.light());
            QCOMPARE(theme.background(), QString("#0e0e10"));
            QCOMPARE(theme.surface(), QString("#1c1c20"));
            QCOMPARE(theme.selection(), QString("#292930"));
            QCOMPARE(theme.border(), QString("#3d3d46"));
            QCOMPARE(theme.foreground(), QString("#f0f0f2"));
            QCOMPARE(theme.secondaryText(), QString("#a8a8b2"));
            QCOMPARE(theme.accent(), QString("#ffd60a"));
            QCOMPARE(theme.accentForeground(), QString("black"));
            QCOMPARE(theme.palette(), expectedEffectFallback);
            QCOMPARE(Theme::colorKeys(), (QStringList{"red", "yellow", "orange", "green", "cyan", "blue", "magenta"}));
            verifyReadable(theme, "no-theme");
        }

        // Dark palette whose own dark_foreground is below 4.5:1 must be adjusted, not used as is.
        QVERIFY(QDir(root.path()).mkpath("dark/theme"));
        write(root.filePath("dark/theme/colors.toml"),
            "mode = \"dark\"\n"
            "accent = \"#7aa2f7\"\n"
            "selection = \"#292e42\"\n"
            "muted = \"#414868\"\n"
            "background = \"#1a1b26\"\n"
            "lighter_background = \"#24283b\"\n"
            "foreground = \"#a9b1d6\"\n"
            "dark_foreground = \"#565f89\"\n"
            "red = \"#f7768e\"\n"
            "yellow = \"#e0af68\"\n"
            "orange = \"#eb927b\"\n"
            "green = \"#9ece6a\"\n"
            "cyan = \"#449dab\"\n"
            "blue = \"#7aa2f7\"\n"
            "magenta = \"#ad8ee6\"\n");
        {
            Theme theme(root.filePath("dark"), nullptr, "/nonexistent/hyprctl");
            QVERIFY(!theme.light());
            QCOMPARE(theme.background(), QString("#1a1b26"));
            QCOMPARE(theme.surface(), QString("#24283b"));
            QCOMPARE(theme.selection(), QString("#292e42"));
            QCOMPARE(theme.border(), QString("#414868"));
            QCOMPARE(theme.foreground(), QString("#a9b1d6"));
            QVERIFY(theme.secondaryText() != QString("#565f89"));
            verifyReadable(theme, "dark");
            // Effect palette must keep only its established keys.
            QCOMPARE(theme.palette().keys().size(), expectedEffectFallback.keys().size());
            QVERIFY(!theme.palette().contains("selection"));
            QVERIFY(!theme.palette().contains("muted"));
            QVERIFY(!theme.palette().contains("lighter_background"));
            QVERIFY(!theme.palette().contains("dark_foreground"));
        }

        // Light palette with low-contrast yellow and dark_foreground.
        QVERIFY(QDir(root.path()).mkpath("light/theme"));
        write(root.filePath("light/theme/colors.toml"),
            "mode = \"light\"\n"
            "accent = \"#1e66f5\"\n"
            "selection = \"#ccd0da\"\n"
            "muted = \"#acb0be\"\n"
            "background = \"#eff1f5\"\n"
            "dark_background = \"#e3e4e8\"\n"
            "lighter_background = \"#dce0e8\"\n"
            "foreground = \"#4c4f69\"\n"
            "dark_foreground = \"#9ca0b0\"\n"
            "light_foreground = \"#5c5f77\"\n"
            "red = \"#d20f39\"\n"
            "yellow = \"#df8e1d\"\n");
        {
            Theme theme(root.filePath("light"), nullptr, "/nonexistent/hyprctl");
            QVERIFY(theme.light());
            QCOMPARE(theme.background(), QString("#eff1f5"));
            QCOMPARE(theme.surface(), QString("#e3e4e8"));
            QCOMPARE(theme.selection(), QString("#ccd0da"));
            QCOMPARE(theme.border(), QString("#acb0be"));
            QCOMPARE(theme.foreground(), QString("#4c4f69"));
            QCOMPARE(theme.accentForeground(), QString("white"));
            QVERIFY(theme.warning() != QString("#df8e1d"));
            verifyReadable(theme, "light");
        }

        // Missing keys: partial dark, partial light, mode-only light, ANSI-only, inferred light.
        const QList<QPair<QString, QByteArray>> partials{
            {"partial-dark", "background = \"#102030\"\naccent = \"#44cc88\"\n"},
            {"partial-light", "mode = \"light\"\nbackground = \"#fafafa\"\n"},
            {"mode-only-light", "mode = \"light\"\n"},
            {"inferred-light", "background = \"#ffffff\"\n"},
            {"ansi-only", "color0 = \"#101014\"\ncolor1 = \"#902020\"\ncolor3 = \"#807020\"\n"
                          "color4 = \"#2040a0\"\ncolor7 = \"#d0d0d8\"\ncolor8 = \"#404048\"\n"},
            {"low-contrast-fg", "mode = \"light\"\nbackground = \"#ffffff\"\nforeground = \"#cccccc\"\n"
                                "dark_foreground = \"#eeeeee\"\nselection = \"#f0f0f0\"\n"},
            {"mid-tone", "mode = \"dark\"\nbackground = \"#757575\"\nforeground = \"#000000\"\n"
                         "lighter_background = \"#ffffff\"\nselection = \"#ffffff\"\naccent = \"#ffffff\"\n"
                         "red = \"#ffffff\"\nyellow = \"#ffffff\"\n"}
        };
        for (const auto &entry : partials) {
            const QString dir = root.filePath(entry.first);
            QVERIFY(QDir(dir).mkpath("theme"));
            write(dir + "/theme/colors.toml", entry.second);
            Theme theme(dir, nullptr, "/nonexistent/hyprctl");
            if (entry.first.contains("light")) {
                QVERIFY2(theme.light(), qPrintable(entry.first));
            }
            verifyReadable(theme, qPrintable(entry.first));
        }

        // No fixed interface hex or white/black colors remain in src/*.qml except the picker swatches.
        const QSet<QString> allowedSwatches{"#ff4040", "#ff9900", "#ffff00", "#40ff80",
                                            "#40cfff", "#4040ff", "#cf40ff", "#ffffff"};
        const QRegularExpression hexLiteral(QStringLiteral("[\"'](#[0-9a-fA-F]{3,8}|white|black)[\"']"));
        for (const char *file : {"Main.qml", "ParameterControl.qml",
                                 "OutputControls.qml", "ModelTextField.qml",
                                 "InspectorPanel.qml", "DevicesPage.qml",
                                 "PanelScrollView.qml"}) {
            const QString fileName = QString::fromLatin1(file);
            QFile qml(QFINDTESTDATA("../src/" + fileName));
            QVERIFY2(qml.open(QIODevice::ReadOnly), qPrintable(fileName));
            const QString text = QString::fromUtf8(qml.readAll());
            auto matches = hexLiteral.globalMatch(text);
            while (matches.hasNext()) {
                const QString color = matches.next().captured(1).toLower();
                QVERIFY2(fileName == "ParameterControl.qml" && allowedSwatches.contains(color),
                         qPrintable(QString("Unexpected fixed color %1 in %2").arg(color, fileName)));
            }
        }
    }

    void windowThemeSwitch()
    {
        auto wcagContrast = [](const QColor &a, const QColor &b) {
            auto lum = [](const QColor &c) {
                auto lin = [](double v) {
                    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
                };
                return 0.2126 * lin(c.redF()) + 0.7152 * lin(c.greenF()) + 0.0722 * lin(c.blueF());
            };
            const double la = lum(a);
            const double lb = lum(b);
            return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
        };

        QTemporaryDir runtime("/tmp/omt.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(1);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));

        QVERIFY(QDir(runtime.path()).mkpath("themes/dark"));
        QVERIFY(QDir(runtime.path()).mkpath("themes/light"));
        QVERIFY(QDir(runtime.path()).mkpath("current"));
        write(runtime.filePath("themes/dark/colors.toml"),
            "mode = \"dark\"\naccent = \"#7aa2f7\"\nselection = \"#292e42\"\nmuted = \"#414868\"\n"
            "background = \"#1a1b26\"\nlighter_background = \"#24283b\"\nforeground = \"#a9b1d6\"\n"
            "dark_foreground = \"#565f89\"\nred = \"#f7768e\"\nyellow = \"#e0af68\"\n");
        write(runtime.filePath("themes/light/colors.toml"),
            "mode = \"light\"\naccent = \"#1e66f5\"\nselection = \"#ccd0da\"\nmuted = \"#acb0be\"\n"
            "background = \"#eff1f5\"\ndark_background = \"#e3e4e8\"\nlighter_background = \"#dce0e8\"\n"
            "foreground = \"#4c4f69\"\ndark_foreground = \"#9ca0b0\"\nlight_foreground = \"#5c5f77\"\n"
            "red = \"#d20f39\"\nyellow = \"#df8e1d\"\n");
        auto switchTheme = [&](const QString &name) {
            const QString link = runtime.filePath("current/theme");
            QFile::remove(link);
            QVERIFY(QFile::link(runtime.filePath("themes/" + name), link));
            write(runtime.filePath("current/theme.name"), name.toUtf8() + '\n');
        };
        switchTheme("dark");

        Theme theme(runtime.filePath("current"), nullptr, "/nonexistent/hyprctl");
        QVERIFY(QFile::copy(QFINDTESTDATA("../src/i18n/en.json"), runtime.filePath("en.json")));
        Translator translator(runtime.filePath("language"), runtime.path());
        DaemonClient client(runtime.filePath("daemon.sock"));
        client.startMonitoring(100);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        QList<QQmlError> warnings;
        connect(&engine, &QQmlEngine::warnings, this,
                [&](const QList<QQmlError> &errors) { warnings.append(errors); });
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1160, 800);
        QTRY_COMPARE(client.effects().size(), 7);
        QTRY_COMPARE(client.devices().size(), 1);
        QTRY_VERIFY(!client.preview().isEmpty());
        QTest::qWait(150);

        std::function<QQuickItem *(QQuickItem *, const QString &)> findItem =
            [&](QQuickItem *item, const QString &name) -> QQuickItem * {
            if (item->objectName() == name) {
                return item;
            }
            for (auto *child : item->childItems()) {
                if (auto *found = findItem(child, name)) {
                    return found;
                }
            }
            return nullptr;
        };

        auto *toggle = findItem(window->contentItem(), "themeToggle");
        auto *help = findItem(window->contentItem(), "shortcutHelp");
        auto *helpTitle = findItem(window->contentItem(), "shortcutHelpTitle");
        auto *helpSearch = findItem(window->contentItem(), "shortcutSearch");
        QVERIFY(toggle);
        QVERIFY(help);
        QVERIFY(helpTitle);
        QVERIFY(helpSearch);

        // Dark palette checks on the open window.
        QVERIFY(!theme.light());
        QCOMPARE(window->property("color").value<QColor>(), QColor("#1a1b26"));
        QCOMPARE(window->grabWindow().pixelColor(10, 10), QColor("#1a1b26"));
        QCOMPARE(help->property("color").value<QColor>(), QColor("#24283b"));
        QCOMPARE(helpTitle->property("color").value<QColor>(), QColor("#a9b1d6"));
        QCOMPARE(helpSearch->property("color").value<QColor>(), QColor("#a9b1d6"));
        QVERIFY(toggle->property("checked").toBool());
        auto *toggleBg = toggle->property("background").value<QQuickItem *>();
        auto *toggleText = toggle->property("contentItem").value<QQuickItem *>();
        QVERIFY(toggleBg && toggleText);
        QCOMPARE(toggleBg->property("color").value<QColor>(), QColor("#7aa2f7"));
        QCOMPARE(toggleText->property("color").value<QColor>(), QColor("black"));
        QVERIFY(wcagContrast(toggleText->property("color").value<QColor>(),
                             toggleBg->property("color").value<QColor>()) >= 4.5);

        // Switch the theme directory to light while the window stays open.
        switchTheme("light");
        QTRY_VERIFY(theme.light());
        QTRY_COMPARE(window->property("color").value<QColor>(), QColor("#eff1f5"));
        QTest::qWait(150);
        QCOMPARE(window->grabWindow().pixelColor(10, 10), QColor("#eff1f5"));
        QCOMPARE(help->property("color").value<QColor>(), QColor("#e3e4e8"));
        QCOMPARE(helpTitle->property("color").value<QColor>(), QColor("#4c4f69"));
        QCOMPARE(helpSearch->property("color").value<QColor>(), QColor("#4c4f69"));
        QVERIFY(wcagContrast(helpTitle->property("color").value<QColor>(),
                             help->property("color").value<QColor>()) >= 4.5);
        QCOMPARE(toggleBg->property("color").value<QColor>(), QColor("#1e66f5"));
        QCOMPARE(toggleText->property("color").value<QColor>(), QColor("white"));
        QVERIFY(wcagContrast(toggleText->property("color").value<QColor>(),
                             toggleBg->property("color").value<QColor>()) >= 4.5);

        // Check device card surface color on the Devices page in light mode.
        auto clickItem = [&](const QString &name) {
            auto *item = findItem(window->contentItem(), name);
            QVERIFY2(item, qPrintable("Missing item: " + name));
            QTRY_VERIFY2(item->isVisible(), qPrintable("Hidden item: " + name));
            const auto pt = item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pt.toPoint());
        };
        clickItem("navDevices");
        clickItem("deviceList-virtual:0");
        QTest::qWait(100);
        auto *card = findItem(window->contentItem(), "deviceCard-virtual:0");
        QVERIFY(card);
        auto *cardBg = card->property("background").value<QQuickItem *>();
        QVERIFY(cardBg);
        QCOMPARE(cardBg->property("color").value<QColor>(), QColor("#e3e4e8"));
        clickItem("navLights");
        QTest::qWait(100);

        // Check color picker popup and ComboBox popup in the light palette.
        auto *colorControl = findItem(window->contentItem(), "parameterControl--color");
        QVERIFY(colorControl);
        auto *picker = colorControl->findChild<QObject *>("parameterPicker--color");
        QVERIFY(picker);
        auto *pickerBg = picker->property("background").value<QQuickItem *>();
        QVERIFY(pickerBg);
        QCOMPARE(pickerBg->property("color").value<QColor>(), QColor("#e3e4e8"));

        client.selectEffect("rainbow");
        QTRY_COMPARE(client.effect().value("id").toString(), QString("rainbow"));
        auto *combo = findItem(window->contentItem(), "parameterCombo--direction");
        QVERIFY(combo);
        auto *comboPopup = combo->property("popup").value<QObject *>();
        QVERIFY(comboPopup);
        auto *comboBg = comboPopup->property("background").value<QQuickItem *>();
        QVERIFY(comboBg);
        QCOMPARE(comboBg->property("color").value<QColor>(), QColor("#e3e4e8"));
        QVERIFY(QMetaObject::invokeMethod(comboPopup, "open"));
        QTRY_VERIFY(comboPopup->property("opened").toBool());
        QTest::qWait(150);
        QVERIFY(QMetaObject::invokeMethod(comboPopup, "close"));

        // Switch back to dark without restarting.
        switchTheme("dark");
        QTRY_VERIFY(!theme.light());
        QTRY_COMPARE(window->property("color").value<QColor>(), QColor("#1a1b26"));
        QTest::qWait(150);
        QCOMPARE(window->grabWindow().pixelColor(10, 10), QColor("#1a1b26"));

        for (const auto &warning : warnings) {
            qDebug().noquote() << warning.toString();
        }
        QVERIFY(warnings.isEmpty());
    }

    void canvasReadability()
    {
        auto wcagContrast = [](const QColor &a, const QColor &b) {
            auto lum = [](const QColor &c) {
                auto lin = [](double v) {
                    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
                };
                return 0.2126 * lin(c.redF()) + 0.7152 * lin(c.greenF()) + 0.0722 * lin(c.blueF());
            };
            const double la = lum(a);
            const double lb = lum(b);
            return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
        };

        QTemporaryDir runtime("/tmp/omc.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(1);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));

        DaemonClient client(runtime.filePath("daemon.sock"));
        client.startMonitoring(25);
        client.setPreviewEnabled(true);
        QTRY_VERIFY(client.layout().contains("virtual:0"));
        QTRY_COMPARE(client.devices().size(), 1);
        client.setPlacement("virtual:0",
            {{"x", 0.2}, {"y", 0.25}, {"width", 0.6}, {"height", 0.5}, {"rotation", 0.0}}, true);
        QTRY_COMPARE(client.layout().value("virtual:0").toMap().value("x").toDouble(), 0.2);

        LayoutEditor editor;
        editor.setWidth(320);
        editor.setHeight(200);
        editor.setClient(&client);

        auto maxContrastInRect = [&](const QImage &img, const QRect &rect, const QColor &bg) {
            double best = 1.0;
            const QRect clipped = rect.intersected(img.rect());
            for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
                for (int x = clipped.left(); x <= clipped.right(); ++x) {
                    best = std::max(best, wcagContrast(img.pixelColor(x, y), bg));
                }
            }
            return best;
        };

        // Test over black, white, saturated primaries, and light/dark theme accents.
        for (const QColor &accent : {QColor("#7aa2f7"), QColor("#1e66f5"), QColor("#ffd60a")}) {
            editor.setProperty("accent", accent);
            for (const QString &fillHex : {QString("#000000"), QString("#ffffff"),
                                           QString("#ff0000"), QString("#00ff00"),
                                           QString("#0000ff"), accent.name()}) {
                const QColor fill(fillHex);
                client.setFillColor(fillHex);
                QTRY_VERIFY(([&] {
                    const auto data = client.preview().section(',', 1).toLatin1();
                    const QImage preview = QImage::fromData(QByteArray::fromBase64(data));
                    return !preview.isNull() && preview.pixelColor(5, 5) == fill;
                })());

                for (const bool selected : {false, true}) {
                    editor.setSelected(selected ? "virtual:0" : "");
                    QImage image(320, 200, QImage::Format_ARGB32_Premultiplied);
                    image.fill(fill);
                    QPainter painter(&image);
                    editor.paint(&painter);
                    painter.end();

                    // Top edge of placement (x: 64..256, y: 50), avoiding handles at corners/midpoints.
                    const double edgeContrast = maxContrastInRect(image, QRect(90, 44, 40, 12), fill);
                    QVERIFY2(edgeContrast >= 4.5, qPrintable(QString("edge contrast %1 on %2 (sel=%3)")
                        .arg(edgeContrast).arg(fillHex).arg(selected)));

                    // Label region around center (160, 100 - 12 = 88): both visible over canvas and
                    // internally readable (text against its pill backdrop).
                    const QRect labelRect(80, 74, 160, 28);
                    const double labelVsBg = maxContrastInRect(image, labelRect, fill);
                    QVERIFY2(labelVsBg >= 4.5, qPrintable(QString("label vs bg %1 on %2")
                        .arg(labelVsBg).arg(fillHex)));
                    QColor darkest = Qt::white, brightest = Qt::black;
                    double minL = 2.0, maxL = -1.0;
                    for (int y = labelRect.top(); y <= labelRect.bottom(); ++y) {
                        for (int x = labelRect.left(); x <= labelRect.right(); ++x) {
                            const QColor px = image.pixelColor(x, y);
                            const double l = Theme::relativeLuminance(px);
                            if (l < minL) { minL = l; darkest = px; }
                            if (l > maxL) { maxL = l; brightest = px; }
                        }
                    }
                    const double labelInternal = wcagContrast(brightest, darkest);
                    QVERIFY2(labelInternal >= 4.5, qPrintable(QString("label internal %1 on %2")
                        .arg(labelInternal).arg(fillHex)));

                    if (selected) {
                        // Top-left corner handle at (64, 50) and rotation handle at (160, 35).
                        for (const QPoint &pt : {QPoint(64, 50), QPoint(160, 35)}) {
                            const double handleContrast = maxContrastInRect(
                                image, QRect(pt.x() - 8, pt.y() - 8, 17, 17), fill);
                            QVERIFY2(handleContrast >= 4.5,
                                     qPrintable(QString("handle contrast %1 on %2 (accent=%3)")
                                         .arg(handleContrast).arg(fillHex, accent.name())));
                        }
                    }
                }
            }
        }

        // A disconnected device keeps readable strokes even when the accent matches the effect.
        const QColor gray("#808080");
        editor.setProperty("accent", gray);
        client.setFillColor(gray.name());
        enumerator.removeEndpoint("virtual:0");
        QTRY_VERIFY(!client.layout().value("virtual:0").toMap().value("connected", true).toBool());
        editor.setSelected("virtual:0");
        QTRY_VERIFY(([&] {
            const auto data = client.preview().section(',', 1).toLatin1();
            const QImage preview = QImage::fromData(QByteArray::fromBase64(data));
            return !preview.isNull() && preview.pixelColor(5, 5) == gray;
        })());
        QImage image(320, 200, QImage::Format_ARGB32_Premultiplied);
        image.fill(gray);
        QPainter painter(&image);
        editor.paint(&painter);
        painter.end();
        for (const QRect &rect : {QRect(90, 44, 40, 12), QRect(152, 27, 17, 17)}) {
            const double contrast = maxContrastInRect(image, rect, gray);
            QVERIFY2(contrast >= 4.5, qPrintable(QString("disconnected contrast %1").arg(contrast)));
        }
    }

    void previewFrameRate()
    {
        // Default 30 fps with virtual devices and an open QML window.
        {
            QTemporaryDir runtime("/tmp/ompr.XXXXXX");
            QTemporaryDir plugins;
            QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
            VirtualEnumerator enumerator(2);
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));

            QLocalSocket control;
            control.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(control.waitForConnected());
            QTRY_COMPARE(call(control, "devices.list").value("result").toArray().size(), 2);
            QVERIFY(!call(control, "effect.set", {{"id", "rainbow"}}).contains("error"));

            // Measure device delivery rate while the window is closed.
            QTest::qWait(1200);
            const auto closedStatus = call(control, "status").value("result").toObject();
            QCOMPARE(closedStatus.value("fps").toInt(), 30);
            const double closedMeasuredFps = closedStatus.value("measuredFps").toDouble();
            QVERIFY2(closedMeasuredFps >= 22.0,
                     qPrintable(QString("closed measuredFps too low: %1").arg(closedMeasuredFps)));

            // Open the full window (Main.qml binds daemonClient.previewEnabled).
            Theme theme(runtime.path(), nullptr, "/nonexistent/hyprctl");
            QVERIFY(QFile::copy(QFINDTESTDATA("../src/i18n/en.json"), runtime.filePath("en.json")));
            Translator translator(runtime.filePath("language"), runtime.path());
            qApp->installTranslator(&translator);
            DaemonClient client(runtime.filePath("daemon.sock"));
            client.startMonitoring(1000);
            QQmlApplicationEngine engine;
            connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
            engine.rootContext()->setContextProperty("theme", &theme);
            engine.rootContext()->setContextProperty("translator", &translator);
            engine.rootContext()->setContextProperty("daemonClient", &client);
            engine.load(QUrl("qrc:/Main.qml"));
            QVERIFY(!engine.rootObjects().isEmpty());
            QTRY_VERIFY(!client.previewImage().isNull());

            QImage previous = client.previewImage();
            int distinctFrames = 0;
            bool measuring = true;
            connect(&client, &DaemonClient::previewChanged, this, [&] {
                if (!measuring) {
                    return;
                }
                const QImage current = client.previewImage();
                if (!current.isNull() && current != previous) {
                    QCOMPARE(current.size(), QSize(320, 200));
                    previous = current;
                    ++distinctFrames;
                }
            });
            QElapsedTimer elapsed;
            elapsed.start();
            QTest::qWait(1500);
            measuring = false;
            const double seconds = elapsed.nsecsElapsed() / 1e9;
            const double distinctFps = distinctFrames / seconds;
            // Must exceed the old 10 fps ceiling and track the 30 fps target.
            QVERIFY2(distinctFps >= 20.0,
                     qPrintable(QString("distinct preview fps too low: %1 (%2 frames in %3 s)")
                                    .arg(distinctFps).arg(distinctFrames).arg(seconds)));
            QVERIFY2(distinctFps <= 36.0,
                     qPrintable(QString("distinct preview fps unexpectedly high: %1").arg(distinctFps)));

            const auto openStatus = call(control, "status").value("result").toObject();
            const double openMeasuredFps = openStatus.value("measuredFps").toDouble();
            // The preview must keep nearly every frame the daemon renders, not just beat 10 fps.
            QVERIFY2(distinctFps >= openMeasuredFps * 0.9,
                     qPrintable(QString("preview drops frames: %1 of %2 fps")
                                    .arg(distinctFps).arg(openMeasuredFps)));
            QVERIFY2(openMeasuredFps >= 20.0 && openMeasuredFps >= closedMeasuredFps * 0.85,
                     qPrintable(QString("preview lowered measuredFps: closed=%1 open=%2")
                                    .arg(closedMeasuredFps).arg(openMeasuredFps)));

            // Existing canvas.get PNG reply still works for other clients.
            const auto snapshot = call(control, "canvas.get").value("result").toObject();
            QCOMPARE(snapshot.value("width").toInt(), 320);
            QCOMPARE(snapshot.value("height").toInt(), 200);
            QCOMPARE(snapshot.value("format").toString(), QString("png"));
            const auto png = QImage::fromData(
                QByteArray::fromBase64(snapshot.value("data").toString().toLatin1()), "PNG");
            QCOMPARE(png.size(), QSize(320, 200));
            qApp->removeTranslator(&translator);
        }

        // Non-default configured fps in config.json (20 fps).
        {
            const auto configDir = m_config.filePath(QUuid::createUuid().toString());
            QVERIFY(QDir().mkpath(configDir));
            write(configDir + "/config.json", R"({"fps":20,"smbus":false})");
            qputenv("OMANEON_CONFIG_DIR", configDir.toUtf8());

            QTemporaryDir runtime("/tmp/ompr2.XXXXXX");
            QTemporaryDir plugins;
            QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
            VirtualEnumerator enumerator(1);
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));

            QLocalSocket control;
            control.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(control.waitForConnected());
            QVERIFY(!call(control, "effect.set", {{"id", "rainbow"}}).contains("error"));

            DaemonClient client(runtime.filePath("daemon.sock"));
            client.setPreviewEnabled(true);
            client.connectToDaemon();
            QTRY_VERIFY(!client.previewImage().isNull());

            QImage previous = client.previewImage();
            int distinctFrames = 0;
            bool measuring = true;
            connect(&client, &DaemonClient::previewChanged, this, [&] {
                if (!measuring) {
                    return;
                }
                const QImage current = client.previewImage();
                if (!current.isNull() && current != previous) {
                    previous = current;
                    ++distinctFrames;
                }
            });
            QElapsedTimer elapsed;
            elapsed.start();
            QTest::qWait(1200);
            measuring = false;
            const double distinctFps = distinctFrames / (elapsed.nsecsElapsed() / 1e9);
            QVERIFY2(distinctFps >= 14.0 && distinctFps <= 24.0,
                     qPrintable(QString("configured 20 fps preview mismatch: %1").arg(distinctFps)));
            const auto status = call(control, "status").value("result").toObject();
            QCOMPARE(status.value("fps").toInt(), 20);
            const double measuredFps = status.value("measuredFps").toDouble();
            QVERIFY(measuredFps >= 14.0);
            QVERIFY2(distinctFps >= measuredFps * 0.9,
                     qPrintable(QString("preview drops frames: %1 of %2 fps")
                                    .arg(distinctFps).arg(measuredFps)));
        }
    }

    void previewWithOlderDaemon()
    {
        QTemporaryDir runtime("/tmp/ompo.XXXXXX");
        QTemporaryDir plugins;
        VirtualEnumerator enumerator(0);
        const auto path = runtime.filePath("daemon.sock");
        auto daemon = std::make_unique<Daemon>(path, &enumerator, QStringList{plugins.path()});
        // Daemons from before the frame push do not know this method.
        QVERIFY(daemon->m_methods.remove("canvas.subscribe"));
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));

        DaemonClient client(path);
        client.setPreviewEnabled(true);
        client.startMonitoring(50);
        QTRY_VERIFY(!client.previewImage().isNull());
        client.setFillColor("#224466");
        QTRY_COMPARE(client.previewImage().pixelColor(5, 5).name(), QString("#224466"));

        // Hidden windows stop asking.
        client.setPreviewEnabled(false);
        QTest::qWait(150);
        client.setFillColor("#664422");
        QTest::qWait(300);
        QCOMPARE(client.previewImage().pixelColor(5, 5).name(), QString("#224466"));
        client.setPreviewEnabled(true);
        QTRY_COMPARE(client.previewImage().pixelColor(5, 5).name(), QString("#664422"));

        // Restarting into the new version goes back to pushed frames.
        daemon.reset();
        QTRY_VERIFY(!client.connected());
        daemon = std::make_unique<Daemon>(path, &enumerator, QStringList{plugins.path()});
        QVERIFY2(daemon->start(&error), qPrintable(error));
        QTRY_COMPARE(daemon->m_previewSubscribers.size(), 1);
        QTRY_VERIFY(!client.previewImage().isNull());
        QVERIFY(!client.m_previewPoll.isActive());
    }

    void previewIdleAndVisibility()
    {
        QTemporaryDir runtime("/tmp/ompv.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(1);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        daemon.setIdlePolicy(4, 60000);
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));

        QLocalSocket control;
        control.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(control.waitForConnected());
        QTRY_COMPARE(call(control, "devices.list").value("result").toArray().size(), 1);

        Theme theme(runtime.path(), nullptr, "/nonexistent/hyprctl");
        QVERIFY(QFile::copy(QFINDTESTDATA("../src/i18n/en.json"), runtime.filePath("en.json")));
        Translator translator(runtime.filePath("language"), runtime.path());
        qApp->installTranslator(&translator);
        {
            DaemonClient client(runtime.filePath("daemon.sock"));
            client.startMonitoring(1000);
            QQmlApplicationEngine engine;
            connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
            engine.rootContext()->setContextProperty("theme", &theme);
            engine.rootContext()->setContextProperty("translator", &translator);
            engine.rootContext()->setContextProperty("daemonClient", &client);
            engine.load(QUrl("qrc:/Main.qml"));
            QVERIFY(!engine.rootObjects().isEmpty());
            auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
            QVERIFY(window);

            // Initial frame arrives on static effect, then daemon goes idle with zero further traffic.
            QTRY_VERIFY(!client.previewImage().isNull());
            QTRY_VERIFY(call(control, "status").value("result").toObject().value("idle").toBool());

            // Subscribe a raw socket too so we can assert zero wire bytes while idle.
            QLocalSocket wire;
            wire.connectToServer(runtime.filePath("daemon.sock"));
            QVERIFY(wire.waitForConnected());
            QCOMPARE(call(wire, "canvas.subscribe", {{"enabled", true}})
                         .value("result").toObject().value("subscribed").toBool(), true);
            QTRY_VERIFY(wire.canReadLine());
            const auto initialEvent = QJsonDocument::fromJson(wire.readLine()).object();
            QCOMPARE(initialEvent.value("event").toString(), QString("canvas.frame"));

            int idleUpdates = 0;
            auto conn = connect(&client, &DaemonClient::previewChanged, this, [&] { ++idleUpdates; });
            QTest::qWait(400);
            QCOMPARE(idleUpdates, 0);
            QCOMPARE(wire.bytesAvailable(), qint64(0));

            // A static color change pushes one updated frame, then returns to silence.
            QVERIFY(!call(control, "color.set", {{"color", "#224466"}}).contains("error"));
            QTRY_COMPARE(client.previewImage().pixelColor(160, 100).name(), QString("#224466"));
            QTRY_VERIFY(call(control, "status").value("result").toObject().value("idle").toBool());
            idleUpdates = 0;
            wire.readAll();
            QTest::qWait(300);
            QCOMPARE(idleUpdates, 0);
            QCOMPARE(wire.bytesAvailable(), qint64(0));
            QCOMPARE(call(wire, "canvas.subscribe", {{"enabled", false}})
                         .value("result").toObject().value("subscribed").toBool(), false);
            wire.disconnectFromServer();
            disconnect(conn);

            // Switch to an animated effect: frames flow while visible, stop when minimized/hidden/closed.
            QVERIFY(!call(control, "effect.set", {{"id", "rainbow"}}).contains("error"));
            int updates = 0;
            connect(&client, &DaemonClient::previewChanged, this, [&] { ++updates; });
            QTRY_VERIFY(updates >= 3);

            window->setVisibility(QWindow::Minimized);
            QTRY_VERIFY(!client.previewEnabled());
            QTRY_VERIFY(daemon.m_previewSubscribers.isEmpty());
            updates = 0;
            QTest::qWait(350);
            QCOMPARE(updates, 0);

            window->setVisibility(QWindow::Windowed);
            QTRY_VERIFY(client.previewEnabled());
            QTRY_VERIFY(updates >= 3);

            window->hide();
            QTRY_VERIFY(!client.previewEnabled());
            QTRY_VERIFY(daemon.m_previewSubscribers.isEmpty());
            updates = 0;
            QTest::qWait(350);
            QCOMPARE(updates, 0);

            window->show();
            QTRY_VERIFY(client.previewEnabled());
            QTRY_VERIFY(!daemon.m_previewSubscribers.isEmpty());
        }
        // Closing the window / destroying the client removes its subscription cleanly.
        QTRY_VERIFY(daemon.m_previewSubscribers.isEmpty());
        qApp->removeTranslator(&translator);
    }

    void previewBackpressureAndReconnect()
    {
        QTemporaryDir runtime("/tmp/ompb.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(1);
        auto daemon = std::make_unique<Daemon>(runtime.filePath("daemon.sock"), &enumerator,
                                               QStringList{plugins.path()});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));

        QLocalSocket control;
        control.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(control.waitForConnected());
        QTRY_COMPARE(call(control, "devices.list").value("result").toArray().size(), 1);

        // Parameter validation for canvas.subscribe.
        for (const auto &bad : QList<QJsonObject>{{}, {{"enabled", "true"}},
                 {{"enabled", 1}}, {{"enabled", QJsonValue::Null}}}) {
            QCOMPARE(call(control, "canvas.subscribe", bad)
                         .value("error").toObject().value("code").toString(),
                     QString("invalid_params"));
        }
        QVERIFY(daemon->m_previewSubscribers.isEmpty());

        QVERIFY(!call(control, "effect.set", {{"id", "rainbow"}}).contains("error"));

        // Raw AF_UNIX client that subscribes and then stops reading completely.
        const int stuckFd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        QVERIFY(stuckFd >= 0);
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        const auto encodedPath = QFile::encodeName(runtime.filePath("daemon.sock"));
        QVERIFY(encodedPath.size() < int(sizeof(address.sun_path)));
        std::copy(encodedPath.begin(), encodedPath.end(), address.sun_path);
        QCOMPARE(::connect(stuckFd, reinterpret_cast<sockaddr *>(&address), sizeof(address)), 0);
        const QByteArray subscribeReq =
            "{\"id\":1,\"method\":\"canvas.subscribe\",\"params\":{\"enabled\":true}}\n";
        QCOMPARE(::write(stuckFd, subscribeReq.constData(), size_t(subscribeReq.size())),
                 subscribeReq.size());
        QTRY_COMPARE(daemon->m_previewSubscribers.size(), 1);
        auto *stuckServerSocket = daemon->m_previewSubscribers.keys().first();

        // A second healthy subscriber receives smooth frames without interference.
        DaemonClient healthy(runtime.filePath("daemon.sock"));
        healthy.setPreviewEnabled(true);
        healthy.connectToDaemon();
        QTRY_VERIFY(!healthy.previewImage().isNull());
        QTRY_COMPARE(daemon->m_previewSubscribers.size(), 2);

        QImage previous = healthy.previewImage();
        int healthyFrames = 0;
        connect(&healthy, &DaemonClient::previewChanged, this, [&] {
            const QImage current = healthy.previewImage();
            if (!current.isNull() && current != previous) {
                previous = current;
                ++healthyFrames;
            }
        });

        QElapsedTimer elapsed;
        elapsed.start();
        QTest::qWait(1500);
        const double healthyFps = healthyFrames / (elapsed.nsecsElapsed() / 1e9);

        // Stuck client's server-side write buffer actually hit backpressure (> 0) and stayed
        // bounded (at most one frame, ~256 KiB), never accumulating the ~45 rendered frames.
        QVERIFY2(stuckServerSocket->bytesToWrite() > 0,
                 "expected stuck client socket buffer to fill and engage backpressure");
        QVERIFY2(stuckServerSocket->bytesToWrite() <= 512 * 1024,
                 qPrintable(QString("unbounded daemon queue for stuck client: %1 bytes")
                                .arg(stuckServerSocket->bytesToWrite())));
        QVERIFY2(healthyFps >= 20.0,
                 qPrintable(QString("healthy subscriber slowed by stuck client: %1 fps").arg(healthyFps)));
        const double measuredFps = call(control, "status").value("result").toObject()
                                       .value("measuredFps").toDouble();
        QVERIFY2(measuredFps >= 20.0,
                 qPrintable(QString("daemon measuredFps slowed by stuck client: %1").arg(measuredFps)));

        // Mid-stream disconnect cleans up the stuck subscriber immediately.
        ::close(stuckFd);
        QTRY_COMPARE(daemon->m_previewSubscribers.size(), 1);

        // Disconnected client clears its preview and resumes streaming after reconnecting.
        DaemonClient reconnecting(runtime.filePath("daemon.sock"));
        LayoutEditor editor;
        editor.setClient(&reconnecting);
        reconnecting.setPreviewEnabled(true);
        reconnecting.startMonitoring(50);
        QTRY_VERIFY(!reconnecting.previewImage().isNull());
        QVERIFY(!reconnecting.preview().isEmpty());

        daemon.reset();
        QTRY_VERIFY(!reconnecting.connected());
        QVERIFY(reconnecting.previewImage().isNull());
        QVERIFY(reconnecting.preview().isEmpty());

        daemon = std::make_unique<Daemon>(runtime.filePath("daemon.sock"), &enumerator,
                                          QStringList{plugins.path()});
        QVERIFY2(daemon->start(&error), qPrintable(error));
        QTRY_VERIFY(reconnecting.connected());
        QTRY_VERIFY(!reconnecting.previewImage().isNull());

        QLocalSocket control2;
        control2.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(control2.waitForConnected());
        QVERIFY(!call(control2, "effect.set", {{"id", "rainbow"}}).contains("error"));

        QImage resumedPrev = reconnecting.previewImage();
        int resumedFrames = 0;
        connect(&reconnecting, &DaemonClient::previewChanged, this, [&] {
            const QImage current = reconnecting.previewImage();
            if (!current.isNull() && current != resumedPrev) {
                resumedPrev = current;
                ++resumedFrames;
            }
        });
        QTRY_VERIFY_WITH_TIMEOUT(resumedFrames >= 5, 2000);
        // State polling still runs alongside active preview streaming.
        QTRY_COMPARE(reconnecting.status().value("effect").toString(), QString("rainbow"));
    }

    void workspaceWindow() { exerciseWindow(true); }
    void windowRedesign() { exerciseWindow(false); }

private:
    void exerciseWindow(bool workspace)
    {
        QTemporaryDir runtime("/tmp/omr.XXXXXX");
        QTemporaryDir plugins;
        write(plugins.filePath("virtual-suite.js"), R"JS(
// Source: original virtual test plugin for Omaneon UI tests; no external protocol.
export function Name() { return "Nollie 8 v2"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [6, 2]; }
export function LedNames() {
    const names = [];
    for (let i = 1; i <= 12; ++i) names.push("LED " + i);
    return names;
}
export function LedPositions() {
    const pos = [];
    for (let y = 0; y < 2; ++y)
        for (let x = 0; x < 6; ++x)
            pos.push([x, y]);
    return pos;
}
export function ControllableParameters() {
    const params = [];
    for (let c = 1; c <= 8; ++c) {
        params.push({property: "channel" + c + "Leds", label: "Channel " + c + " LEDs",
                     type: "number", min: -1, max: 126, step: 1, default: -1});
    }
    params.push({property: "idleColor", label: "Idle color", type: "color", default: '#000000'});
    return params;
}
let role = 0;
function makeGrid(cols, rows) {
    const names = [];
    const pos = [];
    for (let r = 0; r < rows; ++r) {
        for (let c = 0; c < cols; ++c) {
            names.push("LED " + (names.length + 1));
            pos.push([c, r]);
        }
    }
    device.setLeds([], []);
    device.setSize([cols, rows]);
    device.setLeds(names, pos);
}
export function Initialize() {
    const reply = device.read(1, 0);
    role = reply.length > 0 ? reply[0] : 0;
    if (role === 0) {
        device.name = "Nollie 8 v2";
        makeGrid(12, 6);
    } else if (role === 1) {
        device.name = "MSI MPG Z690 CARBON WIFI (Mystic Light)";
        makeGrid(5, 2);
    } else if (role === 2) {
        device.name = "ASUS Aura GPU (NVIDIA, ENE)";
        makeGrid(6, 1);
    } else if (role === 3) {
        device.name = "Aula F75";
        makeGrid(15, 5);
    } else if (role === 4) {
        device.name = "Logitech G502 HERO";
        makeGrid(2, 1);
    } else if (role === 5) {
        device.name = "Logitech G733";
        makeGrid(1, 2);
        device.setAbsent(true);
    }
}
export function Render() {
    if (role === 1) {
        throw new Error("Mystic Light short feature write");
    }
}
export function Shutdown() {}
)JS");

        VirtualEnumerator enumerator(6);
        for (int i = 0; i < 6; ++i) {
            QVERIFY(enumerator.queueReadReply(QString("virtual:%1").arg(i), QByteArray(1, char(i))));
        }
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));

        QVERIFY(QDir(runtime.path()).mkpath("themes/dark"));
        QVERIFY(QDir(runtime.path()).mkpath("themes/light"));
        QVERIFY(QDir(runtime.path()).mkpath("current"));
        write(runtime.filePath("themes/dark/colors.toml"),
            "mode = \"dark\"\naccent = \"#7aa2f7\"\nselection = \"#292e42\"\nmuted = \"#414868\"\n"
            "background = \"#1a1b26\"\nlighter_background = \"#24283b\"\nforeground = \"#c0caf5\"\n"
            "dark_foreground = \"#565f89\"\nred = \"#f7768e\"\nyellow = \"#e0af68\"\n");
        write(runtime.filePath("themes/light/colors.toml"),
            "mode = \"light\"\naccent = \"#1e66f5\"\nselection = \"#ccd0da\"\nmuted = \"#acb0be\"\n"
            "background = \"#eff1f5\"\ndark_background = \"#e3e4e8\"\nlighter_background = \"#dce0e8\"\n"
            "foreground = \"#4c4f69\"\ndark_foreground = \"#9ca0b0\"\nlight_foreground = \"#5c5f77\"\n"
            "red = \"#d20f39\"\nyellow = \"#df8e1d\"\n");
        auto switchTheme = [&](const QString &name) {
            const QString link = runtime.filePath("current/theme");
            QFile::remove(link);
            QVERIFY(QFile::link(runtime.filePath("themes/" + name), link));
            write(runtime.filePath("current/theme.name"), name.toUtf8() + '\n');
        };
        switchTheme("dark");

        Theme theme(runtime.filePath("current"), nullptr, "/nonexistent/hyprctl");
        QVERIFY(QFile::copy(QFINDTESTDATA("../src/i18n/en.json"), runtime.filePath("en.json")));
        Translator translator(runtime.filePath("language"), runtime.path());
        DaemonClient client(runtime.filePath("daemon.sock"));
        client.startMonitoring(100);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        QList<QQmlError> warnings;
        connect(&engine, &QQmlEngine::warnings, this,
                [&](const QList<QQmlError> &errors) { warnings.append(errors); });
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1160, 800);

        QTRY_COMPARE_WITH_TIMEOUT(client.effects().size(), 7, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(client.devices().size(), 6, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!client.preview().isEmpty(), 10000);

        // Configure realistic placements, Rainbow wave, Nollie channel counts and brightness override.
        client.selectEffect("rainbow");
        QTRY_COMPARE(client.effect().value("id").toString(), QString("rainbow"));
        if (workspace) {
            checkWorkspaceControls(window, client);
            for (const auto &warning : warnings) {
                qDebug().noquote() << warning.toString();
            }
            QVERIFY(warnings.isEmpty());
            return;
        }
        client.setParameter("virtual:0", "channel1Leds", 40);
        client.setParameter("virtual:0", "channel2Leds", 16);
        client.setParameter("virtual:0", "channel3Leds", 16);
        client.setOutput("virtual:0", "brightness", 0.85);
        client.setPlacement("virtual:0", {{"x", 0.05}, {"y", 0.10}, {"width", 0.36}, {"height", 0.40}, {"rotation", 0}}, true);
        client.setPlacement("virtual:1", {{"x", 0.49}, {"y", 0.10}, {"width", 0.24}, {"height", 0.17}, {"rotation", 0}}, true);
        client.setPlacement("virtual:2", {{"x", 0.49}, {"y", 0.39}, {"width", 0.28}, {"height", 0.11}, {"rotation", 0}}, true);
        client.setPlacement("virtual:3", {{"x", 0.05}, {"y", 0.64}, {"width", 0.46}, {"height", 0.25}, {"rotation", 0}}, true);
        client.setPlacement("virtual:4", {{"x", 0.55}, {"y", 0.68}, {"width", 0.10}, {"height", 0.16}, {"rotation", 0}}, true);
        client.setPlacement("virtual:5", {{"x", 0.80}, {"y", 0.64}, {"width", 0.13}, {"height", 0.25}, {"rotation", 0}}, true);
        QTRY_COMPARE(client.output().value("devices").toMap().value("virtual:0").toMap().value("brightness").toDouble(), 0.85);
        QTRY_VERIFY(([&] {
            for (const auto &v : client.devices()) {
                const auto m = v.toMap();
                if (m.value("id") == "virtual:0") {
                    for (const auto &p : m.value("parameters").toList()) {
                        if (p.toMap().value("property") == "channel1Leds")
                            return p.toMap().value("value").toInt() == 40;
                    }
                }
            }
            return false;
        })());
        QTRY_VERIFY(([&] {
            for (const auto &v : client.devices()) {
                const auto m = v.toMap();
                if (m.value("id") == "virtual:1")
                    return m.value("state").toString() == "failed";
            }
            return false;
        })());

        std::function<QQuickItem *(QQuickItem *, const QString &)> findItem =
            [&](QQuickItem *item, const QString &name) -> QQuickItem * {
            if (item->objectName() == name) {
                return item;
            }
            for (auto *child : item->childItems()) {
                if (auto *found = findItem(child, name)) {
                    return found;
                }
            }
            return nullptr;
        };
        auto clickItem = [&](const QString &name) {
            auto *item = findItem(window->contentItem(), name);
            QVERIFY2(item, qPrintable("Missing item: " + name));
            QTRY_VERIFY2(item->isVisible(), qPrintable("Hidden item: " + name));
            const auto pt = item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pt.toPoint());
        };

        const QString shotDir = QDir(QFINDTESTDATA("../build")).filePath("screenshots");
        QVERIFY(QDir().mkpath(shotDir));

        auto *editor = window->findChild<LayoutEditor *>("layoutEditor");
        QVERIFY(editor);
        QVERIFY(editor->selected().isEmpty());

        // 1. At 1160x800, effects list, whole canvas, and inspector (effect params) are visible
        //    without scrolling the window, and all 7 effects fit without scrolling their list.
        auto *effectsPanel = findItem(window->contentItem(), "effectsPanel");
        auto *effectList = findItem(window->contentItem(), "effectList");
        auto *inspectorEffect = findItem(window->contentItem(), "inspectorEffectSection");
        auto *inspectorDevice = findItem(window->contentItem(), "inspectorDeviceSection");
        auto *inspectorTitle = findItem(window->contentItem(), "inspectorTitle");
        auto *inspectorSubtitle = findItem(window->contentItem(), "inspectorSubtitle");
        QVERIFY(effectsPanel && effectList && inspectorEffect && inspectorDevice
                && inspectorTitle && inspectorSubtitle);
        QVERIFY(effectsPanel->isVisible() && editor->isVisible());
        QVERIFY(inspectorEffect->isVisible() && !inspectorDevice->isVisible());
        QCOMPARE(inspectorTitle->property("text").toString(), QString("Rainbow wave"));
        QVERIFY(!inspectorSubtitle->property("text").toString().isEmpty());
        // Effects list fits all 7 effects without scrolling.
        auto *effectsScroll = findItem(window->contentItem(), "effectsScroll");
        QVERIFY(effectsScroll);
        QVERIFY2(effectList->property("contentHeight").toReal() <= effectsScroll->property("availableHeight").toReal() + 1.0,
                 qPrintable(QString("contentHeight=%1 availH=%2 panelH=%3")
                     .arg(effectList->property("contentHeight").toReal())
                     .arg(effectsScroll->property("availableHeight").toReal())
                     .arg(effectsPanel->height())));
        // Canvas fits completely within the 1160x800 window.
        const auto canvasRect = editor->mapRectToScene(editor->boundingRect());
        QVERIFY(canvasRect.left() >= 0 && canvasRect.top() >= 0
                && canvasRect.right() <= window->width() && canvasRect.bottom() <= window->height());
        // Device setup controls (LED counts, idle color, white balance, gamma) are NOT visible on Lights page.
        auto *devicesPage = findItem(window->contentItem(), "devicesPage");
        QVERIFY(devicesPage && !devicesPage->isVisible());
        QVERIFY(!findItem(window->contentItem(), "parameterSpin-virtual:0-channel1Leds"));

        QTest::qWait(200);
        QVERIFY(window->grabWindow().save(shotDir + "/lights-1160x800-effect.png"));

        // 2. Selecting a device in the device list changes the inspector to that device.
        clickItem("lightsDevice-virtual:0");
        QTRY_COMPARE(editor->selected(), QString("virtual:0"));
        QVERIFY(!inspectorEffect->isVisible() && inspectorDevice->isVisible());
        QCOMPARE(inspectorTitle->property("text").toString(), QString("Nollie 8 v2"));
        // This fixture declares no zones.
        QVERIFY(!editor->canSplit());
        QVERIFY(!findItem(window->contentItem(), "splitButton")->isVisible());
        auto *inheritBtn = findItem(window->contentItem(), "deviceBrightnessInheritButton");
        auto *inheritedTag = findItem(window->contentItem(), "deviceBrightnessInherited");
        QVERIFY(inheritBtn && inheritedTag);
        QVERIFY(inheritBtn->isVisible() && !inheritedTag->isVisible());
        QTest::qWait(200);
        QVERIFY(window->grabWindow().save(shotDir + "/lights-1160x800-device.png"));

        // Clicking Inherit reverts brightness override and shows Inherited badge.
        clickItem("deviceBrightnessInheritButton");
        QTRY_VERIFY(inheritedTag->isVisible() && !inheritBtn->isVisible());
        // Re-apply brightness override for Devices page screenshot & Inherit all test.
        client.setOutput("virtual:0", "brightness", 0.85);
        QTRY_VERIFY(inheritBtn->isVisible());

        // Long device name + error shows in full in Inspector.
        clickItem("lightsDevice-virtual:1");
        QTRY_COMPARE(editor->selected(), QString("virtual:1"));
        QCOMPARE(inspectorTitle->property("text").toString(),
                 QString("MSI MPG Z690 CARBON WIFI (Mystic Light)"));
        QVERIFY(inspectorSubtitle->property("text").toString().contains("Mystic Light short feature write"));

        // Deselecting via Escape returns Inspector to effect parameters.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(editor->selected().isEmpty());
        QVERIFY(inspectorEffect->isVisible() && !inspectorDevice->isVisible());

        // Selecting on canvas and clicking empty canvas deselects back to effect parameters.
        const auto nolliePt = editor->mapToScene(QPointF(editor->width() * 0.20, editor->height() * 0.25));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, nolliePt.toPoint());
        QTRY_COMPARE(editor->selected(), QString("virtual:0"));
        const auto emptyPt = editor->mapToScene(QPointF(editor->width() * 0.96, editor->height() * 0.05));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, emptyPt.toPoint());
        QTRY_VERIFY(editor->selected().isEmpty());

        // 3. Selecting Nollie and clicking "Set up device ->" jumps straight to Nollie on Devices page (2 actions).
        clickItem("lightsDevice-virtual:0");
        QTRY_COMPARE(editor->selected(), QString("virtual:0"));
        clickItem("setupDeviceButton");
        QTRY_VERIFY(devicesPage->isVisible());
        QTest::qWait(200);

        auto *ch1Spin = findItem(window->contentItem(), "parameterSpin-virtual:0-channel1Leds");
        auto *ch4Spin = findItem(window->contentItem(), "parameterSpin-virtual:0-channel4Leds");
        auto *idleBtn = findItem(window->contentItem(), "parameterColor-virtual:0-idleColor");
        auto *inheritAllBtn = findItem(window->contentItem(), "inheritAllButton");
        QVERIFY(ch1Spin && ch4Spin && idleBtn && inheritAllBtn);
        QVERIFY(ch1Spin->isVisible() && ch4Spin->isVisible() && idleBtn->isVisible());
        // Integer parameters show no decimals; -1 shows as Automatic.
        QCOMPARE(ch1Spin->property("displayText").toString(), QString("40"));
        QCOMPARE(ch4Spin->property("displayText").toString(), QString("Automatic"));
        QVERIFY(inheritAllBtn->isEnabled());
        QVERIFY(window->grabWindow().save(shotDir + "/devices-1160x800-nollie.png"));

        // Typing a count reaches the daemon, and the field keeps following it afterwards.
        auto channel1 = [&] {
            for (const auto &device : client.devices()) {
                for (const auto &parameter : device.toMap().value("parameters").toList()) {
                    if (device.toMap().value("id") == "virtual:0"
                        && parameter.toMap().value("property") == "channel1Leds") {
                        return parameter.toMap().value("value").toInt();
                    }
                }
            }
            return -2;
        };
        auto *ch1Text = ch1Spin->property("contentItem").value<QQuickItem *>();
        QVERIFY(ch1Text);
        auto typeCount = [&](const QString &text) {
            ch1Text->forceActiveFocus();
            QMetaObject::invokeMethod(ch1Text, "selectAll");
            for (const QChar key : text) {
                QTest::keyClick(window, key.toLatin1());
            }
            QTest::keyClick(window, Qt::Key_Return);
        };
        typeCount("25");
        QTRY_COMPARE(channel1(), 25);
        QCOMPARE(ch1Text->property("text").toString(), QString("25"));
        typeCount("25");
        client.setParameter("virtual:0", "channel1Leds", 30);
        QTRY_COMPARE(channel1(), 30);
        QTRY_COMPARE(ch1Spin->property("value").toInt(), 30);
        QTRY_COMPARE(ch1Text->property("text").toString(), QString("30"));
        typeCount("-1");
        QTRY_COMPARE(channel1(), -1);
        QTRY_COMPARE(ch1Text->property("text").toString(), QString("Automatic"));
        typeCount("999");
        QTRY_COMPARE(channel1(), 126);
        QTRY_COMPARE(ch1Text->property("text").toString(), QString("126"));
        client.setParameter("virtual:0", "channel1Leds", 40);
        QTRY_COMPARE(ch1Text->property("text").toString(), QString("40"));

        // Inherit all clears device output overrides.
        clickItem("inheritAllButton");
        QTRY_VERIFY(!inheritAllBtn->isEnabled());
        client.setOutput("virtual:0", "brightness", 0.85);
        QTRY_VERIFY(inheritAllBtn->isEnabled());

        // Switch to All devices on Devices page.
        clickItem("deviceList-all");
        QTest::qWait(200);
        auto *allDetail = findItem(window->contentItem(), "allDevicesDetail");
        QVERIFY(allDetail && allDetail->isVisible());
        QVERIFY(window->grabWindow().save(shotDir + "/devices-1160x800-all.png"));

        // 4. Compact 640x460: check header status dot, canvas on top, every tab, and Devices page.
        clickItem("navLights");
        editor->setSelected("");
        window->resize(640, 460);
        QTest::qWait(200);
        QCOMPARE(window->size(), QSize(640, 460));
        auto *statusDot = findItem(window->contentItem(), "daemonStatusDot");
        auto *compactTabs = findItem(window->contentItem(), "compactTabs");
        QVERIFY(statusDot && statusDot->isVisible());
        QVERIFY(compactTabs && compactTabs->isVisible());
        QVERIFY(editor->property("compact").toBool());
        const auto smallCanvasRect = editor->mapRectToScene(editor->boundingRect());
        QVERIFY(smallCanvasRect.left() >= 0 && smallCanvasRect.right() <= 640
                && smallCanvasRect.bottom() <= compactTabs->mapToScene(QPointF(0, 0)).y() + 30);

        clickItem("compactTabEffects");
        QTest::qWait(150);
        QVERIFY(window->grabWindow().save(shotDir + "/lights-640x460-effects-tab.png"));
        // The list is taller than this tab: the wheel and J both reach its last effect.
        const auto listPoint = effectList->mapToScene(QPointF(effectList->width() / 2, 20)).toPoint();
        QVERIFY(effectList->property("contentHeight").toReal() > effectList->height());
        QCOMPARE(effectList->property("contentY").toReal(), 0.0);
        QWheelEvent wheel(listPoint, window->mapToGlobal(listPoint), {}, {0, -120}, Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(window, &wheel);
        QTRY_VERIFY(effectList->property("contentY").toReal() > 0);
        effectList->forceActiveFocus();
        for (int i = 0; i < 7; ++i) {
            QTest::keyClick(window, Qt::Key_J);
        }
        QCOMPARE(effectList->property("currentIndex").toInt(), 6);
        auto *lastEffect = effectList->property("currentItem").value<QQuickItem *>();
        QVERIFY(lastEffect);
        QTRY_VERIFY(lastEffect->mapToScene(QPointF(0, lastEffect->height())).y() <= window->height());
        QVERIFY(lastEffect->mapToItem(effectList, QPointF(0, 0)).y() >= 0);

        clickItem("compactTabDevices");
        QTest::qWait(150);
        QVERIFY(window->grabWindow().save(shotDir + "/lights-640x460-devices-tab.png"));

        clickItem("compactTabInspector");
        QTest::qWait(150);
        QVERIFY(inspectorTitle->isVisible());
        QCOMPARE(inspectorTitle->property("text").toString(), QString("Rainbow wave"));
        QVERIFY(window->grabWindow().save(shotDir + "/lights-640x460-inspector-effect.png"));

        // Select small device G502 HERO -> Inspector header stays visible with full name.
        editor->setSelected("virtual:4");
        QTest::qWait(150);
        QVERIFY(inspectorTitle->isVisible());
        QCOMPARE(inspectorTitle->property("text").toString(), QString("Logitech G502 HERO"));
        QVERIFY(window->grabWindow().save(shotDir + "/lights-640x460-inspector-device.png"));

        // Daemon refreshes keep the tab the user picked while a device stays selected.
        clickItem("compactTabDevices");
        QSignalSpy refreshes(&client, &DaemonClient::changed);
        QTRY_VERIFY(refreshes.size() >= 10);
        QCOMPARE(window->property("compactTab").toString(), QString("devices"));
        QCOMPARE(editor->selected(), QString("virtual:4"));

        // Devices page at 640x460 (All devices & Nollie 8 v2).
        clickItem("navDevices");
        clickItem("deviceList-all");
        QTest::qWait(150);
        QVERIFY(window->grabWindow().save(shotDir + "/devices-640x460-all.png"));

        clickItem("deviceList-virtual:0");
        QTest::qWait(150);
        QVERIFY(window->grabWindow().save(shotDir + "/devices-640x460-nollie.png"));

        // 5. Light theme Lights page at 1160x800.
        clickItem("navLights");
        window->resize(1160, 800);
        editor->setSelected("virtual:0");
        switchTheme("light");
        QTRY_VERIFY(theme.light());
        QTest::qWait(200);
        QVERIFY(window->grabWindow().save(shotDir + "/lights-1160x800-light-theme.png"));

        // A thin box: its top resize handle resizes, and its rotation handle still rotates.
        window->resize(640, 460);
        QTRY_VERIFY(editor->property("compact").toBool());
        const auto drag = [&](const QPointF &from, const QPointF &by) {
            const auto start = editor->mapToScene(from).toPoint();
            QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
            QTest::mouseMove(window, start + by.toPoint());
            QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, start + by.toPoint());
        };
        for (const double top : {0.4, 0.0}) {
            const double h = 15 / editor->height();
            client.setPlacement("virtual:2", {{"x", 0.4}, {"y", top}, {"width", 62 / editor->width()},
                                              {"height", h}, {"rotation", 0}}, true);
            editor->setSelected("virtual:2");
            const double middle = 0.4 * editor->width() + 31;
            // Near the top edge the rotation handle moves below the box.
            const double boxTop = top * editor->height();
            const double rotateY = top > 0 ? boxTop - 18 : boxTop + 15 + 18;
            drag({middle, boxTop + 1}, {0, 20});
            QCOMPARE(editor->placement().value("rotation").toDouble(), 0.0);
            QVERIFY(!qFuzzyCompare(editor->placement().value("height").toDouble(), h));
            client.setPlacement("virtual:2", {{"x", 0.4}, {"y", top}, {"width", 62 / editor->width()},
                                              {"height", h}, {"rotation", 0}}, true);
            drag({middle, rotateY}, {25, 0});
            QVERIFY(editor->placement().value("rotation").toDouble() != 0.0);
        }
        window->resize(1160, 800);

        // Unplugging a device keeps it selected only while a saved placement remains.
        editor->setSelected("virtual:3");
        enumerator.removeEndpoint("virtual:3");
        QTRY_VERIFY(editor->absent());
        QCOMPARE(editor->selected(), QString("virtual:3"));
        client.resetPlacement("virtual:4");
        // The window shows the reset at once; unplug only after the daemon has applied it.
        QTRY_COMPARE(client.m_layoutPending, 0);
        QVERIFY(client.layout().value("virtual:4").toMap().value("automatic").toBool());
        editor->setSelected("virtual:4");
        enumerator.removeEndpoint("virtual:4");
        QTRY_VERIFY(!client.layout().contains("virtual:4"));
        QVERIFY(editor->selected().isEmpty());
        QVERIFY(inspectorEffect->isVisible() && !inspectorDevice->isVisible());

        // Changing the effect elsewhere closes an open color picker instead of retargeting it.
        client.selectEffect("breathe");
        QTRY_COMPARE(client.effect().value("id").toString(), QString("breathe"));
        QPointer<QObject> picker;
        QTRY_VERIFY(([&] {
            auto *control = findItem(window->contentItem(), "parameterControl--first");
            for (auto *child : control ? control->children() : QObjectList{}) {
                if (child->objectName() == "parameterPicker--first") {
                    picker = child;
                }
            }
            return !picker.isNull();
        })());
        QMetaObject::invokeMethod(picker, "open");
        QTRY_VERIFY(picker->property("opened").toBool());
        client.selectEffect("aurora");
        QTRY_COMPARE(client.effect().value("id").toString(), QString("aurora"));
        QTRY_VERIFY(!picker || !picker->property("visible").toBool());

        // Whole-number fields only suit specs whose valid values are all whole.
        const QVariantMap whole{{"type", "number"}, {"min", -1}, {"step", 1}};
        QVERIFY(DaemonClient::integerParameter(whole));
        auto fractional = whole;
        fractional["min"] = 0.5;
        QVERIFY(!DaemonClient::integerParameter(fractional));
        fractional = whole;
        fractional["step"] = 1.5;
        QVERIFY(!DaemonClient::integerParameter(fractional));

        for (const auto &warning : warnings) {
            qDebug().noquote() << warning.toString();
        }
        QVERIFY(warnings.isEmpty());
    }

private slots:
    void shortcutsOverlay()
    {
        const auto previousDirection = QGuiApplication::layoutDirection();
        const auto restoreDirection = qScopeGuard([&] {
            QGuiApplication::setLayoutDirection(previousDirection);
        });

        QTemporaryDir runtime("/tmp/omsh.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(1);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));

        Theme theme(runtime.path(), nullptr, "/nonexistent/hyprctl");
        QVERIFY(QFile::copy(QFINDTESTDATA("../src/i18n/en.json"), runtime.filePath("en.json")));
        Translator translator(runtime.filePath("language"), runtime.path());
        DaemonClient client(runtime.filePath("daemon.sock"));
        client.startMonitoring(100);

        QQmlApplicationEngine engine;
        bool quitTriggered = false;
        connect(&engine, &QQmlEngine::quit, this, [&] { quitTriggered = true; });
        QList<QQmlError> warnings;
        connect(&engine, &QQmlEngine::warnings, this,
                [&](const QList<QQmlError> &errors) { warnings.append(errors); });
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1100, 720);
        QTRY_COMPARE(client.devices().size(), 1);
        QTRY_COMPARE(client.effects().size(), 7);
        QTRY_VERIFY(!client.preview().isEmpty());

        std::function<QQuickItem *(QQuickItem *, const QString &)> findItem =
            [&](QQuickItem *item, const QString &name) -> QQuickItem * {
            if (item->objectName() == name) {
                return item;
            }
            for (auto *child : item->childItems()) {
                if (auto *found = findItem(child, name)) {
                    return found;
                }
            }
            return nullptr;
        };

        auto *editor = findItem(window->contentItem(), "layoutEditor");
        auto *button = findItem(window->contentItem(), "shortcutsButton");
        auto *help = findItem(window->contentItem(), "shortcutHelp");
        auto *search = findItem(window->contentItem(), "shortcutSearch");
        auto *list = findItem(window->contentItem(), "shortcutList");
        auto *noResults = findItem(window->contentItem(), "shortcutNoResults");
        auto *scroll = findItem(window->contentItem(), "shortcutHelpScroll");
        QVERIFY(editor && button && help && search && list && noResults && scroll);

        const QString shotDir = qEnvironmentVariable("OMANEON_SHORTCUTS_SHOT_DIR");
        const auto grabShot = [&](const QString &name) {
            if (shotDir.isEmpty()) {
                return;
            }
            QVERIFY(QDir().mkpath(shotDir));
            QTest::qWait(120);
            QVERIFY(window->grabWindow().save(QDir(shotDir).filePath(name)));
        };

        // Open with Shift+? from the canvas; search field receives focus immediately.
        editor->forceActiveFocus();
        QVERIFY(editor->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Question, Qt::ShiftModifier);
        QTRY_VERIFY(window->property("helpVisible").toBool());
        QVERIFY(help->isVisible());
        QVERIFY(search->hasActiveFocus());
        QVERIFY(list->isVisible());
        QVERIFY(!noResults->isVisible());
        const int totalCount = list->property("count").toInt();
        QVERIFY2(totalCount >= 40, qPrintable(QString("Expected >= 40 rows, got %1").arg(totalCount)));
        QCOMPARE(list->property("currentIndex").toInt(), 0);
        grabShot("shortcuts-1100x720.png");

        // Verify two aligned columns, accessible names, and no horizontal cutoff in LTR.
        auto *row0 = findItem(list, "shortcutRow-0");
        auto *keys0 = findItem(list, "shortcutKeys-0");
        auto *action0 = findItem(list, "shortcutAction-0");
        auto *keys1 = findItem(list, "shortcutKeys-1");
        auto *action1 = findItem(list, "shortcutAction-1");
        QVERIFY(row0 && keys0 && action0 && keys1 && action1);
        const auto row0Rect = row0->mapRectToScene(row0->boundingRect());
        const auto keys0Rect = keys0->mapRectToScene(keys0->boundingRect());
        const auto action0Rect = action0->mapRectToScene(action0->boundingRect());
        const auto keys1Rect = keys1->mapRectToScene(keys1->boundingRect());
        const auto action1Rect = action1->mapRectToScene(action1->boundingRect());
        QVERIFY(keys0Rect.right() < action0Rect.left());
        QCOMPARE(keys0Rect.left(), keys1Rect.left());
        QCOMPARE(action0Rect.left(), action1Rect.left());
        QVERIFY(row0Rect.contains(keys0Rect.adjusted(0, 0, -0.5, -0.5)));
        QVERIFY(row0Rect.contains(action0Rect.adjusted(0, 0, -0.5, -0.5)));
        QVERIFY(keys0->property("contentWidth").toReal() <= keys0->width() + 0.5);
        QVERIFY(action0->property("contentWidth").toReal() <= action0->width() + 0.5);
        auto *acc0 = QAccessible::queryAccessibleInterface(row0);
        QVERIFY(acc0);
        QVERIFY(acc0->text(QAccessible::Name).contains("Tab"));
        QVERIFY(acc0->text(QAccessible::Name).contains("Cycle"));

        // Up and Down move the highlighted row and scroll the list to keep it in view.
        const qreal startY = list->property("contentY").toReal();
        for (int i = 0; i < 20; ++i) {
            QTest::keyClick(window, Qt::Key_Down);
        }
        QCOMPARE(list->property("currentIndex").toInt(), 20);
        QVERIFY(list->property("contentY").toReal() > startY);
        auto *currentItem = list->property("currentItem").value<QQuickItem *>();
        QVERIFY(currentItem);
        const auto listScene = list->mapRectToScene(list->boundingRect());
        const auto curScene = currentItem->mapRectToScene(currentItem->boundingRect());
        QVERIFY(curScene.top() >= listScene.top() - 1.0 && curScene.bottom() <= listScene.bottom() + 1.0);
        for (int i = 0; i < 20; ++i) {
            QTest::keyClick(window, Qt::Key_Up);
        }
        QCOMPARE(list->property("currentIndex").toInt(), 0);
        QCOMPARE(list->property("contentY").toReal(), 0.0);

        // Filter by action (case-insensitive).
        const auto typeText = [&](const QString &text) {
            for (const QChar ch : text) {
                QTest::keyClick(window, ch.toLatin1());
            }
        };
        typeText("ROTATE");
        QCOMPARE(search->property("text").toString(), QString("ROTATE"));
        const int rotateCount = list->property("count").toInt();
        QVERIFY(rotateCount >= 4 && rotateCount < totalCount);
        QCOMPARE(list->property("currentIndex").toInt(), 0);
        grabShot("shortcuts-1100x720-filtered.png");

        // Filter by key chord (case-insensitive).
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        typeText("ctrl+g");
        QCOMPARE(list->property("count").toInt(), 1);
        auto *matchedKeys = findItem(list, "shortcutKeys-0");
        auto *matchedAction = findItem(list, "shortcutAction-0");
        QVERIFY(matchedKeys && matchedAction);
        QCOMPARE(matchedKeys->property("text").toString(), QString("Ctrl+G"));
        QVERIFY(matchedAction->property("text").toString().contains("Group"));

        // Filter by section name.
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        typeText("effects");
        QCOMPARE(list->property("count").toInt(), 3);

        // Typing 'q' or '?' in search filters text without quitting or closing the overlay.
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_Q);
        QCOMPARE(search->property("text").toString(), QString("q"));
        QVERIFY(window->property("helpVisible").toBool());
        QVERIFY(!quitTriggered);
        QVERIFY(list->property("count").toInt() >= 1);
        // Clicking a row highlights it and does not run the action (e.g. Quit).
        auto *qRow = findItem(list, "shortcutRow-0");
        QVERIFY(qRow);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          qRow->mapToScene(qRow->boundingRect().center()).toPoint());
        QVERIFY(!quitTriggered);
        QVERIFY(window->property("helpVisible").toBool());
        QVERIFY(search->hasActiveFocus());

        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_Question, Qt::ShiftModifier);
        QCOMPARE(search->property("text").toString(), QString("?"));
        QVERIFY(window->property("helpVisible").toBool());
        QCOMPARE(list->property("count").toInt(), 1);

        // Search without results displays the empty state.
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        typeText("zzznomatch");
        QCOMPARE(list->property("count").toInt(), 0);
        QVERIFY(!scroll->isVisible());
        QVERIFY(noResults->isVisible());
        QVERIFY(!noResults->property("text").toString().isEmpty());

        // Tab stays inside the modal, and undo cannot edit the canvas behind it.
        auto *close = findItem(window->contentItem(), "shortcutHelpClose");
        QVERIFY(close);
        client.setPlacement("virtual:0", {{"x", 0.2}, {"y", 0.2}, {"width", 0.3}, {"height", 0.2}, {"rotation", 0}});
        QTRY_COMPARE(client.m_layoutPending, 0);
        const auto moved = client.layout();
        QTest::keyClick(window, Qt::Key_Tab);
        QVERIFY(close->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_Tab);
        QVERIFY(search->hasActiveFocus());
        QTest::qWait(50);
        QCOMPARE(client.layout(), moved);

        // Escape closes and returns focus to the canvas.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->property("helpVisible").toBool());
        QVERIFY(!help->isVisible());
        QTRY_VERIFY(editor->hasActiveFocus());

        // Open via Shortcuts button from another focused control (effectList), then close by clicking outside.
        auto *effects = findItem(window->contentItem(), "effectList");
        QVERIFY(effects);
        effects->forceActiveFocus();
        QVERIFY(effects->hasActiveFocus());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          button->mapToScene(button->boundingRect().center()).toPoint());
        QTRY_VERIFY(window->property("helpVisible").toBool());
        QVERIFY(search->hasActiveFocus());
        QVERIFY(search->property("text").toString().isEmpty());
        QCOMPARE(list->property("count").toInt(), totalCount);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, QPoint(8, 8));
        QTRY_VERIFY(!window->property("helpVisible").toBool());
        QTRY_VERIFY(effects->hasActiveFocus());

        // No mouse button may reach the canvas behind and take the focus from the search field.
        window->resize(1800, 1000);
        const auto canvasEdge = editor->mapToScene({editor->width() / 2, 20}).toPoint();
        window->setProperty("helpVisible", true);
        QTRY_VERIFY(search->hasActiveFocus());
        QTest::mouseClick(window, Qt::MiddleButton, Qt::NoModifier,
                          help->mapToScene({help->width() / 2, 4}).toPoint());
        QVERIFY(search->hasActiveFocus());
        QVERIFY(!help->mapRectToScene(help->boundingRect()).contains(canvasEdge));
        QTest::mouseClick(window, Qt::MiddleButton, Qt::NoModifier, canvasEdge);
        QTRY_VERIFY(!window->property("helpVisible").toBool());
        QTRY_VERIFY(effects->hasActiveFocus());

        // Compact window (640 x 460): fits inside window with two aligned columns.
        window->resize(640, 460);
        QTest::keyClick(window, Qt::Key_Question);
        QTRY_VERIFY(window->property("helpVisible").toBool());
        QTest::qWait(100);
        QVERIFY(window->contentItem()->boundingRect().contains(help->mapRectToScene(help->boundingRect())));
        QVERIFY(search->hasActiveFocus());
        auto *compactKeys = findItem(list, "shortcutKeys-0");
        auto *compactAction = findItem(list, "shortcutAction-0");
        QVERIFY(compactKeys && compactAction);
        QVERIFY(compactKeys->mapRectToScene(compactKeys->boundingRect()).right()
                < compactAction->mapRectToScene(compactAction->boundingRect()).left());
        grabShot("shortcuts-640x460.png");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->property("helpVisible").toBool());

        // Right-to-left layout: keys column mirrors to the right of the action column.
        QGuiApplication::setLayoutDirection(Qt::RightToLeft);
        window->resize(1100, 720);
        QTest::qWait(100);
        QTest::keyClick(window, Qt::Key_Question, Qt::ShiftModifier);
        QTRY_VERIFY(window->property("helpVisible").toBool());
        QTest::qWait(100);
        auto *rtlKeys = findItem(list, "shortcutKeys-0");
        auto *rtlAction = findItem(list, "shortcutAction-0");
        QVERIFY(rtlKeys && rtlAction);
        QVERIFY(rtlKeys->mapRectToScene(rtlKeys->boundingRect()).left()
                > rtlAction->mapRectToScene(rtlAction->boundingRect()).right());
        QCOMPARE(rtlKeys->property("effectiveHorizontalAlignment").toInt(), int(Qt::AlignRight));
        QCOMPARE(rtlAction->property("effectiveHorizontalAlignment").toInt(), int(Qt::AlignRight));
        grabShot("shortcuts-1100x720-rtl.png");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->property("helpVisible").toBool());

        QVERIFY(!quitTriggered);
        for (const auto &warning : warnings) {
            qDebug().noquote() << warning.toString();
        }
        QVERIFY(warnings.isEmpty());
    }

    void windowDeviceListFold()
    {
        const auto previousDirection = QGuiApplication::layoutDirection();
        const auto restoreDirection = qScopeGuard([&] {
            QGuiApplication::setLayoutDirection(previousDirection);
        });

        QTemporaryDir runtime("/tmp/omfl.XXXXXX");
        QTemporaryDir plugins;
        write(plugins.filePath("zoned-controller.js"), R"JS(
// Source: original virtual test plugin for Omaneon UI fold tests; no external protocol.
export function Name() { return "Nollie 8 v2"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [2, 8]; }
export function LedNames() {
    const names = [];
    for (let ch = 1; ch <= 8; ++ch) {
        if (ch <= 4) {
            names.push("Ch" + ch + " LED 1", "Ch" + ch + " LED 2");
        }
    }
    return names;
}
export function LedPositions() {
    const pos = [];
    for (let ch = 0; ch < 4; ++ch) {
        pos.push([0, ch], [1, ch]);
    }
    return pos;
}
export function Zones() {
    const zones = [];
    let index = 0;
    for (let ch = 1; ch <= 8; ++ch) {
        const leds = ch <= 4 ? [index++, index++] : [];
        const positions = ch <= 4 ? [[0, 0], [1, 0]] : [];
        zones.push({
            id: "ch" + ch,
            name: "Channel " + ch,
            size: [ch <= 4 ? 2 : 1, 1],
            leds,
            positions
        });
    }
    return zones;
}
let role = 0;
export function Initialize() {
    const reply = device.read(1, 0);
    role = reply.length > 0 ? reply[0] : 0;
    const names = [
        "Nollie 8 v2",
        "MSI MPG Z690 CARBON WIFI (Mystic Light)",
        "ASUS Aura GPU (NVIDIA, ENE)",
        "Aula F75",
        "Logitech G502 HERO",
        "Logitech G733"
    ];
    device.name = names[role] || "Nollie 8 v2";
}
export function Render() {}
export function Shutdown() {}
)JS");

        VirtualEnumerator enumerator(6);
        for (int i = 0; i < 6; ++i) {
            QVERIFY(enumerator.queueReadReply(QString("virtual:%1").arg(i), QByteArray(1, char(i))));
        }
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));

        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QTRY_COMPARE(call(socket, "devices.list")["result"].toArray().size(), 6);
        QVERIFY(call(socket, "effect.set", {{"id", "rainbow"}}).contains("result"));

        // Split virtual:0 and virtual:5 before the window opens (and give distinct placements).
        QVERIFY(call(socket, "layout.split", {{"id", "virtual:0"}}).contains("result"));
        QVERIFY(call(socket, "layout.split", {{"id", "virtual:5"}}).contains("result"));
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:0"}, {"zone", "ch1"},
            {"placement", Layout::json({0.05, 0.08, 0.28, 0.16, 0})}}).contains("result"));
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:0"}, {"zone", "ch2"},
            {"placement", Layout::json({0.05, 0.30, 0.28, 0.16, 0})}}).contains("result"));
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:5"}, {"zone", "ch1"},
            {"placement", Layout::json({0.62, 0.72, 0.30, 0.18, 0})}}).contains("result"));

        QVERIFY(QDir(runtime.path()).mkpath("theme"));
        write(runtime.filePath("theme/colors.toml"),
            "mode = \"dark\"\naccent = \"#7aa2f7\"\nselection = \"#292e42\"\nmuted = \"#414868\"\n"
            "background = \"#1a1b26\"\nlighter_background = \"#24283b\"\nforeground = \"#c0caf5\"\n"
            "dark_foreground = \"#565f89\"\nred = \"#f7768e\"\nyellow = \"#e0af68\"\n");
        Theme theme(runtime.path(), nullptr, "/nonexistent/hyprctl");
        QVERIFY(QFile::copy(QFINDTESTDATA("../src/i18n/en.json"), runtime.filePath("en.json")));
        Translator translator(runtime.filePath("language"), runtime.path());
        qApp->installTranslator(&translator);
        const auto removeTranslator = qScopeGuard([&] { qApp->removeTranslator(&translator); });

        DaemonClient client(runtime.filePath("daemon.sock"));
        client.startMonitoring(50);

        QQmlApplicationEngine engine;
        connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
        QList<QQmlError> warnings;
        connect(&engine, &QQmlEngine::warnings, this,
                [&](const QList<QQmlError> &errors) { warnings.append(errors); });
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1160, 800);

        auto *editor = window->findChild<LayoutEditor *>("layoutEditor");
        QVERIFY(editor);
        QTRY_COMPARE_WITH_TIMEOUT(client.devices().size(), 6, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!client.previewImage().isNull(), 10000);
        QTRY_COMPARE(editor->rows().size(), 6);

        std::function<QQuickItem *(QQuickItem *, const QString &)> findItem =
            [&](QQuickItem *item, const QString &name) -> QQuickItem * {
            if (item->objectName() == name) {
                return item;
            }
            for (auto *child : item->childItems()) {
                if (auto *found = findItem(child, name)) {
                    return found;
                }
            }
            return nullptr;
        };
        const auto clickItem = [&](const QString &name) {
            // Until the next frame, items just shown by a selection change may overlap the target.
            QSignalSpy rendered(window, &QQuickWindow::frameSwapped);
            window->update();
            QTRY_VERIFY(!rendered.isEmpty());
            auto *target = findItem(window->contentItem(), name);
            QVERIFY2(target, qPrintable("Missing item: " + name));
            QTRY_VERIFY2(target->isVisible(), qPrintable("Hidden item: " + name));
            const auto pt = target->mapToScene(target->boundingRect().center()).toPoint();
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pt);
        };
        const QString shotDir = qEnvironmentVariable("OMANEON_FOLD_SHOT_DIR");
        const auto grabShot = [&](const QString &name) {
            if (shotDir.isEmpty()) {
                return;
            }
            QVERIFY(QDir().mkpath(shotDir));
            QTest::mouseMove(window, {1, 1});
            QTest::qWait(140);
            QVERIFY(window->grabWindow().save(QDir(shotDir).filePath(name)));
        };

        // 1. Pre-split devices start folded; non-split devices have no arrow.
        auto *dev0 = findItem(window->contentItem(), "lightsDevice-virtual:0");
        auto *fold0 = findItem(window->contentItem(), "lightsFold-virtual:0");
        auto *count0 = findItem(window->contentItem(), "lightsFoldCount-virtual:0");
        auto *sel0 = findItem(window->contentItem(), "lightsFoldSelected-virtual:0");
        auto *fold1 = findItem(window->contentItem(), "lightsFold-virtual:1");
        QVERIFY(dev0 && fold0 && count0 && sel0 && fold1);
        QVERIFY(fold0->isVisible());
        QVERIFY(!fold1->isVisible());
        QVERIFY(count0->isVisible());
        QCOMPARE(count0->property("text").toString(), QString("8 zones"));
        QVERIFY(!sel0->isVisible());
        QVERIFY(!findItem(window->contentItem(), "lightsZone-virtual:0-ch1"));
        auto *fold0Content = fold0->property("contentItem").value<QQuickItem *>();
        QVERIFY(fold0Content);
        QCOMPARE(fold0Content->property("text").toString(), QString("▸"));
        auto *fold0Acc = QAccessible::queryAccessibleInterface(fold0);
        QVERIFY(fold0Acc);
        QCOMPARE(fold0Acc->text(QAccessible::Name), QString("Show zones for Nollie 8 v2"));
        grabShot("fold-folded-1160x800.png");

        // 2. Clicking the arrow unfolds without changing selection; clicking rest of row selects device.
        QVERIFY(editor->selected().isEmpty());
        clickItem("lightsFold-virtual:0");
        QCOMPARE(editor->rows().size(), 14);
        QVERIFY(editor->selected().isEmpty());
        QCOMPARE(fold0Content->property("text").toString(), QString("▾"));
        QCOMPARE(fold0Acc->text(QAccessible::Name), QString("Hide zones for Nollie 8 v2"));
        QVERIFY(!count0->isVisible());
        auto *zone1 = findItem(window->contentItem(), "lightsZone-virtual:0-ch1");
        auto *zone8 = findItem(window->contentItem(), "lightsZone-virtual:0-ch8");
        auto *dev1 = findItem(window->contentItem(), "lightsDevice-virtual:1");
        QVERIFY(zone1 && zone8 && dev1);
        QVERIFY(zone1->isVisible() && zone1->isEnabled());
        QVERIFY(zone8->isVisible() && !zone8->isEnabled());
        QTest::qWait(50);
        // Inserted zones sit visually between device 0 and device 1.
        QVERIFY(dev0->mapToScene({0, 0}).y() < zone1->mapToScene({0, 0}).y());
        QVERIFY(zone1->mapToScene({0, 0}).y() < zone8->mapToScene({0, 0}).y());
        QVERIFY(zone8->mapToScene({0, 0}).y() < dev1->mapToScene({0, 0}).y());
        grabShot("fold-unfolded-1160x800.png");

        // Clicking the rest of the row selects the device without re-folding.
        clickItem("lightsDevice-virtual:0");
        QCOMPARE(editor->selected(), QString("virtual:0"));
        QVERIFY(editor->selectedZone().isEmpty());
        QCOMPARE(editor->rows().size(), 14);

        // The strip below the arrow belongs to the row, so it selects instead of doing nothing.
        clickItem("lightsDevice-virtual:1");
        QCOMPARE(editor->selected(), QString("virtual:1"));
        QVERIFY(dev0->height() > fold0->y() + fold0->height() + 4);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          dev0->mapToScene({fold0->x() + fold0->width() / 2, dev0->height() - 3}).toPoint());
        QCOMPARE(editor->selected(), QString("virtual:0"));
        QCOMPARE(editor->rows().size(), 14);

        // 3. Keyboard Left/Right on the focused row folds and unfolds without recreating delegates.
        QPointer<QQuickItem> dev0Ptr = dev0;
        dev0->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(dev0->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(editor->rows().size(), 6);
        QVERIFY(!findItem(window->contentItem(), "lightsZone-virtual:0-ch1"));
        QCOMPARE(findItem(window->contentItem(), "lightsDevice-virtual:0"), dev0Ptr.data());
        QVERIFY(dev0Ptr->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(editor->rows().size(), 14);
        QCOMPARE(findItem(window->contentItem(), "lightsDevice-virtual:0"), dev0Ptr.data());
        QVERIFY(dev0Ptr->hasActiveFocus());

        // Left on a focused zone row returns focus to its parent device row.
        auto *zone2 = findItem(window->contentItem(), "lightsZone-virtual:0-ch2");
        QVERIFY(zone2);
        zone2->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(zone2->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Left);
        QVERIFY(dev0Ptr->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(editor->rows().size(), 6);

        // 4. Splitting in the window unfolds; undo/redo, profile apply, and CLI split start folded.
        clickItem("lightsDevice-virtual:1");
        QCOMPARE(editor->selected(), QString("virtual:1"));
        // The inspector keeps the geometry of the previous device until the next frame.
        auto *splitButton = findItem(window->contentItem(), "splitButton");
        QVERIFY(splitButton);
        QTRY_VERIFY(splitButton->width() >= splitButton->implicitWidth());
        clickItem("splitButton");
        QTRY_VERIFY(editor->split());
        QCOMPARE(editor->rows().size(), 14);
        QVERIFY(findItem(window->contentItem(), "lightsZone-virtual:1-ch1"));
        // Rejoin, then undo to restore split -> starts folded.
        clickItem("splitButton");
        QTRY_VERIFY(!editor->split());
        QCOMPARE(editor->rows().size(), 6);
        editor->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY(editor->split());
        QCOMPARE(editor->rows().size(), 6);
        QVERIFY(!findItem(window->contentItem(), "lightsZone-virtual:1-ch1"));
        // Save profile with virtual:1 split, rejoin, then apply profile -> starts folded.
        client.profile("save", "FoldCheck");
        QTRY_VERIFY(!client.profileBusy());
        clickItem("splitButton");
        QTRY_VERIFY(!editor->split());
        client.profile("apply", "FoldCheck");
        QTRY_VERIFY(!client.profileBusy() && editor->split());
        QCOMPARE(editor->rows().size(), 6);
        // External CLI/socket split on virtual:2 starts folded.
        QVERIFY(call(socket, "layout.split", {{"id", "virtual:2"}}).contains("result"));
        QTRY_VERIFY(findItem(window->contentItem(), "lightsFold-virtual:2")->isVisible());
        QCOMPARE(editor->rows().size(), 6);

        // Splitting with S in the middle of a drag also unfolds the new zones.
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:4"},
            {"placement", Layout::json({0.40, 0.10, 0.14, 0.14, 0})}}).contains("result"));
        clickItem("lightsDevice-virtual:4");
        QCOMPARE(editor->selected(), QString("virtual:4"));
        QTRY_VERIFY(!client.layout().value("virtual:4").toMap().value("automatic").toBool());
        const auto dragStart = editor->mapToScene(
            QPointF(editor->width() * 0.47, editor->height() * 0.17)).toPoint();
        const auto beforeDrag = client.layout().value("virtual:4").toMap().value("x").toDouble();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, dragStart);
        QTest::mouseMove(window, dragStart + QPoint(30, 0));
        QTest::mouseMove(window, dragStart + QPoint(60, 0));
        QVERIFY(client.layout().value("virtual:4").toMap().value("x").toDouble() > beforeDrag);
        QTest::keyClick(window, Qt::Key_S);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, dragStart + QPoint(60, 0));
        QTRY_VERIFY(editor->split());
        QCOMPARE(editor->rows().size(), 14);
        QVERIFY(findItem(window->contentItem(), "lightsZone-virtual:4-ch1"));
        clickItem("lightsDevice-virtual:4");
        clickItem("splitButton");
        QTRY_VERIFY(!editor->split());
        QCOMPARE(editor->rows().size(), 6);

        // 5. Selecting a zone on the canvas unfolds its device and scrolls to reveal the row.
        auto *scroll = findItem(window->contentItem(), "lightsDevicesScroll");
        QVERIFY(scroll);
        auto *flick = scroll->property("contentItem").value<QQuickItem *>();
        QVERIFY(flick);
        // Scroll to the top while virtual:5 (at the bottom) is folded.
        flick->setProperty("contentY", 0.0);
        QVERIFY(!findItem(window->contentItem(), "lightsZone-virtual:5-ch1"));
        const auto canvasZone5 = editor->mapToScene(QPointF(editor->width() * 0.77, editor->height() * 0.81)).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, canvasZone5);
        QCOMPARE(editor->selected(), QString("virtual:5"));
        QCOMPARE(editor->selectedZone(), QString("ch1"));
        auto *zone5 = findItem(window->contentItem(), "lightsZone-virtual:5-ch1");
        QVERIFY(zone5 && zone5->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            const auto scrollRect = scroll->mapRectToScene(scroll->boundingRect());
            const auto zoneRect = zone5->mapRectToScene(zone5->boundingRect());
            return zoneRect.top() >= scrollRect.top() - 1.0
                && zoneRect.bottom() <= scrollRect.bottom() + 1.0;
        })(), 2000);

        // Tab to a zone of folded virtual:0 unfolds virtual:0 and scrolls back up to it.
        editor->setSelected({});
        QVERIFY(!findItem(window->contentItem(), "lightsZone-virtual:0-ch1"));
        editor->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Tab);
        QCOMPARE(editor->selected(), QString("virtual:0"));
        QCOMPARE(editor->selectedZone(), QString("ch1"));
        auto *tabZone = findItem(window->contentItem(), "lightsZone-virtual:0-ch1");
        QVERIFY(tabZone && tabZone->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            const auto scrollRect = scroll->mapRectToScene(scroll->boundingRect());
            const auto zoneRect = tabZone->mapRectToScene(tabZone->boundingRect());
            return zoneRect.top() >= scrollRect.top() - 1.0
                && zoneRect.bottom() <= scrollRect.bottom() + 1.0;
        })(), 2000);

        // 6. Folding a device with a selected zone keeps selection and shows non-color indicator.
        clickItem("lightsFold-virtual:0");
        QVERIFY(!findItem(window->contentItem(), "lightsZone-virtual:0-ch1"));
        QCOMPARE(editor->selected(), QString("virtual:0"));
        QCOMPARE(editor->selectedZone(), QString("ch1"));
        QVERIFY(count0->isVisible());
        QCOMPARE(count0->property("text").toString(), QString("8 zones"));
        QVERIFY(sel0->isVisible());
        auto *sel0Label = sel0->childItems().isEmpty() ? nullptr : sel0->childItems().first();
        QVERIFY(sel0Label);
        QCOMPARE(sel0Label->property("text").toString(), QString("1 selected"));
        auto *dev0Acc = QAccessible::queryAccessibleInterface(dev0);
        QVERIFY(dev0Acc);
        QVERIFY(dev0Acc->text(QAccessible::Name).contains("8 zones"));
        QVERIFY(dev0Acc->text(QAccessible::Name).contains("1 selected"));
        grabShot("fold-selected-1160x800.png");

        // 7. Periodic refresh neither unfolds a folded device nor loses keyboard focus or scroll.
        dev0->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(dev0->hasActiveFocus());
        const qreal savedScrollY = flick->property("contentY").toReal();
        QSignalSpy refreshes(&client, &DaemonClient::changed);
        // Also change another device externally so clientChanged() actually rebuilds m_baseRows.
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:3"},
            {"placement", Layout::json({0.35, 0.55, 0.2, 0.15, 0})}}).contains("result"));
        QTRY_VERIFY(refreshes.size() >= 6);
        QTest::qWait(120);
        QVERIFY(!findItem(window->contentItem(), "lightsZone-virtual:0-ch1"));
        QCOMPARE(findItem(window->contentItem(), "lightsDevice-virtual:0"), dev0Ptr.data());
        QVERIFY(dev0Ptr->hasActiveFocus());
        QCOMPARE(flick->property("contentY").toReal(), savedScrollY);
        QCOMPARE(editor->selected(), QString("virtual:0"));
        QCOMPARE(editor->selectedZone(), QString("ch1"));

        // 8. Compact layout (640 x 460): arrow folds/unfolds without switching tab; rest of row switches.
        window->resize(640, 460);
        QTest::qWait(120);
        clickItem("compactTabDevices");
        QTest::qWait(100);
        QCOMPARE(window->property("compactTab").toString(), QString("devices"));
        QVERIFY(fold0->isVisible() && count0->isVisible() && sel0->isVisible());
        grabShot("fold-compact-640x460.png");
        clickItem("lightsFold-virtual:0");
        QCOMPARE(window->property("compactTab").toString(), QString("devices"));
        QVERIFY(findItem(window->contentItem(), "lightsZone-virtual:0-ch1"));
        clickItem("lightsFold-virtual:0");
        QCOMPARE(window->property("compactTab").toString(), QString("devices"));
        QVERIFY(!findItem(window->contentItem(), "lightsZone-virtual:0-ch1"));
        clickItem("lightsDevice-virtual:0");
        QCOMPARE(window->property("compactTab").toString(), QString("inspector"));
        QCOMPARE(editor->selected(), QString("virtual:0"));
        QVERIFY(editor->selectedZone().isEmpty());

        // A selection made while the list is hidden is revealed once its tab opens.
        clickItem("compactTabDevices");
        flick->setProperty("contentY", 0.0);
        clickItem("compactTabEffects");
        editor->select("virtual:5", "ch4");
        QTest::qWait(200);
        clickItem("compactTabDevices");
        auto *hiddenZone = findItem(window->contentItem(), "lightsZone-virtual:5-ch4");
        QVERIFY(hiddenZone);
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            const auto scrollRect = scroll->mapRectToScene(scroll->boundingRect());
            const auto zoneRect = hiddenZone->mapRectToScene(hiddenZone->boundingRect());
            return zoneRect.top() >= scrollRect.top() - 1.0
                && zoneRect.bottom() <= scrollRect.bottom() + 1.0;
        })(), 2000);
        // The reveal happens once: the user can then scroll away and refreshes leave the list alone.
        QTest::qWait(200);
        flick->setProperty("contentY", 0.0);
        QTest::qWait(200);
        QCOMPARE(flick->property("contentY").toReal(), 0.0);
        clickItem("lightsDevice-virtual:0");

        // 9. Right-to-left layout: arrow and keyboard mirror cleanly.
        window->resize(1160, 800);
        QGuiApplication::setLayoutDirection(Qt::RightToLeft);
        QTest::qWait(120);
        QVERIFY(fold0->isVisible());
        QCOMPARE(fold0Content->property("text").toString(), QString("◂"));
        const auto dev0Rect = dev0->mapRectToScene(dev0->boundingRect());
        const auto fold0Rect = fold0->mapRectToScene(fold0->boundingRect());
        QVERIFY(fold0Rect.center().x() > dev0Rect.center().x());
        dev0->forceActiveFocus(Qt::TabFocusReason);
        // In RTL, Left unfolds and Right folds.
        QTest::keyClick(window, Qt::Key_Left);
        auto *rtlZone = findItem(window->contentItem(), "lightsZone-virtual:0-ch1");
        QVERIFY(rtlZone && rtlZone->isVisible());
        QCOMPARE(fold0Content->property("text").toString(), QString("▾"));
        QCOMPARE(fold0Acc->text(QAccessible::Name), QString("Hide zones for Nollie 8 v2"));
        QTest::qWait(60);
        QVERIFY(rtlZone->mapRectToScene(rtlZone->boundingRect()).right() < dev0Rect.right() - 8.0);
        grabShot("fold-rtl-1160x800.png");
        QTest::keyClick(window, Qt::Key_Right);
        QVERIFY(!findItem(window->contentItem(), "lightsZone-virtual:0-ch1"));
        QCOMPARE(fold0Content->property("text").toString(), QString("◂"));

        for (const auto &warning : warnings) {
            qDebug().noquote() << warning.toString();
        }
        QVERIFY(warnings.isEmpty());
    }

    void windowGroupsSidebarView() { groupsSidebar(SidebarCase::View); }
    void windowGroupRowFocus() { groupsSidebar(SidebarCase::Group); }
    void windowUngroupRowFocus() { groupsSidebar(SidebarCase::Ungroup); }
    void windowCompactRevealView() { groupsSidebar(SidebarCase::Switch); }
    void windowCompactRevealCleared() { groupsSidebar(SidebarCase::Clear); }
    void windowEmptyGroupSelection() { groupsSidebar(SidebarCase::Empty); }

private:
    enum class SidebarCase { View, Group, Ungroup, Switch, Clear, Empty };

    void groupsSidebar(SidebarCase scenario)
    {
        QTemporaryDir runtime("/tmp/omg.XXXXXX");
        QTemporaryDir plugins;
        write(plugins.filePath("virtual.js"), R"JS(
// Source: original virtual test plugin for Omaneon Groups sidebar view tests; no external protocol.
export function Name() { return "Nollie 8 v2"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [2, 8]; }
export function LedNames() {
    const names = [];
    for (let ch = 1; ch <= 8; ++ch) {
        if (ch <= 4) {
            names.push("Ch" + ch + " LED 1", "Ch" + ch + " LED 2");
        }
    }
    return names;
}
export function LedPositions() {
    const pos = [];
    for (let ch = 0; ch < 4; ++ch) {
        pos.push([0, ch], [1, ch]);
    }
    return pos;
}
export function Zones() {
    const zones = [];
    let index = 0;
    for (let ch = 1; ch <= 8; ++ch) {
        const leds = ch <= 4 ? [index++, index++] : [];
        const positions = ch <= 4 ? [[0, 0], [1, 0]] : [];
        zones.push({
            id: "ch" + ch,
            name: "Channel " + ch,
            size: [ch <= 4 ? 2 : 1, 1],
            leds,
            positions
        });
    }
    return zones;
}
let role = 0;
export function Initialize() {
    const reply = device.read(1, 0);
    role = reply.length > 0 ? reply[0] : 0;
    const names = [
        "Nollie 8 v2",
        "MSI MPG Z690 CARBON WIFI (Mystic Light)",
        "ASUS Aura GPU (NVIDIA, ENE)",
        "Aula F75",
        "Logitech G502 HERO",
        "Logitech G733"
    ];
    device.name = names[role] || "Nollie 8 v2";
}
export function Render() {}
export function Shutdown() {}
)JS");

        VirtualEnumerator enumerator(6);
        for (int i = 0; i < 6; ++i) {
            QVERIFY(enumerator.queueReadReply(QString("virtual:%1").arg(i), QByteArray(1, char(i))));
        }
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));

        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QTRY_COMPARE(call(socket, "devices.list")["result"].toArray().size(), 6);
        QVERIFY(call(socket, "effect.set", {{"id", "rainbow"}}).contains("result"));

        // Split virtual:0 and virtual:1; give distinct placements so canvas clicks hit reliably.
        QVERIFY(call(socket, "layout.split", {{"id", "virtual:0"}}).contains("result"));
        QVERIFY(call(socket, "layout.split", {{"id", "virtual:1"}}).contains("result"));
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:0"}, {"zone", "ch1"},
            {"placement", Layout::json({0.05, 0.08, 0.24, 0.14, 0})}}).contains("result"));
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:0"}, {"zone", "ch2"},
            {"placement", Layout::json({0.05, 0.28, 0.24, 0.14, 0})}}).contains("result"));
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:0"}, {"zone", "ch3"},
            {"placement", Layout::json({0.05, 0.48, 0.24, 0.14, 0})}}).contains("result"));
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:0"}, {"zone", "ch4"},
            {"placement", Layout::json({0.05, 0.68, 0.24, 0.14, 0})}}).contains("result"));
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:2"},
            {"placement", Layout::json({0.38, 0.08, 0.22, 0.14, 0})}}).contains("result"));
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:3"},
            {"placement", Layout::json({0.68, 0.08, 0.24, 0.14, 0})}}).contains("result"));
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:4"},
            {"placement", Layout::json({0.68, 0.28, 0.24, 0.14, 0})}}).contains("result"));
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:5"},
            {"placement", Layout::json({0.68, 0.48, 0.24, 0.14, 0})}}).contains("result"));
        QVERIFY(call(socket, "layout.restore", {{"devices", QJsonObject{
            {"virtual:0", QJsonObject{{"customZoneNames", QJsonObject{{"ch1", "Top fan"}}}}}
        }}}).contains("result"));

        QVERIFY(QDir(runtime.path()).mkpath("theme"));
        write(runtime.filePath("theme/colors.toml"),
            "mode = \"dark\"\naccent = \"#7aa2f7\"\nselection = \"#292e42\"\nmuted = \"#414868\"\n"
            "background = \"#1a1b26\"\nlighter_background = \"#24283b\"\nforeground = \"#c0caf5\"\n"
            "dark_foreground = \"#565f89\"\nred = \"#f7768e\"\nyellow = \"#e0af68\"\n");
        Theme theme(runtime.path(), nullptr, "/nonexistent/hyprctl");
        QVERIFY(QFile::copy(QFINDTESTDATA("../src/i18n/en.json"), runtime.filePath("en.json")));
        Translator translator(runtime.filePath("language"), runtime.path());
        qApp->installTranslator(&translator);
        const auto removeTranslator = qScopeGuard([&] { qApp->removeTranslator(&translator); });
        const auto restoreLtr = qScopeGuard([] { QGuiApplication::setLayoutDirection(Qt::LeftToRight); });

        DaemonClient client(runtime.filePath("daemon.sock"));
        client.startMonitoring(50);

        QQmlApplicationEngine engine;
        connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
        QList<QQmlError> warnings;
        connect(&engine, &QQmlEngine::warnings, this,
                [&](const QList<QQmlError> &errors) { warnings.append(errors); });
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("daemonClient", &client);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1160, 800);

        auto *editor = window->findChild<LayoutEditor *>("layoutEditor");
        QVERIFY(editor);
        QTRY_COMPARE_WITH_TIMEOUT(client.devices().size(), 6, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!client.previewImage().isNull(), 10000);
        QTRY_COMPARE(editor->rows().size(), 6);

        std::function<QQuickItem *(QQuickItem *, const QString &)> findItem =
            [&](QQuickItem *item, const QString &name) -> QQuickItem * {
            if (item->objectName() == name) {
                return item;
            }
            for (auto *child : item->childItems()) {
                if (auto *found = findItem(child, name)) {
                    return found;
                }
            }
            return nullptr;
        };
        const auto clickItem = [&](const QString &name) {
            // Until the next frame, items just shown by a selection change may overlap the target.
            QSignalSpy rendered(window, &QQuickWindow::frameSwapped);
            window->update();
            QTRY_VERIFY(!rendered.isEmpty());
            auto *target = findItem(window->contentItem(), name);
            QVERIFY2(target, qPrintable("Missing item: " + name));
            QTRY_VERIFY2(target->isVisible(), qPrintable("Hidden item: " + name));
            const auto pt = target->mapToScene(target->boundingRect().center()).toPoint();
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pt);
        };
        const QString shotDir = qEnvironmentVariable("OMANEON_GROUPS_SHOT_DIR");
        const auto grabShot = [&](const QString &name) {
            if (shotDir.isEmpty()) {
                return;
            }
            QVERIFY(QDir().mkpath(shotDir));
            QTest::mouseMove(window, {1, 1});
            QTest::qWait(140);
            QVERIFY(window->grabWindow().save(QDir(shotDir).filePath(name)));
        };

        QSignalSpy resetSpy(editor->rowModel(), &QAbstractItemModel::modelReset);

        const auto item = [&](const QString &name) { return findItem(window->contentItem(), name); };
        const QString groupId(32, 'a');
        const QString header = "lightsGroup-" + groupId;
        const Layout::Group pair{"Desk", {{"virtual:3", {}}, {"virtual:4", {}}}};
        if (scenario == SidebarCase::Group || scenario == SidebarCase::Ungroup) {
            editor->setListView("groups");
            if (scenario == SidebarCase::Group) {
                editor->setSelected("virtual:3");
                editor->extend(false);
                QCOMPARE(editor->selectionCount(), 2);
                auto *row = item("lightsDevice-virtual:3");
                QVERIFY(row);
                row->forceActiveFocus(Qt::TabFocusReason);
                QVERIFY(row->hasActiveFocus());
                QTest::keyClick(window, Qt::Key_G, Qt::ControlModifier);
                QCOMPARE(client.groups().size(), 1);
                const auto id = client.groups().firstKey();
                auto *group = item("lightsGroup-" + id);
                QVERIFY(group && editor->isFolded("group:" + id));
                QVERIFY(group->hasActiveFocus());
                QTest::keyClick(window, Qt::Key_Right);
                QVERIFY(!editor->isFolded("group:" + id));
                editor->forceActiveFocus();
                client.undoLayout();
                QVERIFY(client.groups().isEmpty());
                client.redoLayout();
                QCOMPARE(client.groups().size(), 1);
                QVERIFY(editor->hasActiveFocus());
                auto *field = item("groupName");
                QVERIFY(field && field->isVisible());
                field->forceActiveFocus();
                auto groups = client.groups();
                groups.insert(groupId, {"Other", {{"virtual:2", {}}, {"virtual:5", {}}}});
                client.setGroups(groups);
                QVERIFY(field->hasActiveFocus());
            } else {
                client.setGroups({{groupId, pair}});
                editor->selectGroup(groupId);
                auto *group = item(header);
                QVERIFY(group);
                group->forceActiveFocus(Qt::TabFocusReason);
                QVERIFY(group->hasActiveFocus());
                QTest::keyClick(window, Qt::Key_G, Qt::ControlModifier | Qt::ShiftModifier);
                QVERIFY(client.groups().isEmpty());
                auto *first = item("lightsDevice-virtual:3");
                auto *second = item("lightsDevice-virtual:4");
                QVERIFY(first && second);
                QVERIFY(first->hasActiveFocus() || second->hasActiveFocus());
            }
            QVERIFY(warnings.isEmpty());
            return;
        }

        if (scenario == SidebarCase::Switch || scenario == SidebarCase::Clear) {
            // Keep Desk below the fold in both views.
            Layout::Groups groups{{groupId, pair}};
            for (int i = 1; i <= 4; ++i) {
                const auto zone = QString("ch%1").arg(i);
                groups.insert(QString(32, QChar('0' + i)), {zone, {{"virtual:0", zone}, {"virtual:1", zone}}});
            }
            client.setGroups(groups);
            window->resize(640, 460);
            QTRY_VERIFY(editor->compact());
            auto *scroll = item("lightsDevicesScroll");
            QVERIFY(scroll && !scroll->isVisible());
            auto *flick = scroll->property("contentItem").value<QQuickItem *>();
            QVERIFY(flick);
            const auto point = editor->mapToScene({editor->width() * .8, editor->height() * .35}).toPoint();
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
            QCOMPARE(editor->groupName(), "Desk");
            QCOMPARE(editor->listView(), "devices");
            if (scenario == SidebarCase::Switch) {
                QTest::keyClick(window, Qt::Key_G);
                QCOMPARE(editor->listView(), "groups");
            } else {
                QTest::keyClick(window, Qt::Key_Escape);
                QCOMPARE(editor->selectionCount(), 0);
            }
            QTest::qWait(120);
            clickItem("compactTabDevices");
            QTRY_VERIFY(scroll->isVisible());
            if (scenario == SidebarCase::Switch) {
                auto *group = item(header);
                QVERIFY(group && group->property("selected").toBool());
                QTRY_VERIFY_WITH_TIMEOUT(group->mapRectToItem(scroll, group->boundingRect()).bottom()
                                         <= scroll->height() + 1, 1000);
                QVERIFY(group->mapRectToItem(scroll, group->boundingRect()).top() >= -1);
                QVERIFY(flick->property("contentY").toReal() > 0);
            } else {
                QTest::qWait(120);
                QCOMPARE(flick->property("contentY").toReal(), 0.0);
            }
            QVERIFY(warnings.isEmpty());
            return;
        }

        if (scenario == SidebarCase::Empty) {
            const Layout::Groups groups{{groupId, {"Spare", {{"virtual:0", "ch5"}, {"virtual:0", "ch6"}}}}};
            QVERIFY(call(socket, "layout.restore", {{"devices", QJsonObject{}},
                {"groups", Layout::groupsToJson(groups)}}).contains("result"));
            QTRY_COMPARE(client.groups(), groups);
            editor->setListView("groups");
            QTRY_VERIFY(item(header) && item(header)->width() > 0);
            clickItem(header);
            QCOMPARE(editor->selected(), "virtual:0");
            QCOMPARE(editor->groupName(), "Spare");
            QCOMPARE(editor->selectedZone(), "ch5");
            QCOMPARE(editor->selectionCount(), 2);
            QVERIFY(item(header)->property("selected").toBool());
            auto *field = item("groupName");
            auto *ungroup = item("ungroupButton");
            QVERIFY(field && field->isVisible() && field->property("text") == "Spare");
            QVERIFY(ungroup && ungroup->isVisible() && ungroup->isEnabled());
            const auto before = client.layout();
            editor->manipulate("move", .1, .1);
            QCOMPARE(client.layout(), before);
            // Compare within one preview frame so only the selection can affect the image.
            const auto paintCanvas = [&] {
                QImage image(editor->size().toSize(), QImage::Format_ARGB32_Premultiplied);
                image.fill(Qt::transparent);
                QPainter painter(&image);
                editor->paint(&painter);
                painter.end();
                return image;
            };
            const auto selectedCanvas = paintCanvas();
            editor->setSelected({});
            QCOMPARE(paintCanvas(), selectedCanvas);
            editor->selectGroup(groupId);
            editor->toggleSelectionVisibility();
            QTRY_COMPARE(client.m_layoutPending, 0);
            QCOMPARE(client.hidden(), (Layout::Hidden{{"virtual:0", "ch5"}, {"virtual:0", "ch6"}}));
            QCOMPARE(editor->groupName(), "Spare");
            QVERIFY(item("lightsHiddenBadgeGroup-" + groupId)->isVisible());
            editor->toggleSelectionVisibility();
            QTRY_COMPARE(client.m_layoutPending, 0);
            QVERIFY(client.hidden().empty());
            editor->renameGroup("Unused");
            QCOMPARE(editor->groupName(), "Unused");
            QTRY_COMPARE(field->property("text").toString(), "Unused");
            QTRY_VERIFY(ungroup->width() > 0);
            clickItem("ungroupButton");
            QTRY_VERIFY(client.groups().isEmpty());
            QVERIFY(!editor->canUngroup());
            QVERIFY(editor->selectedZone().isEmpty());
            QVERIFY(warnings.isEmpty());
            return;
        }

        // 1. Default view is Devices; switch to Groups by mouse -> shows empty-groups hint
        // without changing selection, and lists every device under "Not grouped".
        QCOMPARE(editor->listView(), QString("devices"));
        editor->setSelected("virtual:2");
        QCOMPARE(editor->selected(), QString("virtual:2"));
        auto *viewDevices = findItem(window->contentItem(), "lightsViewDevices");
        auto *viewGroups = findItem(window->contentItem(), "lightsViewGroups");
        auto *emptyGroups = findItem(window->contentItem(), "lightsGroupsEmpty");
        QVERIFY(viewDevices && viewGroups && emptyGroups);
        QVERIFY(viewDevices->property("active").toBool());
        QVERIFY(!viewGroups->property("active").toBool());
        QVERIFY(!emptyGroups->isVisible());

        auto *viewDevicesAcc = QAccessible::queryAccessibleInterface(viewDevices);
        auto *viewGroupsAcc = QAccessible::queryAccessibleInterface(viewGroups);
        QVERIFY(viewDevicesAcc && viewGroupsAcc);
        QVERIFY(viewDevicesAcc->state().checked);
        QVERIFY(!viewGroupsAcc->state().checked);

        clickItem("lightsViewGroups");
        QCOMPARE(editor->listView(), QString("groups"));
        QCOMPARE(editor->selected(), QString("virtual:2"));
        QVERIFY(!viewDevices->property("active").toBool());
        QVERIFY(viewGroups->property("active").toBool());
        QVERIFY(!viewDevicesAcc->state().checked);
        QVERIFY(viewGroupsAcc->state().checked);
        QVERIFY(emptyGroups->isVisible());
        auto *emptyAcc = QAccessible::queryAccessibleInterface(emptyGroups);
        QVERIFY(emptyAcc && emptyAcc->text(QAccessible::Name).contains("No groups yet"));
        QVERIFY(findItem(window->contentItem(), "lightsSection-ungrouped"));
        grabShot("groups-empty-1160x800.png");

        // 2. Keyboard switching: G shortcut (disabled when help overlay open), Tab/Space/Arrows.
        QTest::keyClick(window, Qt::Key_G);
        QCOMPARE(editor->listView(), QString("devices"));
        QCOMPARE(editor->selected(), QString("virtual:2"));
        QTest::keyClick(window, Qt::Key_G);
        QCOMPARE(editor->listView(), QString("groups"));

        QTest::keyClick(window, Qt::Key_Question);
        QTRY_VERIFY(window->property("helpVisible").toBool());
        QTest::keyClick(window, Qt::Key_G);
        QCOMPARE(editor->listView(), QString("groups"));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->property("helpVisible").toBool());

        viewDevices->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(editor->listView(), QString("devices"));
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(editor->listView(), QString("groups"));
        QVERIFY(viewGroups->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(editor->listView(), QString("devices"));
        QVERIFY(viewDevices->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(editor->listView(), QString("groups"));

        // 3. Create groups covering split zones (including an empty zone), a fully-grouped
        // split controller, and whole devices (including one that gets unplugged).
        const QString coolerId = QStringLiteral("00000000000000000000000000000001");
        const QString deskId = QStringLiteral("00000000000000000000000000000002");
        const QString boardId = QStringLiteral("00000000000000000000000000000003");
        Layout::Groups initialGroups;
        initialGroups.insert(coolerId, {"Cooler", {
            {"virtual:0", "ch1"}, {"virtual:0", "ch2"}, {"virtual:0", "ch3"}, {"virtual:0", "ch5"}
        }});
        initialGroups.insert(deskId, {"Desk", {
            {"virtual:3", {}}, {"virtual:4", {}}, {"virtual:5", {}}
        }});
        QList<Layout::Target> allBoardZones;
        for (int ch = 1; ch <= 8; ++ch) {
            allBoardZones.append({"virtual:1", QString("ch%1").arg(ch)});
        }
        initialGroups.insert(boardId, {"Board", allBoardZones});
        QVERIFY(call(socket, "layout.restore", {
            {"devices", QJsonObject{}},
            {"groups", Layout::groupsToJson(initialGroups)}
        }).contains("result"));
        QTRY_COMPARE(editor->groupCount(), 3);
        QVERIFY(!emptyGroups->isVisible());

        // Unplug virtual:5 so Desk contains a disconnected member.
        enumerator.removeEndpoint("virtual:5");
        QTRY_COMPARE(client.devices().size(), 5);
        QTRY_VERIFY(([&] {
            for (const auto &rowVal : editor->rows()) {
                const auto row = rowVal.toMap();
                if (row["groupId"].toString() == deskId) {
                    return true;
                }
            }
            return false;
        })());

        // Verify groups start folded, sorted alphabetically (Board, Cooler, Desk),
        // and split controllers behave as documented in "Not grouped".
        editor->setSelected({});
        auto *boardRow = findItem(window->contentItem(), "lightsGroup-" + boardId);
        auto *coolerRow = findItem(window->contentItem(), "lightsGroup-" + coolerId);
        auto *deskRow = findItem(window->contentItem(), "lightsGroup-" + deskId);
        auto *dev0Row = findItem(window->contentItem(), "lightsDevice-virtual:0");
        auto *dev1Row = findItem(window->contentItem(), "lightsDevice-virtual:1");
        auto *fold0 = findItem(window->contentItem(), "lightsFold-virtual:0");
        auto *count0 = findItem(window->contentItem(), "lightsFoldCount-virtual:0");
        auto *fold1 = findItem(window->contentItem(), "lightsFold-virtual:1");
        QVERIFY(boardRow && coolerRow && deskRow && dev0Row && dev1Row && fold0 && count0 && fold1);
        QVERIFY(boardRow->mapToScene({0, 0}).y() < coolerRow->mapToScene({0, 0}).y());
        QVERIFY(coolerRow->mapToScene({0, 0}).y() < deskRow->mapToScene({0, 0}).y());
        QVERIFY(fold0->isVisible());
        QCOMPARE(count0->property("text").toString(), QString("4 zones"));
        // virtual:1 has all 8 zones in Board -> still in "Not grouped", no fold arrow.
        QVERIFY(!fold1->isVisible());
        QVERIFY(!findItem(window->contentItem(), "lightsZone-virtual:0-ch1"));
        QVERIFY(!findItem(window->contentItem(), "lightsDevice-virtual:3"));
        grabShot("groups-folded-1160x800.png");

        // Verify every device or zone appears exactly once across unfolded Groups view.
        for (const auto &key : {QString("group:") + boardId, QString("group:") + coolerId,
                                QString("group:") + deskId, QString("device:virtual:0")}) {
            editor->setFolded(key, false);
        }
        QSet<QString> seenTargets;
        for (const auto &rowVal : editor->rows()) {
            const auto row = rowVal.toMap();
            const auto kind = row["kind"].toString();
            if (kind == "group" || kind == "section") {
                continue;
            }
            const QString id = row["id"].toString();
            const QString zone = row["zone"].toString();
            const QString key = id + "|" + zone;
            QVERIFY2(!seenTargets.contains(key), qPrintable("Duplicate target in Groups view: " + key));
            seenTargets.insert(key);
        }
        // Expected: 8 zones of virtual:0 + controller virtual:0 + 8 zones of virtual:1
        // + controller virtual:1 + virtual:2 + virtual:3 + virtual:4 + virtual:5 = 22.
        QCOMPARE(seenTargets.size(), 22);

        // Verify zone member labels include controller name, empty zone is marked & selectable only in a group,
        // and disconnected member is marked "Not connected".
        auto *ch1Member = findItem(window->contentItem(), "lightsZone-virtual:0-ch1");
        auto *ch2Member = findItem(window->contentItem(), "lightsZone-virtual:0-ch2");
        auto *ch5Member = findItem(window->contentItem(), "lightsZone-virtual:0-ch5");
        auto *dev5Member = findItem(window->contentItem(), "lightsDevice-virtual:5");
        QVERIFY(ch1Member && ch2Member && ch5Member && dev5Member);
        QCOMPARE(ch1Member->property("label").toString(), QString("Top fan · Nollie 8 v2"));
        QCOMPARE(ch2Member->property("label").toString(), QString("Channel 2 · Nollie 8 v2"));
        auto *ungroupedEmpty = item("lightsZone-virtual:0-ch6");
        QVERIFY(ungroupedEmpty && !ungroupedEmpty->isEnabled());
        QVERIFY(ch5Member->isEnabled());
        auto *ch5Acc = QAccessible::queryAccessibleInterface(ch5Member);
        QVERIFY(ch5Acc && ch5Acc->text(QAccessible::Name).contains("(empty)"));
        auto *dev5Acc = QAccessible::queryAccessibleInterface(dev5Member);
        QVERIFY(dev5Acc && dev5Acc->text(QAccessible::Name).contains("Not connected"));

        // Capture unfolded Cooler & Desk in LTR (with Board folded so both fit cleanly).
        editor->setFolded("group:" + boardId, true);
        editor->setFolded("device:virtual:0", true);
        grabShot("groups-unfolded-1160x800.png");

        // 4. Fold state survives view switches (both directions).
        editor->setFolded("group:" + deskId, true);
        editor->setFolded("device:virtual:0", false);
        // Now Cooler and device:virtual:0 are unfolded; Board and Desk are folded.
        editor->setListView("devices");
        QVERIFY(!editor->isFolded("device:virtual:0"));
        QVERIFY(editor->isFolded("device:virtual:1"));
        // Trigger clientChanged() while in Devices view.
        QVERIFY(call(socket, "layout.set", {{"id", "virtual:2"},
            {"placement", Layout::json({0.42, 0.15, 0.2, 0.15, 0})}}).contains("result"));
        QTest::qWait(120);
        editor->setListView("groups");
        QVERIFY(!editor->isFolded("group:" + coolerId));
        QVERIFY(editor->isFolded("group:" + boardId));
        QVERIFY(!editor->isFolded("device:virtual:0"));
        editor->setFolded("device:virtual:0", true);
        editor->setFolded("group:" + coolerId, true);
        QTest::qWait(60);

        // 5. Clicking a group row selects the whole group without unfolding it;
        // inspector can rename and move it.
        coolerRow = findItem(window->contentItem(), "lightsGroup-" + coolerId);
        auto *coolerFoldBtn = findItem(window->contentItem(), "lightsFoldGroup-" + coolerId);
        QVERIFY(coolerRow && coolerFoldBtn);
        auto *coolerFoldAcc = QAccessible::queryAccessibleInterface(coolerFoldBtn);
        QVERIFY(coolerFoldAcc);
        QCOMPARE(coolerFoldAcc->text(QAccessible::Name), QString("Show members for Cooler"));

        clickItem("lightsGroup-" + coolerId);
        QCOMPARE(editor->selectionCount(), 4);
        QCOMPARE(editor->groupName(), QString("Cooler"));
        QVERIFY(editor->isFolded("group:" + coolerId));
        QVERIFY(coolerRow->property("selected").toBool());
        auto *groupField = findItem(window->contentItem(), "groupName");
        QVERIFY(groupField && groupField->isVisible());
        QCOMPARE(groupField->property("text").toString(), QString("Cooler"));
        grabShot("groups-whole-selected-1160x800.png");

        // Pressing G while typing in groupName must NOT switch listView.
        groupField->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_G);
        QCOMPARE(editor->listView(), QString("groups"));
        QTest::keyClick(window, Qt::Key_Escape);
        editor->forceActiveFocus();

        // 6. Clicking a member row selects only that member; folding shows "1 selected" badge.
        clickItem("lightsFoldGroup-" + coolerId);
        QVERIFY(!editor->isFolded("group:" + coolerId));
        QCOMPARE(coolerFoldAcc->text(QAccessible::Name), QString("Hide members for Cooler"));
        QTest::qWait(60);
        clickItem("lightsZone-virtual:0-ch5");
        QCOMPARE(editor->selectionCount(), 1);
        QCOMPARE(editor->selectedZone(), "ch5");
        QVERIFY(editor->selectedName().endsWith("Channel 5"));
        QVERIFY(item("removeFromGroupButton")->isVisible());
        for (const auto *name : {"placement-x", "inspectorShapeSection", "inspectorOrderSection",
                                 "resetPlacementButton"}) {
            QVERIFY(!item(name) || !item(name)->isVisible() || !item(name)->isEnabled());
        }
        clickItem("lightsZone-virtual:0-ch2");
        QCOMPARE(editor->selectionCount(), 1);
        QCOMPARE(editor->selected(), QString("virtual:0"));
        QCOMPARE(editor->selectedZone(), QString("ch2"));
        QVERIFY(!coolerRow->property("selected").toBool());
        clickItem("lightsFoldGroup-" + coolerId);
        QVERIFY(editor->isFolded("group:" + coolerId));
        QCOMPARE(editor->selectionCount(), 1);
        auto *coolerBadge = findItem(window->contentItem(), "lightsFoldSelectedGroup-" + coolerId);
        QVERIFY(coolerBadge && coolerBadge->isVisible());
        auto *coolerAcc = QAccessible::queryAccessibleInterface(coolerRow);
        QVERIFY(coolerAcc);
        QVERIFY(coolerAcc->text(QAccessible::Name).contains("4 members"));
        QVERIFY(coolerAcc->text(QAccessible::Name).contains("1 selected"));
        grabShot("groups-member-selected-1160x800.png");

        // 7. Selecting a group on the canvas highlights its group row and scrolls to it
        // without unfolding; pressing I isolates one member, unfolding and revealing it.
        editor->setSelected({});
        editor->setFolded("group:" + deskId, false);
        editor->setFolded("device:virtual:0", false);
        auto *scroll = findItem(window->contentItem(), "lightsDevicesScroll");
        QVERIFY(scroll);
        auto *flick = scroll->property("contentItem").value<QQuickItem *>();
        QVERIFY(flick);
        QTRY_VERIFY(flick->property("contentHeight").toReal() > flick->property("height").toReal() + 60.0);
        flick->setProperty("contentY", flick->property("contentHeight").toReal() - flick->property("height").toReal());
        QVERIFY(flick->property("contentY").toReal() > 50.0);

        const auto canvasCh2 = editor->mapToScene(QPointF(editor->width() * 0.17, editor->height() * 0.35)).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, canvasCh2);
        QCOMPARE(editor->groupName(), QString("Cooler"));
        QVERIFY(editor->isFolded("group:" + coolerId));
        QVERIFY(coolerRow->property("selected").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            const auto scrollRect = scroll->mapRectToScene(scroll->boundingRect());
            const auto rowRect = coolerRow->mapRectToScene(coolerRow->boundingRect());
            return rowRect.top() >= scrollRect.top() - 1.0
                && rowRect.bottom() <= scrollRect.bottom() + 1.0;
        })(), 2000);

        // Press I on canvas -> isolates primary member, unfolding Cooler and revealing it.
        editor->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_I);
        QCOMPARE(editor->selectionCount(), 1);
        QVERIFY(!editor->isFolded("group:" + coolerId));
        QVERIFY(findItem(window->contentItem(), "lightsZone-virtual:0-ch2"));
        editor->setFolded("group:" + coolerId, true);

        // 8. Group changes (rename reorder, ungroup, undo, profile apply) preserve
        // scroll position, keyboard focus, and delegate identity (zero model resets!).
        QVERIFY(resetSpy.isEmpty());
        editor->setSelected({});
        editor->setFolded("group:" + deskId, true);
        editor->setFolded("group:" + boardId, false);
        editor->setFolded("device:virtual:0", false);
        QTRY_VERIFY(flick->property("contentHeight").toReal() > flick->property("height").toReal() + 120.0);
        auto *dev2Row = findItem(window->contentItem(), "lightsDevice-virtual:2");
        QVERIFY(dev2Row);
        QPointer<QQuickItem> dev2Ptr = dev2Row;
        dev2Row->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(dev2Ptr->hasActiveFocus());
        const qreal targetScrollY = 48.0;
        flick->setProperty("contentY", targetScrollY);
        QTest::qWait(60);
        const qreal savedScrollY = flick->property("contentY").toReal();
        QVERIFY(savedScrollY > 10.0);

        // Save profile with current 3 groups.
        client.profile("save", "GroupsState");
        QTRY_VERIFY(!client.profileBusy());

        // Rename Desk -> "AAA Desk" so it reorders above Board and Cooler.
        auto reordered = client.groups();
        reordered[deskId].name = QStringLiteral("AAA Desk");
        client.setGroups(reordered);
        QTRY_VERIFY(([&] {
            auto *d = findItem(window->contentItem(), "lightsGroup-" + deskId);
            auto *b = findItem(window->contentItem(), "lightsGroup-" + boardId);
            return d && b && d->mapToScene({0, 0}).y() < b->mapToScene({0, 0}).y();
        })());
        QVERIFY(resetSpy.isEmpty());
        QCOMPARE(findItem(window->contentItem(), "lightsDevice-virtual:2"), dev2Ptr.data());
        QVERIFY(dev2Ptr->hasActiveFocus());
        QCOMPARE(flick->property("contentY").toReal(), savedScrollY);

        // Undo rename -> reorders Desk back below Cooler without losing focus/scroll.
        client.undoLayout();
        QTRY_VERIFY(([&] {
            auto *d = findItem(window->contentItem(), "lightsGroup-" + deskId);
            auto *c = findItem(window->contentItem(), "lightsGroup-" + coolerId);
            return d && c && d->mapToScene({0, 0}).y() > c->mapToScene({0, 0}).y();
        })());
        QVERIFY(resetSpy.isEmpty());
        QCOMPARE(findItem(window->contentItem(), "lightsDevice-virtual:2"), dev2Ptr.data());
        QVERIFY(dev2Ptr->hasActiveFocus());
        QCOMPARE(flick->property("contentY").toReal(), savedScrollY);

        // Apply saved profile after removing Desk -> restores Desk without losing focus/scroll.
        auto withoutDesk = client.groups();
        withoutDesk.remove(deskId);
        client.setGroups(withoutDesk);
        QTRY_COMPARE(editor->groupCount(), 2);
        QVERIFY(resetSpy.isEmpty());
        QCOMPARE(findItem(window->contentItem(), "lightsDevice-virtual:2"), dev2Ptr.data());
        QVERIFY(dev2Ptr->hasActiveFocus());
        QCOMPARE(flick->property("contentY").toReal(), savedScrollY);

        client.profile("apply", "GroupsState");
        QTRY_VERIFY(!client.profileBusy() && editor->groupCount() == 3);
        QVERIFY(resetSpy.isEmpty());
        QCOMPARE(findItem(window->contentItem(), "lightsDevice-virtual:2"), dev2Ptr.data());
        QVERIFY(dev2Ptr->hasActiveFocus());
        QCOMPARE(flick->property("contentY").toReal(), savedScrollY);

        // Focus an unfolded member inside Desk, ungroup Desk -> member moves to "Not grouped"
        // keeping its delegate and keyboard focus!
        editor->setFolded("group:" + deskId, false);
        auto *dev3Row = findItem(window->contentItem(), "lightsDevice-virtual:3");
        QVERIFY(dev3Row);
        QPointer<QQuickItem> dev3Ptr = dev3Row;
        dev3Row->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(dev3Ptr->hasActiveFocus());
        auto dissolvedDesk = client.groups();
        dissolvedDesk.remove(deskId);
        client.setGroups(dissolvedDesk);
        QTRY_COMPARE(editor->groupCount(), 2);
        QVERIFY(resetSpy.isEmpty());
        QCOMPARE(findItem(window->contentItem(), "lightsDevice-virtual:3"), dev3Ptr.data());
        QVERIFY(dev3Ptr->hasActiveFocus());

        // Restore all 3 groups for compact & RTL checks.
        client.undoLayout();
        QTRY_COMPARE(editor->groupCount(), 3);
        editor->setFolded("group:" + boardId, true);
        editor->setFolded("device:virtual:0", true);
        editor->setFolded("group:" + coolerId, true);
        QTest::qWait(60);

        // 9. Compact layout (640 x 460): switch visible, arrow stays on devices tab,
        // clicking group row switches to inspector and selects whole group.
        window->resize(640, 460);
        QTest::qWait(120);
        clickItem("compactTabDevices");
        QTest::qWait(100);
        QCOMPARE(window->property("compactTab").toString(), QString("devices"));
        QVERIFY(viewDevices->isVisible() && viewGroups->isVisible());
        grabShot("groups-compact-640x460.png");

        clickItem("lightsFoldGroup-" + coolerId);
        QCOMPARE(window->property("compactTab").toString(), QString("devices"));
        QVERIFY(!editor->isFolded("group:" + coolerId));
        clickItem("lightsFoldGroup-" + coolerId);
        QCOMPARE(window->property("compactTab").toString(), QString("devices"));
        QVERIFY(editor->isFolded("group:" + coolerId));

        clickItem("lightsGroup-" + coolerId);
        QCOMPARE(window->property("compactTab").toString(), QString("inspector"));
        QCOMPARE(editor->selectionCount(), 4);
        QCOMPARE(editor->groupName(), QString("Cooler"));

        // 10. Right-to-left layout: view switch, fold arrow, indentation and keyboard mirror cleanly.
        window->resize(1160, 800);
        QGuiApplication::setLayoutDirection(Qt::RightToLeft);
        QTest::qWait(120);
        auto *rtlCooler = findItem(window->contentItem(), "lightsGroup-" + coolerId);
        auto *rtlCoolerFold = findItem(window->contentItem(), "lightsFoldGroup-" + coolerId);
        QVERIFY(rtlCooler && rtlCoolerFold && rtlCoolerFold->isVisible());
        auto *rtlFoldContent = rtlCoolerFold->property("contentItem").value<QQuickItem *>();
        QVERIFY(rtlFoldContent);
        QCOMPARE(rtlFoldContent->property("text").toString(), QString("◂"));
        const auto rtlCoolerRect = rtlCooler->mapRectToScene(rtlCooler->boundingRect());
        const auto rtlFoldRect = rtlCoolerFold->mapRectToScene(rtlCoolerFold->boundingRect());
        QVERIFY(rtlFoldRect.center().x() > rtlCoolerRect.center().x());

        rtlCooler->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Left);
        auto *rtlMember = findItem(window->contentItem(), "lightsZone-virtual:0-ch1");
        QVERIFY(rtlMember && rtlMember->isVisible());
        QCOMPARE(rtlFoldContent->property("text").toString(), QString("▾"));
        QTest::qWait(60);
        QVERIFY(rtlMember->mapRectToScene(rtlMember->boundingRect()).right() < rtlCoolerRect.right() - 8.0);
        grabShot("groups-rtl-1160x800.png");
        QTest::keyClick(window, Qt::Key_Right);
        QVERIFY(!findItem(window->contentItem(), "lightsZone-virtual:0-ch1"));

        // In RTL, view switch mirrors arrows too (Right -> Devices, Left -> Groups).
        viewGroups->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(editor->listView(), QString("devices"));
        QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(editor->listView(), QString("groups"));

        for (const auto &warning : warnings) {
            qDebug().noquote() << warning.toString();
        }
        QVERIFY(warnings.isEmpty());
    }

private:
    void checkWorkspaceControls(QQuickWindow *window, DaemonClient &client)
    {
        auto *editor = window->findChild<LayoutEditor *>("layoutEditor");
        auto *fit = window->findChild<QQuickItem *>("fitCanvasButton");
        auto *tip = window->findChild<QObject *>("deviceToolTip");
        QVERIFY(editor && fit && tip);
        const QString dir = QDir(QFINDTESTDATA("../build")).filePath("screenshots");
        QVERIFY(QDir().mkpath(dir));
        QTRY_COMPARE(client.layout().size(), 6);
        for (const auto size : {QSize(1160, 800), QSize(640, 460)}) {
            window->resize(size);
            QTRY_COMPARE(editor->compact(), size.width() == 640);
            QTest::mouseMove(window, {5, 5});
            const auto save = [&](const QString &state) {
                QTest::qWait(100);
                const auto shot = window->grabWindow();
                QCOMPARE(shot.size(), size);
                QVERIFY(shot.save(QString("%1/workspace-%2x%3-%4.png")
                    .arg(dir).arg(size.width()).arg(size.height()).arg(state)));
            };
            QCOMPARE(editor->canvasRect(), editor->boundingRect());
            QVERIFY(fit->isVisible());
            QVERIFY(window->contentItem()->boundingRect().contains(fit->mapRectToScene(fit->boundingRect())));
            save("automatic");

            const auto point = editor->mapToScene({editor->width() / 2, editor->height() / 4}).toPoint();
            QTest::mouseMove(window, point);
            QTRY_VERIFY(tip->property("visible").toBool());
            QCOMPARE(tip->property("text").toString(), QString("MSI MPG Z690 CARBON WIFI (Mystic Light)"));
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
            QCOMPARE(editor->selected(), QString("virtual:1"));
            QTest::mouseMove(window, {5, 5});
            QTRY_VERIFY(!tip->property("visible").toBool());
            save("1x");

            const auto revision = client.m_layoutRevision;
            const auto history = client.m_undo.size();
            QTest::keyClick(window, Qt::Key_Plus, Qt::ControlModifier);
            QCOMPARE(editor->canvasRect().width(), editor->width() * 1.2);
            QTest::keyClick(window, Qt::Key_Minus, Qt::ControlModifier);
            QCOMPARE(editor->canvasRect(), editor->boundingRect());
            QTest::mouseMove(window, point);
            for (int i = 0; i < 4; ++i) {
                QTest::keyClick(window, Qt::Key_Equal, Qt::ControlModifier);
            }
            QTest::mouseMove(window, {5, 5});
            const auto zoomed = editor->canvasRect();
            QVERIFY(zoomed.width() > 2 * editor->width());
            const auto local = editor->mapFromScene(point);
            const auto anchor = zoomed.topLeft() + local * (zoomed.width() / editor->width());
            QVERIFY(QLineF(anchor, local).length() < 0.01);
            QTest::keyClick(window, Qt::Key_Right, Qt::ControlModifier);
            QCOMPARE(editor->canvasRect(), zoomed.translated(40, 0));
            QTest::keyPress(window, Qt::Key_Space);
            QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, point);
            QTest::mouseMove(window, point + QPoint(-40, 15));
            QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, point + QPoint(-40, 15));
            QTest::keyRelease(window, Qt::Key_Space);
            QCOMPARE(editor->canvasRect(), zoomed.translated(0, 15));
            QCOMPARE(editor->selected(), QString("virtual:1"));
            QTest::mouseMove(window, {5, 5});
            save("zoomed");
            QTest::keyClick(window, Qt::Key_F);
            QCOMPARE(editor->canvasRect(), editor->boundingRect());
            editor->zoom(2);
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                              fit->mapToScene(fit->boundingRect().center()).toPoint());
            QCOMPARE(editor->canvasRect(), editor->boundingRect());
            QCOMPARE(client.m_layoutRevision, revision);
            QCOMPARE(client.m_undo.size(), history);
            const auto width = editor->placement()["width"].toDouble();
            QTest::keyClick(window, Qt::Key_Plus);
            QCOMPARE(editor->placement()["width"].toDouble(), width * 1.05);
            QTest::keyClick(window, Qt::Key_Minus);
            QCOMPARE(editor->placement()["width"].toDouble(), width);
            QTest::keyClick(window, Qt::Key_0, Qt::ControlModifier);
            QVERIFY(!editor->placement()["automatic"].toBool());
            QTest::keyClick(window, Qt::Key_0);
            QTRY_VERIFY(editor->placement()["automatic"].toBool());
            editor->setSelected({});
            window->setProperty("compactTab", "effects");
        }
    }
};

int runI18nTests(int argc, char **argv);

int runProductTests(int argc, char **argv)
{
    ProductTests tests;
    const int result = QTest::qExec(&tests, argc, argv);
    return result | runI18nTests(argc, argv);
}
#include "product_tests.moc"
