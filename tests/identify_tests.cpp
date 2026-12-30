#include "cli.h"
#include "daemon.h"
#include "identify.h"
#include "sleepnotifier.h"
#include "virtualenumerator.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>
#include <condition_variable>
#include <mutex>

namespace {
class BlockingVirtualEnumerator final : public DeviceEnumerator
{
public:
    explicit BlockingVirtualEnumerator(VirtualEnumerator *inner, QObject *parent = nullptr)
        : DeviceEnumerator(parent), m_inner(inner)
    {
        connect(m_inner, &DeviceEnumerator::changed, this, &DeviceEnumerator::changed);
    }

    ~BlockingVirtualEnumerator() override { releaseStarting(); }

    QList<DeviceEndpoint> endpoints() const override { return m_inner->endpoints(); }

    std::unique_ptr<Transport> open(const DeviceEndpoint &endpoint, QString *error) override
    {
        if (endpoint.name == "starting") {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait_for(lock, std::chrono::seconds(5), [this] { return m_released; });
        }
        return m_inner->open(endpoint, error);
    }

    void releaseStarting()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_released = true;
        }
        m_cv.notify_all();
    }

private:
    VirtualEnumerator *m_inner;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_released = false;
};

QList<QByteArray> writePackets(const VirtualEnumerator &enumerator, const QString &id)
{
    QList<QByteArray> writes;
    for (const auto &packet : enumerator.packets(id)) {
        if (packet.kind == VirtualTransport::Packet::Write) {
            writes.append(packet.bytes);
        }
    }
    return writes;
}
class FakeSleepNotifier final : public SleepNotifier
{
public:
    using SleepNotifier::SleepNotifier;
    void inhibit() override { ++inhibits; }
    void release() override { ++releases; }
    int inhibits = 0;
    int releases = 0;
};

QByteArray packetFor(const QList<QRgb> &colors)
{
    QByteArray bytes;
    bytes.reserve(1 + colors.size() * 3);
    bytes.append(char(0xa5));
    for (const QRgb rgb : colors) {
        bytes.append(char(qRed(rgb)));
        bytes.append(char(qGreen(rgb)));
        bytes.append(char(qBlue(rgb)));
    }
    return bytes;
}

QByteArray solidPacket(int leds, QRgb rgb)
{
    return packetFor(QList<QRgb>(leds, rgb));
}
}

class IdentifyTests : public QObject
{
    Q_OBJECT
    QTemporaryDir root;
    QString config;
    QByteArray previousConfig, previousTheme;
    VirtualEnumerator devices;
    std::unique_ptr<Daemon> daemon;
    QLocalSocket socket;

    static QByteArray readFile(const QString &path)
    {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
    }

    static void writeFile(const QString &path, const QByteArray &data)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(data), data.size());
    }

    void addVirtual(int index, const QString &name = {})
    {
        DeviceEndpoint endpoint;
        endpoint.bus = "virtual";
        endpoint.path = QString::number(index);
        endpoint.name = name;
        devices.addEndpoint(endpoint);
    }

    void startDaemon(const QStringList &pluginDirs = {}, bool waitRunning = true,
                     DeviceEnumerator *customEnumerator = nullptr)
    {
        const QStringList dirs = pluginDirs.isEmpty() ? QStringList{root.filePath("plugins")} : pluginDirs;
        daemon = std::make_unique<Daemon>(root.filePath("omaneon/daemon.sock"),
                                          customEnumerator ? customEnumerator : static_cast<DeviceEnumerator *>(&devices),
                                          dirs);
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        socket.connectToServer(root.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());
        if (waitRunning) {
            QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"].toInt(),
                         devices.endpoints().size());
        }
    }

    void stopDaemon()
    {
        socket.abort();
        daemon.reset();
    }

    QJsonObject rawCall(QLocalSocket &sock, const QString &method, const QJsonObject &params = {})
    {
        sock.write(QJsonDocument(QJsonObject{{"id", 1}, {"method", method}, {"params", params}})
                   .toJson(QJsonDocument::Compact) + '\n');
        QElapsedTimer timer;
        timer.start();
        while (!sock.canReadLine() && timer.elapsed() < 3000) {
            QTest::qWait(1);
        }
        return QJsonDocument::fromJson(sock.readLine()).object();
    }

    QJsonObject call(const QString &method, const QJsonObject &params = {}, const QString &expectedCode = {})
    {
        const auto reply = rawCall(socket, method, params);
        const auto actualCode = reply["error"].toObject()["code"].toString();
        if (reply.isEmpty() || actualCode != expectedCode) {
            QTest::qFail(qPrintable(method + " expected='" + expectedCode + "' got="
                                    + QJsonDocument(reply).toJson(QJsonDocument::Compact)),
                         __FILE__, __LINE__);
        }
        return reply["result"].toObject();
    }

    QJsonArray callArray(const QString &method, const QJsonObject &params = {})
    {
        const auto reply = rawCall(socket, method, params);
        if (reply.isEmpty() || reply.contains("error")) {
            QTest::qFail(qPrintable(method + " failed: "
                                    + QJsonDocument(reply).toJson(QJsonDocument::Compact)),
                         __FILE__, __LINE__);
        }
        return reply["result"].toArray();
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
        stopDaemon();
        for (const auto &endpoint : devices.endpoints()) {
            devices.removeEndpoint(endpoint.id());
        }
        qputenv("OMANEON_CONFIG_DIR", previousConfig);
        qputenv("OMANEON_THEME_DIR", previousTheme);
    }

    void defaultsAndCadence()
    {
        // Real default values: 5 s total, 500 ms half-period (1 Hz, well below 3 Hz), half white.
        QCOMPARE(Identify::DefaultDurationMs, 5000);
        QCOMPARE(Identify::DefaultPhaseMs, 500);
        QCOMPARE(Identify::OnColor, qRgb(128, 128, 128));
        QCOMPARE(Identify::OffColor, qRgb(0, 0, 0));

        addVirtual(0);
        startDaemon();
        QCOMPARE(daemon->m_identify.durationMs(), 5000);
        QCOMPARE(daemon->m_identify.phaseMs(), 500);
        stopDaemon();

        const QJsonObject dev0{{"id", "virtual:0"}, {"state", "running"}};
        const QJsonObject dev1{{"id", "virtual:1"}, {"state", "running"}};
        const auto sample = [](Identify &id, const QString &devId, const QJsonObject &dev, qint64 t) {
            QList<QRgb> colors(2, qRgb(10, 20, 30));
            id.apply(devId, dev, colors, t);
            return colors.first();
        };

        // Normal 5 s blink alternates 500 ms on / 500 ms off and expires at 5000 ms.
        Identify blink;
        QVERIFY(!blink.active());
        blink.start(1000, {{"virtual:0", {}}});
        QVERIFY(blink.active());
        QCOMPARE(sample(blink, "virtual:0", dev0, 1000), Identify::OnColor);
        QCOMPARE(sample(blink, "virtual:0", dev0, 1499), Identify::OnColor);
        QCOMPARE(sample(blink, "virtual:0", dev0, 1500), Identify::OffColor);
        QCOMPARE(sample(blink, "virtual:0", dev0, 1999), Identify::OffColor);
        QCOMPARE(sample(blink, "virtual:0", dev0, 2000), Identify::OnColor);
        QCOMPARE(sample(blink, "virtual:0", dev0, 5999), Identify::OffColor);
        QVERIFY(!blink.advance(5999));
        QVERIFY(blink.advance(6000));
        QVERIFY(!blink.active());
        QCOMPARE(sample(blink, "virtual:0", dev0, 6000), qRgb(10, 20, 30));

        // Replacing during the OFF half-period keeps the phase clock (does not snap to ON).
        Identify replaceOff;
        replaceOff.start(0, {{"virtual:0", {}}});
        QCOMPARE(sample(replaceOff, "virtual:0", dev0, 0), Identify::OnColor);
        QCOMPARE(sample(replaceOff, "virtual:0", dev0, 600), Identify::OffColor);
        replaceOff.start(600, {{"virtual:0", {}}});
        QCOMPARE(sample(replaceOff, "virtual:0", dev0, 600), Identify::OffColor);
        QCOMPARE(sample(replaceOff, "virtual:0", dev0, 999), Identify::OffColor);
        QCOMPARE(sample(replaceOff, "virtual:0", dev0, 1000), Identify::OnColor);
        QVERIFY(!replaceOff.advance(5599));
        QVERIFY(replaceOff.advance(5600));

        // Rapid stop/start every 100 ms must never light more than once per 1000 ms (1 Hz).
        Identify rapidStopStart;
        int onEdges = 0;
        bool wasOn = false;
        for (qint64 t = 0; t < 3000; t += 100) {
            if ((t / 100) % 2 == 0) {
                rapidStopStart.start(t, {{"virtual:0", {}}});
            } else {
                rapidStopStart.stop(t);
            }
            const bool isOn = sample(rapidStopStart, "virtual:0", dev0, t) == Identify::OnColor;
            if (isOn && !wasOn) {
                ++onEdges;
            }
            wasOn = isOn;
        }
        QVERIFY2(onEdges <= 3, qPrintable(QString("Too many ON edges in 3 s: %1").arg(onEdges)));

        // Rapid alternating replacements dev0 <-> dev1 every 100 ms never flash dev0 > 1 Hz.
        Identify alternating;
        int dev0OnEdges = 0;
        bool dev0WasOn = false;
        for (qint64 t = 0; t < 3000; t += 100) {
            const QString target = ((t / 100) % 2 == 0) ? "virtual:0" : "virtual:1";
            alternating.start(t, {{target, {}}});
            const bool isOn = sample(alternating, "virtual:0", dev0, t) == Identify::OnColor;
            if (isOn && !dev0WasOn) {
                ++dev0OnEdges;
            }
            dev0WasOn = isOn;
        }
        QVERIFY2(dev0OnEdges <= 3, qPrintable(QString("Too many dev0 ON edges in 3 s: %1").arg(dev0OnEdges)));
        Q_UNUSED(dev1);
    }

    void deviceZoneAndMultiTargets()
    {
        addVirtual(0);
        addVirtual(1);
        addVirtual(2);
        startDaemon();
        daemon->setIdentifyPolicy(2000, 120);
        call("output.set", {{"gamma", 1.0}});
        call("color.set", {{"color", "#ff0000"}});
        const QByteArray red4 = solidPacket(4, qRgb(255, 0, 0));
        const QByteArray white4 = solidPacket(4, Identify::OnColor);
        const QByteArray off4 = solidPacket(4, Identify::OffColor);
        QTRY_VERIFY(!devices.packets("virtual:0").isEmpty() && devices.packets("virtual:0").last().bytes == red4);
        QTRY_VERIFY(!devices.packets("virtual:1").isEmpty() && devices.packets("virtual:1").last().bytes == red4);
        QTRY_VERIFY(!devices.packets("virtual:2").isEmpty() && devices.packets("virtual:2").last().bytes == red4);

        // 1. Whole device blinks; other devices keep exact effect colors.
        const auto p1Before = devices.packets("virtual:1").size();
        const auto p2Before = devices.packets("virtual:2").size();
        const auto startWhole = call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
        QCOMPARE(startWhole["active"].toBool(), true);
        QCOMPARE(startWhole["targets"].toArray(), (QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
        QCOMPARE(startWhole["skipped"].toArray(), QJsonArray{});
        QCOMPARE(call("status")["identify"].toObject(), (QJsonObject{
            {"active", true}, {"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}
        }));
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, white4);
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, off4);
        for (qsizetype i = p1Before; i < devices.packets("virtual:1").size(); ++i) {
            QCOMPARE(devices.packets("virtual:1")[i].bytes, red4);
        }
        for (qsizetype i = p2Before; i < devices.packets("virtual:2").size(); ++i) {
            QCOMPARE(devices.packets("virtual:2")[i].bytes, red4);
        }
        call("identify.stop");
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, red4);

        // 2. Single zone on an UNSPLIT device blinks only its LEDs; other zone keeps effect.
        QCOMPARE(call("layout.zones", {{"id", "virtual:0"}})["virtual:0"].toObject()["split"].toBool(), false);
        const QByteArray leftWhite = packetFor({Identify::OnColor, Identify::OnColor, qRgb(255, 0, 0), qRgb(255, 0, 0)});
        const QByteArray leftOff = packetFor({Identify::OffColor, Identify::OffColor, qRgb(255, 0, 0), qRgb(255, 0, 0)});
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", "left"}}}}});
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, leftWhite);
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, leftOff);
        QCOMPARE(devices.packets("virtual:1").last().bytes, red4);
        call("identify.stop");
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, red4);

        // 3. Split device zone target + multi-target group selection (zone + whole device).
        call("layout.split", {{"id", "virtual:0"}});
        QCOMPARE(call("layout.zones", {{"id", "virtual:0"}})["virtual:0"].toObject()["split"].toBool(), true);
        const QByteArray rightWhite = packetFor({qRgb(255, 0, 0), qRgb(255, 0, 0), Identify::OnColor, Identify::OnColor});
        const QByteArray rightOff = packetFor({qRgb(255, 0, 0), qRgb(255, 0, 0), Identify::OffColor, Identify::OffColor});
        const auto p2GroupBefore = devices.packets("virtual:2").size();
        const QJsonArray groupTargets{
            QJsonObject{{"id", "virtual:0"}, {"zone", "right"}},
            QJsonObject{{"id", "virtual:1"}}
        };
        const auto startGroup = call("identify.start", {{"targets", groupTargets}});
        QCOMPARE(startGroup["targets"].toArray(), groupTargets);
        QTRY_VERIFY(devices.packets("virtual:0").last().bytes == rightWhite
                    && devices.packets("virtual:1").last().bytes == white4);
        QTRY_VERIFY(devices.packets("virtual:0").last().bytes == rightOff
                    && devices.packets("virtual:1").last().bytes == off4);
        for (qsizetype i = p2GroupBefore; i < devices.packets("virtual:2").size(); ++i) {
            QCOMPARE(devices.packets("virtual:2")[i].bytes, red4);
        }

        // 4. Two distinct zones of the same controller are allowed and blink both zones.
        const QJsonArray bothZones{
            QJsonObject{{"id", "virtual:0"}, {"zone", "left"}},
            QJsonObject{{"id", "virtual:0"}, {"zone", "right"}}
        };
        call("identify.start", {{"targets", bothZones}});
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, white4);
        QTRY_COMPARE(devices.packets("virtual:1").last().bytes, red4);
        call("identify.stop");
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, red4);
    }

    void idleExpiryStopAndCanvas()
    {
        addVirtual(0);
        startDaemon();
        daemon->setIdlePolicy(3, 60000);
        daemon->setIdentifyPolicy(360, 120);
        call("output.set", {{"gamma", 1.0}});
        call("color.set", {{"color", "#2266aa"}});
        const QByteArray effectPacket = solidPacket(4, qRgb(0x22, 0x66, 0xaa));
        const QByteArray whitePacket = solidPacket(4, Identify::OnColor);
        const QByteArray offPacket = solidPacket(4, Identify::OffColor);

        // Wait for daemon to go idle on the static effect.
        QTRY_VERIFY(call("status")["idle"].toBool());
        QCOMPARE(devices.packets("virtual:0").last().bytes, effectPacket);
        const auto canvasBefore = call("canvas.get")["data"].toString();
        QVERIFY(!canvasBefore.isEmpty());

        // Stopping when nothing is blinking succeeds quietly and keeps daemon idle.
        const auto noopStop = call("identify.stop");
        QCOMPARE(noopStop["active"].toBool(), false);
        QCOMPARE(noopStop["targets"].toArray(), QJsonArray{});
        QVERIFY(call("status")["idle"].toBool());

        // Start blink from an independent client socket and disconnect it right away:
        // daemon owns the timer, renders ON & OFF phases, updates m_lastFrames, keeps canvas unchanged,
        // restores effect colors on expiry, and returns to idle.
        {
            QLocalSocket ephemeral;
            ephemeral.connectToServer(root.filePath("omaneon/daemon.sock"));
            QVERIFY(ephemeral.waitForConnected());
            const auto reply = rawCall(ephemeral, "identify.start",
                {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
            QVERIFY(!reply.contains("error"));
            ephemeral.disconnectFromServer();
        }

        QTRY_VERIFY(!call("status")["idle"].toBool());
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, whitePacket);
        // m_lastFrames must hold the real delivered blink color, not the un-overlaid effect color.
        QCOMPARE(daemon->m_lastFrames.value("virtual:0"), QList<QRgb>(4, Identify::OnColor));
        // Preview canvas image must never change during blink.
        QCOMPARE(call("canvas.get")["data"].toString(), canvasBefore);

        // Observe the OFF phase while still active.
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, offPacket);
        QCOMPARE(call("canvas.get")["data"].toString(), canvasBefore);

        // Expiry ends blink automatically, delivers effect colors, and returns daemon to idle.
        QTRY_VERIFY_WITH_TIMEOUT(!call("status")["identify"].toObject()["active"].toBool(), 2000);
        QTRY_VERIFY_WITH_TIMEOUT(call("status")["idle"].toBool(), 2000);
        QCOMPARE(devices.packets("virtual:0").last().bytes, effectPacket);
        QCOMPARE(daemon->m_lastFrames.value("virtual:0"), QList<QRgb>(4, qRgb(0x22, 0x66, 0xaa)));
        QCOMPARE(call("canvas.get")["data"].toString(), canvasBefore);

        // Explicit early stop from idle wakes, blinks, then stops cleanly and returns to idle.
        daemon->setIdentifyPolicy(5000, 120);
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, whitePacket);
        const auto stopped = call("identify.stop");
        QCOMPARE(stopped["active"].toBool(), false);
        QCOMPARE(stopped["targets"].toArray(), QJsonArray{});
        QCOMPARE(call("status")["identify"].toObject()["active"].toBool(), false);
        QTRY_VERIFY_WITH_TIMEOUT(call("status")["idle"].toBool(), 2000);
        QCOMPARE(devices.packets("virtual:0").last().bytes, effectPacket);
    }

    void brightnessZeroAndNoSideEffects()
    {
        addVirtual(0);
        addVirtual(1);
        startDaemon();
        daemon->setIdentifyPolicy(300, 100);
        call("color.set", {{"color", "#00ff88"}});
        call("output.set", {{"brightness", 0.0}});
        call("profile.save", {{"name", "Baseline"}});
        // Flush debounced writes so we can assert state.json & layout.json do not change.
        daemon->m_settings.flush();
        daemon->m_layoutSettings.flush();

        const QByteArray black4 = solidPacket(4, qRgb(0, 0, 0));
        const QByteArray white4 = solidPacket(4, Identify::OnColor);
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, black4);
        QTRY_COMPARE(devices.packets("virtual:1").last().bytes, black4);

        const auto outputBefore = call("output.get");
        const auto layoutBefore = call("layout.get", {{"includeZones", true}, {"includeGroups", true},
                                                      {"includeOrder", true}, {"includeHidden", true}});
        const auto profilesBefore = call("profile.list");
        const auto stateFileBefore = readFile(config + "/state.json");
        const auto layoutFileBefore = readFile(config + "/layout.json");
        QCOMPARE(call("status")["unsavedChanges"].toBool(), false);

        // Global brightness 0: virtual:0 still blinks half-intensity white, virtual:1 stays black.
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, white4);
        QCOMPARE(devices.packets("virtual:1").last().bytes, black4);
        QCOMPARE(call("status")["unsavedChanges"].toBool(), false);
        QTRY_VERIFY_WITH_TIMEOUT(!call("status")["identify"].toObject()["active"].toBool(), 2000);
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, black4);

        daemon->m_settings.flush();
        daemon->m_layoutSettings.flush();
        QCOMPARE(call("output.get"), outputBefore);
        QCOMPARE(call("layout.get", {{"includeZones", true}, {"includeGroups", true},
                                     {"includeOrder", true}, {"includeHidden", true}}), layoutBefore);
        QCOMPARE(call("profile.list"), profilesBefore);
        QCOMPARE(call("status")["unsavedChanges"].toBool(), false);
        QCOMPARE(readFile(config + "/state.json"), stateFileBefore);
        QCOMPARE(readFile(config + "/layout.json"), layoutFileBefore);

        // Per-device brightness 0 override also stays visible during blink.
        call("output.set", {{"brightness", 1.0}, {"gamma", 1.0}});
        call("output.set", {{"device", "virtual:0"}, {"brightness", 0.0}});
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, black4);
        QTRY_COMPARE(devices.packets("virtual:1").last().bytes, solidPacket(4, qRgb(0, 255, 136)));
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, white4);
        QCOMPARE(devices.packets("virtual:1").last().bytes, solidPacket(4, qRgb(0, 255, 136)));
        call("identify.stop");
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, black4);
    }

    void validationAndUnavailableDevices()
    {
        QTemporaryDir plugins;
        QVERIFY(plugins.isValid());
        // One virtual plugin reads an optional 1-byte role from its transport in Initialize():
        // none -> running, 1 -> absent, 2 -> failed; BlockingVirtualEnumerator holds "starting" in open().
        writeFile(plugins.filePath("matrix.js"), R"JS(
// Source: test plugin for Omaneon identify tests.
let isAbsent = false;
export function Name() { return "Test Matrix"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [4, 1]; }
export function LedNames() { return ["LED 1", "LED 2", "LED 3", "LED 4"]; }
export function LedPositions() { return [[0,0],[1,0],[2,0],[3,0]]; }
export function Zones() {
    return [
        {id: "left", name: "Left", size: [2, 1], leds: [0, 1], positions: [[0,0],[1,0]]},
        {id: "right", name: "Right", size: [2, 1], leds: [2, 3], positions: [[0,0],[1,0]]}
    ];
}
export function Initialize() {
    const reply = device.read(1, 0);
    if (reply && reply.length > 0 && reply[0] === 1) {
        isAbsent = true;
        device.setAbsent(true);
    } else if (reply && reply.length > 0 && reply[0] === 2) {
        throw new Error("Simulated init failure");
    }
}
export function Render() {
    if (isAbsent) {
        device.setAbsent(true);
        return;
    }
    const rgb = device.colors();
    device.write([0xa5].concat(rgb), 1 + rgb.length);
}
export function Shutdown() {}
)JS");

        BlockingVirtualEnumerator blocking(&devices);
        addVirtual(0, "running");
        addVirtual(1, "absent");
        addVirtual(2, "failed");
        addVirtual(3, "starting");
        QVERIFY(devices.queueReadReply("virtual:1", QByteArray(1, char(1))));
        QVERIFY(devices.queueReadReply("virtual:2", QByteArray(1, char(2))));
        startDaemon({plugins.path()}, false, &blocking);

        QTRY_VERIFY(([&] {
            const auto states = call("status")["deviceStates"].toObject();
            return states["running"].toInt() == 1
                && states["absent"].toInt() == 1
                && states["failed"].toInt() == 1
                && states["starting"].toInt() == 1;
        })());

        daemon->setIdentifyPolicy(5000, 120);

        // Start a valid blink so we can prove failing calls never disturb it.
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
        const auto activeBefore = call("status")["identify"].toObject();
        QCOMPARE(activeBefore["active"].toBool(), true);

        // Structural validation and duplicate rejections.
        QJsonArray oversized;
        for (int i = 0; i < Layout::MaxMembers + 1; ++i) {
            oversized.append(QJsonObject{{"id", QString("virtual:%1").arg(i)}});
        }
        const QList<QJsonObject> badParams{
            {},
            {{"targets", "virtual:0"}},
            {{"targets", QJsonObject{}}},
            {{"targets", QJsonArray{}}},
            {{"targets", oversized}},
            {{"targets", QJsonArray{42}}},
            {{"targets", QJsonArray{QJsonObject{}}}},
            {{"targets", QJsonArray{QJsonObject{{"id", ""}}}}},
            {{"targets", QJsonArray{QJsonObject{{"id", 1}}}}},
            {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", ""}}}}},
            {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", 2}}}}},
            {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}, {"extra", true}}}}},
            {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}, QJsonObject{{"id", "virtual:0"}}}}},
            {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", "left"}},
                                    QJsonObject{{"id", "virtual:0"}, {"zone", "left"}}}}},
            {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}},
                                    QJsonObject{{"id", "virtual:0"}, {"zone", "left"}}}}},
            {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", "left"}},
                                    QJsonObject{{"id", "virtual:0"}}}}},
            // Unknown zone (alone and mixed with valid device).
            {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", "nope"}}}}},
            {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}},
                                    QJsonObject{{"id", "virtual:1"}, {"zone", "nope"}}}}},
        };
        for (const auto &params : badParams) {
            call("identify.start", params, "invalid_params");
            QCOMPARE(call("status")["identify"].toObject(), activeBefore);
        }

        // Unknown devices (alone and mixed with valid running device) -> device_not_found.
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:99"}}}}}, "device_not_found");
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}},
                                                       QJsonObject{{"id", "virtual:99"}}}}}, "device_not_found");
        QCOMPARE(call("status")["identify"].toObject(), activeBefore);

        // Unavailable single devices and unavailable-only lists -> device_unavailable.
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:1"}}}}}, "device_unavailable");
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:2"}}}}}, "device_unavailable");
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:3"}}}}}, "device_unavailable");
        call("identify.start", {{"targets", QJsonArray{
            QJsonObject{{"id", "virtual:1"}},
            QJsonObject{{"id", "virtual:2"}},
            QJsonObject{{"id", "virtual:3"}}
        }}}, "device_unavailable");
        QCOMPARE(call("status")["identify"].toObject(), activeBefore);

        // Mixed list with unavailable devices and at least one running device skips unavailable ones.
        const auto mixed = call("identify.start", {{"targets", QJsonArray{
            QJsonObject{{"id", "virtual:1"}, {"zone", "left"}},
            QJsonObject{{"id", "virtual:2"}},
            QJsonObject{{"id", "virtual:3"}},
            QJsonObject{{"id", "virtual:0"}, {"zone", "right"}}
        }}});
        QCOMPARE(mixed["active"].toBool(), true);
        QCOMPARE(mixed["targets"].toArray(), (QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", "right"}}}));
        QCOMPARE(mixed["skipped"].toArray(), (QJsonArray{
            QJsonObject{{"id", "virtual:1"}, {"zone", "left"}, {"state", "absent"}},
            QJsonObject{{"id", "virtual:2"}, {"state", "failed"}},
            QJsonObject{{"id", "virtual:3"}, {"state", "starting"}}
        }));
        QCOMPARE(call("status")["identify"].toObject(), (QJsonObject{
            {"active", true}, {"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", "right"}}}}
        }));

        // Unblock virtual:3 before teardown so shutdown is immediate (and blocking outlives daemon).
        blocking.releaseStarting();
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["starting"].toInt(), 0);
        stopDaemon();

        // Targeting a zone on a device that declares no zones fails with invalid_params.
        for (const auto &ep : devices.endpoints()) {
            devices.removeEndpoint(ep.id());
        }
        QTemporaryDir unzonedPlugins;
        QVERIFY(unzonedPlugins.isValid());
        writeFile(unzonedPlugins.filePath("unzoned.js"), R"JS(
// Source: test plugin for Omaneon identify tests.
export function Name() { return "Unzoned Strip"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [2, 1]; }
export function LedNames() { return ["LED 1", "LED 2"]; }
export function LedPositions() { return [[0,0],[1,0]]; }
export function Initialize() {}
export function Render() {
    const rgb = device.colors();
    device.write([0xa5].concat(rgb), 1 + rgb.length);
}
export function Shutdown() {}
)JS");
        addVirtual(0);
        startDaemon({unzonedPlugins.path()});
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", "left"}}}}},
             "invalid_params");
    }

    void replacementAndRapidRequests()
    {
        addVirtual(0);
        addVirtual(1);
        startDaemon();
        daemon->setIdentifyPolicy(400, 120);
        call("output.set", {{"gamma", 1.0}});
        call("color.set", {{"color", "#ff0000"}});
        const QByteArray red4 = solidPacket(4, qRgb(255, 0, 0));
        const QByteArray white4 = solidPacket(4, Identify::OnColor);
        const QByteArray off4 = solidPacket(4, Identify::OffColor);
        QTRY_VERIFY(!devices.packets("virtual:0").isEmpty() && devices.packets("virtual:0").last().bytes == red4);
        QTRY_VERIFY(!devices.packets("virtual:1").isEmpty() && devices.packets("virtual:1").last().bytes == red4);

        // Replacing virtual:0 with virtual:1 returns virtual:0 to effect immediately and blinks virtual:1.
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, white4);
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:1"}}}}});
        QCOMPARE(call("status")["identify"].toObject()["targets"].toArray(),
                 (QJsonArray{QJsonObject{{"id", "virtual:1"}}}));
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, red4);
        QTRY_VERIFY(devices.packets("virtual:1").last().bytes == white4
                    || devices.packets("virtual:1").last().bytes == off4);

        call("identify.stop");
        QTRY_COMPARE(devices.packets("virtual:1").last().bytes, red4);

        // Repeated rapid requests on virtual:0 keep the 1/(2*phaseMs) cadence and extend duration.
        daemon->setIdentifyPolicy(500, 150);
        QTest::qWait(320); // Clear previous cycle cooldown before measuring.
        const auto startPacketIdx = devices.packets("virtual:0").size();
        QElapsedTimer window;
        window.start();
        for (int i = 0; i < 6; ++i) {
            call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
            QTest::qWait(35);
        }
        // After ~210 ms of rapid replacements, we should still be actively blinking (~500 ms from last call).
        QCOMPARE(call("status")["identify"].toObject()["active"].toBool(), true);
        // Count OFF->ON transitions during the ~210 ms burst (period is 300 ms -> at most 1 ON cycle).
        const auto packets = devices.packets("virtual:0");
        int onCycles = 0;
        bool wasWhite = false;
        for (qsizetype i = startPacketIdx; i < packets.size(); ++i) {
            const bool isWhite = packets[i].bytes == white4;
            if (isWhite && !wasWhite) {
                ++onCycles;
            }
            wasWhite = isWhite;
        }
        QVERIFY2(onCycles >= 1 && onCycles <= 2,
                 qPrintable(QString("Unexpected ON cycle count during rapid replace: %1").arg(onCycles)));
        QTRY_VERIFY_WITH_TIMEOUT(!call("status")["identify"].toObject()["active"].toBool(), 2000);
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, red4);
    }

    void disconnectFailAbsentAndReturn()
    {
        QTemporaryDir plugins;
        QVERIFY(plugins.isValid());
        // Controllable virtual plugin: mode property can be "normal", "absent", or "fail".
        writeFile(plugins.filePath("controllable.js"), R"JS(
// Source: test plugin for Omaneon identify tests.
export function Name() { return "Controllable Strip"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [4, 1]; }
export function LedNames() { return ["LED 1", "LED 2", "LED 3", "LED 4"]; }
export function LedPositions() { return [[0,0],[1,0],[2,0],[3,0]]; }
export function RefreshInterval() { return 100; }
export function ControllableParameters() {
    return [{property: "mode", label: "Mode", type: "combobox",
             values: ["normal", "absent", "fail"], default: "normal"}];
}
export function Initialize() {}
export function Render() {
    const reply = device.read(1, 0);
    if (reply && reply.length > 0 && reply[0] === 1) {
        device.setAbsent(true);
        return;
    }
    if (reply && reply.length > 0 && reply[0] === 2) {
        device.setAbsent(false);
    }
    if (mode === "absent") {
        device.setAbsent(true);
        return;
    }
    if (mode === "fail") {
        throw new Error("Simulated render failure");
    }
    const rgb = device.colors();
    device.write([0xa5].concat(rgb), 1 + rgb.length);
}
export function Shutdown() {}
)JS");

        addVirtual(0);
        addVirtual(1);
        startDaemon({plugins.path()});
        daemon->setIdentifyPolicy(3000, 100);
        call("output.set", {{"gamma", 1.0}});
        call("color.set", {{"color", "#0000ff"}});
        const QByteArray blue4 = solidPacket(4, qRgb(0, 0, 255));
        const QByteArray white4 = solidPacket(4, Identify::OnColor);
        const QByteArray off4 = solidPacket(4, Identify::OffColor);
        const auto writes = [this](const QString &id) { return writePackets(devices, id); };
        QTRY_VERIFY(!writes("virtual:0").isEmpty() && writes("virtual:0").last() == blue4);
        QTRY_VERIFY(!writes("virtual:1").isEmpty() && writes("virtual:1").last() == blue4);

        // 1. Single target disconnects: blink ends immediately, virtual:1 is NOT blinked,
        // and replugging virtual:0 inside the original duration does NOT resume blinking.
        const auto p1Before = writes("virtual:1").size();
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
        QTRY_COMPARE(writes("virtual:0").last(), white4);
        devices.removeEndpoint("virtual:0");
        QTRY_COMPARE(call("status")["identify"].toObject()["active"].toBool(), false);
        QCOMPARE(call("status")["identify"].toObject()["targets"].toArray(), QJsonArray{});
        const auto w1After = writes("virtual:1");
        for (qsizetype i = p1Before; i < w1After.size(); ++i) {
            QCOMPARE(w1After[i], blue4);
        }
        addVirtual(0);
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"].toInt(), 2);
        QTRY_VERIFY(!writes("virtual:0").isEmpty() && writes("virtual:0").last() == blue4);
        QTest::qWait(250);
        QCOMPARE(call("status")["identify"].toObject()["active"].toBool(), false);
        QCOMPARE(writes("virtual:0").last(), blue4);

        // 2. Multi-target: disconnect virtual:0 while virtual:1 keeps blinking;
        // replugging virtual:0 inside the remaining duration does NOT resume blinking on virtual:0.
        call("identify.start", {{"targets", QJsonArray{
            QJsonObject{{"id", "virtual:0"}},
            QJsonObject{{"id", "virtual:1"}}
        }}});
        QTRY_VERIFY(writes("virtual:0").last() == white4 && writes("virtual:1").last() == white4);
        devices.removeEndpoint("virtual:0");
        QTRY_COMPARE(call("status")["identify"].toObject()["targets"].toArray(),
                     (QJsonArray{QJsonObject{{"id", "virtual:1"}}}));
        addVirtual(0);
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"].toInt(), 2);
        const auto returnedStart = writes("virtual:0").size();
        QTRY_VERIFY(writes("virtual:1").last() == off4);
        QTRY_VERIFY(writes("virtual:1").last() == white4);
        QCOMPARE(call("status")["identify"].toObject()["targets"].toArray(),
                 (QJsonArray{QJsonObject{{"id", "virtual:1"}}}));
        const auto w0Returned = writes("virtual:0");
        QVERIFY(w0Returned.size() > returnedStart);
        for (qsizetype i = returnedStart; i < w0Returned.size(); ++i) {
            QCOMPARE(w0Returned[i], blue4);
        }
        call("identify.stop");
        QTRY_COMPARE(writes("virtual:1").last(), blue4);

        // 3. Target becomes absent mid-blink -> pruned and blink ends; recovering inside
        // duration does NOT resume blinking.
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
        QTRY_COMPARE(writes("virtual:0").last(), white4);
        devices.queueReadReply("virtual:0", QByteArray(1, char(1)));
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["absent"].toInt(), 1);
        QCOMPARE(call("status")["identify"].toObject()["active"].toBool(), false);
        devices.queueReadReply("virtual:0", QByteArray(1, char(2)));
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"].toInt(), 2);
        // The recovery poll itself may reuse pre-absent lastColors; once the daemon delivers
        // the effect color, no subsequent frame may blink again.
        QTRY_COMPARE(writes("virtual:0").last(), blue4);
        const auto afterRecover = writes("virtual:0").size();
        QTest::qWait(220);
        const auto w0Recovered = writes("virtual:0");
        for (qsizetype i = afterRecover; i < w0Recovered.size(); ++i) {
            QCOMPARE(w0Recovered[i], blue4);
        }

        // 4. Target fails mid-blink -> pruned cleanly, blink ends, no crash.
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
        QTRY_COMPARE(writes("virtual:0").last(), white4);
        call("devices.setProperty", {{"id", "virtual:0"}, {"property", "mode"}, {"value", "fail"}});
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["failed"].toInt(), 1);
        QCOMPARE(call("status")["identify"].toObject()["active"].toBool(), false);
    }

    void suspendCancelsBlink()
    {
        addVirtual(0);
        startDaemon();
        FakeSleepNotifier sleep;
        daemon->setSleepNotifier(&sleep);
        daemon->setResumePolicy(20, {});
        daemon->setIdentifyPolicy(5000, 100);
        call("output.set", {{"gamma", 1.0}});
        call("color.set", {{"color", "#00aa44"}});
        const QByteArray green4 = solidPacket(4, qRgb(0, 0xaa, 0x44));
        const QByteArray white4 = solidPacket(4, Identify::OnColor);
        QTRY_VERIFY(!devices.packets("virtual:0").isEmpty() && devices.packets("virtual:0").last().bytes == green4);

        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, white4);
        QCOMPARE(call("status")["identify"].toObject()["active"].toBool(), true);

        // Suspend immediately cancels the blink.
        emit sleep.preparingForSleep(true);
        QCOMPARE(call("status")["identify"].toObject()["active"].toBool(), false);
        QCOMPARE(call("status")["identify"].toObject()["targets"].toArray(), QJsonArray{});
        // Starting a blink while sleeping is rejected.
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}}, "device_unavailable");
        QTRY_COMPARE(sleep.releases, 1);

        // Resume: device returns to running and shows ONLY the effect color, never blinking again.
        const auto resumePacketStart = devices.packets("virtual:0").size();
        emit sleep.preparingForSleep(false);
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"].toInt(), 1);
        QTRY_VERIFY(devices.packets("virtual:0").size() > resumePacketStart);
        QTest::qWait(250);
        QCOMPARE(call("status")["identify"].toObject()["active"].toBool(), false);
        for (qsizetype i = resumePacketStart; i < devices.packets("virtual:0").size(); ++i) {
            QCOMPARE(devices.packets("virtual:0")[i].bytes, green4);
        }
    }

    void frameSourceCompatibility()
    {
        addVirtual(0);
        startDaemon();
        daemon->setIdentifyPolicy(2000, 120);
        call("output.set", {{"gamma", 1.0}});
        const QList<QRgb> sourceColors{qRgb(0x11, 0x22, 0x33), qRgb(0x22, 0x33, 0x44),
                                       qRgb(0x33, 0x44, 0x55), qRgb(0x44, 0x55, 0x66)};
        daemon->setFrameSource([sourceColors](const QJsonObject &) { return sourceColors; });
        const QByteArray fullSource = packetFor(sourceColors);
        const QByteArray leftOn = packetFor({Identify::OnColor, Identify::OnColor,
                                             sourceColors[2], sourceColors[3]});
        const QByteArray leftOff = packetFor({Identify::OffColor, Identify::OffColor,
                                              sourceColors[2], sourceColors[3]});
        QTRY_VERIFY(!devices.packets("virtual:0").isEmpty()
                    && devices.packets("virtual:0").last().bytes == fullSource);

        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", "left"}}}}});
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, leftOn);
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, leftOff);

        call("identify.stop");
        QTRY_COMPARE(devices.packets("virtual:0").last().bytes, fullSource);
    }

    void cliParsingAndProcess()
    {
        using C = Cli::Command;
        auto opts = Cli::parse({"identify", "virtual:0"});
        QCOMPARE(opts.command, C::Identify);
        QCOMPARE(opts.device, QString("virtual:0"));
        QVERIFY(opts.zone.isEmpty());
        QVERIFY(!opts.stop);
        QVERIFY(!opts.json);

        opts = Cli::parse({"identify", "virtual:0", "left", "--json"});
        QCOMPARE(opts.command, C::Identify);
        QCOMPARE(opts.device, QString("virtual:0"));
        QCOMPARE(opts.zone, QString("left"));
        QVERIFY(opts.json);
        QVERIFY(!opts.stop);

        opts = Cli::parse({"identify", "--json", "virtual:0", "right"});
        QCOMPARE(opts.command, C::Identify);
        QCOMPARE(opts.device, QString("virtual:0"));
        QCOMPARE(opts.zone, QString("right"));
        QVERIFY(opts.json);

        opts = Cli::parse({"identify", "--stop"});
        QCOMPARE(opts.command, C::Identify);
        QVERIFY(opts.stop);
        QVERIFY(!opts.json);

        opts = Cli::parse({"identify", "--stop", "--json"});
        QCOMPARE(opts.command, C::Identify);
        QVERIFY(opts.stop);
        QVERIFY(opts.json);

        for (const auto &bad : QList<QStringList>{
                 {"identify"},
                 {"identify", "--json"},
                 {"identify", "--stop", "virtual:0"},
                 {"identify", "--stop", "--stop"},
                 {"identify", "--json", "--json"},
                 {"identify", "virtual:0", "left", "extra"},
                 {"identify", "--unknown"},
                 {"identify", ""},
                 {"identify", "virtual:0", ""}}) {
            QCOMPARE(Cli::parse(bad).command, C::Error);
            QVERIFY(!Cli::parse(bad).error.isEmpty());
        }

        QCOMPARE(Cli::humanIdentify({{"active", false}, {"targets", QJsonArray{}}}),
                 QString("Stopped identifying.\n"));
        QCOMPARE(Cli::humanIdentify({
            {"active", true},
            {"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", "left"}}}},
            {"skipped", QJsonArray{QJsonObject{{"id", "virtual:1"}, {"state", "absent"}}}}
        }), QString("Identifying: virtual:0 (left)\nSkipped: virtual:1 (device off (receiver connected))\n"));

        // End-to-end CLI process against a virtual daemon in an isolated runtime dir.
        QTemporaryDir runtime(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/cli-id.XXXXXX");
        QVERIFY(runtime.isValid());
        addVirtual(0);
        daemon = std::make_unique<Daemon>(runtime.filePath("omaneon/daemon.sock"), &devices,
                                          QStringList{root.filePath("plugins")});
        QString error;
        QVERIFY2(daemon->start(&error), qPrintable(error));
        socket.connectToServer(runtime.filePath("omaneon/daemon.sock"));
        QVERIFY(socket.waitForConnected());
        QTRY_COMPARE(call("status")["deviceStates"].toObject()["running"].toInt(), 1);

        const auto binary = QFINDTESTDATA("../build/omaneon");
        struct CliResult {
            int code = -1;
            QString out;
            QString err;
        };
        auto runCli = [&](const QStringList &args, const QString &runtimeDir) -> CliResult {
            QProcess process;
            auto env = QProcessEnvironment::systemEnvironment();
            env.insert("XDG_RUNTIME_DIR", runtimeDir);
            process.setProcessEnvironment(env);
            process.start(binary, args);
            QElapsedTimer timer;
            timer.start();
            while (process.state() != QProcess::NotRunning && timer.elapsed() < 5000) {
                QTest::qWait(5);
            }
            if (process.state() != QProcess::NotRunning) {
                process.kill();
                process.waitForFinished(1000);
                return {-1, {}, QStringLiteral("CLI timed out")};
            }
            return {process.exitCode(),
                    QString::fromUtf8(process.readAllStandardOutput()),
                    QString::fromUtf8(process.readAllStandardError())};
        };

        // Start whole device with --json.
        {
            const auto [code, out, err] = runCli({"identify", "virtual:0", "--json"}, runtime.path());
            QCOMPARE(code, 0);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            const auto json = QJsonDocument::fromJson(out.toUtf8()).object();
            QCOMPARE(json["active"].toBool(), true);
            QCOMPARE(json["targets"].toArray(), (QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
            QCOMPARE(json["skipped"].toArray(), QJsonArray{});
            QCOMPARE(call("status")["identify"].toObject()["active"].toBool(), true);
        }

        // Start zone with unique device prefix (human output).
        {
            const auto [code, out, err] = runCli({"identify", "virt", "left"}, runtime.path());
            QCOMPARE(code, 0);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            QCOMPARE(out, QString("Identifying: virtual:0 (left)\n"));
            QCOMPARE(call("status")["identify"].toObject()["targets"].toArray(),
                     (QJsonArray{QJsonObject{{"id", "virtual:0"}, {"zone", "left"}}}));
        }

        // Status CLI mentions Identifying while active.
        {
            const auto [code, out, err] = runCli({"status"}, runtime.path());
            QCOMPARE(code, 0);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            QVERIFY(out.contains("Identifying: virtual:0 (left)\n"));
        }

        // Stop with --json, then stop again quietly.
        {
            const auto [code, out, err] = runCli({"identify", "--stop", "--json"}, runtime.path());
            QCOMPARE(code, 0);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            const auto json = QJsonDocument::fromJson(out.toUtf8()).object();
            QCOMPARE(json["active"].toBool(), false);
            QCOMPARE(json["targets"].toArray(), QJsonArray{});
            QCOMPARE(call("status")["identify"].toObject()["active"].toBool(), false);
        }
        {
            const auto [code, out, err] = runCli({"identify", "--stop"}, runtime.path());
            QCOMPARE(code, 0);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            QCOMPARE(out, QString("Stopped identifying.\n"));
        }

        // Unknown zone and unknown device fail with exit 1 and non-empty error.
        {
            const auto [code, out, err] = runCli({"identify", "virtual:0", "missing"}, runtime.path());
            QCOMPARE(code, 1);
            QVERIFY(!err.trimmed().isEmpty());
            Q_UNUSED(out);
        }
        {
            const auto [code, out, err] = runCli({"identify", "nope"}, runtime.path());
            QCOMPARE(code, 1);
            QVERIFY(!err.trimmed().isEmpty());
            Q_UNUSED(out);
        }

        // Syntax error exits 2.
        {
            const auto [code, out, err] = runCli({"identify"}, runtime.path());
            QCOMPARE(code, 2);
            QVERIFY(!err.trimmed().isEmpty());
            Q_UNUSED(out);
        }

        // Daemon not running exits 3.
        {
            QTemporaryDir emptyRuntime(qEnvironmentVariable("XDG_RUNTIME_DIR") + "/cli-none.XXXXXX");
            QVERIFY(emptyRuntime.isValid());
            const auto [code, out, err] = runCli({"identify", "--stop"}, emptyRuntime.path());
            QCOMPARE(code, 3);
            Q_UNUSED(out);
            Q_UNUSED(err);
            const auto [code2, out2, err2] = runCli({"identify", "virtual:0"}, emptyRuntime.path());
            QCOMPARE(code2, 3);
            Q_UNUSED(out2);
            Q_UNUSED(err2);
        }
    }
};

int runIdentifyTests(int argc, char **argv)
{
    IdentifyTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "identify_tests.moc"
