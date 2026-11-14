#include "cli.h"
#include "daemon.h"
#include "daemonclient.h"
#include "settings.h"
#include "theme.h"
#include "translator.h"
#include "virtualenumerator.h"
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest>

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
        QVERIFY(!Cli::typedValues({"color=red"}, extra, &values, &error));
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
            QCOMPARE(entries.size(), 4);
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
            QCOMPARE(layout.value("virtual:0").toObject().value("width"), QJsonValue(1));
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

    void window()
    {
        QTemporaryDir runtime("/tmp/omp.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(1);
        auto daemon = std::make_unique<Daemon>(runtime.filePath("daemon.sock"), &enumerator,
                                               QStringList{plugins.path()});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        Theme theme(runtime.path(), nullptr, "/nonexistent/hyprctl");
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
        QTRY_COMPARE(client.effects().size(), 3);
        QTRY_VERIFY(!client.preview().isEmpty());
        QTRY_COMPARE(client.devices().size(), 1);
        QTest::qWait(200);
        client.selectEffect("rainbow");
        QTRY_COMPARE(client.effect().value("id").toString(), QString("rainbow"));
        client.setParameter({}, "speed", 2);
        QTRY_COMPARE(parameter(QJsonObject::fromVariantMap(client.effect()), "speed"), QJsonValue(2));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QCOMPARE(parameter(call(socket, "effect.get").value("result").toObject(), "speed"), QJsonValue(2));
        const auto image = window->grabWindow();
        QVERIFY(!image.isNull());
        QVERIFY(image.save(QFINDTESTDATA("../build/tests") + "/window.png"));
        daemon.reset();
        QTRY_VERIFY(!client.connected());
        QTest::qWait(150);
        QVERIFY(window->grabWindow().save(QFINDTESTDATA("../build/tests") + "/window-offline.png"));
        for (const auto &warning : warnings) {
            qDebug().noquote() << warning.toString();
        }
        QVERIFY(warnings.isEmpty());
    }
};

int runProductTests(int argc, char **argv)
{
    ProductTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "product_tests.moc"
