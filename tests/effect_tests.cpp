#include "effectrenderer.h"
#include "layout.h"
#include "sampler.h"
#include "samplingreference.h"
#include "hostconfig.h"
#include "framerate.h"
#include "daemon.h"
#include "theme.h"
#include "parameters.h"
#include "cli.h"
#include "virtualenumerator.h"
#include <QFile>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QtTest>

namespace {
QString effects()
{
    return QFileInfo(QFINDTESTDATA("../effects/solid.qml")).absolutePath();
}

void write(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}

QJsonObject request(QLocalSocket &socket, const QString &method, const QJsonObject &params = {})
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

class IdleSleep final : public SleepNotifier
{
public:
    bool held = false;
    int acquisitions = 0;
    void inhibit() override { held = true; ++acquisitions; }
    void release() override { held = false; }
    void prepare(bool sleeping) { emit preparingForSleep(sleeping); }
};

struct IdleRig
{
    static constexpr int SettleFrames = 6;
    QTemporaryDir root{"/tmp/omi.XXXXXX"};
    VirtualEnumerator enumerator{2};
    Daemon daemon{root.filePath("daemon.sock"), &enumerator, {root.filePath("plugins")}};
    QLocalSocket socket;
    QByteArray previousEffects = qgetenv("OMANEON_EFFECT_PATH");
    QByteArray previousTheme = qgetenv("OMANEON_THEME_DIR");

    ~IdleRig()
    {
        const auto restore = [](const char *key, const QByteArray &value) {
            if (value.isNull()) {
                qunsetenv(key);
            } else {
                qputenv(key, value);
            }
        };
        restore("OMANEON_EFFECT_PATH", previousEffects);
        restore("OMANEON_THEME_DIR", previousTheme);
    }

    bool start(QString *error, int refreshMs = 60000, bool slowPlugin = false, int deviceRefreshMs = 0)
    {
        QDir().mkpath(root.filePath("plugins"));
        if (!QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), root.filePath("plugins/virtual.js"))) {
            return false;
        }
        if (slowPlugin || deviceRefreshMs) {
            QFile plugin(root.filePath("plugins/virtual.js"));
            if (!plugin.open(QIODevice::ReadWrite)) {
                return false;
            }
            auto source = plugin.readAll();
            if (slowPlugin) {
                source.replace("return [\n        {property:",
                               "return [\n        {property: \"renderDelay\", label: \"Render delay\", "
                               "type: \"number\", default: 0, min: 0, max: 500, step: 1},\n        {property:");
                source.replace("export function Render() {", "export function Render() {\n    device.pause(renderDelay);");
            }
            if (deviceRefreshMs) {
                source += QString("\nexport function RefreshInterval() { return %1; }\n")
                              .arg(deviceRefreshMs).toUtf8();
            }
            if (!plugin.resize(0) || !plugin.seek(0) || plugin.write(source) != source.size()) {
                return false;
            }
        }
        // A spatial static fixture lets layout changes affect packets without a time source.
        write(root.filePath("split.qml"), R"QML(import QtQuick
Item {
    readonly property string name: qsTr("Static split")
    Rectangle { width: parent.width / 2; height: parent.height; color: "#ff0000" }
    Rectangle { x: parent.width / 2; width: parent.width / 2; height: parent.height; color: "#0000ff" }
})QML");
        qputenv("OMANEON_EFFECT_PATH", root.path().toUtf8());
        daemon.setIdlePolicy(SettleFrames, refreshMs);
        if (!daemon.start(error)) {
            return false;
        }
        socket.connectToServer(root.filePath("daemon.sock"));
        return socket.waitForConnected();
    }

    QJsonObject call(const QString &method, const QJsonObject &params = {})
    {
        return request(socket, method, params);
    }

    bool idle() { return call("status")["result"].toObject()["idle"].toBool(); }
    qsizetype count(int device = 0) const
    {
        return enumerator.packets(QString("virtual:%1").arg(device)).size();
    }
    QByteArray last(int device = 0) const
    {
        const auto packets = enumerator.packets(QString("virtual:%1").arg(device));
        return packets.isEmpty() ? QByteArray() : packets.last().bytes;
    }
    bool stablePackets()
    {
        const auto before = QList<qsizetype>{count(), count(1)};
        // Several frame intervals distinguish idle from worker scheduling jitter.
        QTest::qWait(250);
        return before == QList<qsizetype>{count(), count(1)};
    }
    static QByteArray solid(QRgb color, int leds = 4)
    {
        QByteArray packet(1, char(0xa5));
        for (int i = 0; i < leds; ++i) {
            packet.append(char(qRed(color)));
            packet.append(char(qGreen(color)));
            packet.append(char(qBlue(color)));
        }
        return packet;
    }
};

bool near(QRgb actual, QRgb expected, int tolerance = 5)
{
    return qAbs(qRed(actual) - qRed(expected)) <= tolerance
        && qAbs(qGreen(actual) - qGreen(expected)) <= tolerance
        && qAbs(qBlue(actual) - qBlue(expected)) <= tolerance;
}
}

class EffectTests : public QObject
{
    Q_OBJECT
    QTemporaryDir m_stateDirectory;
private slots:
    void init()
    {
        const auto path = m_stateDirectory.filePath(QUuid::createUuid().toString());
        qputenv("OMANEON_CONFIG_DIR", path.toUtf8());
    }

    void bundledPerformance_data()
    {
        QTest::addColumn<QString>("id");
        for (const auto &id : {"solid", "rainbow", "gradient", "breathe", "aurora", "spectrum"}) {
            QTest::newRow(id) << QString(id);
        }
    }

    void bundledPerformance()
    {
        QFETCH(QString, id);
        EffectRenderer renderer;
        QString error;
        QVERIFY(renderer.initialize(&error));
        QCOMPARE(renderer.backend(), QString("software"));
        renderer.discover({effects()});
        QVERIFY2(renderer.load(id, {}, &error), qPrintable(error));
        QVERIFY(!renderer.render(0).isNull());
        QElapsedTimer timer;
        timer.start();
        for (int frame = 1; frame <= 60; ++frame) {
            QVERIFY(!renderer.render(frame / 30.0).isNull());
        }
        qInfo() << id << "60 frames:" << timer.elapsed() << "ms";
    }

    void emergencySolid()
    {
        EffectRenderer renderer;
        QString error;
        QVERIFY(renderer.initialize(&error));
        QVERIFY(renderer.discover({"/nonexistent/omaneon-effects"}).isEmpty());
        QVERIFY2(renderer.loadFallback(&error, ":/missing-solid.qml"), qPrintable(error));
        QCOMPARE(renderer.id(), QString("solid"));
        QCOMPARE(renderer.render(0).size(), QSize(320, 200));
        QCOMPARE(renderer.render(0).pixelColor(100, 100).alpha(), 255);
    }

    void spectrumBars()
    {
        EffectRenderer renderer;
        QString error;
        QVERIFY2(renderer.initialize(&error), qPrintable(error));
        // Load the resource as well as checking filesystem discovery in solid().
        renderer.discover({":/effects"});
        auto theme = Theme::readPalette({});
        theme.insert("background", "#010203");
        const QStringList keys{"red", "yellow", "orange", "green", "cyan", "blue", "magenta"};
        renderer.setTheme(theme);
        QVERIFY2(renderer.load("spectrum", {}, &error), qPrintable(error));
        QVERIFY(renderer.usesAudio());
        QVERIFY(renderer.animated());
        const AudioValues silence;
        const auto idle = renderer.render(0, silence);
        for (int y = 0; y < idle.height(); ++y) {
            for (int x = 0; x < idle.width(); ++x) {
                QCOMPARE(idle.pixelColor(x, y), QColor("#010203"));
            }
        }
        for (int band = 0; band < 32; ++band) {
            AudioValues audio;
            audio.spectrum[band] = 1;
            const auto image = renderer.render(1, audio);
            QCOMPARE(image, renderer.render(1, audio));
            const QColor color(theme[keys[band * 6 / 31]].toString());
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    QCOMPARE(image.pixelColor(x, y), x / 10 == band ? color : QColor("#010203"));
                }
            }
        }
        AudioValues audio;
        audio.spectrum.fill(0.25);
        const auto quarter = renderer.render(0, audio);
        QCOMPARE(quarter.pixelColor(5, 149), QColor("#010203"));
        QCOMPARE(quarter.pixelColor(5, 150), QColor(theme["red"].toString()));
        QVERIFY(renderer.load("spectrum", {{"gain", 2}, {"mirror", true}}, &error));
        const auto mirrored = renderer.render(0, audio);
        QCOMPARE(mirrored.pixelColor(5, 49), QColor("#010203"));
        QCOMPARE(mirrored.pixelColor(5, 50), QColor(theme["red"].toString()));
        QCOMPARE(mirrored.pixelColor(5, 149), QColor(theme["red"].toString()));
        QCOMPARE(mirrored.pixelColor(5, 150), QColor("#010203"));
        theme.insert("red", "#abcdef");
        renderer.setTheme(theme);
        QCOMPARE(renderer.render(0, audio).pixelColor(5, 100), QColor("#abcdef"));
        for (const auto &params : QList<QJsonObject>{{{"gain", -1}}, {{"gain", 5}},
                {{"gain", "bad"}}, {{"mirror", "true"}}}) {
            QVERIFY(!renderer.load("spectrum", params, &error));
        }
        QCOMPARE(renderer.render(10, silence), idle);
    }

    void auroraBands()
    {
        EffectRenderer renderer;
        QString error;
        QVERIFY(renderer.initialize(&error));
        renderer.discover({effects()});
        QVERIFY(renderer.load("aurora", {{"speed", 0}, {"scale", 0.5}}, &error));
        const auto tiled = renderer.render(0);
        for (int y = 0; y < tiled.height(); ++y) {
            for (int x = 0; x < tiled.width() / 2; ++x) {
                QVERIFY(near(tiled.pixel(x, y), tiled.pixel(x + tiled.width() / 2, y), 3));
            }
        }
        QVERIFY(renderer.load("aurora", {{"speed", 0.1}}, &error));
        const auto first = renderer.render(0.7);
        QCOMPARE(first, renderer.render(0.7));
        QVERIFY(first != renderer.render(2.3));
        auto colors = Theme::readPalette("/nonexistent");
        for (const auto &key : {"red", "yellow", "orange", "green", "cyan", "blue", "magenta"}) {
            colors.insert(key, "#334455");
        }
        renderer.setTheme(colors);
        QVERIFY(first != renderer.render(0.7));
        QVERIFY(renderer.load("aurora", {{"intensity", 0}}, &error));
        const auto black = renderer.render(2.3);
        for (int y = 0; y < black.height(); ++y) {
            for (int x = 0; x < black.width(); ++x) {
                QCOMPARE(black.pixel(x, y), qRgb(0, 0, 0));
            }
        }
    }

    void paletteParsing()
    {
        QTemporaryDir dir;
        auto defaults = Theme::readPalette(dir.filePath("missing"));
        QCOMPARE(defaults.value("background"), QJsonValue("#000000"));
        write(dir.filePath("colors.toml"),
              " mode = 'light' # comment\n accent = '#aBc' # hi\n"
              "background = \"#123456\"\nforeground = '#badhex'\nred = '#1234567'\n"
              "yellow = '#123'\norange = '#234'\ngreen = '#345'\ncyan = '#456'\n"
              "blue = '#567'\nmagenta = '#678'\n");
        auto colors = Theme::readPalette(dir.filePath("colors.toml"));
        QCOMPARE(colors.value("mode"), QJsonValue("light"));
        QCOMPARE(colors.value("accent"), QJsonValue("#aabbcc"));
        QCOMPARE(colors.value("background"), QJsonValue("#123456"));
        QCOMPARE(colors.value("foreground"), defaults.value("foreground"));
        QCOMPARE(colors.value("red"), defaults.value("red"));
        QCOMPARE(colors.value("magenta"), QJsonValue("#667788"));
        write(dir.filePath("colors.toml"), "accent = '#123' garbage\nmode = 'unknown'\n");
        QCOMPARE(Theme::readPalette(dir.filePath("colors.toml")), defaults);
        QVERIFY(!Parameters::value({{"type", "color"}}, "accent"));
        QCOMPARE(Cli::parse({"theme", "--json"}).command, Cli::Command::Theme);
        QVERIFY(Cli::parse({"theme", "--json"}).json);
        QCOMPARE(Cli::parse({"theme", "extra"}).command, Cli::Command::Error);
    }

    void themeKeepsRoot()
    {
        QTemporaryDir dir;
        write(dir.filePath("counter.qml"),
              "import QtQuick\nItem {\n"
              "readonly property string name: 'Theme update counter'\n"
              "property color accent: '#000000'\n"
              "property int updates: 0\nonAccentChanged: updates++\n"
              "Rectangle { anchors.fill: parent; color: Qt.rgba(0, parent.updates / 255, 0, 1) }\n"
              "}\n");
        EffectRenderer renderer;
        QString error;
        QVERIFY(renderer.initialize(&error));
        renderer.discover({dir.path()});
        QVERIFY(renderer.load("counter", {}, &error));
        const auto before = qGreen(renderer.render(0).pixel(1, 1));
        auto palette = Theme::readPalette({});
        palette.insert("accent", "#123456");
        renderer.setTheme(palette);
        QCOMPARE(qGreen(renderer.render(0).pixel(1, 1)), before + 1);
        palette.insert("accent", "#654321");
        renderer.setTheme(palette);
        QCOMPARE(qGreen(renderer.render(0).pixel(1, 1)), before + 2);
    }

    void themeEffects()
    {
        EffectRenderer renderer;
        QString error;
        QVERIFY(renderer.initialize(&error));
        renderer.discover({effects()});
        auto palette = Theme::readPalette({});
        palette.insert("accent", "#123456");
        renderer.setTheme(palette);
        QVERIFY(renderer.load("solid", {}, &error));
        QCOMPARE(renderer.render(0).pixelColor(50, 50), QColor("#123456"));
        QCOMPARE(renderer.state()["parameters"].toArray()[0].toObject()["linked"], QJsonValue("accent"));
        palette.insert("accent", "#abcdef");
        renderer.setTheme(palette);
        QCOMPARE(renderer.render(0).pixelColor(50, 50), QColor("#abcdef"));
        for (const auto &id : {"breathe", "aurora"}) {
            QVERIFY2(renderer.load(id, {}, &error), qPrintable(error));
            auto first = renderer.render(0.7);
            QCOMPARE(first, renderer.render(0.7));
            QVERIFY(first != renderer.render(2.3));
            auto other = palette;
            for (auto it = other.begin(); it != other.end(); ++it) {
                if (it.key() != "mode") {
                    it.value() = "#010203";
                }
            }
            renderer.setTheme(other);
            QVERIFY(first != renderer.render(0.7));
            renderer.setTheme(palette);
        }
    }

    void liveThemeAndPersistence()
    {
        QTemporaryDir theme;
        const auto previous = qgetenv("OMANEON_THEME_DIR");
        qputenv("OMANEON_THEME_DIR", theme.path().toUtf8());
        struct Restore {
            QByteArray value;
            ~Restore() { qputenv("OMANEON_THEME_DIR", value); }
        } restore{previous};
        QVERIFY(QDir(theme.path()).mkdir("theme"));
        write(theme.filePath("theme/colors.toml"), "accent = '#123456'\n");
        write(theme.filePath("theme.name"), "Test theme\n");
        QTemporaryDir runtime("/tmp/omt.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(1);
        QString error;
        auto daemon = std::make_unique<Daemon>(runtime.filePath("daemon.sock"), &enumerator,
                                               QStringList{plugins.path()});
        QVERIFY2(daemon->start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        // Compare theme colors directly, independently of LED output correction.
        QVERIFY(!request(socket, "output.set", {{"gamma", 1.0}}).contains("error"));
        auto color = [&] {
            auto canvas = request(socket, "canvas.get")["result"].toObject();
            return QImage::fromData(QByteArray::fromBase64(canvas["data"].toString().toLatin1()))
                .pixelColor(50, 50);
        };
        auto set = [&](const QString &value) {
            return request(socket, "effect.set", {{"id", "solid"},
                           {"parameters", QJsonObject{{"color", value}}}});
        };
        auto linked = [&] {
            return request(socket, "effect.get")["result"].toObject()["parameters"].toArray()[0]
                .toObject().value("linked").toString();
        };
        QTRY_COMPARE(color(), QColor("#123456"));
        QCOMPARE(linked(), QString("accent"));
        QCOMPARE(request(socket, "status")["result"].toObject()["theme"], QJsonValue("Test theme"));
        QCOMPARE(request(socket, "theme.get")["result"].toObject()["accent"], QJsonValue("#123456"));
        write(theme.filePath("theme/colors.toml"), "accent = '#abcdef'\n");
        QTRY_COMPARE(color(), QColor("#abcdef"));
        QByteArray packet(1, char(0xa5));
        for (int i = 0; i < 4; ++i) {
            packet.append(QByteArray::fromHex("abcdef"));
        }
        QTRY_VERIFY(!enumerator.packets("virtual:0").isEmpty()
                     && enumerator.packets("virtual:0").last().bytes == packet);
        QVERIFY(QDir(theme.path()).mkdir("replacement"));
        write(theme.filePath("replacement/colors.toml"), "accent = '#234567'\n");
        QVERIFY(QDir(theme.path()).rename("theme", "old"));
        QVERIFY(QDir(theme.path()).rename("replacement", "theme"));
        QTRY_COMPARE(color(), QColor("#234567"));
        QVERIFY(QDir(theme.path()).rename("theme", "target"));
        QVERIFY(QFile::link(theme.filePath("target"), theme.filePath("theme")));
        QTRY_COMPARE(color(), QColor("#234567"));
        QVERIFY(QDir(theme.path()).mkdir("target2"));
        write(theme.filePath("target2/colors.toml"), "accent = '#345678'\n");
        QVERIFY(QFile::link(theme.filePath("target2"), theme.filePath("next")));
        QVERIFY(::rename(qPrintable(theme.filePath("next")), qPrintable(theme.filePath("theme"))) == 0);
        QTRY_COMPARE(color(), QColor("#345678"));
        QVERIFY(!set("#ff0000").contains("error"));
        QCOMPARE(linked(), QString());
        write(theme.filePath("target2/colors.toml"), "accent = '#456789'\n");
        QTRY_COMPARE(request(socket, "theme.get")["result"].toObject()["accent"], QJsonValue("#456789"));
        QTRY_COMPARE(color(), QColor("#ff0000"));
        QVERIFY(!set("accent").contains("error"));
        QTRY_COMPARE(color(), QColor("#456789"));
        QVERIFY(!request(socket, "effect.set", {{"id", "gradient"},
                         {"parameters", QJsonObject{{"to", "#010203"}}}}).contains("error"));
        socket.disconnectFromServer();
        daemon.reset();
        daemon = std::make_unique<Daemon>(runtime.filePath("daemon.sock"), &enumerator,
                                          QStringList{plugins.path()});
        QVERIFY(daemon->start(&error));
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        const auto specs = request(socket, "effect.get")["result"].toObject()["parameters"].toArray();
        QCOMPARE(specs[0].toObject()["linked"], QJsonValue("accent"));
        QCOMPARE(specs[1].toObject()["value"], QJsonValue("#010203"));
        QVERIFY(!specs[1].toObject().contains("linked"));
    }

    void solid()
    {
        EffectRenderer renderer;
        QString error;
        QVERIFY2(renderer.initialize(&error), qPrintable(error));
        QCOMPARE(renderer.backend(), QString("software"));
        QCOMPARE(renderer.discover({effects()}).size(), 7);
        QVERIFY2(renderer.load("solid", {{"color", "#1234ab"}}, &error), qPrintable(error));
        const auto image = renderer.render(12.3);
        QCOMPARE(image.size(), QSize(320, 200));
        for (const auto &p : QList<QPoint>{{0, 0}, {159, 99}, {319, 199}}) {
            QCOMPARE(image.pixel(p), qRgb(0x12, 0x34, 0xab));
        }
    }

    void gradient_data()
    {
        QTest::addColumn<int>("angle");
        QTest::newRow("horizontal") << 0;
        QTest::newRow("vertical") << 90;
    }

    void gradient()
    {
        QFETCH(int, angle);
        EffectRenderer renderer;
        QString error;
        QVERIFY(renderer.initialize(&error));
        renderer.discover({effects()});
        QVERIFY2(renderer.load("gradient", {{"angle", angle}, {"from", "#ff0000"},
                                           {"to", "#0000ff"}}, &error), qPrintable(error));
        const auto image = renderer.render(0);
        QVERIFY(near(image.pixel(0, 0), qRgb(255, 0, 0)));
        QVERIFY(near(image.pixel(160, 100), qRgb(127, 0, 128)));
        QVERIFY(near(image.pixel(319, 199), qRgb(0, 0, 255)));
        QVERIFY(renderer.load("gradient", {{"angle", angle}, {"speed", 0.3},
                                          {"from", "#ff0000"}, {"to", "#0000ff"}}, &error));
        const auto a = renderer.render(0.5);
        QCOMPARE(a, renderer.render(0.5));
        QVERIFY(a != renderer.render(1.0));
    }

    void rainbow()
    {
        EffectRenderer renderer;
        QString error;
        QVERIFY(renderer.initialize(&error));
        renderer.discover({effects()});
        QVERIFY2(renderer.load("rainbow", {}, &error), qPrintable(error));
        auto image = renderer.render(0);
        QVERIFY(image.pixel(0, 100) != image.pixel(100, 100));
        QCOMPARE(image, renderer.render(0));
        QVERIFY(image != renderer.render(1));
        QVERIFY(renderer.load("rainbow", {{"brightness", 0}}, &error));
        QCOMPARE(renderer.render(1).pixel(100, 100), qRgb(0, 0, 0));
        QVERIFY(renderer.load("rainbow", {{"saturation", 0}}, &error));
        image = renderer.render(2);
        QCOMPARE(image.pixel(0, 100), qRgb(255, 255, 255));
        QCOMPARE(image.pixel(200, 100), qRgb(255, 255, 255));
        QVERIFY(renderer.load("rainbow", {{"direction", "vertical"}}, &error));
        image = renderer.render(0);
        QVERIFY(image.pixel(100, 0) != image.pixel(100, 75));
    }

    void validation()
    {
        EffectRenderer renderer;
        QString error;
        QVERIFY(renderer.initialize(&error));
        renderer.discover({effects()});
        QVERIFY(renderer.load("solid", {}, &error));
        for (const auto &values : QList<QJsonObject>{{{"speed", "fast"}}, {{"saturation", -1}},
                 {{"brightness", 2}}, {{"unknown", 1}}, {{"direction", "diagonal"}}, {{"speed", true}}}) {
            QVERIFY(!renderer.load("rainbow", values, &error));
            QVERIFY(!error.isEmpty());
            QCOMPARE(renderer.id(), QString("solid"));
        }
        QVERIFY(!renderer.load("missing", {}, &error));
        QVERIFY(!renderer.load("solid", {{"color", "unknown"}}, &error));
    }

    void discoveryAndFailure()
    {
        QTemporaryDir a;
        QTemporaryDir b;
        write(a.filePath("bad.qml"), "import QtQuick\nItem { broken syntax }");
        write(a.filePath("context.qml"), R"QML(import QtQuick
Item { readonly property string name: daemonClient.name })QML");
        QVERIFY(QFile::copy(effects() + "/solid.qml", a.filePath("same.qml")));
        write(b.filePath("same.qml"), "broken");
        EffectRenderer renderer;
        QString error;
        QVERIFY(renderer.initialize(&error));
        const auto entries = renderer.discover({a.path(), b.path()});
        QCOMPARE(entries.size(), 3);
        QVERIFY(!entries[0].toObject().value("error").toString().isEmpty());
        QVERIFY(!entries[1].toObject().value("error").toString().isEmpty());
        QCOMPARE(entries[2].toObject().value("path").toString(), a.filePath("same.qml"));
        QVERIFY(renderer.load("same", {{"color", "#abcdef"}}, &error));
        const auto previous = renderer.render(0);
        QVERIFY(!renderer.load("bad", {}, &error));
        QVERIFY(!renderer.load("context", {}, &error));
        QCOMPARE(renderer.render(0), previous);
    }

    void boundedJavaScript()
    {
        QTemporaryDir dir;
        write(dir.filePath("loop.qml"), R"QML(import QtQuick
Item {
    readonly property string name: qsTr("Loop")
    Component.onCompleted: { while (true) {} }
})QML");
        EffectRenderer renderer;
        QString error;
        QVERIFY(renderer.initialize(&error));
        QElapsedTimer elapsed;
        elapsed.start();
        const auto entries = renderer.discover({dir.path(), effects()});
        qInfo() << "Rejected effect evaluation:" << elapsed.elapsed() << "ms";
        QVERIFY(!entries[0].toObject().value("error").toString().isEmpty());
        QVERIFY(renderer.load("solid", {}, &error));
        QVERIFY(!renderer.load("loop", {}, &error));
        QCOMPARE(renderer.id(), QString("solid"));
    }

    void runtimeFailure()
    {
        QTemporaryDir dir;
        write(dir.filePath("runtime.qml"),
              "import QtQuick\nItem {\n"
              "readonly property string name: 'Runtime error'\n"
              "property real time: 0\n"
              "Rectangle { anchors.fill: parent; "
              "color: parent.time > 1 ? missingContext.color : '#123456' }\n}\n");
        EffectRenderer renderer;
        QString error;
        QVERIFY(renderer.initialize(&error));
        renderer.discover({dir.path()});
        QVERIFY(renderer.load("runtime", {}, &error));
        const auto image = renderer.render(0);
        QCOMPARE(image.pixel(100, 100), qRgb(0x12, 0x34, 0x56));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("Effect evaluation failed:.*"));
        QCOMPARE(renderer.render(2), image);
        QCOMPARE(renderer.render(3), image);
    }

    void layout()
    {
        Layout layout;
        layout.placements.insert("a", {0.1, 0.2, 0.3, 0.4, 90});
        Layout decoded;
        QString error;
        QVERIFY(Layout::fromJson(layout.toJson(), &decoded, &error));
        QCOMPARE(decoded.toJson(), layout.toJson());
        for (const auto &bad : QList<QJsonObject>{{{"a", 3}}, {{"a", QJsonObject{}}},
                 {{"a", QJsonObject{{"x", 0}, {"y", 0}, {"width", -1}, {"height", 1}, {"rotation", 0}}}}}) {
            QVERIFY(!Layout::fromJson(bad, &decoded, &error));
            QCOMPARE(decoded.toJson(), layout.toJson());
        }
        Layout automatic;
        for (int count = 1; count <= 3; ++count) {
            QJsonArray devices;
            for (int i = count - 1; i >= 0; --i) {
                devices.append(QJsonObject{{"id", QString::number(i)}});
            }
            for (int i = 0; i < count; ++i) {
                auto p = automatic.placement(QString::number(i), devices);
                // Unknown dimensions use a single square cell, even in a partial last row.
                QCOMPARE(p.width, 0.125);
                QCOMPARE(p.height, 0.2);
                const double cx = count == 1 || i == 2 ? 0.5 : 0.25 + 0.5 * i;
                const double cy = count < 3 ? 0.5 : (i < 2 ? 0.25 : 0.75);
                QCOMPARE(p.x, cx - 0.0625);
                QCOMPARE(p.y, cy - 0.1);
            }
        }
    }

    void automaticWidthFollowsColumns()
    {
        const auto device = [](const QString &id, int columns, int rows) {
            QJsonArray leds;
            for (int y = 0; y < rows; ++y) {
                for (int x = 0; x < columns; ++x) {
                    leds.append(QJsonObject{{"x", x}, {"y", y}});
                }
            }
            return QJsonObject{{"id", id}, {"size", QJsonArray{columns, rows}}, {"leds", leds}};
        };
        const QJsonArray devices{device("a", 1, 2), device("b", 2, 1), device("c", 8, 8), device("d", 40, 5)};
        const Layout automatic;
        const QList<double> widths{0.109375, 0.25, 0.21875, 0.4};
        const QList<double> heights{0.35, 0.2, 0.35, 0.08};
        for (int i = 0; i < devices.size(); ++i) {
            const auto p = automatic.placement(devices[i].toObject()["id"].toString(), devices);
            QCOMPARE(p.width, widths[i]);
            QCOMPARE(p.x, 0.25 + (i % 2) * 0.5 - widths[i] / 2);
            QCOMPARE(p.y, 0.25 + (i / 2) * 0.5 - heights[i] / 2);
            QCOMPARE(p.height, heights[i]);
        }

        // A one-column device over a full hue sweep keeps a saturated color instead of an average.
        QImage hues(320, 200, QImage::Format_RGB32);
        for (int x = 0; x < hues.width(); ++x) {
            for (int y = 0; y < hues.height(); ++y) {
                hues.setPixelColor(x, y, QColor::fromHsvF(float(x) / hues.width(), 1, 1));
            }
        }
        const auto headset = devices[0].toObject();
        for (const auto color : Sampler::sample(hues, headset, automatic.placement("a", devices))) {
            QVERIFY(QColor(color).hsvSaturationF() > 0.7);
        }

        // Positions the user stored are never touched.
        Layout stored;
        stored.placements.insert("a", {0, 0, 1, 0.25, 0});
        QCOMPARE(stored.placement("a", devices).width, 1.0);
    }

    void sampling_data()
    {
        QTest::addColumn<int>("w");
        QTest::addColumn<int>("h");
        QTest::addColumn<int>("rotation");
        for (const auto &size : QList<QSize>{{4, 1}, {3, 2}}) {
            for (int rotation : {0, 90, 180}) {
                QTest::newRow(qPrintable(QString("%1x%2-%3").arg(size.width()).arg(size.height()).arg(rotation)))
                    << size.width() << size.height() << rotation;
            }
        }
    }

    void sampling()
    {
        QFETCH(int, w);
        QFETCH(int, h);
        QFETCH(int, rotation);
        QJsonArray leds;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                leds.append(QJsonObject{{"x", x}, {"y", y}});
            }
        }
        QJsonObject device{{"size", QJsonArray{w, h}}, {"leds", leds}};
        QImage image(320, 200, QImage::Format_RGB32);
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                image.setPixel(x, y, qRgb(x % 256, y, 0));
            }
        }
        Placement p{0.1, 0.2, 0.6, 0.4, double(rotation)};
        const auto colors = Sampler::sample(image, device, p);
        for (int i = 0; i < leds.size(); ++i) {
            double x = (double(i % w) + 0.5) / w * 0.6 - 0.3;
            double y = (double(i / w) + 0.5) / h * 0.4 - 0.2;
            const double px = 0.4 + (rotation == 0 ? x : rotation == 90 ? -y : -x);
            const double py = 0.4 + (rotation == 0 ? y : rotation == 90 ? x : -y);
            auto point = Sampler::point(device, leds[i].toObject(), p);
            QVERIFY(qAbs(point.x() - px) < 1e-12);
            QVERIFY(qAbs(point.y() - py) < 1e-12);
            QCOMPARE(colors[i], referenceSample(image, device, leds[i].toObject(), p));
        }
        p = {0, 0, 1, 1, 90};
        device.insert("size", QJsonArray{1, 1});
        QCOMPARE(Sampler::point(device, {{"x", 100}, {"y", 100}}, p), QPointF(0, 1));
    }

    void areaSampling()
    {
        QJsonObject device{{"size", QJsonArray{1, 1}},
                           {"leds", QJsonArray{QJsonObject{{"x", 0}, {"y", 0}}}}};
        QImage image(4, 4, QImage::Format_RGB32);
        image.fill(qRgb(0, 0, 0));
        image.setPixel(2, 2, qRgb(160, 80, 32));
        QCOMPARE(Sampler::sample(image, device, {}).first(), qRgb(10, 5, 2));
        QVERIFY(Sampler::sample(image, device, {}).first() != image.pixel(2, 2));
        image.setPixel(3, 3, qRgb(16, 32, 48));
        // A footprint centred on the bottom-right edge contains only the last pixel.
        QCOMPARE(Sampler::sample(image, device, {0.75, 0.75, 0.5, 0.5, 0}).first(), image.pixel(3, 3));
        const QImage pattern = image;
        for (double angle : {0.0, 37.0, 90.0}) {
            image = pattern;
            const Placement p{-0.25, 0.1, 1, 0.6, angle};
            QCOMPARE(Sampler::sample(image, device, p).first(),
                     referenceSample(image, device, device["leds"].toArray()[0].toObject(), p));
            image.fill(qRgb(17, 91, 203));
            QCOMPARE(Sampler::sample(image, device, p).first(), qRgb(17, 91, 203));
        }
        QCOMPARE(Sampler::sample(image, device, {0.5, 0.5, 0.001, 0.001, 37}).first(), qRgb(17, 91, 203));
        QCOMPARE(Sampler::sample({}, device, {}).first(), qRgb(0, 0, 0));
    }

    void fpsConfiguration()
    {
        QTemporaryDir config;
        QCOMPARE(HostConfig::framesPerSecond(config.path()), 30);
        write(config.filePath("config.json"), "{}");
        QCOMPARE(HostConfig::framesPerSecond(config.path()), 30);
        for (int fps : {1, 24, 30, 60}) {
            write(config.filePath("config.json"), QJsonDocument(QJsonObject{{"fps", fps}}).toJson());
            QCOMPARE(HostConfig::framesPerSecond(config.path()), fps);
        }
        for (const auto &value : QList<QJsonValue>{0, -1, 61, 29.5, "60", true, QJsonValue::Null,
                                                  QJsonArray{}, QJsonObject{}}) {
            write(config.filePath("config.json"), QJsonDocument(QJsonObject{{"fps", value}}).toJson());
            QTest::ignoreMessage(QtWarningMsg, "Invalid config.json setting 'fps'; using 30.");
            QCOMPARE(HostConfig::framesPerSecond(config.path()), 30);
        }
    }

    void measuredFrameRate()
    {
        FrameRate rate;
        rate.reset(10000);
        QCOMPARE(rate.measured(10000), 0.0);
        QCOMPARE(rate.measured(10500), 0.0);
        for (int i = 1; i <= 20; ++i) {
            rate.record(10000 + i * 100);
        }
        QCOMPARE(rate.measured(12000), 10.0);
        QCOMPARE(rate.measured(13000), 5.0);
        QCOMPARE(rate.measured(14000), 0.0);
        rate.record(14000);
        QCOMPARE(rate.measured(14000), 0.5);
        rate.reset(15000);
        QCOMPARE(rate.measured(16000), 0.0);
        rate.record(16000);
        QCOMPARE(rate.measured(16000), 1.0);
    }

    void socketAndPackets()
    {
        QTemporaryDir runtime("/tmp/ome.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        qputenv("OMANEON_EFFECT_PATH", effects().toUtf8());
        QDir().mkpath(HostConfig::directory());
        write(HostConfig::directory() + "/config.json", "{\"fps\":24}");
        VirtualEnumerator enumerator(1);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        // This test compares the effect sampler's raw bytes.
        QVERIFY(!request(socket, "output.set", {{"gamma", 1.0}}).contains("error"));
        QTRY_VERIFY(!enumerator.packets("virtual:0").isEmpty());
        auto result = request(socket, "effect.set", {{"id", "gradient"}});
        QVERIFY2(!result.contains("error"), qPrintable(QJsonDocument(result).toJson()));
        QCOMPARE(request(socket, "effect.get").value("result").toObject().value("id").toString(),
                 QString("gradient"));
        EffectRenderer renderer;
        QVERIFY(renderer.initialize(&error));
        renderer.discover({effects()});
        QVERIFY(renderer.load("gradient", {}, &error));
        QJsonArray leds;
        for (int x = 0; x < 4; ++x) {
            leds.append(QJsonObject{{"x", x}, {"y", 0}});
        }
        QJsonObject device{{"size", QJsonArray{4, 1}}, {"leds", leds}};
        QByteArray expected(1, char(0xa5));
        // The automatic placement of a single four-column device.
        for (auto rgb : Sampler::sample(renderer.render(0), device, {0.25, 0.4, 0.5, 0.2, 0})) {
            expected.append(char(qRed(rgb)));
            expected.append(char(qGreen(rgb)));
            expected.append(char(qBlue(rgb)));
        }
        QTRY_COMPARE(enumerator.packets("virtual:0").last().bytes, expected);
        auto status = request(socket, "status").value("result").toObject();
        QCOMPARE(status.value("fps").toInt(), 24);
        QVERIFY(status.value("measuredFps").isDouble());
        QVERIFY(status.value("measuredFps").toDouble() > 0);
        write(HostConfig::directory() + "/config.json", "{\"fps\":60}");
        QCOMPARE(request(socket, "status")["result"].toObject()["fps"].toInt(), 24);
        QCOMPARE(status.value("effect").toString(), QString("gradient"));
        QCOMPARE(status.value("renderBackend").toString(), QString("software"));
        for (const auto &params : QList<QJsonObject>{{}, {{"id", 5}}, {{"id", "missing"}},
                 {{"id", "rainbow"}, {"parameters", QJsonObject{{"speed", "bad"}}}},
                 {{"id", "solid"}, {"parameters", 1}}}) {
            QCOMPARE(request(socket, "effect.set", params).value("error").toObject().value("code").toString(),
                     QString("invalid_params"));
        }
        QVERIFY(!request(socket, "color.set", {{"color", "#010203"}}).contains("error"));
        QCOMPARE(request(socket, "effect.get").value("result").toObject().value("id").toString(),
                 QString("solid"));
        QCOMPARE(request(socket, "color.get").value("result").toObject().value("color").toString(),
                 QString("#010203"));
        qunsetenv("OMANEON_EFFECT_PATH");
    }

    void animatedClassification()
    {
        EffectRenderer renderer;
        QVERIFY(!renderer.animated());
        QString error;
        QVERIFY(renderer.initialize(&error));
        renderer.discover({effects()});
        QVERIFY(renderer.load("solid", {}, &error));
        QVERIFY(!renderer.animated());
        QVERIFY(renderer.load("rainbow", {{"brightness", 0}}, &error));
        QVERIFY(renderer.animated());
        QVERIFY(!renderer.load("missing", {}, &error));
        QVERIFY(renderer.animated());
        QVERIFY(renderer.load("solid", {}, &error));
        QVERIFY(!renderer.animated());
        QVERIFY(renderer.loadFallback(&error, ":/missing-solid.qml"));
        QVERIFY(!renderer.animated());
    }

    void idleStatic()
    {
        IdleRig rig;
        QString error;
        QVERIFY2(rig.start(&error), qPrintable(error));
        QVERIFY(!rig.call("output.set", {{"gamma", 1}}).contains("error"));
        QVERIFY(!rig.call("color.set", {{"color", "#123456"}}).contains("error"));
        QTRY_VERIFY(rig.idle());
        for (int i = 0; i < 2; ++i) {
            QTRY_VERIFY(rig.count(i) >= IdleRig::SettleFrames);
            const auto packets = rig.enumerator.packets(QString("virtual:%1").arg(i));
            int matching = 0;
            for (const auto &packet : packets) {
                matching += packet.bytes == IdleRig::solid(qRgb(0x12, 0x34, 0x56));
            }
            QVERIFY(matching >= IdleRig::SettleFrames);
            QCOMPARE(rig.last(i), IdleRig::solid(qRgb(0x12, 0x34, 0x56)));
        }
        QTRY_VERIFY(rig.stablePackets());
        QVERIFY(rig.idle());
    }

    void idleDeviceRefresh()
    {
        IdleRig rig;
        // A second plugin without the export shares the idle daemon with refreshed devices.
        QVERIFY(QDir().mkpath(rig.root.filePath("plugins")));
        write(rig.root.filePath("plugins/quiet.js"), R"JS(
// Source: original test protocol for Omaneon; no external protocol.
export function Name() { return 'Quiet'; }
export function Type() { return 'hid'; }
export function VendorId() { return 1; }
export function ProductId() { return 2; }
export function Size() { return [1, 1]; }
export function LedNames() { return ['A']; }
export function LedPositions() { return [[0, 0]]; }
export function Initialize() {}
export function Render() { device.write(device.colors(), 3); }
export function Shutdown() {}
)JS");
        DeviceEndpoint quiet;
        quiet.bus = "hid";
        quiet.path = "quiet";
        quiet.vendorId = 1;
        quiet.productId = 2;
        rig.enumerator.addEndpoint(quiet);
        QString error;
        QVERIFY2(rig.start(&error, 60000, false, 100), qPrintable(error));
        QVERIFY(!rig.call("output.set", {{"gamma", 1}}).contains("error"));
        QVERIFY(!rig.call("color.set", {{"color", "#123456"}}).contains("error"));
        QTRY_VERIFY(rig.idle());
        // Allow the final mailbox frame to finish before measuring the quiet device.
        QTest::qWait(250);
        const auto quietCount = rig.enumerator.packets(quiet.id()).size();
        QVERIFY(quietCount >= IdleRig::SettleFrames);
        const auto before = QList<qsizetype>{rig.count(), rig.count(1)};
        QTRY_VERIFY(rig.count() >= before[0] + 3 && rig.count(1) >= before[1] + 3);
        QVERIFY(rig.idle());
        // measuredFps covers two seconds. Refresh traffic must not record canvas frames.
        QTest::qWait(2200);
        const auto status = rig.call("status")["result"].toObject();
        QVERIFY(status["idle"].toBool());
        QCOMPARE(status["measuredFps"].toDouble(), 0.0);
        QCOMPARE(rig.enumerator.packets(quiet.id()).size(), quietCount);
        for (int i = 0; i < 2; ++i) {
            QVERIFY(rig.count(i) > before[i] + 3);
            QCOMPARE(rig.last(i), IdleRig::solid(qRgb(0x12, 0x34, 0x56)));
        }
        const auto changedAt = rig.count();
        QVERIFY(!rig.call("color.set", {{"color", "#654321"}}).contains("error"));
        QTRY_VERIFY(rig.idle());
        const auto packets = rig.enumerator.packets("virtual:0");
        int matching = 0;
        for (qsizetype i = changedAt; i < packets.size(); ++i) {
            matching += packets[i].bytes == IdleRig::solid(qRgb(0x65, 0x43, 0x21));
        }
        QVERIFY(matching >= IdleRig::SettleFrames);
        QTRY_COMPARE(rig.last(), IdleRig::solid(qRgb(0x65, 0x43, 0x21)));
    }

    void idleSlowDevice()
    {
        constexpr int RenderDelayMs = 150;
        IdleRig rig;
        QString error;
        QVERIFY2(rig.start(&error, 60000, true), qPrintable(error));
        // Properties are unavailable until the worker has finished initializing.
        QTRY_COMPARE(rig.call("devices.get", {{"id", "virtual:0"}})["result"]
                         .toObject()["state"].toString(), QString("running"));
        QVERIFY(!rig.call("output.set", {{"gamma", 1}}).contains("error"));
        QVERIFY(!rig.call("devices.setProperty", {{"id", "virtual:0"},
            {"property", "renderDelay"}, {"value", RenderDelayMs}}).contains("error"));
        const int fps = rig.call("status")["result"].toObject()["fps"].toInt();
        QVERIFY(fps > 0 && RenderDelayMs > 1000 / fps);
        QVERIFY(!rig.call("color.set", {{"color", "#ff0000"}}).contains("error"));
        QTRY_VERIFY(rig.idle());
        QTRY_VERIFY(rig.stablePackets());

        const auto before = QList<qsizetype>{rig.count(), rig.count(1)};
        const auto finalColor = IdleRig::solid(qRgb(0x12, 0x34, 0x56));
        QVERIFY(!rig.call("color.set", {{"color", "#123456"}}).contains("error"));
        QTRY_VERIFY(rig.idle());
        QList<int> matching;
        for (int i = 0; i < 2; ++i) {
            const auto packets = rig.enumerator.packets(QString("virtual:%1").arg(i));
            int count = 0;
            for (qsizetype j = before[i]; j < packets.size(); ++j) {
                count += packets[j].bytes == finalColor;
            }
            matching.append(count);
            QVERIFY2(count >= IdleRig::SettleFrames,
                     qPrintable(QString("Device %1 completed only %2 final-color packets before idle; expected at least %3")
                         .arg(i).arg(count).arg(IdleRig::SettleFrames)));
            QCOMPARE(rig.last(i), finalColor);
        }
        // More fast-device packets confirm that the slow worker dropped mailbox frames.
        QVERIFY(matching[1] > matching[0]);
        QTRY_VERIFY(rig.stablePackets());
        const auto stopped = QList<qsizetype>{rig.count(), rig.count(1)};
        QTest::qWait(4 * RenderDelayMs);
        QCOMPARE((QList<qsizetype>{rig.count(), rig.count(1)}), stopped);
        QVERIFY(rig.idle());
    }

    void idleWake_data()
    {
        QTest::addColumn<QString>("method");
        QTest::addColumn<QJsonObject>("params");
        QTest::addColumn<bool>("spatial");
        QTest::addColumn<QByteArray>("expected");
        // The first automatic slot already lies entirely in the red half.
        const QJsonObject right{{"x", 0.5}, {"y", 0}, {"width", 0.5}, {"height", 1}, {"rotation", 0}};
        QTest::newRow("effect") << QString("effect.set")
            << QJsonObject{{"id", "solid"}, {"parameters", QJsonObject{{"color", "#00ff00"}}}}
            << false << IdleRig::solid(qRgb(0, 255, 0));
        QTest::newRow("color") << QString("color.set") << QJsonObject{{"color", "#0000ff"}}
            << false << IdleRig::solid(qRgb(0, 0, 255));
        QTest::newRow("output") << QString("output.set") << QJsonObject{{"brightness", 0.5}}
            << false << IdleRig::solid(qRgb(128, 0, 0));
        QTest::newRow("layout") << QString("layout.set")
            << QJsonObject{{"id", "virtual:0"}, {"placement", right}}
            << true << IdleRig::solid(qRgb(0, 0, 255));
        QTest::newRow("property") << QString("devices.setProperty")
            << QJsonObject{{"id", "virtual:0"}, {"property", "enabled"}, {"value", false}}
            << false << IdleRig::solid(qRgb(0, 0, 0));
        QTest::newRow("led-count") << QString("devices.setProperty")
            << QJsonObject{{"id", "virtual:0"}, {"property", "ledCount"}, {"value", 6}}
            << false << IdleRig::solid(qRgb(255, 0, 0), 6);
    }

    void idleWake()
    {
        QFETCH(QString, method);
        QFETCH(QJsonObject, params);
        QFETCH(bool, spatial);
        QFETCH(QByteArray, expected);
        IdleRig rig;
        QString error;
        QVERIFY2(rig.start(&error), qPrintable(error));
        QVERIFY(!rig.call("output.set", {{"gamma", 1}}).contains("error"));
        QVERIFY(!rig.call("color.set", {{"color", "#ff0000"}}).contains("error"));
        if (spatial) {
            QVERIFY(!rig.call("effect.set", {{"id", "split"}}).contains("error"));
        }
        QTRY_VERIFY(rig.idle());
        QTRY_VERIFY(rig.stablePackets());
        const auto before = rig.count();
        const auto beforeOther = rig.count(1);
        QVERIFY(rig.last() != expected);
        const auto result = rig.call(method, params);
        QVERIFY2(!result.contains("error"), qPrintable(QJsonDocument(result).toJson()));
        QTRY_VERIFY(rig.count() > before);
        QTRY_COMPARE(rig.last(), expected);
        QTRY_VERIFY(rig.idle());
        QTRY_VERIFY(rig.stablePackets());
        QVERIFY(rig.count() >= before + IdleRig::SettleFrames);
        QVERIFY(rig.count(1) >= beforeOther + IdleRig::SettleFrames);
        QCOMPARE(rig.last(), expected);
        if (spatial) {
            const auto right = rig.last();
            const auto count = rig.count();
            QVERIFY(!rig.call("layout.reset", {{"id", "virtual:0"}}).contains("error"));
            QTRY_VERIFY(rig.count() > count && rig.last() != right);
            QTRY_VERIFY(rig.idle());
            QTRY_VERIFY(rig.stablePackets());
            QVERIFY(rig.count() >= count + IdleRig::SettleFrames);
        }
    }

    void idleThemeWake()
    {
        IdleRig rig;
        QDir().mkpath(rig.root.filePath("theme"));
        write(rig.root.filePath("theme/colors.toml"), "accent = '#ff0000'\n");
        qputenv("OMANEON_THEME_DIR", rig.root.path().toUtf8());
        // Theme is constructed with the daemon, so use a fresh daemon after selecting the fixture root.
        VirtualEnumerator enumerator(1);
        QDir().mkpath(rig.root.filePath("plugins"));
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), rig.root.filePath("plugins/virtual.js")));
        Daemon daemon(rig.root.filePath("theme.sock"), &enumerator, {rig.root.filePath("plugins")});
        daemon.setIdlePolicy(IdleRig::SettleFrames, 60000);
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(rig.root.filePath("theme.sock"));
        QVERIFY(socket.waitForConnected());
        const auto idle = [&] { return request(socket, "status")["result"].toObject()["idle"].toBool(); };
        QTRY_VERIFY(idle());
        QTRY_VERIFY(enumerator.packets("virtual:0").size() >= IdleRig::SettleFrames);
        QCOMPARE(enumerator.packets("virtual:0").last().bytes, IdleRig::solid(qRgb(255, 0, 0)));
        const auto before = enumerator.packets("virtual:0").size();
        write(rig.root.filePath("theme/colors.toml"), "accent = '#00ff00'\n");
        QTRY_VERIFY(enumerator.packets("virtual:0").size() > before);
        QTRY_COMPARE(enumerator.packets("virtual:0").last().bytes, IdleRig::solid(qRgb(0, 255, 0)));
        QTRY_VERIFY(idle());
        QVERIFY(enumerator.packets("virtual:0").size() >= before + IdleRig::SettleFrames);
    }

    void idleRefresh()
    {
        IdleRig rig;
        QString error;
        QVERIFY2(rig.start(&error, 1200), qPrintable(error));
        QTRY_VERIFY(rig.idle());
        QTRY_VERIFY(rig.count() >= IdleRig::SettleFrames);
        QTRY_VERIFY(rig.stablePackets());
        const auto before = rig.count();
        const auto beforeOther = rig.count(1);
        const auto color = rig.last();
        // No control requests between these two quiet windows: only the refresh can wake it.
        QTRY_VERIFY_WITH_TIMEOUT(rig.count() >= before + IdleRig::SettleFrames, 5000);
        QTRY_VERIFY(rig.stablePackets());
        QVERIFY(rig.count(1) >= beforeOther + IdleRig::SettleFrames);
        QCOMPARE(rig.last(), color);
        QVERIFY(rig.idle());
    }

    void idleContinuous_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::newRow("rainbow") << QString("rainbow");
        QTest::newRow("unchanging-animated") << QString("black-rainbow");
        QTest::newRow("frame-source") << QString("frame-source");
    }

    void idleContinuous()
    {
        QFETCH(QString, mode);
        IdleRig rig;
        QString error;
        QVERIFY2(rig.start(&error), qPrintable(error));
        QTRY_VERIFY(rig.idle());
        if (mode == "frame-source") {
            rig.daemon.setFrameSource([](const QJsonObject &device) {
                return QList<QRgb>(device["leds"].toArray().size(), qRgb(1, 2, 3));
            });
        } else {
            const QJsonObject parameters = mode == "black-rainbow" ? QJsonObject{{"brightness", 0}} : QJsonObject{};
            QVERIFY(!rig.call("effect.set", {{"id", "rainbow"}, {"parameters", parameters}}).contains("error"));
        }
        const auto before = rig.count();
        QTRY_VERIFY(rig.count() > before + 3 * IdleRig::SettleFrames);
        QVERIFY(!rig.idle());
        const auto running = rig.count();
        QTest::qWait(350);
        QVERIFY(rig.count() > running);
        QVERIFY(!rig.idle());
        if (mode == "frame-source") {
            rig.daemon.setFrameSource({});
            QTRY_VERIFY(rig.idle());
            QTRY_VERIFY(rig.stablePackets());
        }
    }

    void idleReplug()
    {
        IdleRig rig;
        QString error;
        QVERIFY2(rig.start(&error), qPrintable(error));
        QVERIFY(!rig.call("color.set", {{"color", "#00ff00"}}).contains("error"));
        QTRY_VERIFY(rig.idle());
        QTRY_VERIFY(rig.stablePackets());
        const auto endpoint = rig.enumerator.endpoints().first();
        const auto other = rig.count(1);
        rig.enumerator.removeEndpoint(endpoint.id());
        QTRY_COMPARE(rig.call("devices.list")["result"].toArray().size(), 1);
        QTRY_VERIFY(rig.count(1) >= other + IdleRig::SettleFrames);
        QTRY_VERIFY(rig.idle());
        QTRY_VERIFY(rig.stablePackets());
        rig.enumerator.addEndpoint(endpoint);
        QTRY_COMPARE(rig.call("devices.list")["result"].toArray().size(), 2);
        QTRY_VERIFY(rig.count() >= IdleRig::SettleFrames);
        QTRY_COMPARE(rig.last(), IdleRig::solid(qRgb(0, 255, 0)));
        QTRY_VERIFY(rig.idle());
        QTRY_VERIFY(rig.stablePackets());
    }

    void idleSleep()
    {
        IdleSleep sleep;
        IdleRig rig;
        rig.daemon.setSleepNotifier(&sleep);
        rig.daemon.setResumePolicy(30, {});
        QString error;
        QVERIFY2(rig.start(&error, 1200), qPrintable(error));
        QVERIFY(!rig.call("color.set", {{"color", "#00ff00"}}).contains("error"));
        QTRY_VERIFY(rig.idle());
        QTRY_VERIFY(rig.stablePackets());
        sleep.prepare(true);
        QTRY_VERIFY(!sleep.held);
        const auto before = rig.count();
        const auto beforeOther = rig.count(1);
        int rendered = 0;
        rig.daemon.setFrameSource([&](const QJsonObject &) {
            ++rendered;
            return QList<QRgb>(4, qRgb(255, 0, 0));
        });
        QVERIFY(!rig.call("color.set", {{"color", "#0000ff"}}).contains("error"));
        // Sleep outlasts the refresh deadline, including a wake request during sleep.
        QTest::qWait(1500);
        QCOMPARE(rendered, 0);
        QCOMPARE(rig.count(), before);
        QCOMPARE(rig.count(1), beforeOther);
        rig.daemon.setFrameSource({});
        sleep.prepare(false);
        QCOMPARE(sleep.acquisitions, 2);
        QTRY_VERIFY(rig.count() >= before + IdleRig::SettleFrames);
        QTRY_VERIFY(rig.count(1) >= beforeOther + IdleRig::SettleFrames);
        QTRY_COMPARE(rig.last(), IdleRig::solid(qRgb(0, 0, 255)));
        QTRY_VERIFY(rig.idle());
        QTRY_VERIFY(rig.stablePackets());
    }

    void slowFrames()
    {
        QTemporaryDir runtime("/tmp/ome.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator(1);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        int calls = 0;
        QList<qint64> starts;
        QElapsedTimer elapsed;
        elapsed.start();
        daemon.setFrameSource([&](const QJsonObject &device) {
            starts.append(elapsed.elapsed());
            ++calls;
            QThread::msleep(75);
            return QList<QRgb>(device.value("leds").toArray().size(), qRgb(1, 2, 3));
        });
        QString error;
        QVERIFY(daemon.start(&error));
        QTest::qWait(600);
        QVERIFY(calls >= 3);
        QVERIFY(calls <= 7);
        for (int i = 1; i < starts.size(); ++i) {
            QVERIFY(starts[i] - starts[i - 1] >= 90);
        }
    }
};

int runEffectTests(int argc, char **argv)
{
    EffectTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "effect_tests.moc"
