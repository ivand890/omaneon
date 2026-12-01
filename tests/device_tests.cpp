#include "cli.h"
#include "daemon.h"
#include "daemonclient.h"
#include "devicemanager.h"
#include "virtualenumerator.h"
#include <QFile>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QRegularExpression>
#include <QtTest>

namespace {
QString bundledPlugins()
{
    // Daemon tests must never load the attached motherboard's plugin, even with a virtual enumerator.
    static QTemporaryDir directory;
    static const bool copied = QFile::copy(QFINDTESTDATA("../plugins/virtual.js"),
                                           directory.filePath("virtual.js"))
        && QFile::copy(QFINDTESTDATA("../plugins/nollie8.js"), directory.filePath("nollie8.js"));
    return copied ? directory.path() : QString();
}

bool writePlugin(const QString &directory, const QString &source, const QString &name = "test.js")
{
    QFile file(directory + '/' + name);
    const auto bytes = source.toUtf8();
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QString plugin(const QString &render = "device.write([0xa5].concat(device.colors()), 4);",
               const QString &type = "virtual", const QString &extra = {},
               const QString &initialize = {}, const QString &shutdown = "device.write([0xfe], 1);")
{
    return QString(R"JS(
// Source: original test protocol for Omaneon; no external protocol.
export function Name() { return 'Test strip'; }
export function Type() { return '%1'; }
export function Size() { return [1, 1]; }
export function LedNames() { return ['A']; }
export function LedPositions() { return [[0, 0]]; }
export function Initialize() { %2 }
export function Render() { %3 }
export function Shutdown() { %4 }
%5
)JS").arg(type, initialize, render, shutdown, extra);
}

DeviceEndpoint hidEndpoint(int interface = 2, int product = 0xabcd)
{
    DeviceEndpoint endpoint;
    endpoint.bus = "hid";
    endpoint.vendorId = 0x1234;
    endpoint.productId = product;
    endpoint.interface = interface;
    endpoint.usage = 3;
    endpoint.usagePage = 4;
    endpoint.collection = 5;
    endpoint.path = "fake-endpoint";
    endpoint.serial = "test-serial";
    return endpoint;
}

const QString ids = "export function VendorId() { return 0x1234; }\n"
                    "export function ProductId() { return 0xabcd; }\n";

QJsonObject device(const DeviceManager &manager, const QString &id = "virtual:0")
{
    for (const auto &value : manager.devices()) {
        if (value.toObject().value("id") == id) {
            return value.toObject();
        }
    }
    return {};
}

QJsonObject request(QLocalSocket &socket, const QString &method, const QJsonValue &params = QJsonObject{})
{
    socket.write(QJsonDocument(QJsonObject{{"id", 42}, {"method", method}, {"params", params}})
                 .toJson(QJsonDocument::Compact) + '\n');
    QElapsedTimer timer;
    timer.start();
    while (!socket.canReadLine() && timer.elapsed() < 3000) {
        QTest::qWait(1);
    }
    return QJsonDocument::fromJson(socket.readLine()).object();
}
}

class DeviceTests : public QObject
{
    Q_OBJECT
    QTemporaryDir m_stateDirectory;
private slots:
    void init()
    {
        QVERIFY(!bundledPlugins().isEmpty());
        const auto path = m_stateDirectory.filePath(QUuid::createUuid().toString());
        qputenv("OMANEON_CONFIG_DIR", path.toUtf8());
    }

    void discoveryAndFillPacket()
    {
        VirtualEnumerator enumerator(1);
        DeviceManager manager(&enumerator, {bundledPlugins()});
        manager.start();
        QCOMPARE(manager.devices().size(), 1);
        QTRY_COMPARE(device(manager).value("state").toString(), QString("running"));
        QCOMPARE(device(manager).value("plugin").toString(), QString("virtual.js"));
        QCOMPARE(device(manager).value("leds").toArray().size(), 4);
        manager.setFrame("virtual:0", QList<QRgb>(4, qRgb(0x12, 0x34, 0x56)));
        QTRY_COMPARE(enumerator.packets("virtual:0").size(), 1);
        QCOMPARE(enumerator.packets("virtual:0").first().bytes,
                 QByteArray::fromHex("a5123456123456123456123456"));
    }

    void brokenAndConflictingPlugins()
    {
        QTemporaryDir first;
        QTemporaryDir second;
        QVERIFY(writePlugin(first.path(), "broken syntax!", "bad.js"));
        QVERIFY(writePlugin(first.path(), plugin(), "good.js"));
        QVERIFY(writePlugin(second.path(), plugin(), "conflict.js"));
        VirtualEnumerator enumerator(1);
        DeviceManager manager(&enumerator, {first.path(), second.path()});
        manager.start();
        const auto plugins = manager.plugins();
        QCOMPARE(plugins.size(), 3);
        QCOMPARE(plugins[0].toObject().value("state").toString(), QString("rejected"));
        QVERIFY(!plugins[0].toObject().value("error").toString().isEmpty());
        QCOMPARE(plugins[1].toObject().value("state").toString(), QString("loaded"));
        QCOMPARE(plugins[2].toObject().value("state").toString(), QString("rejected"));
        QVERIFY(plugins[2].toObject().value("error").toString().contains("earlier"));
        QTRY_COMPARE(device(manager).value("state").toString(), QString("running"));
        QCOMPARE(device(manager).value("plugin").toString(), QString("good.js"));
    }

    void endpointMatching_data()
    {
        QTest::addColumn<int>("interface");
        QTest::addColumn<int>("product");
        QTest::addColumn<bool>("accepted");
        QTest::newRow("matched") << 2 << 0xabcd << true;
        QTest::newRow("validate-rejected") << 1 << 0xabcd << false;
        QTest::newRow("pid-rejected") << 2 << 0xabce << false;
    }

    void endpointMatching()
    {
        QFETCH(int, interface);
        QFETCH(int, product);
        QFETCH(bool, accepted);
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), plugin({}, "hid", ids + R"JS(
export function Validate(e) {
    return e.interface === 2 && e.usage === 3 && e.usagePage === 4 && e.collection === 5;
}
)JS")));
        VirtualEnumerator enumerator;
        const auto endpoint = hidEndpoint(interface, product);
        enumerator.addEndpoint(endpoint);
        DeviceManager manager(&enumerator, {dir.path()});
        manager.start();
        if (accepted) {
            QTRY_COMPARE(device(manager, endpoint.id()).value("state").toString(), QString("running"));
            QCOMPARE(endpoint.id(), QString("hid:1234:abcd:test-serial"));
        } else {
            QTRY_VERIFY(manager.devices().isEmpty());
        }
        QVERIFY(enumerator.packets(endpoint.id()).isEmpty());
        auto noSerial = endpoint;
        noSerial.serial.clear();
        QVERIFY(noSerial.id().endsWith(":fake-endpoint"));
    }

    void resumeSettleCanBeCancelled()
    {
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), plugin({}, "hid", ids, "device.write([0xfa], 1);")));
        VirtualEnumerator enumerator;
        const auto endpoint = hidEndpoint();
        enumerator.addEndpoint(endpoint);
        DeviceManager manager(&enumerator, {dir.path()});
        constexpr int settleMs = 160;
        manager.setResumePolicy(settleMs, {});
        QSignalSpy suspended(&manager, &DeviceManager::suspended);
        manager.start();
        QTRY_COMPARE(device(manager, endpoint.id()).value("state").toString(), QString("running"));
        manager.suspend();
        QTRY_COMPARE(suspended.size(), 1);
        const auto before = enumerator.packets(endpoint.id()).size();
        QCOMPARE(before, 2);

        manager.resume();
        // An enumerator notification must not reopen devices during the settle window.
        emit enumerator.changed();
        QCOMPARE(enumerator.packets(endpoint.id()).size(), before);
        QVERIFY(manager.devices().isEmpty());
        manager.suspend();
        QTRY_COMPARE(suspended.size(), 2);
        QTest::qWait(settleMs + 20);
        QCOMPARE(enumerator.packets(endpoint.id()).size(), before);
        QVERIFY(manager.devices().isEmpty());

        manager.resume();
        QTest::qWait(settleMs / 2);
        QVERIFY(manager.devices().isEmpty());
        QCOMPARE(enumerator.packets(endpoint.id()).size(), before);
        QTRY_COMPARE(device(manager, endpoint.id()).value("state").toString(), QString("running"));
        QCOMPARE(enumerator.packets(endpoint.id()).size(), before + 1);
    }

    void latestFrameWins()
    {
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), plugin(
            "device.write([1], 1); device.pause(180); device.write(device.colors(), 3);")));
        VirtualEnumerator enumerator(1);
        DeviceManager manager(&enumerator, {dir.path()});
        manager.start();
        QTRY_COMPARE(device(manager).value("state").toString(), QString("running"));
        manager.setFrame("virtual:0", {qRgb(1, 2, 3)});
        QTRY_COMPARE(enumerator.packets("virtual:0").size(), 1);
        QElapsedTimer timer;
        timer.start();
        for (int i = 0; i < 10000; ++i) {
            manager.setFrame("virtual:0", {qRgb(i % 256, 0, 0)});
        }
        manager.setFrame("virtual:0", {qRgb(0xfe, 7, 8)});
        QVERIFY2(timer.elapsed() < 100, "Submitting frames blocked the main thread");
        QTRY_COMPARE(enumerator.packets("virtual:0").size(), 4);
        QTest::qWait(220);
        const auto packets = enumerator.packets("virtual:0");
        QCOMPARE(packets.size(), 4);
        QCOMPARE(packets[1].bytes, QByteArray::fromHex("010203"));
        QCOMPARE(packets[3].bytes, QByteArray::fromHex("fe0708"));
    }

    void refreshLastDeliveredFrame()
    {
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), plugin("device.write(device.colors(), 3);", "virtual",
                                               "export function RefreshInterval() { return 100; }")));
        VirtualEnumerator enumerator(1);
        DeviceManager manager(&enumerator, {dir.path()});
        manager.start();
        QTRY_COMPARE(device(manager).value("state").toString(), QString("running"));
        QTest::qWait(350);
        QVERIFY(enumerator.packets("virtual:0").isEmpty());
        manager.setFrame("virtual:0", {qRgb(1, 2, 3)});
        QTRY_COMPARE(manager.renderedFrames("virtual:0"), quint64(1));
        QTRY_VERIFY(enumerator.packets("virtual:0").size() >= 4);
        QCOMPARE(manager.renderedFrames("virtual:0"), quint64(1));
        for (const auto &packet : enumerator.packets("virtual:0")) {
            QCOMPARE(packet.bytes, QByteArray::fromHex("010203"));
        }
        manager.setFrame("virtual:0", {qRgb(4, 5, 6)});
        QTRY_COMPARE(manager.renderedFrames("virtual:0"), quint64(2));
        const auto before = enumerator.packets("virtual:0").size();
        QTRY_VERIFY(enumerator.packets("virtual:0").size() >= before + 3);
        const auto packets = enumerator.packets("virtual:0");
        for (qsizetype i = before; i < packets.size(); ++i) {
            QCOMPARE(packets[i].bytes, QByteArray::fromHex("040506"));
        }
        QCOMPARE(manager.renderedFrames("virtual:0"), quint64(2));
        // A rejected mailbox frame must not replace the last delivered colors or disarm refresh.
        manager.setFrame("virtual:0", {qRgb(7, 8, 9), qRgb(10, 11, 12)});
        const auto afterInvalid = enumerator.packets("virtual:0").size();
        QTRY_VERIFY(enumerator.packets("virtual:0").size() >= afterInvalid + 3);
        QCOMPARE(enumerator.packets("virtual:0").last().bytes, QByteArray::fromHex("040506"));
        QCOMPARE(manager.renderedFrames("virtual:0"), quint64(2));
        QCOMPARE(device(manager).value("state").toString(), QString("running"));
    }

    void refreshDoesNotDuplicateMailboxFrames()
    {
        QTemporaryDir dir;
        // The first packet acknowledges entry into a slow Render. Its successor
        // is already in the mailbox when that Render finishes, even past the old deadline.
        QVERIFY(writePlugin(dir.path(), plugin("device.write(device.colors(), 3); device.pause(400);",
                                               "virtual",
                                               "export function RefreshInterval() { return 100; }")));
        VirtualEnumerator enumerator(1);
        DeviceManager manager(&enumerator, {dir.path()});
        manager.start();
        QTRY_COMPARE(device(manager).value("state").toString(), QString("running"));
        for (int i = 1; i <= 3; ++i) {
            manager.setFrame("virtual:0", {qRgb(i, 0, 0)});
            QTRY_VERIFY(enumerator.packets("virtual:0").size() >= i);
        }
        manager.shutdown();
        const auto packets = enumerator.packets("virtual:0");
        QCOMPARE(packets.size(), 4);
        for (int i = 1; i <= 3; ++i) {
            QByteArray expected(3, '\0');
            expected[0] = char(i);
            QCOMPARE(packets[i - 1].bytes, expected);
        }
        QCOMPARE(packets.last().bytes, QByteArray::fromHex("fe"));
    }

    void refreshActiveCadence()
    {
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), plugin("device.write(device.colors(), 3);", "virtual",
                                               "export function RefreshInterval() { return 1000; }")));
        VirtualEnumerator enumerator(1);
        DeviceManager manager(&enumerator, {dir.path()});
        manager.start();
        QTRY_COMPARE(device(manager).value("state").toString(), QString("running"));
        // Span the initial deadline while completing frames far more often than
        // requested. A timer that was not rearmed would insert an extra packet.
        for (int i = 1; i <= 25; ++i) {
            manager.setFrame("virtual:0", {qRgb(i, 0, 0)});
            QTRY_COMPARE(manager.renderedFrames("virtual:0"), quint64(i));
            QTest::qWait(50);
        }
        manager.shutdown();
        const auto packets = enumerator.packets("virtual:0");
        QCOMPARE(packets.size(), 26);
        for (int i = 1; i <= 25; ++i) {
            QByteArray expected(3, '\0');
            expected[0] = char(i);
            QCOMPARE(packets[i - 1].bytes, expected);
        }
        QCOMPARE(packets.last().bytes, QByteArray::fromHex("fe"));
    }

    void refreshSuspendAndShutdown()
    {
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), plugin("device.write(device.colors(), 3);", "virtual",
            "export function RefreshInterval() { return 100; }", {},
            "device.write([0xfe, arguments[0] ? 1 : 0], 2);")));
        VirtualEnumerator enumerator(1);
        DeviceManager manager(&enumerator, {dir.path()});
        QSignalSpy suspended(&manager, &DeviceManager::suspended);
        manager.start();
        QTRY_COMPARE(device(manager).value("state").toString(), QString("running"));
        manager.setFrame("virtual:0", {qRgb(1, 2, 3)});
        QTRY_VERIFY(enumerator.packets("virtual:0").size() >= 3);
        manager.suspend();
        QTRY_COMPARE(suspended.size(), 1);
        QCOMPARE(enumerator.packets("virtual:0").last().bytes, QByteArray::fromHex("fe01"));
        auto stopped = enumerator.packets("virtual:0").size();
        QTest::qWait(350);
        QCOMPARE(enumerator.packets("virtual:0").size(), stopped);
        manager.resume();
        QTRY_COMPARE(device(manager).value("state").toString(), QString("running"));
        QTest::qWait(350);
        QCOMPARE(enumerator.packets("virtual:0").size(), stopped);
        manager.setFrame("virtual:0", {qRgb(4, 5, 6)});
        QTRY_VERIFY(enumerator.packets("virtual:0").size() >= stopped + 3);
        manager.shutdown();
        QCOMPARE(enumerator.packets("virtual:0").last().bytes, QByteArray::fromHex("fe00"));
        stopped = enumerator.packets("virtual:0").size();
        QTest::qWait(350);
        QCOMPARE(enumerator.packets("virtual:0").size(), stopped);
    }

    void refreshFailureStopsWorker()
    {
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), "let calls = 0;\n" + plugin("device.write(device.colors(), 3); "
            "if (++calls === 2) throw new Error('refresh failed');", "virtual",
            "export function RefreshInterval() { return 100; }")));
        VirtualEnumerator enumerator(1);
        DeviceManager manager(&enumerator, {dir.path()});
        manager.start();
        QTRY_COMPARE(device(manager).value("state").toString(), QString("running"));
        manager.setFrame("virtual:0", {qRgb(1, 2, 3)});
        QTRY_COMPARE(device(manager).value("state").toString(), QString("failed"));
        QVERIFY(device(manager).value("error").toString().contains("refresh failed"));
        QTest::qWait(350);
        manager.shutdown();
        QCOMPARE(enumerator.packets("virtual:0").size(), 2);
    }

    void refreshWaitsForMatchingLayout()
    {
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), "let first = true;\n" + plugin("device.write(device.colors(), device.colors().length); "
            "if (first) { first = false; device.setLeds(['A', 'B'], [[0, 0], [0, 0]]); }",
            "virtual", "export function RefreshInterval() { return 100; }")));
        VirtualEnumerator enumerator(1);
        DeviceManager manager(&enumerator, {dir.path()});
        manager.start();
        QTRY_COMPARE(device(manager).value("state").toString(), QString("running"));
        manager.setFrame("virtual:0", {qRgb(1, 2, 3)});
        QTRY_COMPARE(device(manager).value("leds").toArray().size(), 2);
        QTest::qWait(350);
        QCOMPARE(enumerator.packets("virtual:0").size(), 1);
        QCOMPARE(manager.renderedFrames("virtual:0"), quint64(1));
        manager.setFrame("virtual:0", {qRgb(4, 5, 6), qRgb(7, 8, 9)});
        QTRY_VERIFY(enumerator.packets("virtual:0").size() >= 4);
        QCOMPARE(enumerator.packets("virtual:0").last().bytes, QByteArray::fromHex("040506070809"));
        QCOMPARE(manager.renderedFrames("virtual:0"), quint64(2));
        QCOMPARE(device(manager).value("state").toString(), QString("running"));
    }

    void noRefreshWithoutExport()
    {
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), plugin()));
        VirtualEnumerator enumerator(1);
        DeviceManager manager(&enumerator, {dir.path()});
        manager.start();
        QTRY_COMPARE(device(manager).value("state").toString(), QString("running"));
        manager.setFrame("virtual:0", {qRgb(1, 2, 3)});
        QTRY_COMPARE(manager.renderedFrames("virtual:0"), quint64(1));
        QTest::qWait(350);
        QCOMPARE(enumerator.packets("virtual:0").size(), 1);
        QCOMPARE(manager.renderedFrames("virtual:0"), quint64(1));
    }

    void failureIsIsolated()
    {
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), plugin("throw new Error('render failed');")));
        QVERIFY(writePlugin(dir.path(), plugin("device.write(device.colors(), 3);", "hid", ids), "hid.js"));
        VirtualEnumerator enumerator(1);
        const auto endpoint = hidEndpoint();
        enumerator.addEndpoint(endpoint);
        DeviceManager manager(&enumerator, {dir.path()});
        manager.start();
        QTRY_COMPARE(device(manager).value("state").toString(), QString("running"));
        QTRY_COMPARE(device(manager, endpoint.id()).value("state").toString(), QString("running"));
        manager.setFrame("virtual:0", {qRgb(1, 2, 3)});
        manager.setFrame(endpoint.id(), {qRgb(4, 5, 6)});
        QTRY_COMPARE(device(manager).value("state").toString(), QString("failed"));
        QVERIFY(device(manager).value("error").toString().contains("render failed"));
        QTRY_COMPARE(enumerator.packets(endpoint.id()).size(), 1);
        QCOMPARE(device(manager, endpoint.id()).value("state").toString(), QString("running"));
        manager.setFrame(endpoint.id(), {qRgb(7, 8, 9)});
        QTRY_COMPARE(enumerator.packets(endpoint.id()).size(), 2);
        QCOMPARE(enumerator.packets(endpoint.id()).last().bytes, QByteArray::fromHex("070809"));
    }

    void hotplugDuringFrame()
    {
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), plugin("device.write([1], 1); device.pause(180);")));
        VirtualEnumerator enumerator;
        DeviceManager manager(&enumerator, {dir.path()});
        manager.start();
        QVERIFY(manager.devices().isEmpty());
        DeviceEndpoint endpoint;
        endpoint.bus = "virtual";
        endpoint.path = "7";
        enumerator.addEndpoint(endpoint);
        QTRY_COMPARE(device(manager, endpoint.id()).value("state").toString(), QString("running"));
        manager.setFrame(endpoint.id(), {qRgb(1, 2, 3)});
        QTRY_COMPARE(enumerator.packets(endpoint.id()).size(), 1);
        bool replied = false;
        QString code;
        manager.setProperty(endpoint.id(), "unused", 1, [&](const QString &error, const QString &) {
            code = error;
            replied = true;
        });
        QElapsedTimer timer;
        timer.start();
        enumerator.removeEndpoint(endpoint.id());
        QVERIFY(timer.elapsed() < 100);
        QVERIFY(manager.devices().isEmpty());
        manager.setFrame(endpoint.id(), {qRgb(4, 5, 6)});
        QTRY_VERIFY(replied);
        QCOMPARE(code, QString("device_unavailable"));
        QTRY_COMPARE(enumerator.packets(endpoint.id()).size(), 2);
        QCOMPARE(enumerator.packets(endpoint.id()).last().bytes, QByteArray::fromHex("fe"));
        enumerator.addEndpoint(endpoint);
        QTRY_COMPARE(device(manager, endpoint.id()).value("state").toString(), QString("running"));
        QCOMPARE(manager.devices().size(), 1);
        manager.shutdown();
        QCoreApplication::processEvents();
        QVERIFY(manager.devices().isEmpty());
    }

    void shutdownIsBounded_data()
    {
        QTest::addColumn<QString>("phase");
        QTest::newRow("initialize") << QString("initialize");
        QTest::newRow("render") << QString("render");
        QTest::newRow("shutdown") << QString("shutdown");
    }

    void shutdownIsBounded()
    {
        QFETCH(QString, phase);
        QTemporaryDir dir;
        const QString stuck = "device.write([1], 1); while (true) {}";
        QVERIFY(writePlugin(dir.path(), plugin(phase == "render" ? stuck : "",
                                               "virtual", {}, phase == "initialize" ? stuck : "",
                                               phase == "shutdown" ? stuck : "")));
        VirtualEnumerator enumerator(3);
        DeviceManager manager(&enumerator, {dir.path()});
        manager.start();
        if (phase != "initialize") {
            for (int i = 0; i < 3; ++i) {
                const auto id = "virtual:" + QString::number(i);
                QTRY_COMPARE(device(manager, id).value("state").toString(), QString("running"));
                if (phase == "render") {
                    manager.setFrame(id, {qRgb(1, 2, 3)});
                }
            }
        }
        if (phase != "shutdown") {
            for (int i = 0; i < 3; ++i) {
                QTRY_COMPARE(enumerator.packets("virtual:" + QString::number(i)).size(), 1);
            }
        }
        QElapsedTimer timer;
        timer.start();
        manager.shutdown();
        QVERIFY2(timer.elapsed() < 2500, "Worker shutdown exceeded its bound");
        QCoreApplication::processEvents();
        QVERIFY(manager.devices().isEmpty());
    }

    void propertyAndDaemonMethods()
    {
        QTemporaryDir dir;
        VirtualEnumerator enumerator(1);
        Daemon daemon(dir.filePath("daemon.sock"), &enumerator, {bundledPlugins()});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QLocalSocket socket;
        socket.connectToServer(dir.filePath("daemon.sock"));
        QTRY_COMPARE(socket.state(), QLocalSocket::ConnectedState);
        QJsonArray devices;
        QTRY_VERIFY((devices = request(socket, "devices.list").value("result").toArray()).size() == 1
                    && devices.first().toObject().value("state") == "running");
        const auto plugins = request(socket, "plugins.list").value("result").toArray();
        QCOMPARE(plugins.size(), 2);
        QSet<QString> pluginFiles;
        for (const auto &plugin : plugins) {
            QCOMPARE(plugin.toObject().value("state").toString(), QString("loaded"));
            pluginFiles.insert(plugin.toObject().value("path").toString().section('/', -1));
        }
        QCOMPARE(pluginFiles, QSet<QString>({"nollie8.js", "virtual.js"}));
        const auto initial = request(socket, "color.get").value("result").toObject().value("color");
        QVERIFY(QRegularExpression("^#[0-9a-f]{6}$").match(initial.toString()).hasMatch());
        QCOMPARE(request(socket, "color.set", QJsonObject{{"color", "#FF0000"}})
                 .value("result").toObject().value("color").toString(), QString("#ff0000"));
        QCOMPARE(request(socket, "color.get").value("result").toObject().value("color").toString(),
                 QString("#ff0000"));
        const QByteArray red = QByteArray::fromHex("a5ff0000ff0000ff0000ff0000");
        QTRY_VERIFY(!enumerator.packets("virtual:0").isEmpty()
                    && enumerator.packets("virtual:0").last().bytes == red);
        QVERIFY(request(socket, "devices.setProperty", QJsonObject{{"id", "virtual:0"},
                        {"property", "ledCount"}, {"value", 2}}).contains("result"));
        QTRY_COMPARE(request(socket, "devices.get", QJsonObject{{"id", "virtual:0"}}).value("result").toObject()
                     .value("leds").toArray().size(), 2);
        const auto strip = request(socket, "devices.get", QJsonObject{{"id", "virtual:0"}})
                               .value("result").toObject();
        QCOMPARE(strip.value("size").toArray(), QJsonArray({2, 1}));
        QCOMPARE(strip.value("parameters").toArray().first().toObject().value("value").toInt(), 2);
        QCOMPARE(strip.value("leds").toArray()[1].toObject().value("x").toInt(), 1);
        QTRY_COMPARE(enumerator.packets("virtual:0").last().bytes, QByteArray::fromHex("a5ff0000ff0000"));
        const auto status = request(socket, "status").value("result").toObject();
        QCOMPARE(status.value("devices").toInt(), 1);
        QCOMPARE(status.value("fps").toInt(), 30);
        QVERIFY(status.value("measuredFps").isDouble());
        DaemonClient client(dir.filePath("daemon.sock"));
        client.startMonitoring(25);
        QTRY_COMPARE(client.devices().size(), 1);
        QTRY_COMPARE(client.fillColor(), QString("#ff0000"));
        client.setFillColor("bad");
        QTRY_VERIFY(!client.error().isEmpty());
        client.setFillColor("#123456");
        QTRY_COMPARE(client.fillColor(), QString("#123456"));
        QVERIFY(client.error().isEmpty());
    }

    void daemonMethodErrors_data()
    {
        QTest::addColumn<QString>("method");
        QTest::addColumn<QJsonValue>("params");
        QTest::addColumn<QString>("code");
        for (const auto &method : {"ping", "status", "devices.list", "plugins.list", "color.get",
                                   "color.set", "devices.setProperty"}) {
            QTest::newRow(method) << QString(method) << QJsonValue(QJsonArray{}) << QString("invalid_params");
        }
        QTest::newRow("color-missing") << QString("color.set") << QJsonValue(QJsonObject{})
                                       << QString("invalid_params");
        for (const auto &color : {QJsonValue(5), QJsonValue("red"), QJsonValue("#123"),
                                  QJsonValue("#12345678"), QJsonValue("#gg0000")}) {
            QTest::newRow(qPrintable("color-" + color.toVariant().toString()))
                << QString("color.set") << QJsonValue(QJsonObject{{"color", color}})
                << QString("invalid_params");
        }
        const QJsonObject valid{{"id", "virtual:0"}, {"property", "ledCount"}, {"value", 2}};
        for (const auto &key : {"id", "property", "value"}) {
            auto params = valid;
            params.remove(key);
            QTest::newRow(qPrintable(QString("missing-") + key)) << QString("devices.setProperty")
                << QJsonValue(params) << QString("invalid_params");
        }
        for (const auto &value : {QJsonValue(0), QJsonValue(2.5), QJsonValue("2"), QJsonValue(true),
                                  QJsonValue(QJsonValue::Null), QJsonValue(QJsonArray{})}) {
            auto params = valid;
            params.insert("value", value);
            QTest::newRow(qPrintable("value-" + QString::number(value.type()) + value.toVariant().toString()))
                << QString("devices.setProperty") << QJsonValue(params) << QString("invalid_params");
        }
        auto unknownProperty = valid;
        unknownProperty.insert("property", "noSuchProperty");
        QTest::newRow("unknown-property") << QString("devices.setProperty") << QJsonValue(unknownProperty)
                                         << QString("invalid_params");
        auto unknownDevice = valid;
        unknownDevice.insert("id", "unknown");
        QTest::newRow("unknown-device") << QString("devices.setProperty") << QJsonValue(unknownDevice)
                                       << QString("device_not_found");
        auto wrongId = valid;
        wrongId.insert("id", 1);
        QTest::newRow("id-type") << QString("devices.setProperty") << QJsonValue(wrongId)
                                << QString("invalid_params");
        auto wrongName = valid;
        wrongName.insert("property", "");
        QTest::newRow("property-empty") << QString("devices.setProperty") << QJsonValue(wrongName)
                                       << QString("invalid_params");
    }

    void daemonMethodErrors()
    {
        QFETCH(QString, method);
        QFETCH(QJsonValue, params);
        QFETCH(QString, code);
        QTemporaryDir dir;
        VirtualEnumerator enumerator(1);
        Daemon daemon(dir.filePath("daemon.sock"), &enumerator, {bundledPlugins()});
        QString error;
        QVERIFY(daemon.start(&error));
        QLocalSocket socket;
        socket.connectToServer(dir.filePath("daemon.sock"));
        QTRY_COMPARE(socket.state(), QLocalSocket::ConnectedState);
        QTRY_COMPARE(request(socket, "devices.list").value("result").toArray().first().toObject()
                     .value("state").toString(), QString("running"));
        const auto reply = request(socket, method, params);
        QCOMPARE(reply.value("id").toInt(), 42);
        QCOMPARE(reply.value("error").toObject().value("code").toString(), code);
        QVERIFY(!reply.value("error").toObject().value("message").toString().isEmpty());
        QVERIFY(request(socket, "ping").contains("result"));
        QCOMPARE(request(socket, "devices.list").value("result").toArray().first().toObject()
                 .value("state").toString(), QString("running"));
    }

    void retiredWorkerDoesNotAffectHotplug()
    {
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), plugin("throw new Error('failed device');")));
        QVERIFY(writePlugin(dir.path(), plugin("device.write(device.colors(), 3);", "hid", ids), "hid.js"));
        VirtualEnumerator enumerator(1);
        DeviceManager manager(&enumerator, {dir.path()});
        manager.start();
        QTRY_COMPARE(device(manager).value("state").toString(), QString("running"));
        manager.setFrame("virtual:0", {qRgb(1, 2, 3)});
        QTRY_COMPARE(device(manager).value("state").toString(), QString("failed"));
        QTest::qWait(30);
        const auto endpoint = hidEndpoint();
        enumerator.addEndpoint(endpoint);
        QTRY_COMPARE(device(manager, endpoint.id()).value("state").toString(), QString("running"));
        enumerator.removeEndpoint("virtual:0");
        manager.setFrame(endpoint.id(), {qRgb(7, 8, 9)});
        QTRY_COMPARE(enumerator.packets(endpoint.id()).size(), 1);
        QCOMPARE(enumerator.packets(endpoint.id()).first().bytes, QByteArray::fromHex("070809"));
        QCOMPARE(device(manager, endpoint.id()).value("state").toString(), QString("running"));
    }

    void daemonRejectedPluginAndUnavailableDevice()
    {
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), "invalid module", "bad.js"));
        QVERIFY(writePlugin(dir.path(), plugin("throw new Error('failed device');")));
        VirtualEnumerator enumerator(1);
        Daemon daemon(dir.filePath("daemon.sock"), &enumerator, {dir.path()});
        QString error;
        QVERIFY(daemon.start(&error));
        QLocalSocket socket;
        socket.connectToServer(dir.filePath("daemon.sock"));
        QTRY_COMPARE(socket.state(), QLocalSocket::ConnectedState);
        const auto plugins = request(socket, "plugins.list").value("result").toArray();
        QCOMPARE(plugins.size(), 2);
        QCOMPARE(plugins.first().toObject().value("state").toString(), QString("rejected"));
        QVERIFY(!plugins.first().toObject().value("error").toString().isEmpty());
        QTRY_COMPARE(request(socket, "devices.list").value("result").toArray().first().toObject()
                     .value("state").toString(), QString("failed"));
        const auto reply = request(socket, "devices.setProperty", QJsonObject{{"id", "virtual:0"},
                                    {"property", "x"}, {"value", 1}});
        QCOMPARE(reply.value("error").toObject().value("code").toString(), QString("device_unavailable"));
        QCOMPARE(request(socket, "status").value("result").toObject().value("devices").toInt(), 1);
    }

    void disconnectedPropertyReplyIsSafe()
    {
        QTemporaryDir dir;
        QVERIFY(writePlugin(dir.path(), plugin("device.write([1], 1); device.pause(180);")));
        VirtualEnumerator enumerator(1);
        Daemon daemon(dir.filePath("daemon.sock"), &enumerator, {dir.path()});
        QString error;
        QVERIFY(daemon.start(&error));
        QLocalSocket socket;
        socket.connectToServer(dir.filePath("daemon.sock"));
        QTRY_COMPARE(socket.state(), QLocalSocket::ConnectedState);
        QTRY_VERIFY(!enumerator.packets("virtual:0").isEmpty());
        socket.write("{\"id\":1,\"method\":\"devices.setProperty\",\"params\":{"
                     "\"id\":\"virtual:0\",\"property\":\"x\",\"value\":1}}\n");
        socket.flush();
        QCoreApplication::processEvents();
        socket.abort();
        enumerator.removeEndpoint("virtual:0");
        QTest::qWait(220);
        QLocalSocket healthy;
        healthy.connectToServer(dir.filePath("daemon.sock"));
        QTRY_COMPARE(healthy.state(), QLocalSocket::ConnectedState);
        QVERIFY(request(healthy, "ping").contains("result"));
        QVERIFY(request(healthy, "devices.list").value("result").toArray().isEmpty());
    }

    void frameSourceSeam()
    {
        QTemporaryDir dir;
        VirtualEnumerator enumerator(1);
        Daemon daemon(dir.filePath("daemon.sock"), &enumerator, {bundledPlugins()});
        daemon.setFrameSource([](const QJsonObject &device) {
            return QList<QRgb>(device.value("leds").toArray().size(), qRgb(1, 2, 3));
        });
        QString error;
        QVERIFY(daemon.start(&error));
        QLocalSocket socket;
        socket.connectToServer(dir.filePath("daemon.sock"));
        QVERIFY(socket.waitForConnected());
        // The injected source seam is checked independently of LED correction.
        QVERIFY(!request(socket, "output.set", QJsonObject{{"gamma", 1.0}}).contains("error"));
        QTRY_VERIFY(!enumerator.packets("virtual:0").isEmpty());
        QTRY_COMPARE(enumerator.packets("virtual:0").last().bytes,
                 QByteArray::fromHex("a5010203010203010203010203"));
    }

    void cliCommands()
    {
        using C = Cli::Command;
        QCOMPARE(Cli::parse({"devices"}).command, C::Devices);
        QCOMPARE(Cli::parse({"devices", "--json"}).command, C::Devices);
        QVERIFY(Cli::parse({"devices", "--json"}).json);
        QCOMPARE(Cli::parse({"color"}).command, C::Color);
        QVERIFY(Cli::parse({"color", "--json"}).json);
        QCOMPARE(Cli::parse({"color", "#ABCdef", "--json"}).color, QString("#ABCdef"));
        QCOMPARE(Cli::parse({"color", "--json", "#ABCdef"}).command, C::Color);
        for (const auto &args : QList<QStringList>{{"devices", "extra"}, {"devices", "--json", "--json"},
             {"color", "red"}, {"color", "#123"}, {"color", "#12345678"},
             {"color", "#112233", "#445566"}, {"color", "--json", "--json"}}) {
            QCOMPARE(Cli::parse(args).command, C::Error);
            QVERIFY(!Cli::parse(args).error.isEmpty());
        }
    }
};

int runDeviceTests(int argc, char **argv)
{
    DeviceTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "device_tests.moc"
