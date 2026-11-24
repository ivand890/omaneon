// Source: original work for Omaneon; synthetic PCM and fake capture only.
#include "audioanalyzer.h"
#include "audiosource.h"
#include "daemon.h"
#include "virtualenumerator.h"
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>
#include <algorithm>
#include <cmath>
#include <limits>
#include <thread>
#include <vector>

namespace {
constexpr double Pi = 3.14159265358979323846;

std::vector<float> sine(int rate, double hz, int frames = AudioAnalyzer::FftSize)
{
    std::vector<float> pcm(frames);
    for (int i = 0; i < frames; ++i) {
        pcm[i] = float(0.5 * std::sin(2 * Pi * hz * i / rate));
    }
    return pcm;
}

class FakeAudioSleep final : public SleepNotifier
{
public:
    void inhibit() override {}
    void release() override {}
    void prepare(bool sleeping) { emit preparingForSleep(sleeping); }
};

struct CaptureState
{
    int starts = 0;
    int stops = 0;
    bool fail = false;
    AudioSource::Callback callback;
    AudioSource::Status status{AudioSource::State::Streaming, {}};
};

class FakeAudioSource final : public AudioSource
{
public:
    explicit FakeAudioSource(std::shared_ptr<CaptureState> state) : state(std::move(state)) {}
    bool start(Callback callback, QString *error) override
    {
        ++state->starts;
        state->callback = std::move(callback);
        if (state->fail) {
            *error = QStringLiteral("Synthetic start failure");
            return false;
        }
        return true;
    }
    void stop() override { ++state->stops; state->callback = {}; }
    Status status() const override { return state->status; }
private:
    std::shared_ptr<CaptureState> state;
};

void write(const QString &path, const QByteArray &data)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(data), data.size());
}

QByteArray effect(const QByteArray &properties, const QByteArray &value = "0")
{
    return "// Source: original work for Omaneon; synthetic audio test page.\n"
        "import QtQuick\nItem {\n readonly property string name: qsTr(\"Audio test\")\n"
        + properties + "\n Rectangle { anchors.fill: parent; color: Qt.rgba(" + value
        + ", " + value + ", " + value + ", 1) }\n}\n";
}

bool zeros(const AudioValues &values)
{
    return values.level == 0 && values.bass == 0 && values.mid == 0 && values.treble == 0
        && std::all_of(values.spectrum.begin(), values.spectrum.end(), [](double x) { return x == 0; });
}
}

class AudioTests : public QObject
{
    Q_OBJECT
    QTemporaryDir m_root;
    QByteArray m_config;
    QByteArray m_effects;
    QString m_effectPath;
private slots:
    void init()
    {
        m_config = qgetenv("OMANEON_CONFIG_DIR");
        m_effects = qgetenv("OMANEON_EFFECT_PATH");
        const auto path = m_root.filePath(QUuid::createUuid().toString());
        m_effectPath = path + "/effects";
        QVERIFY(QDir().mkpath(m_effectPath));
        qputenv("OMANEON_CONFIG_DIR", (path + "/config").toUtf8());
        qputenv("OMANEON_EFFECT_PATH", m_effectPath.toUtf8());
    }

    void cleanup()
    {
        for (const auto &entry : {qMakePair("OMANEON_CONFIG_DIR", m_config),
                                  qMakePair("OMANEON_EFFECT_PATH", m_effects)}) {
            if (entry.second.isNull()) {
                qunsetenv(entry.first);
            } else {
                qputenv(entry.first, entry.second);
            }
        }
    }

    void sineBands_data()
    {
        QTest::addColumn<int>("rate");
        QTest::addColumn<int>("bin");
        QTest::addColumn<int>("region");
        QTest::newRow("bass-48k") << 48000 << 6 << 0;
        QTest::newRow("mid-48k") << 48000 << 43 << 1;
        QTest::newRow("treble-48k") << 48000 << 341 << 2;
        QTest::newRow("mid-44k1") << 44100 << 48 << 1;
        QTest::newRow("treble-32k") << 32000 << 512 << 2;
    }

    void sineBands()
    {
        QFETCH(int, rate); QFETCH(int, bin); QFETCH(int, region);
        const double hz = double(bin) * rate / AudioAnalyzer::FftSize;
        const auto pcm = sine(rate, hz);
        write(m_effectPath + "/audio.qml", effect("property var audioSpectrum: []"));
        VirtualEnumerator enumerator{0};
        Daemon daemon(m_root.filePath("daemon.sock"), &enumerator, {});
        auto state = std::make_shared<CaptureState>();
        daemon.setAudioSource(std::make_unique<FakeAudioSource>(state));
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QVERIFY(daemon.selectEffect("audio", {}, &error));
        AudioAnalyzer analyzer;
        for (int i = 0; i < 16; ++i) {
            analyzer.add(pcm.data(), pcm.size(), rate);
            state->callback(pcm.data(), pcm.size(), 1, rate);
            const auto captured = daemon.audioValues();
            QCOMPARE(captured.spectrum, analyzer.values().spectrum);
            QCOMPARE(captured.level, analyzer.values().level);
        }
        const auto values = analyzer.values();
        const int expected = int(32 * std::log(hz / 30) / std::log(16000.0 / 30));
        QCOMPARE(int(std::max_element(values.spectrum.begin(), values.spectrum.end())
                     - values.spectrum.begin()), expected);
        QVERIFY(values.spectrum[expected] > 0.85);
        const std::array<double, 3> regions{values.bass, values.mid, values.treble};
        QCOMPARE(int(std::max_element(regions.begin(), regions.end()) - regions.begin()), region);
        QVERIFY(regions[region] > 0.85);
        QVERIFY(values.level > 0.8 && values.level < 1);
        for (double value : values.spectrum) {
            QVERIFY(value >= 0 && value <= 1 && std::isfinite(value));
        }
    }

    void lowSpectrumBands_data()
    {
        QTest::addColumn<double>("hz");
        QTest::newRow("band-0") << 33.0;
        QTest::newRow("band-1") << 40.0;
        QTest::newRow("band-3") << 60.0;
    }

    void lowSpectrumBands()
    {
        QFETCH(double, hz);
        const auto pcm = sine(48000, hz, AudioAnalyzer::FftSize * 16);
        AudioAnalyzer analyzer;
        analyzer.add(pcm.data(), pcm.size(), 48000);
        const int band = int(32 * std::log(hz / 30) / std::log(16000.0 / 30));
        QVERIFY2(analyzer.values().spectrum[band] > 0.75, "A low band without a bin must respond");
    }

    void statusStates()
    {
        write(m_effectPath + "/audio.qml", effect("property real audioLevel: 0"));
        write(m_effectPath + "/static.qml", effect(""));
        VirtualEnumerator enumerator{0};
        Daemon daemon(m_root.filePath("daemon.sock"), &enumerator, {});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        const auto audio = [&] {
            QJsonObject result;
            daemon.dispatch(R"({"id":1,"method":"status"})", [&](const QJsonObject &reply) {
                result = reply.value("result").toObject().value("audio").toObject();
            });
            return result;
        };
        QVERIFY(daemon.selectEffect("static", {}, &error));
        QCOMPARE(audio().value("state").toString(), QString("inactive"));
        QVERIFY(daemon.selectEffect("audio", {}, &error));
        QCOMPARE(audio().value("state").toString(), QString("unavailable"));
        QVERIFY(!audio().value("error").toString().isEmpty());
        auto state = std::make_shared<CaptureState>();
        state->fail = true;
        QTest::ignoreMessage(QtWarningMsg, "Cannot start audio capture: Synthetic start failure");
        daemon.setAudioSource(std::make_unique<FakeAudioSource>(state));
        QCOMPARE(audio().value("state").toString(), QString("unavailable"));
        QCOMPARE(audio().value("error").toString(), QString("Synthetic start failure"));
        state->fail = false;
        state->status.state = AudioSource::State::Connecting;
        daemon.setAudioSource(std::make_unique<FakeAudioSource>(state));
        QCOMPARE(audio().value("state").toString(), QString("connecting"));
        state->status.state = AudioSource::State::NoSink;
        QCOMPARE(audio().value("state").toString(), QString("no-sink"));
        QVERIFY(zeros(daemon.audioValues()));
        state->status.state = AudioSource::State::Streaming;
        const auto pcm = sine(48000, 1000);
        std::thread capture([&] { state->callback(pcm.data(), pcm.size(), 1, 48000); });
        capture.join();
        QCOMPARE(audio().value("state").toString(), QString("capturing"));
        QVERIFY(daemon.audioValues().level > 0);
        // Below -60 dBFS for 250 ms is silence, even while PCM keeps arriving.
        std::vector<float> quiet(2048, 0.0005f);
        for (int i = 0; i < 5; ++i) {
            state->callback(quiet.data(), quiet.size(), 1, 48000);
            QCOMPARE(audio().value("state").toString(), QString("capturing"));
        }
        state->callback(quiet.data(), quiet.size(), 1, 48000);
        QCOMPARE(audio().value("state").toString(), QString("silent"));
        QVERIFY(zeros(daemon.audioValues()));
        // Sound in opposite-phase channels still counts as capturing.
        std::vector<float> stereo(pcm.size() * 2);
        for (std::size_t i = 0; i < pcm.size(); ++i) {
            stereo[2 * i] = pcm[i];
            stereo[2 * i + 1] = -pcm[i];
        }
        state->callback(stereo.data(), pcm.size(), 2, 48000);
        QCOMPARE(audio().value("state").toString(), QString("capturing"));
        QVERIFY(zeros(daemon.audioValues()));
        QTest::qWait(270);
        QCOMPARE(audio().value("state").toString(), QString("no-sink"));
        state->callback(pcm.data(), pcm.size(), 1, 48000);
        QCOMPARE(audio().value("state").toString(), QString("capturing"));
        state->status.state = AudioSource::State::NoSink;
        QCOMPARE(audio().value("state").toString(), QString("no-sink"));
        QVERIFY(zeros(daemon.audioValues()));
        state->status = {AudioSource::State::Unavailable, QStringLiteral("Synthetic connection loss")};
        QCOMPARE(audio().value("state").toString(), QString("unavailable"));
        QCOMPARE(audio().value("error").toString(), QString("Synthetic connection loss"));
        QVERIFY(zeros(daemon.audioValues()));
        QVERIFY(daemon.m_renderer.animated());
        QVERIFY(daemon.m_frames.isActive());
        QVERIFY(daemon.selectEffect("static", {}, &error));
        QCOMPARE(audio().value("state").toString(), QString("inactive"));
        QVERIFY(!state->callback);
    }

    void silenceSmoothingAndChunking()
    {
        AudioAnalyzer silence;
        std::vector<float> quiet(AudioAnalyzer::FftSize);
        silence.add(quiet.data(), quiet.size(), 48000);
        QVERIFY(zeros(silence.values()));
        AudioAnalyzer whole, split;
        const auto pcm = sine(48000, 1000, AudioAnalyzer::FftSize * 8 + 51);
        whole.add(pcm.data(), pcm.size(), 48000);
        for (std::size_t start = 0; start < pcm.size(); start += 137) {
            split.add(pcm.data() + start, std::min<std::size_t>(137, pcm.size() - start), 48000);
        }
        QCOMPARE(whole.values().spectrum, split.values().spectrum);
        QCOMPARE(whole.values().level, split.values().level);
        const auto tone = sine(48000, 1000);
        AudioAnalyzer envelope;
        envelope.add(tone.data(), tone.size(), 48000);
        const double attack = envelope.values().level;
        QVERIFY(attack > 0 && attack < whole.values().level);
        envelope.add(quiet.data(), quiet.size(), 48000);
        const double released = envelope.values().level;
        QVERIFY(released > 0 && released < attack);
        QVERIFY(attack - released < attack);
        for (int i = 0; i < 100; ++i) {
            envelope.add(quiet.data(), quiet.size(), 48000);
        }
        QVERIFY(zeros(envelope.values()));
        whole.add(quiet.data(), quiet.size(), 44100);
        QVERIFY(zeros(whole.values()));
        whole.reset();
        QVERIFY(zeros(whole.values()));
        quiet[3] = std::numeric_limits<float>::quiet_NaN();
        quiet[4] = std::numeric_limits<float>::infinity();
        whole.add(quiet.data(), quiet.size(), 48000);
        QVERIFY(zeros(whole.values()));
    }

    void hostInputs_data()
    {
        QTest::addColumn<QString>("input");
        for (const auto &key : {"audioLevel", "audioBass", "audioMid", "audioTreble", "audioSpectrum"}) {
            QTest::newRow(key) << QString(key);
        }
    }

    void hostInputs()
    {
        QFETCH(QString, input);
        const bool spectrum = input == "audioSpectrum";
        const auto declaration = spectrum ? QByteArray("property var audioSpectrum: []")
            : "property real " + input.toUtf8() + ": 1";
        const auto expression = spectrum ? QByteArray("(audioSpectrum.length === 32 ? audioSpectrum[7] : 1)")
            : input.toUtf8();
        write(m_effectPath + "/audio.qml", effect(declaration, expression));
        EffectRenderer renderer;
        QString error;
        QVERIFY2(renderer.initialize(&error), qPrintable(error));
        renderer.discover({m_effectPath});
        QVERIFY2(renderer.load("audio", {}, &error), qPrintable(error));
        QVERIFY(renderer.usesAudio());
        QVERIFY(renderer.animated());
        QCOMPARE(renderer.render(0).pixelColor(100, 100), QColor(Qt::black));
        AudioValues values;
        values.level = values.bass = values.mid = values.treble = 0.5;
        values.spectrum[7] = 0.5;
        const auto color = renderer.render(1, values).pixelColor(100, 100);
        QVERIFY(std::abs(color.red() - 128) <= 1);
        QCOMPARE(color.red(), color.green());
        QCOMPARE(renderer.render(2).pixelColor(100, 100), QColor(Qt::black));
        write(m_effectPath + "/reserved.qml", effect(declaration
            + "\nreadonly property var parameters: [{property: \"" + input.toUtf8()
            + "\", label: qsTr(\"Reserved\"), type: \"number\", default: 0}]"));
        const auto entries = renderer.discover({m_effectPath});
        bool rejected = false;
        for (const auto &entry : entries) {
            if (entry.toObject()["id"] == "reserved") {
                rejected = entry.toObject()["error"].toString().contains("Invalid or duplicate parameter");
            }
        }
        QVERIFY(rejected);
        QVERIFY(!renderer.load("reserved", {}, &error));
        QCOMPARE(renderer.id(), QString("audio"));
    }

    void invalidInputTypes()
    {
        int i = 0;
        for (const auto &declaration : {"readonly property real audioLevel: 0", "property int audioBass: 0",
                "property string audioMid: ''", "property real audioSpectrum: 0",
                "readonly property var audioSpectrum: []"}) {
            write(m_effectPath + QString("/invalid%1.qml").arg(i++), effect(declaration));
        }
        EffectRenderer renderer;
        const auto entries = renderer.discover({m_effectPath});
        QCOMPARE(entries.size(), i);
        for (const auto &entry : entries) {
            QVERIFY(entry.toObject()["error"].toString().contains("Invalid audio host input"));
        }
    }

    void captureLifecycleAndFakePcm()
    {
        write(m_effectPath + "/audio.qml", effect("property real audioBass: 0", "audioBass"));
        write(m_effectPath + "/static.qml", effect(""));
        VirtualEnumerator enumerator{0};
        auto state = std::make_shared<CaptureState>();
        AudioSource::Callback oldCallback;
        {
            Daemon daemon(m_root.filePath("daemon.sock"), &enumerator, {});
            daemon.setAudioSource(std::make_unique<FakeAudioSource>(state));
            QString error;
            QVERIFY2(daemon.start(&error), qPrintable(error));
            QCOMPARE(state->starts, 0);
            QVERIFY(daemon.selectEffect("static", {}, &error));
            QCOMPARE(state->starts, 0);
            QVERIFY(daemon.selectEffect("audio", {}, &error));
            QCOMPARE(state->starts, 1);
            QVERIFY(zeros(daemon.audioValues()));
            const auto pcm = sine(48000, 140.625);
            std::vector<float> stereo(pcm.size() * 2);
            for (std::size_t i = 0; i < pcm.size(); ++i) {
                stereo[2 * i] = stereo[2 * i + 1] = pcm[i];
            }
            // Exercise the callback from a capture thread; no Qt/QML crosses it.
            std::thread capture([&] { state->callback(stereo.data(), pcm.size(), 2, 48000); });
            capture.join();
            daemon.renderFrame();
            const auto values = daemon.audioValues();
            QVERIFY(values.bass > 0.6);
            QVERIFY(values.bass > values.mid && values.bass > values.treble);
            QVERIFY(daemon.m_canvas.pixelColor(100, 100).red() > 150);
            QVERIFY(!daemon.selectEffect("missing", {}, &error));
            QCOMPARE(state->starts, 1);
            QCOMPARE(state->stops, 0);
            state->callback(nullptr, 0, 0, 0);
            QVERIFY(zeros(daemon.audioValues()));
            state->callback(pcm.data(), pcm.size(), 1, 48000);
            QVERIFY(daemon.audioValues().level > 0);
            QTest::qWait(270);
            QVERIFY(zeros(daemon.audioValues()));
            // Silence and a missing source both keep the audio effect out of idle.
            daemon.setIdlePolicy(1, 60000);
            QTest::qWait(120);
            QVERIFY(!daemon.m_idle);
            QVERIFY(daemon.m_frames.isActive());
            std::vector<float> quiet(AudioAnalyzer::FftSize);
            for (int i = 0; i < 100; ++i) {
                state->callback(quiet.data(), quiet.size(), 1, 48000);
                daemon.audioValues();
            }
            QVERIFY(zeros(daemon.audioValues()));
            oldCallback = state->callback;
            QVERIFY(daemon.selectEffect("static", {}, &error));
            QCOMPARE(state->stops, 1);
            QVERIFY(!state->callback);
            oldCallback(pcm.data(), pcm.size(), 1, 48000);
            QVERIFY(zeros(daemon.audioValues()));
            QVERIFY(daemon.selectEffect("audio", {}, &error));
            QCOMPARE(state->starts, 2);
            QVERIFY(zeros(daemon.audioValues()));
        }
        QCOMPARE(state->stops, 2);
        // A retained callback owns only its old mailbox, never the daemon.
        oldCallback(nullptr, 0, 0, 0);
    }

    void restoredEffectReplacementAndSuspend()
    {
        write(m_effectPath + "/audio.qml", effect("property real audioLevel: 0"));
        VirtualEnumerator enumerator{0};
        QString error;
        {
            Daemon saved(m_root.filePath("daemon.sock"), &enumerator, {});
            QVERIFY2(saved.start(&error), qPrintable(error));
            QVERIFY(saved.selectEffect("audio", {}, &error));
        }
        auto state = std::make_shared<CaptureState>();
        FakeAudioSleep sleep;
        Daemon restored(m_root.filePath("daemon.sock"), &enumerator, {});
        restored.setSleepNotifier(&sleep);
        restored.setResumePolicy(30, {});
        restored.setAudioSource(std::make_unique<FakeAudioSource>(state));
        QCOMPARE(state->starts, 0);
        QVERIFY2(restored.start(&error), qPrintable(error));
        QCOMPARE(state->starts, 1);
        QCOMPARE(restored.m_renderer.id(), QString("audio"));
        QVERIFY(restored.selectEffect("audio", {}, &error));
        QCOMPARE(state->stops, 1);
        QCOMPARE(state->starts, 2);
        sleep.prepare(true);
        QCOMPARE(state->stops, 2);
        QVERIFY(zeros(restored.audioValues()));
        QVERIFY(restored.selectEffect("audio", {}, &error));
        QCOMPARE(state->starts, 2);
        sleep.prepare(false);
        QCOMPARE(state->starts, 3);
        // Rendering wakes once the resume settle wait has reopened the devices.
        QTRY_VERIFY(restored.m_frames.isActive());
    }

    void absentFailedAndReplacedSource()
    {
        write(m_effectPath + "/audio.qml", effect("property real audioLevel: 1", "audioLevel"));
        VirtualEnumerator enumerator{0};
        Daemon daemon(m_root.filePath("daemon.sock"), &enumerator, {});
        QString error;
        QVERIFY2(daemon.start(&error), qPrintable(error));
        QVERIFY(daemon.selectEffect("audio", {}, &error));
        daemon.setIdlePolicy(1, 60000);
        QTest::qWait(120);
        QVERIFY(!daemon.m_idle);
        QVERIFY(daemon.m_frames.isActive());
        QVERIFY(zeros(daemon.audioValues()));
        QCOMPARE(daemon.m_renderer.render(0, daemon.audioValues()).pixelColor(100, 100), QColor(Qt::black));
        auto failed = std::make_shared<CaptureState>();
        failed->fail = true;
        QTest::ignoreMessage(QtWarningMsg, "Cannot start audio capture: Synthetic start failure");
        daemon.setAudioSource(std::make_unique<FakeAudioSource>(failed));
        QCOMPARE(failed->starts, 1);
        QCOMPARE(failed->stops, 1);
        QVERIFY(zeros(daemon.audioValues()));
        QVERIFY(daemon.m_renderer.animated());
        auto working = std::make_shared<CaptureState>();
        daemon.setAudioSource(std::make_unique<FakeAudioSource>(working));
        QCOMPARE(working->starts, 1);
        const auto pcm = sine(48000, 1000);
        working->callback(pcm.data(), pcm.size(), 1, 48000);
        QVERIFY(daemon.audioValues().level > 0);
        std::vector<float> quiet(AudioAnalyzer::FftSize * 10);
        working->callback(quiet.data(), quiet.size(), 1, 48000);
        QVERIFY(zeros(daemon.audioValues()));
        // Opposite stereo channels cancel during mono downmixing.
        std::vector<float> stereo(pcm.size() * 2);
        for (std::size_t i = 0; i < pcm.size(); ++i) {
            stereo[2 * i] = pcm[i];
            stereo[2 * i + 1] = -pcm[i];
        }
        working->callback(stereo.data(), pcm.size(), 2, 48000);
        QVERIFY(zeros(daemon.audioValues()));
        daemon.setAudioSource(nullptr);
        QCOMPARE(working->stops, 1);
        QVERIFY(zeros(daemon.audioValues()));
    }
};

int runAudioTests(int argc, char **argv)
{
    AudioTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "audio_tests.moc"
