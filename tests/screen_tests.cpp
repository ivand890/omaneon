// Source: original work for Omaneon; synthetic screen frames and virtual LEDs only.
#include "daemon.h"
#include "portalscreenhelpers.h"
#include "virtualenumerator.h"
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>
#include <spa/buffer/buffer.h>
#include <spa/param/video/raw.h>
#include <algorithm>
#include <atomic>
#include <sys/stat.h>
#include <thread>

namespace {
class FakeScreenSleep final : public SleepNotifier
{
public:
    void inhibit() override {}
    void release() override {}
    void prepare(bool sleeping) { emit preparingForSleep(sleeping); }
};

struct Capture
{
    int starts = 0;
    int stops = 0;
    bool fail = false;
    ScreenSource::Status status;
    ScreenSource::Callback callback;
};

class FakeScreenSource final : public ScreenSource
{
public:
    explicit FakeScreenSource(Capture &capture) : m_capture(capture) {}
    bool start(Callback callback, QString *error) override
    {
        ++m_capture.starts;
        m_capture.callback = std::move(callback);
        if (m_capture.fail) {
            *error = QStringLiteral("Synthetic start failure");
            return false;
        }
        return true;
    }
    void stop() override
    {
        ++m_capture.stops;
        m_capture.callback = {};
    }
    Status status() const override { return m_capture.status; }
private:
    Capture &m_capture;
};

QImage frame(QRgb color)
{
    QImage image(EffectRenderer::Width, EffectRenderer::Height, QImage::Format_RGB32);
    image.fill(color);
    return image;
}
}

class ScreenTests : public QObject
{
    Q_OBJECT
    QTemporaryDir m_root;
    QByteArray m_oldConfig;
    QByteArray m_oldEffects;

    static QJsonObject status(Daemon &daemon)
    {
        QJsonObject result;
        daemon.dispatch(R"({"id":1,"method":"status"})", [&](const QJsonObject &reply) {
            result = reply["result"].toObject()["screen"].toObject();
        });
        return result;
    }

private slots:
    void init()
    {
        m_oldConfig = qgetenv("OMANEON_CONFIG_DIR");
        m_oldEffects = qgetenv("OMANEON_EFFECT_PATH");
        QVERIFY(m_root.isValid());
        const auto config = m_root.filePath(QUuid::createUuid().toString());
        qputenv("OMANEON_CONFIG_DIR", config.toUtf8());
        qputenv("OMANEON_EFFECT_PATH", "");
    }

    void cleanup()
    {
        qputenv("OMANEON_CONFIG_DIR", m_oldConfig);
        if (m_oldEffects.isNull()) {
            qunsetenv("OMANEON_EFFECT_PATH");
        } else {
            qputenv("OMANEON_EFFECT_PATH", m_oldEffects);
        }
    }

    void statusAndBlackOutput()
    {
        QTemporaryDir runtime("/tmp/omo.XXXXXX");
        VirtualEnumerator enumerator{0};
        Capture capture;
        Daemon daemon(runtime.filePath("omaneon/daemon.sock"), &enumerator, {});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QCOMPARE(status(daemon)["state"], QJsonValue("inactive"));

        QVERIFY2(daemon.selectEffect("ambilight", {}, &error), qPrintable(error));
        QVERIFY(daemon.m_frames.isActive());
        QCOMPARE(status(daemon)["state"], QJsonValue("unavailable"));
        QVERIFY(!status(daemon)["error"].toString().isEmpty());
        const auto checkBlack = [&] {
            daemon.renderFrame();
            QCOMPARE(daemon.m_canvas.pixelColor(100, 100), QColor(Qt::black));
        };
        checkBlack();

        const auto binary = QCoreApplication::applicationDirPath() + "/../omaneon";
        for (const bool json : {false, true}) {
            QProcess cli;
            cli.setProcessChannelMode(QProcess::SeparateChannels);
            auto env = QProcessEnvironment::systemEnvironment();
            env.insert("XDG_RUNTIME_DIR", runtime.path());
            cli.setProcessEnvironment(env);
            cli.start(binary, json ? QStringList{"status", "--json"} : QStringList{"status"});
            QTRY_COMPARE(cli.state(), QProcess::NotRunning);
            QCOMPARE(cli.exitCode(), 0);
            const auto output = cli.readAllStandardOutput();
            if (json) {
                QCOMPARE(QJsonDocument::fromJson(output).object()["screen"].toObject(), status(daemon));
            } else {
                QVERIFY(output.contains("Screen: unavailable (No screen capture source is available.)"));
            }
        }

        capture.fail = true;
        daemon.setScreenSource(std::make_unique<FakeScreenSource>(capture));
        QCOMPARE(capture.stops, 1);
        QCOMPARE(status(daemon)["state"], QJsonValue("unavailable"));
        QCOMPARE(status(daemon)["error"], QJsonValue("Synthetic start failure"));
        checkBlack();

        capture.fail = false;
        daemon.setScreenSource(std::make_unique<FakeScreenSource>(capture));
        QCOMPARE(status(daemon)["state"], QJsonValue("requesting"));
        checkBlack();
        capture.status.state = ScreenSource::State::Streaming;
        capture.callback(frame(qRgb(255, 0, 0)));
        QCOMPARE(status(daemon)["state"], QJsonValue("capturing"));
        daemon.renderFrame();
        QCOMPARE(daemon.m_canvas.pixelColor(100, 100), QColor(Qt::red));

        capture.callback({});
        checkBlack();
        capture.callback(frame(qRgb(255, 0, 0)));
        daemon.renderFrame();
        QCOMPARE(daemon.m_canvas.pixelColor(100, 100), QColor(Qt::red));
        capture.status = {ScreenSource::State::Unavailable, QStringLiteral("Synthetic stream failure")};
        QCOMPARE(status(daemon)["state"], QJsonValue("unavailable"));
        QCOMPARE(status(daemon)["error"], QJsonValue("Synthetic stream failure"));
        checkBlack();

        capture.status.state = ScreenSource::State::Requesting;
        QVERIFY(daemon.selectEffect("ambilight", {}, &error));
        capture.status.state = ScreenSource::State::Denied;
        QCOMPARE(status(daemon), (QJsonObject{{"state", "denied"}}));
        checkBlack();
    }

    void mailboxLifecycleAndSampledLeds()
    {
        QTemporaryDir runtime("/tmp/omo.XXXXXX");
        QTemporaryDir plugins;
        QVERIFY(QFile::copy(QFINDTESTDATA("../plugins/virtual.js"), plugins.filePath("virtual.js")));
        VirtualEnumerator enumerator{1};
        FakeScreenSleep sleep;
        Capture capture;
        capture.status.state = ScreenSource::State::Streaming;
        const auto red = frame(qRgb(255, 0, 0));
        ScreenSource::Callback stale;
        QString error;
        {
            Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {plugins.path()});
            daemon.setSleepNotifier(&sleep);
            daemon.setScreenSource(std::make_unique<FakeScreenSource>(capture));
            QCOMPARE(capture.starts, 0);
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QCOMPARE(capture.starts, 0);
            QVERIFY(!daemon.m_screenBuffer);
            QVERIFY2(daemon.selectEffect("ambilight", {{"smoothing", 0}}, &error), qPrintable(error));
            QCOMPARE(capture.starts, 1);

            // Race mailbox reads against a producer. The final borrowed frame is
            // wider and taller than the canvas, and dies on the producer thread.
            std::atomic<bool> done{false};
            std::thread producer([&] {
                for (int i = 0; i < 24; ++i) {
                    capture.callback(red);
                }
                QImage image(1920, 1080, QImage::Format_RGB32);
                image.fill(Qt::blue);
                for (int y = 0; y < image.height(); ++y) {
                    auto *row = reinterpret_cast<QRgb *>(image.scanLine(y));
                    std::fill(row, row + image.width() / 2, qRgb(255, 0, 0));
                }
                capture.callback(image);
                image.fill(Qt::green);
                done = true;
            });
            while (!done) {
                daemon.screenFrame();
                std::this_thread::yield();
            }
            producer.join();
            QCOMPARE(daemon.screenFrame().size(), QSize(EffectRenderer::Width, EffectRenderer::Height));
            const auto expected = QByteArray::fromHex("a5ff0000ff00000000ff0000ff");
            QTRY_VERIFY(!enumerator.packets("virtual:0").isEmpty()
                        && enumerator.packets("virtual:0").last().bytes == expected);

            QVERIFY(!daemon.selectEffect("missing", {}, &error));
            QCOMPARE(capture.stops, 0);
            stale = capture.callback;
            sleep.prepare(true);
            QCOMPARE(capture.stops, 1);
            QVERIFY(!daemon.m_screenBuffer);
            QCOMPARE(status(daemon)["state"], QJsonValue("inactive"));
            sleep.prepare(false);
            QCOMPARE(capture.starts, 2);
            stale(red);
            QVERIFY(daemon.screenFrame().isNull());
            daemon.renderFrame();
            QCOMPARE(daemon.m_canvas.pixelColor(100, 100), QColor(Qt::black));

            QVERIFY(daemon.selectEffect("solid", {}, &error));
            QCOMPARE(capture.stops, 2);
            QVERIFY(!daemon.m_screenBuffer);
            sleep.prepare(true);
            sleep.prepare(false);
            QCOMPARE(capture.starts, 2);
            QVERIFY(daemon.selectEffect("ambilight", {}, &error));
            QCOMPARE(capture.starts, 3);
        }
        QCOMPARE(capture.stops, 3);
        stale(red);
        // The selection persists and starts capture on a fresh daemon.
        Daemon restored(runtime.filePath("daemon.sock"), &enumerator, {});
        restored.setScreenSource(std::make_unique<FakeScreenSource>(capture));
        QVERIFY2(restored.start(&error), qPrintable(error));
        QCOMPARE(capture.starts, 4);
        QVERIFY(restored.screenFrame().isNull());
    }

    void denialSurvivesResume()
    {
        QTemporaryDir runtime("/tmp/omo.XXXXXX");
        VirtualEnumerator enumerator{0};
        FakeScreenSleep sleep;
        Capture capture;
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
        daemon.setSleepNotifier(&sleep);
        daemon.setScreenSource(std::make_unique<FakeScreenSource>(capture));
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QVERIFY2(daemon.selectEffect("ambilight", {}, &error), qPrintable(error));
        QCOMPARE(capture.starts, 1);
        capture.status.state = ScreenSource::State::Denied;

        const auto edit = [&] {
            bool applied = false;
            daemon.dispatch(R"({"id":1,"method":"effect.set","params":{"id":"ambilight","parameters":{"saturation":0.5}}})",
                [&](const QJsonObject &reply) { applied = reply.contains("result"); });
            QVERIFY(applied);
            QCOMPARE(status(daemon)["state"], QJsonValue("denied"));
            QCOMPARE(capture.starts, 1);
        };
        edit();
        QCOMPARE(capture.stops, 0);
        for (int i = 0; i < 2; ++i) {
            sleep.prepare(true);
            QCOMPARE(status(daemon)["state"], QJsonValue("inactive"));
            sleep.prepare(false);
            QCOMPARE(status(daemon)["state"], QJsonValue("denied"));
            QCOMPARE(capture.starts, 1);
            QVERIFY(daemon.screenFrame().isNull());
        }
        QCOMPARE(capture.stops, 1);
        edit();
        QCOMPARE(capture.stops, 1);

        capture.status.state = ScreenSource::State::Requesting;
        QVERIFY2(daemon.selectEffect("ambilight", {}, &error), qPrintable(error));
        QCOMPARE(capture.starts, 2);
        QCOMPARE(status(daemon)["state"], QJsonValue("requesting"));
        capture.status.state = ScreenSource::State::Denied;
        sleep.prepare(true);
        sleep.prepare(false);
        QCOMPARE(capture.starts, 2);
        capture.status.state = ScreenSource::State::Requesting;
        daemon.setScreenSource(std::make_unique<FakeScreenSource>(capture));
        QCOMPARE(capture.starts, 3);
        QCOMPARE(status(daemon)["state"], QJsonValue("requesting"));
    }

    void sameEffectEditKeepsStreaming()
    {
        QTemporaryDir runtime("/tmp/omo.XXXXXX");
        VirtualEnumerator enumerator{0};
        Capture capture;
        capture.status.state = ScreenSource::State::Streaming;
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
        daemon.setScreenSource(std::make_unique<FakeScreenSource>(capture));
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QVERIFY2(daemon.selectEffect("ambilight", {}, &error), qPrintable(error));
        auto mailbox = daemon.m_screenBuffer;
        capture.callback(frame(qRgb(255, 0, 0)));

        bool applied = false;
        daemon.dispatch(R"({"id":1,"method":"effect.set","params":{"id":"ambilight","parameters":{"smoothing":0.5}}})",
            [&](const QJsonObject &reply) { applied = reply.contains("result"); });
        QVERIFY(applied);
        QCOMPARE(capture.starts, 1);
        QCOMPARE(capture.stops, 0);
        QCOMPARE(daemon.m_screenBuffer, mailbox);
        QCOMPARE(status(daemon)["state"], QJsonValue("capturing"));
        QCOMPARE(daemon.screenFrame().pixelColor(100, 100), QColor(Qt::red));
    }

    void profileKeepsStreaming()
    {
        QTemporaryDir runtime("/tmp/omo.XXXXXX");
        VirtualEnumerator enumerator{0};
        Capture capture;
        capture.status.state = ScreenSource::State::Streaming;
        Daemon daemon(runtime.filePath("daemon.sock"), &enumerator, {});
        daemon.setScreenSource(std::make_unique<FakeScreenSource>(capture));
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QVERIFY2(daemon.selectEffect("ambilight", {}, &error), qPrintable(error));
        const auto profile = [&](const QByteArray &action) {
            bool done = false;
            daemon.dispatch(R"({"id":1,"method":"profile.)" + action + R"(","params":{"name":"Film"}})",
                [&](const QJsonObject &reply) { done = reply.contains("result"); });
            return done;
        };
        QVERIFY(profile("save"));
        QVERIFY(profile("apply"));
        QCOMPARE(capture.starts, 1);
        QCOMPARE(capture.stops, 0);
        capture.status.state = ScreenSource::State::Denied;
        QVERIFY(profile("apply"));
        QCOMPARE(capture.starts, 2);
    }

    void portalOptionsAndResponses()
    {
        using namespace PortalScreen;
        QCOMPARE(createOptions("request", "session"),
                 (QVariantMap{{"handle_token", "request"}, {"session_handle_token", "session"}}));
        QCOMPARE(requestOptions("start"), (QVariantMap{{"handle_token", "start"}}));
        const QVariantMap options{{"handle_token", "select"}, {"types", 3u}, {"multiple", false},
                                  {"cursor_mode", 1u}, {"persist_mode", 2u}};
        QCOMPARE(selectOptions("select", {}), options);
        auto withToken = options;
        withToken.insert("restore_token", "previous-token");
        QCOMPARE(selectOptions("select", "previous-token"), withToken);
        QCOMPARE(selectOptions("select", QString(QChar::Null)), options);

        const QList<StreamEntry> monitor{{42, {{"source_type", 1u}, {"pipewire-serial", qulonglong(625)}}}};
        const QVariantMap response{{"streams", QVariant::fromValue(monitor)}, {"restore_token", "next-token"}};
        auto grant = startResult(0, response);
        QCOMPARE(grant.result, RequestResult::Granted);
        QVERIFY(grant.stream);
        QCOMPARE(grant.stream->node, 42u);
        QCOMPARE(grant.stream->serial, quint64(625));
        QCOMPARE(grant.restoreToken, QString("next-token"));
        QCOMPARE(startResult(1, response).result, RequestResult::Denied);
        QVERIFY(!startResult(1, response).stream);
        QVERIFY(startResult(1, response).restoreToken.isEmpty());
        QCOMPARE(startResult(2, response).result, RequestResult::Failed);
        QVERIFY(!startResult(2, response).stream);
        QVERIFY(!startResult(0, {}).stream);
        QVERIFY(!startResult(0, {{"streams", 42u}}).stream);

        for (const auto &invalid : {QList<StreamEntry>{}, QList<StreamEntry>{{0, {}}},
                                   QList<StreamEntry>{{42, {}}, {43, {}}}}) {
            QVERIFY(!startResult(0, {{"streams", QVariant::fromValue(invalid)}}).stream);
        }
        const auto window = QVariant::fromValue(QList<StreamEntry>{{42, {{"source_type", 2u}}}});
        QVERIFY(startResult(0, {{"streams", window}}).stream);
        const auto legacy = QVariant::fromValue(QList<StreamEntry>{{42, {}}});
        grant = startResult(0, {{"streams", legacy}});
        QVERIFY(grant.stream);
        QCOMPARE(grant.stream->serial, quint64(0));
        QVERIFY(grant.restoreToken.isEmpty());
    }

    void portalRestoreTokenFile()
    {
        using namespace PortalScreen;
        const auto path = m_root.filePath("state/omaneon/token");
        QVERIFY(takeRestoreToken(path).isEmpty());
        QVERIFY(saveRestoreToken(path, "previous-token"));
        struct stat info{};
        QCOMPARE(::stat(QFile::encodeName(path).constData(), &info), 0);
        QCOMPARE(info.st_mode & 07777, mode_t(0600));
        QCOMPARE(::stat(QFile::encodeName(QFileInfo(path).absolutePath()).constData(), &info), 0);
        QCOMPARE(info.st_mode & 07777, mode_t(0700));

        QFile oldFile(path);
        QVERIFY(oldFile.open(QIODevice::ReadOnly));
        QVERIFY(saveRestoreToken(path, "replacement-token"));
        QCOMPARE(QJsonDocument::fromJson(oldFile.readAll()).object().value("restore_token").toString(),
                 QString("previous-token"));
        QCOMPARE(::stat(QFile::encodeName(path).constData(), &info), 0);
        QCOMPARE(info.st_mode & 07777, mode_t(0600));

        // Simulate a restore with a stale token. The backend can prompt again
        // during that same request and return a fresh token if consent is granted.
        const auto options = selectOptions("select", takeRestoreToken(path));
        QCOMPARE(options.value("restore_token").toString(), QString("replacement-token"));
        QVERIFY(takeRestoreToken(path).isEmpty());
        QVERIFY(!selectOptions("select-again", takeRestoreToken(path)).contains("restore_token"));
        const auto monitor = QVariant::fromValue(QList<StreamEntry>{{42, {}}});
        const auto grant = startResult(0, {{"streams", monitor}, {"restore_token", "fresh-token"}});
        QVERIFY(grant.stream);
        QVERIFY(saveRestoreToken(path, grant.restoreToken));
        QCOMPARE(takeRestoreToken(path), QString("fresh-token"));

        QVERIFY(saveRestoreToken(path, "valid-token"));
        QFile garbled(path);
        QVERIFY(garbled.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(garbled.write("{broken-json"), 12);
        garbled.close();
        QVERIFY(takeRestoreToken(path).isEmpty());
        QVERIFY(!QFile::exists(path));
    }

    void portalRestoreTokenPath()
    {
        const QByteArray systemd = qgetenv("STATE_DIRECTORY");
        const QByteArray xdg = qgetenv("XDG_STATE_HOME");
        const auto restore = qScopeGuard([&] {
            systemd.isNull() ? qunsetenv("STATE_DIRECTORY") : qputenv("STATE_DIRECTORY", systemd);
            xdg.isNull() ? qunsetenv("XDG_STATE_HOME") : qputenv("XDG_STATE_HOME", xdg);
        });
        qputenv("STATE_DIRECTORY", m_root.filePath("service").toUtf8());
        qputenv("XDG_STATE_HOME", m_root.filePath("state").toUtf8());
        QCOMPARE(PortalScreen::defaultTokenPath(), m_root.filePath("service/screen-restore-token"));
        qunsetenv("STATE_DIRECTORY");
        QCOMPARE(PortalScreen::defaultTokenPath(), m_root.filePath("state/omaneon/screen-restore-token"));
        qputenv("XDG_STATE_HOME", "relative");
        QCOMPARE(PortalScreen::defaultTokenPath(), QDir::home().filePath(".local/state/omaneon/screen-restore-token"));
    }

    void portalPixelFormatsAndStride_data()
    {
        QTest::addColumn<uint>("format");
        QTest::addColumn<QByteArray>("pixel");
        QTest::addColumn<QColor>("expected");
        QTest::newRow("BGRx") << uint(SPA_VIDEO_FORMAT_BGRx) << QByteArray::fromHex("33221100") << QColor(17, 34, 51);
        QTest::newRow("BGRA") << uint(SPA_VIDEO_FORMAT_BGRA) << QByteArray::fromHex("33221180") << QColor(17, 34, 51, 128);
        QTest::newRow("RGBx") << uint(SPA_VIDEO_FORMAT_RGBx) << QByteArray::fromHex("11223300") << QColor(17, 34, 51);
        QTest::newRow("RGBA") << uint(SPA_VIDEO_FORMAT_RGBA) << QByteArray::fromHex("11223380") << QColor(17, 34, 51, 128);
    }

    void portalPixelFormatsAndStride()
    {
        QFETCH(uint, format);
        QFETCH(QByteArray, pixel);
        QFETCH(QColor, expected);
        alignas(4) uchar data[32]{};
        QCOMPARE(pixel.size(), 4);
        for (int i = 0; i < 4; ++i) {
            data[4 + i] = data[20 + i] = uchar(pixel.at(i));
        }
        spa_chunk chunk{4, 24, 12, 0};
        spa_data plane{SPA_DATA_MemFd, 0, -1, 0, sizeof(data), data, &chunk};
        const spa_buffer buffer{0, 1, nullptr, &plane};
        spa_video_info_raw info{};
        info.format = spa_video_format(format);
        info.size = {2, 2};
        const auto borrowed = PortalScreen::screenImage(buffer, info);
        QCOMPARE(borrowed.constBits(), data + 4);
        QCOMPARE(borrowed.bytesPerLine(), 12);
        QCOMPARE(borrowed.pixelColor(0, 0), expected);
        QCOMPARE(borrowed.pixelColor(1, 1), expected);

        chunk.size = 20; // Last row has no padding available to QImage.
        const auto packed = PortalScreen::screenImage(buffer, info);
        QCOMPARE(packed.bytesPerLine(), 8);
        QCOMPARE(packed.pixelColor(1, 1), expected);
        chunk.size = 19;
        QVERIFY(PortalScreen::screenImage(buffer, info).isNull());
        chunk.size = 24;
        chunk.stride = 4;
        QVERIFY(PortalScreen::screenImage(buffer, info).isNull());
        chunk.stride = 12;
        plane.type = SPA_DATA_DmaBuf;
        QVERIFY(PortalScreen::screenImage(buffer, info).isNull());
    }

    void portalCropAndTransform()
    {
        alignas(4) uchar pixels[]{255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255};
        spa_chunk chunk{0, sizeof(pixels), 12, 0};
        spa_data plane{SPA_DATA_MemPtr, 0, -1, 0, sizeof(pixels), pixels, &chunk};
        spa_meta_region crop{{{1, 0}, {2, 1}}};
        spa_meta_videotransform transform{SPA_META_TRANSFORMATION_90};
        spa_meta metadata[]{{SPA_META_VideoCrop, sizeof(crop), &crop},
                            {SPA_META_VideoTransform, sizeof(transform), &transform}};
        const spa_buffer buffer{2, 1, metadata, &plane};
        spa_video_info_raw info{};
        info.format = SPA_VIDEO_FORMAT_RGBA;
        info.size = {3, 1};
        const auto image = PortalScreen::screenImage(buffer, info);
        QCOMPARE(image.size(), QSize(1, 2));
        QCOMPARE(image.pixelColor(0, 0), QColor(Qt::blue));
        QCOMPARE(image.pixelColor(0, 1), QColor(Qt::green));
        transform.transform = SPA_META_TRANSFORMATION_Flipped90;
        QCOMPARE(PortalScreen::screenImage(buffer, info).pixelColor(0, 0), QColor(Qt::green));
        crop.region.size.width = 3;
        QVERIFY(PortalScreen::screenImage(buffer, info).isNull());
    }

    void declaredInputAndParameters()
    {
        QTemporaryDir dir;
        const auto write = [&](const QString &id, const QByteArray &declaration) {
            QFile effect(dir.filePath(id + ".qml"));
            QVERIFY(effect.open(QIODevice::WriteOnly));
            QVERIFY(effect.write("import QtQuick\nItem { readonly property string name: qsTr(\"Test\");\n"
                                 + declaration + "\n}") > 0);
        };
        write("valid", "property var screen: null");
        write("type", "property url screen: ''");
        write("readonly", "readonly property var screen: null");
        write("reserved", R"(property var screen: null
            readonly property var parameters: [
                {property: "screen", label: qsTr("Screen"), type: "number", default: 0}
            ])");

        EffectRenderer renderer;
        QString error;
        QVERIFY2(renderer.initialize(&error), qPrintable(error));
        const auto entries = renderer.discover({dir.path(), ":/effects"});
        const auto errorFor = [&](const QString &id) {
            for (const auto &entry : entries) {
                if (entry.toObject()["id"] == id) {
                    return entry.toObject()["error"].toString();
                }
            }
            return QString{};
        };
        QVERIFY(errorFor("type").contains("Invalid screen host input"));
        QVERIFY(errorFor("readonly").contains("Invalid screen host input"));
        QVERIFY(errorFor("reserved").contains("Invalid or duplicate parameter"));
        QVERIFY2(renderer.load("valid", {}, &error), qPrintable(error));
        QVERIFY(renderer.usesScreen());
        QVERIFY(renderer.animated());

        const auto blue = frame(qRgb(0, 0, 255));
        const auto red = frame(qRgb(255, 0, 0));
        QVERIFY2(renderer.load("ambilight", {{"saturation", 0}}, &error), qPrintable(error));
        const auto gray = renderer.render(0, {}, blue).pixelColor(100, 100);
        QVERIFY(gray.red() > 0 && gray.red() < 255);
        QCOMPARE(gray.red(), gray.green());
        QCOMPARE(gray.green(), gray.blue());

        const auto transition = [&] {
            if (!renderer.load("ambilight", {{"smoothing", 0.5}}, &error)) {
                return QImage{};
            }
            renderer.render(1, {}, red);
            renderer.render(10, {}, red);
            renderer.render(10.1, {}, blue);
            return renderer.render(10.5, {}, blue);
        };
        const auto blended = transition();
        QVERIFY(!blended.isNull());
        const auto color = blended.pixelColor(100, 100);
        QVERIFY(color.red() > 0 && color.red() < 255);
        QVERIFY(color.blue() > 0 && color.blue() < 255);
        QCOMPARE(transition(), blended);
        QCOMPARE(renderer.render(10.5, {}, blue.copy()), blended);
        QCOMPARE(renderer.render(20, {}, blue).pixelColor(100, 100), QColor(Qt::blue));
        QCOMPARE(renderer.render(20.1).pixelColor(100, 100), QColor(Qt::black));
    }
};

int runScreenTests(int argc, char **argv)
{
    ScreenTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "screen_tests.moc"
