#include "cli.h"
#include "daemon.h"
#include "daemonclient.h"
#include "identify.h"
#include "layouteditor.h"
#include "sleepnotifier.h"
#include "theme.h"
#include "translator.h"
#include "virtualenumerator.h"
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPainter>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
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

    static QQuickItem *findItem(QQuickItem *item, const QString &name)
    {
        if (!item) {
            return nullptr;
        }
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

    struct WindowHarness {
        std::unique_ptr<Theme> theme;
        std::unique_ptr<Translator> translator;
        std::unique_ptr<DaemonClient> client;
        std::unique_ptr<QQmlApplicationEngine> engine;
        std::unique_ptr<QSignalSpy> warnings;
        QQuickWindow *window = nullptr;
        LayoutEditor *editor = nullptr;
    };

    void setupWindow(WindowHarness &h, int monitorIntervalMs = 50)
    {
        if (!QDir(config).exists("theme")) {
            QVERIFY(QDir(config).mkdir("theme"));
            writeFile(config + "/theme/colors.toml",
                      "mode = \"dark\"\naccent = \"#7aa2f7\"\nbackground = \"#1a1b26\"\n"
                      "lighter_background = \"#24283b\"\nforeground = \"#a9b1d6\"\n");
        }
        h.theme = std::make_unique<Theme>(config, nullptr, "/nonexistent/hyprctl");
        h.translator = std::make_unique<Translator>(config + "/language", ":/i18n");
        h.client = std::make_unique<DaemonClient>(root.filePath("omaneon/daemon.sock"));
        h.client->startMonitoring(monitorIntervalMs);
        h.engine = std::make_unique<QQmlApplicationEngine>();
        h.engine->rootContext()->setContextProperty("theme", h.theme.get());
        h.engine->rootContext()->setContextProperty("translator", h.translator.get());
        h.engine->rootContext()->setContextProperty("daemonClient", h.client.get());
        h.warnings = std::make_unique<QSignalSpy>(h.engine.get(), &QQmlEngine::warnings);
        h.engine->load(QUrl("qrc:/Main.qml"));
        QVERIFY(!h.engine->rootObjects().isEmpty());
        h.window = qobject_cast<QQuickWindow *>(h.engine->rootObjects().first());
        QVERIFY(h.window);
        h.window->resize(1160, 800);
        h.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(h.window));
        h.editor = h.window->findChild<LayoutEditor *>("layoutEditor");
        QVERIFY(h.editor);
    }

    static QImage paintEditor(LayoutEditor *editor)
    {
        QImage image(editor->size().toSize(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        editor->paint(&painter);
        painter.end();
        return image;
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

    void windowCanvasAndListRightClick()
    {
        addVirtual(0);
        addVirtual(1);
        addVirtual(2);
        addVirtual(3);
        startDaemon();
        daemon->setIdentifyPolicy(5000, 60);
        call("color.set", {{"color", "#114488"}});
        // virtual:0 and virtual:1 overlap at (0.28, 0.25); virtual:2 is split; virtual:3 is separate.
        call("layout.set", {{"id", "virtual:0"}, {"placement", Layout::json({0.06, 0.12, 0.30, 0.28, 0})}});
        call("layout.set", {{"id", "virtual:1"}, {"placement", Layout::json({0.20, 0.12, 0.30, 0.28, 0})}});
        call("layout.set", {{"id", "virtual:2"}, {"placement", Layout::json({0.58, 0.12, 0.36, 0.28, 0})}});
        call("layout.set", {{"id", "virtual:3"}, {"placement", Layout::json({0.06, 0.56, 0.30, 0.28, 0})}});
        call("layout.split", {{"id", "virtual:2"}});
        call("profile.save", {{"name", "Base"}});
        QCOMPARE(call("status")["unsavedChanges"].toBool(), false);

        WindowHarness h;
        setupWindow(h, 50);
        QTRY_VERIFY(h.client->connected() && h.client->devices().size() == 4
                    && h.client->layout().size() == 4 && !h.client->previewImage().isNull());
        QTRY_VERIFY(h.editor->width() > 100 && h.editor->height() > 100);

        const auto item = [&](const QString &name) { return findItem(h.window->contentItem(), name); };
        const auto pt = [&](double x, double y) {
            return h.editor->mapToScene(QPointF(x * h.editor->width(), y * h.editor->height())).toPoint();
        };
        const auto syncFrame = [&] {
            QSignalSpy rendered(h.window, &QQuickWindow::frameSwapped);
            h.window->update();
            QVERIFY(rendered.wait(2000));
        };
        const auto clickItem = [&](const QString &name, Qt::MouseButton btn = Qt::LeftButton,
                                   Qt::KeyboardModifiers mods = {}) {
            syncFrame();
            auto *target = item(name);
            QVERIFY2(target && target->isVisible() && target->isEnabled(), qPrintable(name));
            QTest::mouseClick(h.window, btn, mods,
                              target->mapToScene(target->boundingRect().center()).toPoint());
        };
        const auto daemonTargets = [&] {
            return call("status")["identify"].toObject()["targets"].toArray();
        };
        const auto daemonActive = [&] {
            return call("status")["identify"].toObject()["active"].toBool();
        };

        const auto undoBefore = h.client->m_undo.size();
        const auto redoBefore = h.client->m_redo.size();

        // Right-click empty canvas does nothing and keeps selection empty.
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, pt(0.85, 0.85));
        QTest::qWait(40);
        QCOMPARE(daemonActive(), false);
        QCOMPARE(h.editor->selectionCount(), 0);

        // Select virtual:3 first, then right-click virtual:0: selection MUST stay on virtual:3.
        h.editor->setSelected("virtual:3");
        QCOMPARE(h.editor->selected(), QString("virtual:3"));
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, pt(0.12, 0.25));
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
        QCOMPARE(h.editor->selected(), QString("virtual:3"));
        QCOMPARE(h.editor->selectionCount(), 1);
        QVERIFY(!h.client->layoutDragging());
        QCOMPARE(h.client->m_undo.size(), undoBefore);
        QCOMPARE(h.client->m_redo.size(), redoBefore);
        QCOMPARE(call("status")["unsavedChanges"].toBool(), false);

        // Right-click empty canvas while active does NOT stop or deselect.
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, pt(0.85, 0.85));
        QTest::qWait(40);
        QCOMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
        QCOMPARE(h.editor->selected(), QString("virtual:3"));

        // Right-click virtual:0 again stops it.
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, pt(0.12, 0.25));
        QTRY_COMPARE(daemonActive(), false);
        QCOMPARE(h.editor->selected(), QString("virtual:3"));

        // Rapid double right-click: press 1 starts, press 2 stops, doubleClick does not reset or restart.
        const auto pos0 = pt(0.12, 0.25);
        QTest::mousePress(h.window, Qt::RightButton, Qt::NoModifier, pos0);
        QTest::mouseRelease(h.window, Qt::RightButton, Qt::NoModifier, pos0);
        QTest::mousePress(h.window, Qt::RightButton, Qt::NoModifier, pos0);
        QTest::mouseRelease(h.window, Qt::RightButton, Qt::NoModifier, pos0);
        QTRY_COMPARE(daemonActive(), false);
        QCOMPARE(h.editor->selected(), QString("virtual:3"));
        QCOMPARE(h.client->m_undo.size(), undoBefore);

        // Right-clicking something else replaces the blink without changing selection.
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, pt(0.12, 0.25));
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, pt(0.42, 0.25));
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:1"}}}));
        QCOMPARE(h.editor->selected(), QString("virtual:3"));
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, pt(0.42, 0.25));
        QTRY_COMPARE(daemonActive(), false);

        // Overlapping items and stacking order: default order puts virtual:1 above virtual:0.
        // Click once at overlap to establish click-cycling state, then verify right-click preserves it.
        const auto overlapPt = pt(0.28, 0.25);
        QTest::mouseClick(h.window, Qt::LeftButton, Qt::NoModifier, overlapPt);
        QCOMPARE(h.editor->selected(), QString("virtual:1"));
        const auto clickedBefore = h.editor->m_clicked;
        const auto lastClickBefore = h.editor->m_lastClick;
        QCOMPARE(clickedBefore, (Layout::Target{"virtual:1", {}}));
        // Right-click at overlap identifies virtual:1 (topmost / selected) without altering cycle state.
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, overlapPt);
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:1"}}}));
        QCOMPARE(h.editor->m_clicked, clickedBefore);
        QCOMPARE(h.editor->m_lastClick, lastClickBefore);
        QCOMPARE(h.editor->m_next, Layout::Target{});
        // A second left-click at overlap still cycles to virtual:0 underneath!
        QTest::mouseClick(h.window, Qt::LeftButton, Qt::NoModifier, overlapPt);
        QCOMPARE(h.editor->selected(), QString("virtual:0"));
        // Now virtual:0 is selected (painted on top at overlap): right-click at overlap identifies virtual:0.
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, overlapPt);
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
        QCOMPARE(h.editor->selected(), QString("virtual:0"));
        // Reorder virtual:0 above virtual:1 and deselect: right-click at overlap identifies topmost (virtual:0).
        h.editor->bringToFront();
        QTRY_COMPARE(h.client->m_layoutPending, 0);
        h.editor->setSelected({});
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, overlapPt);
        QTRY_COMPARE(daemonActive(), false); // was already virtual:0, so stops it
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, overlapPt);
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, overlapPt);
        QTRY_COMPARE(daemonActive(), false);

        // Right-click during an active left-button drag must not interrupt the drag or trigger identify.
        h.editor->setSelected("virtual:3");
        const double xBeforeDrag = h.client->layout()["virtual:3"].toMap()["x"].toDouble();
        QTest::mousePress(h.window, Qt::LeftButton, Qt::NoModifier, pt(0.20, 0.70));
        QTest::mouseMove(h.window, pt(0.30, 0.70));
        QCOMPARE(h.editor->m_gesture, LayoutEditor::Gesture::Drag);
        QTest::mousePress(h.window, Qt::RightButton, Qt::NoModifier, pt(0.12, 0.25));
        QTest::mouseRelease(h.window, Qt::RightButton, Qt::NoModifier, pt(0.12, 0.25));
        QCOMPARE(h.editor->m_gesture, LayoutEditor::Gesture::Drag);
        QCOMPARE(daemonActive(), false);
        QTest::mouseMove(h.window, pt(0.35, 0.70));
        QTest::mouseRelease(h.window, Qt::LeftButton, Qt::NoModifier, pt(0.35, 0.70));
        QTRY_COMPARE(h.client->m_layoutPending, 0);
        QVERIFY(h.client->layout()["virtual:3"].toMap()["x"].toDouble() > xBeforeDrag + 0.05);
        QCOMPARE(daemonActive(), false);

        // Right-click during an active middle-button pan must not interrupt the pan or identify.
        const auto rectBeforePan = h.editor->canvasRect();
        QTest::mousePress(h.window, Qt::MiddleButton, Qt::NoModifier, pt(0.50, 0.50));
        QCOMPARE(h.editor->m_gesture, LayoutEditor::Gesture::Pan);
        QTest::mousePress(h.window, Qt::RightButton, Qt::NoModifier, pt(0.12, 0.25));
        QTest::mouseRelease(h.window, Qt::RightButton, Qt::NoModifier, pt(0.12, 0.25));
        QCOMPARE(h.editor->m_gesture, LayoutEditor::Gesture::Pan);
        QCOMPARE(daemonActive(), false);
        QTest::mouseMove(h.window, pt(0.55, 0.55));
        QTest::mouseRelease(h.window, Qt::MiddleButton, Qt::NoModifier, pt(0.55, 0.55));
        QVERIFY(h.editor->canvasRect() != rectBeforePan);
        h.editor->fit();

        // Right-click during an active rectangle selection must not interrupt it or identify.
        QTest::mousePress(h.window, Qt::LeftButton, Qt::NoModifier, pt(0.88, 0.88));
        QCOMPARE(h.editor->m_gesture, LayoutEditor::Gesture::Rectangle);
        QTest::mousePress(h.window, Qt::RightButton, Qt::NoModifier, pt(0.12, 0.25));
        QTest::mouseRelease(h.window, Qt::RightButton, Qt::NoModifier, pt(0.12, 0.25));
        QCOMPARE(h.editor->m_gesture, LayoutEditor::Gesture::Rectangle);
        QCOMPARE(daemonActive(), false);
        QTest::mouseRelease(h.window, Qt::LeftButton, Qt::NoModifier, pt(0.88, 0.88));

        // Split device zone right-click on canvas blinks ONLY that zone's LEDs while other zone keeps effect.
        const auto leftPlacement = h.editor->m_placements.value({"virtual:2", "left"});
        const auto leftCenter = pt(leftPlacement.x + leftPlacement.width / 2.0,
                                   leftPlacement.y + leftPlacement.height / 2.0);
        const auto baselinePackets = writePackets(devices, "virtual:2");
        QTRY_VERIFY(!writePackets(devices, "virtual:2").isEmpty());
        const QByteArray effectPacket = writePackets(devices, "virtual:2").last();
        const QRgb rightRgb0 = qRgb(uchar(effectPacket[7]), uchar(effectPacket[8]), uchar(effectPacket[9]));
        const QRgb rightRgb1 = qRgb(uchar(effectPacket[10]), uchar(effectPacket[11]), uchar(effectPacket[12]));
        const QByteArray expectedLeftOn = packetFor({Identify::OnColor, Identify::OnColor, rightRgb0, rightRgb1});
        const QByteArray expectedLeftOff = packetFor({Identify::OffColor, Identify::OffColor, rightRgb0, rightRgb1});

        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, leftCenter);
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:2"}, {"zone", "left"}}}));
        QTRY_COMPARE(writePackets(devices, "virtual:2").last(), expectedLeftOn);
        QTRY_COMPARE(writePackets(devices, "virtual:2").last(), expectedLeftOff);
        // Stop left zone blink.
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, leftCenter);
        QTRY_COMPARE(daemonActive(), false);
        QTRY_COMPARE(writePackets(devices, "virtual:2").last(), effectPacket);

        // Groups: create group {virtual:0, virtual:3}.
        h.editor->select("virtual:0", {});
        h.editor->selectTarget({"virtual:3", {}}, true, false);
        QCOMPARE(h.editor->selectionCount(), 2);
        h.editor->group();
        QTRY_COMPARE(h.client->m_layoutPending, 0);
        const QString groupId = h.client->groups().firstKey();
        QVERIFY(!groupId.isEmpty());

        // Nothing selected: right-click virtual:0 on canvas identifies the WHOLE group {virtual:0, virtual:3}.
        h.editor->setSelected({});
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, pt(0.12, 0.25));
        QTRY_COMPARE(daemonTargets().size(), 2);
        QCOMPARE(h.editor->selectionCount(), 0);
        // Right-click virtual:3 (other member of same group) stops the whole group blink.
        const auto v3Placement = h.editor->m_placements.value({"virtual:3", {}});
        const auto v3Center = pt(v3Placement.x + v3Placement.width / 2.0,
                                 v3Placement.y + v3Placement.height / 2.0);
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, v3Center);
        QTRY_COMPARE(daemonActive(), false);

        // Isolated group member (keyboard I): right-click isolated member identifies ONLY it,
        // preserving isolation; right-click the other member identifies the whole group while preserving isolation.
        h.editor->selectGroup(groupId);
        QCOMPARE(h.editor->selectionCount(), 2);
        h.editor->isolate();
        QCOMPARE(h.editor->selectionCount(), 1);
        const QString isolatedDev = h.editor->selected();
        const QString otherDev = isolatedDev == "virtual:0" ? "virtual:3" : "virtual:0";
        const auto isolatedPt = isolatedDev == "virtual:0" ? pt(0.12, 0.25) : v3Center;
        const auto otherPt = otherDev == "virtual:0" ? pt(0.12, 0.25) : v3Center;
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, isolatedPt);
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", isolatedDev}}}));
        QCOMPARE(h.editor->selectionCount(), 1);
        QCOMPARE(h.editor->selected(), isolatedDev);
        // Right-clicking the other member replaces with whole group without changing isolated selection!
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, otherPt);
        QTRY_COMPARE(daemonTargets().size(), 2);
        QCOMPARE(h.editor->selectionCount(), 1);
        QCOMPARE(h.editor->selected(), isolatedDev);
        // Stop via other member.
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, otherPt);
        QTRY_COMPARE(daemonActive(), false);

        // Devices list right-click: whole split device, unfolded zone, grouped device, hidden device.
        h.editor->setSelected("virtual:1");
        h.editor->setListView("devices");
        clickItem("lightsDevice-virtual:2", Qt::RightButton);
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:2"}}}));
        QCOMPARE(h.editor->selected(), QString("virtual:1"));
        // Unfold virtual:2 and right-click right zone row.
        h.editor->setFolded("device:virtual:2", false);
        QTRY_VERIFY(item("lightsZone-virtual:2-right") && item("lightsZone-virtual:2-right")->isVisible());
        clickItem("lightsZone-virtual:2-right", Qt::RightButton);
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:2"}, {"zone", "right"}}}));
        QCOMPARE(h.editor->selected(), QString("virtual:1"));
        // Right-click grouped device row in Devices list identifies whole group.
        clickItem("lightsDevice-virtual:0", Qt::RightButton);
        QTRY_COMPARE(daemonTargets().size(), 2);
        QCOMPARE(h.editor->selected(), QString("virtual:1"));
        // Hide virtual:1 on canvas, then right-click virtual:1 in Devices list -> still blinks!
        h.editor->toggleSelectionVisibility();
        QTRY_COMPARE(h.client->m_layoutPending, 0);
        QVERIFY(h.editor->selectionAllHidden());
        clickItem("lightsDevice-virtual:1", Qt::RightButton);
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:1"}}}));
        QTRY_VERIFY(item("lightsIdentifyingBadge-virtual:1") && item("lightsIdentifyingBadge-virtual:1")->isVisible());
        clickItem("lightsDevice-virtual:1", Qt::RightButton);
        QTRY_COMPARE(daemonActive(), false);

        // Groups list right-click: group header -> whole group; unfolded member -> single member!
        h.editor->setListView("groups");
        QTRY_VERIFY(item("lightsGroup-" + groupId) && item("lightsGroup-" + groupId)->isVisible());
        clickItem("lightsGroup-" + groupId, Qt::RightButton);
        QTRY_COMPARE(daemonTargets().size(), 2);
        QCOMPARE(h.editor->selected(), QString("virtual:1"));
        h.editor->setFolded("group:" + groupId, false);
        QTRY_VERIFY(item("lightsDevice-virtual:0") && item("lightsDevice-virtual:0")->isVisible());
        clickItem("lightsDevice-virtual:0", Qt::RightButton);
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
        QCOMPARE(h.editor->selected(), QString("virtual:1"));
        clickItem("lightsDevice-virtual:0", Qt::RightButton);
        QTRY_COMPARE(daemonActive(), false);

        // Compact mode: right-click in Devices tab and on canvas does NOT change selection or compactTab!
        h.window->resize(640, 460);
        h.window->setProperty("compactTab", "devices");
        syncFrame();
        QVERIFY(h.window->property("compact").toBool());
        h.editor->setListView("devices");
        QTRY_VERIFY(item("lightsDevice-virtual:1") && item("lightsDevice-virtual:1")->isVisible());
        clickItem("lightsDevice-virtual:1", Qt::RightButton);
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:1"}}}));
        QCOMPARE(h.window->property("compactTab").toString(), QString("devices"));
        QCOMPARE(h.editor->selected(), QString("virtual:1"));
        // Right-click virtual:2 left zone on compact canvas also keeps compactTab on "devices".
        const auto compactLeft = pt(leftPlacement.x + leftPlacement.width / 2.0,
                                    leftPlacement.y + leftPlacement.height / 2.0);
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, compactLeft);
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:2"}, {"zone", "left"}}}));
        QCOMPARE(h.window->property("compactTab").toString(), QString("devices"));
        QCOMPARE(h.editor->selected(), QString("virtual:1"));
        QTest::mouseClick(h.window, Qt::RightButton, Qt::NoModifier, compactLeft);
        QTRY_COMPARE(daemonActive(), false);

        QVERIFY(h.warnings->isEmpty());
    }

    void windowShortcutInspectorAndGuards()
    {
        addVirtual(0);
        addVirtual(1);
        addVirtual(2);
        startDaemon();
        daemon->setIdentifyPolicy(5000, 60);
        call("layout.split", {{"id", "virtual:2"}});

        WindowHarness h;
        setupWindow(h, 50);
        QTRY_VERIFY(h.client->connected() && h.client->devices().size() == 3
                    && h.client->layout().size() == 3);
        QTRY_VERIFY(h.editor->width() > 100 && h.editor->height() > 100);

        const auto item = [&](const QString &name) { return findItem(h.window->contentItem(), name); };
        const auto syncFrame = [&] {
            QSignalSpy rendered(h.window, &QQuickWindow::frameSwapped);
            h.window->update();
            QVERIFY(rendered.wait(2000));
        };
        const auto clickItem = [&](const QString &name) {
            syncFrame();
            auto *target = item(name);
            QVERIFY2(target && target->isVisible() && target->isEnabled(), qPrintable(name));
            QTest::mouseClick(h.window, Qt::LeftButton, Qt::NoModifier,
                              target->mapToScene(target->boundingRect().center()).toPoint());
        };
        const auto daemonTargets = [&] {
            return call("status")["identify"].toObject()["targets"].toArray();
        };
        const auto daemonActive = [&] {
            return call("status")["identify"].toObject()["active"].toBool();
        };

        // Nothing selected: canIdentify is false, identifyButton hidden, L does nothing.
        QCOMPARE(h.editor->selectionCount(), 0);
        QVERIFY(!h.editor->canIdentify());
        auto *identifyBtn = item("identifyButton");
        QVERIFY(identifyBtn);
        QVERIFY(!identifyBtn->isVisible());
        h.editor->forceActiveFocus();
        QTest::keyClick(h.window, Qt::Key_L);
        QTest::qWait(40);
        QCOMPARE(daemonActive(), false);

        // Single device selected: L starts and stops; autorepeat does NOT stop!
        h.editor->setSelected("virtual:0");
        QVERIFY(h.editor->canIdentify());
        QTRY_VERIFY(identifyBtn->isVisible() && identifyBtn->isEnabled());
        QCOMPARE(identifyBtn->property("checked").toBool(), false);
        QCOMPARE(identifyBtn->property("text").toString(), QString("Identify"));

        h.editor->forceActiveFocus();
        QTest::keyClick(h.window, Qt::Key_L);
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
        QTRY_VERIFY(h.editor->selectionIdentifying());
        QCOMPARE(identifyBtn->property("checked").toBool(), true);
        QCOMPARE(identifyBtn->property("text").toString(), QString("Stop identifying"));

        // Send an autorepeat Key_L press: Shortcut has autoRepeat: false, so blink MUST stay active.
        {
            QKeyEvent repeatPress(QEvent::KeyPress, Qt::Key_L, Qt::NoModifier, QStringLiteral("l"), true);
            QCoreApplication::sendEvent(h.window, &repeatPress);
            QKeyEvent repeatRelease(QEvent::KeyRelease, Qt::Key_L, Qt::NoModifier, QStringLiteral("l"), true);
            QCoreApplication::sendEvent(h.window, &repeatRelease);
            QTest::qWait(40);
            QCOMPARE(daemonActive(), true);
        }

        // Inspector button stops it and reads inactive again.
        clickItem("identifyButton");
        QTRY_COMPARE(daemonActive(), false);
        QTRY_VERIFY(!h.editor->selectionIdentifying());
        QCOMPARE(identifyBtn->property("checked").toBool(), false);
        QCOMPARE(identifyBtn->property("text").toString(), QString("Identify"));

        // Inspector button starts it again; L stops it.
        clickItem("identifyButton");
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
        h.editor->forceActiveFocus();
        QTest::keyClick(h.window, Qt::Key_L);
        QTRY_COMPARE(daemonActive(), false);

        // Hidden item selected: L and Inspector button still identify and stop it.
        h.editor->toggleSelectionVisibility();
        QTRY_COMPARE(h.client->m_layoutPending, 0);
        QVERIFY(h.editor->selectionAllHidden());
        QVERIFY(h.editor->canIdentify());
        QVERIFY(identifyBtn->isVisible() && identifyBtn->isEnabled());
        QTest::keyClick(h.window, Qt::Key_L);
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
        clickItem("identifyButton");
        QTRY_COMPARE(daemonActive(), false);
        h.editor->showAll();
        QTRY_COMPARE(h.client->m_layoutPending, 0);

        // Multi-selection including whole device + its own zone (deduplication / overlap normalization):
        // Selecting virtual:2 (whole) and virtual:2:left and virtual:1 must normalize to {virtual:2, virtual:1}.
        h.editor->setSelection({{"virtual:2", {}}, {"virtual:2", "left"}, {"virtual:1", {}}, {"virtual:1", {}}},
                               {"virtual:2", {}});
        QCOMPARE(h.editor->selectionCount(), 4);
        clickItem("identifyButton");
        QTRY_COMPARE(daemonTargets(), (QJsonArray{
            QJsonObject{{"id", "virtual:2"}}, QJsonObject{{"id", "virtual:1"}}}));
        QVERIFY(h.client->error().isEmpty());
        QTRY_VERIFY(h.editor->selectionIdentifying());
        h.editor->forceActiveFocus();
        QTest::keyClick(h.window, Qt::Key_L);
        QTRY_COMPARE(daemonActive(), false);

        // Guards: typing in zoneName and groupName must type 'l'/'L' and NOT trigger identify.
        h.editor->select("virtual:2", "left");
        syncFrame();
        auto *zoneField = item("zoneName");
        QVERIFY(zoneField && zoneField->isVisible());
        zoneField->forceActiveFocus();
        QTest::keyClick(h.window, Qt::Key_L);
        QTest::qWait(40);
        QCOMPARE(daemonActive(), false);
        QVERIFY(zoneField->property("text").toString().contains('l', Qt::CaseInsensitive));
        QTest::keyClick(h.window, Qt::Key_Escape);

        h.editor->select("virtual:0", {});
        h.editor->selectTarget({"virtual:1", {}}, true, false);
        h.editor->group();
        QTRY_COMPARE(h.client->m_layoutPending, 0);
        syncFrame();
        auto *groupField = item("groupName");
        QVERIFY(groupField && groupField->isVisible());
        groupField->forceActiveFocus();
        QTest::keyClick(h.window, Qt::Key_L);
        QTest::qWait(40);
        QCOMPARE(daemonActive(), false);
        QTest::keyClick(h.window, Qt::Key_Escape);

        // Guard: ShortcutsOverlay open -> L does not identify; also verify L and Right-click appear in overlay.
        h.editor->forceActiveFocus();
        h.window->setProperty("helpVisible", true);
        syncFrame();
        auto *searchField = item("shortcutSearch");
        QVERIFY(searchField && searchField->isVisible());
        QTest::keyClick(h.window, Qt::Key_L);
        QTest::qWait(40);
        QCOMPARE(daemonActive(), false);
        auto *shortcutList = item("shortcutList");
        QVERIFY(shortcutList);
        const auto entries = shortcutList->parentItem()->parentItem()->parentItem()->parentItem()->parentItem()
            ->property("entries").toList();
        bool foundL = false, foundRightClick = false;
        for (const auto &entryVal : entries) {
            const auto entry = entryVal.toMap();
            if (entry["keys"].toString() == "L" && entry["action"].toString().contains("Identify", Qt::CaseInsensitive)) {
                foundL = true;
            }
            if (entry["keys"].toString() == "Right-click"
                && entry["action"].toString().contains("Identify", Qt::CaseInsensitive)) {
                foundRightClick = true;
            }
        }
        QVERIFY(foundL);
        QVERIFY(foundRightClick);
        h.window->setProperty("helpVisible", false);
        syncFrame();

        // Guard: Profile menu open -> L does not identify.
        clickItem("profileButton");
        auto *profileMenu = h.window->findChild<QObject *>("profileMenu");
        QVERIFY(profileMenu);
        QTRY_VERIFY(profileMenu->property("visible").toBool());
        QTest::keyClick(h.window, Qt::Key_L);
        QTest::qWait(40);
        QCOMPARE(daemonActive(), false);
        QTest::keyClick(h.window, Qt::Key_Escape);
        QTRY_VERIFY(!profileMenu->property("visible").toBool());

        // Guard: Devices page -> L does not identify.
        h.window->setProperty("page", "devices");
        syncFrame();
        QTest::keyClick(h.window, Qt::Key_L);
        QTest::qWait(40);
        QCOMPARE(daemonActive(), false);
        h.window->setProperty("page", "lights");
        syncFrame();

        // Guard: Disconnected daemon -> canIdentify is false, L does nothing.
        stopDaemon();
        QTRY_VERIFY(!h.client->connected());
        QVERIFY(!h.editor->canIdentify());
        QTest::keyClick(h.window, Qt::Key_L);
        QTest::qWait(40);
        QVERIFY(!h.client->identifyActive());

        QVERIFY(h.warnings->isEmpty());
    }

    void windowHighlightExternalExpiryAndDisconnect()
    {
        addVirtual(0);
        addVirtual(1);
        addVirtual(2);
        startDaemon();
        // Short blink policy with slow 1000 ms main monitor interval to prove prompt expiry (< 600 ms).
        daemon->setIdentifyPolicy(240, 60);
        call("color.set", {{"color", "#203040"}});
        call("layout.set", {{"id", "virtual:0"}, {"placement", Layout::json({0.06, 0.12, 0.30, 0.28, 0})}});
        call("layout.set", {{"id", "virtual:1"}, {"placement", Layout::json({0.42, 0.12, 0.30, 0.28, 0})}});
        call("layout.set", {{"id", "virtual:2"}, {"placement", Layout::json({0.06, 0.56, 0.40, 0.28, 0})}});
        call("layout.split", {{"id", "virtual:2"}});
        call("layout.setShape", {{"id", "virtual:2"}, {"zone", "left"}, {"shape", QJsonObject{{"type", "ring"}}}});

        WindowHarness h;
        setupWindow(h, 1000);
        QTRY_VERIFY(h.client->connected() && h.client->devices().size() == 3
                    && h.client->layout().size() == 3 && !h.client->previewImage().isNull());
        QTRY_VERIFY(h.editor->width() > 100 && h.editor->height() > 100);

        // Capture distinct baselines: unselected, hovered, selected.
        h.editor->setSelected({});
        const QImage baseUnselected = paintEditor(h.editor);
        const auto v1Placement = h.editor->m_placements.value({"virtual:1", {}});
        const QPointF v1Px(
            (v1Placement.x + v1Placement.width / 2.0) * h.editor->width(),
            (v1Placement.y + v1Placement.height / 2.0) * h.editor->height());
        h.editor->updateHover(v1Px);
        const QImage hoveredV1 = paintEditor(h.editor);
        h.editor->updateHover({-1, -1});
        h.editor->setSelected("virtual:1");
        const QImage selectedV1 = paintEditor(h.editor);
        h.editor->setSelected({});

        // Start long blink for visual paint comparisons.
        daemon->setIdentifyPolicy(5000, 60);
        // External/CLI start on virtual:1 (unselected) highlights canvas distinctly from normal, hover, and selected!
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:1"}}}}});
        // Force a refresh so we don't wait 1s for the first external poll to arrive.
        h.client->refresh();
        QTRY_VERIFY(h.client->identifyActive());
        const QImage identifyingUnselected = paintEditor(h.editor);
        QVERIFY(identifyingUnselected != baseUnselected);
        QVERIFY(identifyingUnselected != hoveredV1);
        QVERIFY(identifyingUnselected != selectedV1);
        // Steady 0 Hz highlight: painting again produces identical pixels.
        QCOMPARE(paintEditor(h.editor), identifyingUnselected);

        // Also distinct when selected + identifying vs selected alone.
        h.editor->setSelected("virtual:1");
        const QImage identifyingSelected = paintEditor(h.editor);
        QVERIFY(identifyingSelected != selectedV1);
        QVERIFY(identifyingSelected != identifyingUnselected);
        QVERIFY(h.editor->selectionIdentifying());

        // External/CLI stop clears highlight promptly (driven by fast 100 ms identify poll, not 1000 ms retry!).
        QElapsedTimer stopTimer;
        stopTimer.start();
        call("identify.stop");
        QTRY_VERIFY_WITH_TIMEOUT(!h.client->identifyActive(), 500);
        QVERIFY2(stopTimer.elapsed() < 500, qPrintable(QString("Stop took %1 ms").arg(stopTimer.elapsed())));
        QCOMPARE(paintEditor(h.editor), selectedV1);

        // Whole split-device highlight (all zones of virtual:2 highlighted) vs single ring zone (virtual:2:left).
        h.editor->setSelected({});
        const QList<Layout::Target> expectedV2{{"virtual:2", {}}};
        const QList<Layout::Target> expectedV2Left{{"virtual:2", "left"}};
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:2"}}}}});
        h.client->refresh();
        QTRY_COMPARE(h.client->identifyTargets(), expectedV2);
        const QImage wholeSplitHighlight = paintEditor(h.editor);
        QVERIFY(wholeSplitHighlight != baseUnselected);
        // Ring-shaped left zone highlight differs from both base and whole split device highlight.
        call("identify.start", {{"targets", QJsonArray{QJsonObject{{"id", "virtual:2"}, {"zone", "left"}}}}});
        h.client->refresh();
        QTRY_COMPARE(h.client->identifyTargets(), expectedV2Left);
        const QImage leftZoneHighlight = paintEditor(h.editor);
        QVERIFY(leftZoneHighlight != baseUnselected);
        QVERIFY(leftZoneHighlight != wholeSplitHighlight);
        call("identify.stop");
        QTRY_VERIFY_WITH_TIMEOUT(!h.client->identifyActive(), 500);

        // Prompt expiry with 1000 ms main monitor interval: highlight clears well within 650 ms of 240 ms blink!
        daemon->setIdentifyPolicy(240, 60);
        h.editor->setSelected("virtual:1");
        h.editor->identifySelection();
        QTRY_VERIFY(h.client->identifyActive());
        QElapsedTimer expiryTimer;
        expiryTimer.start();
        QTRY_VERIFY_WITH_TIMEOUT(!h.client->identifyActive(), 700);
        QVERIFY2(expiryTimer.elapsed() < 700, qPrintable(QString("Expiry took %1 ms").arg(expiryTimer.elapsed())));
        QCOMPARE(paintEditor(h.editor), selectedV1);

        // Disconnect while blinking clears highlight immediately.
        daemon->setIdentifyPolicy(5000, 60);
        h.editor->identifySelection();
        QTRY_VERIFY(h.client->identifyActive());
        QVERIFY(paintEditor(h.editor) != selectedV1);
        stopDaemon();
        QTRY_VERIFY(!h.client->connected());
        QVERIFY(!h.client->identifyActive());
        QVERIFY(!h.editor->selectionIdentifying());
        QVERIFY(h.warnings->isEmpty());
    }

    void windowUnpluggedUnavailableAndPrunedMembers()
    {
        const QString mixPlugins = root.filePath("mix-window-plugins");
        QVERIFY(QDir().mkpath(mixPlugins));
        writeFile(mixPlugins + "/mix.js", R"JS(
// Source: test plugin for Omaneon window identify tests.
let isAbsent = false;
export function Name() { return "Window Mix"; }
export function Publisher() { return "Omaneon"; }
export function Type() { return "virtual"; }
export function Size() { return [2, 1]; }
export function LedNames() { return ["L1", "L2"]; }
export function LedPositions() { return [[0, 0], [1, 0]]; }
export function Initialize() {
    const reply = device.read(1, 0);
    if (reply && reply.length > 0 && reply[0] === 1) {
        isAbsent = true;
        device.setAbsent(true);
    } else if (reply && reply.length > 0 && reply[0] === 2) {
        throw new Error("Init failed");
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

        addVirtual(0, "ok0");
        addVirtual(1, "ok1");
        addVirtual(2, "absent");
        addVirtual(3, "fail");
        addVirtual(4, "starting");
        QVERIFY(devices.queueReadReply("virtual:2", QByteArray(1, char(1))));
        QVERIFY(devices.queueReadReply("virtual:3", QByteArray(1, char(2))));

        // Pre-seed remembered unplugged devices virtual:7, virtual:8, virtual:9 and disjoint groups.
        const QString groupWithUnplugged = QString(32, 'a');
        const QString groupOnlyUnplugged = QString(32, 'b');
        const QString groupWithAbsent = QString(32, 'c');
        const QString groupTwoRunning = QString(32, 'd');
        writeFile(config + "/layout.json", QJsonDocument(QJsonObject{
            {"version", 1},
            {"placements", QJsonObject{
                {"virtual:0", Layout::json({0.05, 0.10, 0.20, 0.20, 0})},
                {"virtual:1", Layout::json({0.30, 0.10, 0.20, 0.20, 0})},
                {"virtual:2", Layout::json({0.55, 0.10, 0.20, 0.20, 0})},
                {"virtual:3", Layout::json({0.05, 0.45, 0.20, 0.20, 0})},
                {"virtual:4", Layout::json({0.30, 0.45, 0.20, 0.20, 0})},
                {"virtual:7", Layout::json({0.55, 0.45, 0.20, 0.20, 0})},
                {"virtual:8", Layout::json({0.78, 0.45, 0.20, 0.20, 0})},
                {"virtual:9", Layout::json({0.78, 0.10, 0.20, 0.20, 0})}
            }},
            {"names", QJsonObject{
                {"virtual:7", "Old Strip A"},
                {"virtual:8", "Old Strip B"},
                {"virtual:9", "Old Strip C"}
            }},
            {"groups", Layout::groupsToJson({
                {groupWithUnplugged, {"With Unplugged", {{"virtual:0", {}}, {"virtual:9", {}}}}},
                {groupOnlyUnplugged, {"Only Unplugged", {{"virtual:7", {}}, {"virtual:8", {}}}}},
                {groupWithAbsent, {"With Absent", {{"virtual:1", {}}, {"virtual:2", {}}}}},
            })}
        }).toJson());

        BlockingVirtualEnumerator blocking(&devices);
        startDaemon({mixPlugins}, false, &blocking);
        QTRY_VERIFY([&] {
            const auto states = call("status")["deviceStates"].toObject();
            return states["running"].toInt() == 2 && states["absent"].toInt() == 1
                && states["failed"].toInt() == 1 && states["starting"].toInt() == 1;
        }());

        WindowHarness h;
        setupWindow(h, 50);
        QTRY_VERIFY(h.client->connected() && h.client->devices().size() == 5
                    && h.client->groups().size() == 3);
        const auto daemonTargets = [&] {
            return call("status")["identify"].toObject()["targets"].toArray();
        };
        const auto daemonActive = [&] {
            return call("status")["identify"].toObject()["active"].toBool();
        };

        // Group with remembered unplugged member + running member: unplugged member is left out,
        // virtual:0 blinks with no error, and a second trigger stops it!
        h.editor->selectGroup(groupWithUnplugged);
        h.editor->identifySelection();
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
        QTRY_VERIFY(h.editor->selectionIdentifying());
        QVERIFY(h.client->error().isEmpty());
        h.editor->identifySelection();
        QTRY_COMPARE(daemonActive(), false);

        // Group with ONLY unplugged members: fails with daemon's clear error shown in client error banner.
        h.editor->selectGroup(groupOnlyUnplugged);
        h.editor->identifySelection();
        QTRY_VERIFY(h.client->error().contains("Unknown device"));
        QCOMPARE(daemonActive(), false);

        // Group with running + absent: daemon skips absent, virtual:1 blinks, selectionIdentifying is true,
        // and triggering again stops it!
        h.editor->selectGroup(groupWithAbsent);
        h.editor->identifySelection();
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:1"}}}));
        QTRY_VERIFY(h.editor->selectionIdentifying());
        QVERIFY(h.client->error().isEmpty());

        // Right-clicking an isolated absent member, or a failed/starting single device while virtual:1
        // is blinking: shows daemon's clear error in the error banner and leaves virtual:1 blinking!
        auto *errorLabel = findItem(h.window->contentItem(), "daemonError");
        QVERIFY(errorLabel);
        h.editor->identifyMember("virtual:2", {});
        QTRY_COMPARE(h.client->error(), QString("Device is off."));
        QCOMPARE(errorLabel->property("text").toString(), QString("Device is off."));
        QCOMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:1"}}}));
        h.editor->identify("virtual:3", {});
        QTRY_COMPARE(h.client->error(), QString("Device has failed."));
        QCOMPARE(errorLabel->property("text").toString(), QString("Device has failed."));
        QCOMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:1"}}}));
        h.editor->identify("virtual:4", {});
        QTRY_COMPARE(h.client->error(), QString("Device is still starting."));
        QCOMPARE(errorLabel->property("text").toString(), QString("Device is still starting."));
        QCOMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:1"}}}));

        // Right-clicking the absent member's row in Devices view resolves to the whole group (which is
        // blinking on virtual:1) and stops it!
        h.editor->identify("virtual:2", {});
        QTRY_COMPARE(daemonActive(), false);

        // Pruning tolerance: start blinking {virtual:0, virtual:1}, unplug virtual:1 so daemon prunes it,
        // and verify triggering {virtual:0, virtual:1} again STOPS the blink instead of restarting!
        call("layout.restore", {{"devices", QJsonObject{}},
            {"groups", Layout::groupsToJson({
                {groupTwoRunning, {"Pair", {{"virtual:0", {}}, {"virtual:1", {}}}}}})}});
        QTRY_VERIFY(h.client->groups().contains(groupTwoRunning));
        h.editor->selectGroup(groupTwoRunning);
        h.editor->identifySelection();
        QTRY_COMPARE(daemonTargets().size(), 2);
        devices.removeEndpoint("virtual:1");
        const QList<Layout::Target> expectedV0{{"virtual:0", {}}};
        QTRY_COMPARE(daemonTargets(), (QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
        QTRY_COMPARE(h.client->identifyTargets(), expectedV0);
        QVERIFY(h.editor->selectionIdentifying());
        h.editor->identifySelection();
        QTRY_COMPARE(daemonActive(), false);

        blocking.releaseStarting();
        QVERIFY(h.warnings->isEmpty());
    }

    void clientPollingLagAndStaleReplies()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sockPath = dir.filePath("fake.sock");
        QLocalServer server;
        QVERIFY(server.listen(sockPath));

        DaemonClient client(sockPath);
        client.connectToDaemon();
        QTRY_VERIFY(server.hasPendingConnections());
        auto *peer = server.nextPendingConnection();
        QVERIFY(peer);
        QTRY_VERIFY(client.connected());

        LayoutEditor editor;
        editor.setClient(&client);

        auto readRequest = [&]() -> QJsonObject {
            QElapsedTimer t;
            t.start();
            while (!peer->canReadLine() && t.elapsed() < 2000) {
                QTest::qWait(1);
            }
            return QJsonDocument::fromJson(peer->readLine()).object();
        };
        auto sendReply = [&](const QString &id, const QJsonObject &result) {
            peer->write(QJsonDocument(QJsonObject{{"id", id}, {"result", result}})
                        .toJson(QJsonDocument::Compact) + '\n');
            peer->flush();
        };
        auto statusResult = [](bool active, const QJsonArray &targets, const QString &profileName = {}) {
            QJsonObject st{
                {"version", "0.1.0"}, {"protocol", 1}, {"pid", 1}, {"uptimeSeconds", 5},
                {"identify", QJsonObject{{"active", active}, {"targets", targets}}}
            };
            if (!profileName.isEmpty()) {
                st.insert("activeProfile", QJsonObject{{"id", QString(32, 'a')}, {"name", profileName}});
                st.insert("unsavedChanges", false);
            }
            return st;
        };

        // 1. In-flight status poll sent BEFORE identify.start must not undo the highlight when it arrives later.
        client.request("status", {}, [](const QJsonObject &, const QString &) {});
        const auto oldStatusReq = readRequest();
        QCOMPARE(oldStatusReq["method"].toString(), QString("status"));

        editor.identify("virtual:0", {});
        const auto startReq = readRequest();
        QCOMPARE(startReq["method"].toString(), QString("identify.start"));
        QVERIFY(client.identifyActive());
        QCOMPARE(client.identifyTargets(), (QList<Layout::Target>{{"virtual:0", {}}}));

        // Deliver the older status (active=false) BEFORE startReq replies: highlight must stay!
        // Other status fields (like activeProfile) still update cleanly.
        sendReply(oldStatusReq["id"].toString(), statusResult(false, {}, "Work"));
        QTRY_COMPARE(client.status()["activeProfile"].toMap()["name"].toString(), QString("Work"));
        QVERIFY(client.identifyActive());
        QCOMPARE(client.status()["identify"].toMap()["active"].toBool(), true);

        // 2. Quick second right-click BEFORE startReq replies must send identify.stop (not a second start),
        //    and the late startReq reply must NOT revive the highlight!
        editor.identify("virtual:0", {});
        const auto stopReq = readRequest();
        QCOMPARE(stopReq["method"].toString(), QString("identify.stop"));
        QVERIFY(!client.identifyActive());

        // Now deliver the late startReq reply (active=true): must be ignored!
        sendReply(startReq["id"].toString(),
                  {{"active", true}, {"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
        QTest::qWait(20);
        QVERIFY(!client.identifyActive());
        sendReply(stopReq["id"].toString(), {{"active", false}, {"targets", QJsonArray{}}});
        QTest::qWait(20);
        QVERIFY(!client.identifyActive());

        // 3. An older status reply (active=true) arriving AFTER identify.stop must NOT revive the highlight.
        editor.identify("virtual:0", {});
        const auto start2 = readRequest();
        sendReply(start2["id"].toString(),
                  {{"active", true}, {"targets", QJsonArray{QJsonObject{{"id", "virtual:0"}}}}});
        QTRY_VERIFY(client.identifyActive());

        client.request("status", {}, [](const QJsonObject &, const QString &) {});
        const auto staleActiveStatus = readRequest();
        editor.identify("virtual:0", {});
        const auto stop2 = readRequest();
        QCOMPARE(stop2["method"].toString(), QString("identify.stop"));
        QVERIFY(!client.identifyActive());

        sendReply(staleActiveStatus["id"].toString(),
                  statusResult(true, QJsonArray{QJsonObject{{"id", "virtual:0"}}}));
        QTest::qWait(20);
        QVERIFY(!client.identifyActive());
        sendReply(stop2["id"].toString(), {{"active", false}, {"targets", QJsonArray{}}});
        QTest::qWait(20);
        QVERIFY(!client.identifyActive());
    }
};

int runIdentifyTests(int argc, char **argv)
{
    IdentifyTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "identify_tests.moc"
