#include "effectrenderer.h"
#include "layout.h"
#include "sampler.h"
#include "daemon.h"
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

    void solid()
    {
        EffectRenderer renderer;
        QString error;
        QVERIFY2(renderer.initialize(&error), qPrintable(error));
        QCOMPARE(renderer.backend(), QString("software"));
        QCOMPARE(renderer.discover({effects()}).size(), 3);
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
        QVERIFY2(renderer.load("gradient", {{"angle", angle}}, &error), qPrintable(error));
        const auto image = renderer.render(0);
        QVERIFY(near(image.pixel(0, 0), qRgb(255, 0, 0)));
        QVERIFY(near(image.pixel(160, 100), qRgb(127, 0, 128)));
        QVERIFY(near(image.pixel(319, 199), qRgb(0, 0, 255)));
        QVERIFY(renderer.load("gradient", {{"angle", angle}, {"speed", 0.3}}, &error));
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
        QVERIFY(!renderer.load("solid", {{"color", "red"}}, &error));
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
        QVERIFY(elapsed.elapsed() < 3000);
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
                QCOMPARE(p.x, 0);
                QCOMPARE(p.width, 1);
                QCOMPARE(p.y, double(i) / count);
                QCOMPARE(p.height, 1.0 / count);
            }
        }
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
            QCOMPARE(colors[i], image.pixel(int(point.x() * 320), int(point.y() * 200)));
        }
        p = {0, 0, 1, 1, 90};
        device.insert("size", QJsonArray{1, 1});
        QCOMPARE(Sampler::point(device, {{"x", 100}, {"y", 100}}, p), QPointF(0, 1));
    }

    void socketAndPackets()
    {
        QTemporaryDir runtime("/tmp/ome.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        qputenv("OMANEON_EFFECT_PATH", effects().toUtf8());
        VirtualEnumerator enumerator(1);
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(runtime.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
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
        for (auto rgb : Sampler::sample(renderer.render(0), device, {})) {
            expected.append(char(qRed(rgb)));
            expected.append(char(qGreen(rgb)));
            expected.append(char(qBlue(rgb)));
        }
        QTRY_COMPARE(enumerator.packets("virtual:0").last().bytes, expected);
        auto status = request(socket, "status").value("result").toObject();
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
