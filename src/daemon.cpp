#include "daemon.h"
#include "cli.h"
#include "parameters.h"
#include "theme.h"
#include "sampler.h"
#include "virtualenumerator.h"
#include "hidrawenumerator.h"
#include "compositeenumerator.h"
#include "smbusenumerator.h"
#include "hostconfig.h"
#include "effectfiles.h"
#include <QCoreApplication>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QPainter>
#include <QPointer>
#include <QRegularExpression>
#include <QUuid>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

static constexpr int MaxCustomNames = 1024;
static constexpr int MaxNamesPerDevice = 256;
static constexpr int MaxDeviceShapes = 1024;
static constexpr int MaxZoneShapes = 1024;
static constexpr int MaxShapesPerDevice = 256;

// Each session owns a bounded interleaved mailbox. The capture thread only
// copies; sanitizing, downmixing, silence detection, FFT and QML stay here.
struct Daemon::AudioBuffer
{
    static constexpr std::size_t Capacity = AudioAnalyzer::FftSize * 4;
    std::mutex mutex;
    std::array<float, Capacity * 64> pcm;
    std::size_t size = 0;
    std::size_t next = 0;
    int rate = 0;
    int channels = 0;
    bool discontinuity = false;

    void push(const float *data, std::size_t frames, int channelCount, int sampleRate)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!data || channelCount <= 0 || channelCount > 64 || sampleRate <= 0 || sampleRate > 768000) {
            size = next = 0;
            rate = channels = 0;
            discontinuity = true;
            return;
        }
        if (rate != sampleRate || channels != channelCount || frames > Capacity - size) {
            // Drop old samples on overflow instead of accumulating capture latency.
            size = next = 0;
            discontinuity = true;
        }
        rate = sampleRate;
        channels = channelCount;
        const auto count = std::min(frames, Capacity);
        const auto first = std::min(count, Capacity - next);
        data += (frames - count) * channels;
        std::memcpy(pcm.data() + next * channels, data, first * channels * sizeof(float));
        std::memcpy(pcm.data(), data + first * channels, (count - first) * channels * sizeof(float));
        next = (next + count) % Capacity;
        size += count;
    }
};

struct Daemon::ScreenBuffer
{
    std::mutex mutex;
    QImage latest;

    void copy(const QImage &frame)
    {
        QImage canvas;
        if (!frame.isNull()) {
            // Copy borrowed pixels directly onto a canvas-sized image.
            canvas = QImage(EffectRenderer::Width, EffectRenderer::Height, QImage::Format_RGB32);
            canvas.fill(Qt::black);
            QPainter painter(&canvas);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(canvas.rect(), frame, frame.rect());
        }
        std::lock_guard<std::mutex> lock(mutex);
        latest = std::move(canvas);
    }
};

QString daemonSocketPath()
{
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    return runtime.isEmpty() ? QString() : runtime + "/omaneon/daemon.sock";
}

static QJsonObject failure(const QJsonValue &id, const QString &code, const QString &message)
{
    return {{"id", id}, {"error", QJsonObject{{"code", code}, {"message", message}}}};
}

struct ZoneLabels
{
    QJsonObject editable;
    QJsonObject remembered;
};

static ZoneLabels zoneLabels(const QString &id, const QJsonObject &device, const QJsonObject &saved,
                             const Layout &layout, const QMap<QString, Shape> &shapes,
                             const QJsonObject &custom)
{
    // A plugin can omit empty zones. Their labels still validate saved records on
    // restart, but only currently reported zones may be edited while connected.
    ZoneLabels labels;
    for (const auto &value : device.value("zones").toArray()) {
        const auto zone = value.toObject();
        labels.editable.insert(zone.value("id").toString(), zone.value("name"));
    }
    labels.remembered = device.isEmpty() ? saved : labels.editable;
    const auto remember = [&](const QString &key) {
        if (!labels.remembered.contains(key)) {
            labels.remembered.insert(key, saved.value(key).toString(key));
        }
    };
    for (const auto &key : layout.zones.value(id).placements.keys() + shapes.keys() + custom.keys()) {
        remember(key);
    }
    // Automatic zones may have no other record to validate these targets on restart.
    const auto rememberTargets = [&](const auto &targets) {
        for (const auto &target : targets) {
            if (target.device == id && !target.zone.isEmpty()) {
                remember(target.zone);
            }
        }
    };
    rememberTargets(layout.hidden);
    rememberTargets(layout.order);
    for (const auto &group : layout.groups) {
        rememberTargets(group.members);
    }
    if (device.isEmpty()) {
        labels.editable = labels.remembered;
    }
    return labels;
}

Daemon::Daemon(const QString &socketPath, QObject *parent)
    : Daemon(socketPath, nullptr, DeviceManager::pluginPaths(), parent)
{
}

Daemon::Daemon(const QString &socketPath, DeviceEnumerator *enumerator, const QStringList &pluginPaths,
               QObject *parent)
    : QObject(parent), m_path(socketPath)
{
    m_targetFps = HostConfig::framesPerSecond(HostConfig::directory());
    if (!enumerator) {
        bool valid = false;
        const int count = qEnvironmentVariableIntValue("OMANEON_VIRTUAL_DEVICES", &valid);
        QList<DeviceEnumerator *> children{
            new VirtualEnumerator(valid ? qMax(0, count) : 0), new HidrawEnumerator};
        HostConfig::addSmbus(&children, HostConfig::directory(), [] { return new SmbusEnumerator; });
        m_ownedEnumerator = std::make_unique<CompositeEnumerator>(children);
        enumerator = m_ownedEnumerator.get();
    }
    const auto layoutState = m_layoutSettings.state();
    QString layoutError;
    Layout::fromJson(layoutState.value("placements").toObject(), &m_layout, &layoutError);
    if (layoutState.contains("zones")) {
        if (!layoutState.value("zones").isObject()
            || !Layout::zonesFromJson(layoutState.value("zones").toObject(), &m_layout.zones, &layoutError)) {
            m_layoutSettings.backup();
            qWarning().noquote() << tr("Invalid saved zone layout; keeping the valid placements: %1")
                .arg(layoutError);
        }
    }
    if (!m_layout.loadGroups(layoutState)) {
        m_layoutSettings.backup();
        qWarning().noquote() << tr("Invalid saved groups. Keeping valid groups and placements.");
    }
    if (!m_layout.loadOrder(layoutState)) {
        m_layoutSettings.backup();
        qWarning().noquote() << tr("Invalid saved stacking order. Keeping valid order and placements.");
    }
    if (!m_layout.loadHidden(layoutState)) {
        m_layoutSettings.backup();
        qWarning().noquote() << tr("Invalid saved hidden items. Keeping valid hidden items and placements.");
    }
    const auto custom = layoutState.value("customZoneNames");
    const auto stored = custom.toObject();
    int count = 0;
    for (auto it = stored.begin(); it != stored.end(); ++it) {
        const auto labels = it.value().toObject();
        const auto known = layoutState.value("zoneNames").toObject().value(it.key()).toObject();
        const auto placements = m_layout.zones.value(it.key()).placements;
        QJsonObject valid;
        for (auto z = labels.begin(); z != labels.end(); ++z) {
            const auto name = z.value().toString();
            if (count < MaxCustomNames && valid.size() < MaxNamesPerDevice
                && !it.key().isEmpty() && !z.key().isEmpty() && z.key().size() <= 64
                && (known.value(z.key()).isString() || placements.contains(z.key()))
                && Profiles::validName(name) && name == name.trimmed()) {
                valid.insert(z.key(), name);
                ++count;
            }
        }
        if (!valid.isEmpty()) {
            m_customZoneNames.insert(it.key(), valid);
        }
    }
    if (!custom.isUndefined() && custom != m_customZoneNames) {
        m_layoutSettings.backup();
        qWarning().noquote() << tr("Invalid saved zone names. Keeping valid names and placements.");
    }
    const auto storedDeviceShapes = layoutState.value("shapes");
    if (!storedDeviceShapes.isUndefined()) {
        bool invalid = !storedDeviceShapes.isObject();
        const auto obj = storedDeviceShapes.toObject();
        const auto names = layoutState.value("names").toObject();
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            Shape shape;
            if (m_deviceShapes.size() < MaxDeviceShapes && !it.key().isEmpty()
                && (names.value(it.key()).isString() || m_layout.placements.contains(it.key()))
                && Shape::fromJson(it.value(), &shape) && !shape.isDefault()) {
                m_deviceShapes.insert(it.key(), shape);
            } else {
                invalid = true;
            }
        }
        if (invalid) {
            m_layoutSettings.backup();
            qWarning().noquote() << tr("Invalid saved device shapes. Keeping valid shapes and placements.");
        }
    }
    const auto storedZoneShapes = layoutState.value("zoneShapes");
    if (!storedZoneShapes.isUndefined()) {
        bool invalid = !storedZoneShapes.isObject();
        const auto obj = storedZoneShapes.toObject();
        int shapeCount = 0;
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            if (it.key().isEmpty() || !it.value().isObject() || it.value().toObject().isEmpty()) {
                invalid = true;
                continue;
            }
            const auto entries = it.value().toObject();
            const auto known = layoutState.value("zoneNames").toObject().value(it.key()).toObject();
            const auto placements = m_layout.zones.value(it.key()).placements;
            QMap<QString, Shape> valid;
            for (auto z = entries.begin(); z != entries.end(); ++z) {
                Shape shape;
                if (shapeCount < MaxZoneShapes && valid.size() < MaxShapesPerDevice
                    && !z.key().isEmpty() && z.key().size() <= 64
                    && (known.value(z.key()).isString() || placements.contains(z.key()))
                    && Shape::fromJson(z.value(), &shape) && !shape.isDefault()) {
                    valid.insert(z.key(), shape);
                    ++shapeCount;
                } else {
                    invalid = true;
                }
            }
            if (!valid.isEmpty()) {
                m_zoneShapes.insert(it.key(), std::move(valid));
            }
        }
        if (invalid) {
            m_layoutSettings.backup();
            qWarning().noquote() << tr("Invalid saved zone shapes. Keeping valid shapes and placements.");
        }
    }
    m_devices = std::make_unique<DeviceManager>(enumerator, pluginPaths);
    const auto savedOutput = m_settings.state().value("output").toObject();
    for (auto it = savedOutput.begin(); it != savedOutput.end(); ++it) {
        if (OutputCorrection::valid(it.key(), it.value())) {
            m_output.insert(it.key(), it.value());
        }
    }
    QJsonObject overrides;
    const auto savedDevices = savedOutput.value("devices").toObject();
    for (auto it = savedDevices.begin(); it != savedDevices.end(); ++it) {
        QJsonObject values;
        const auto saved = it.value().toObject();
        for (auto v = saved.begin(); v != saved.end(); ++v) {
            if (OutputCorrection::valid(v.key(), v.value())) {
                values.insert(v.key(), v.value());
            }
        }
        if (!values.isEmpty()) {
            overrides.insert(it.key(), values);
        }
    }
    m_output.insert("devices", overrides);
    m_activeProfile = m_settings.state().value("activeProfile").toString();
    if (m_profiles.get(m_activeProfile).isEmpty()) {
        m_activeProfile.clear();
    }
    m_effectValues = m_settings.state().value("effects").toObject();
    m_deviceValues = m_settings.state().value("devices").toObject();
    connect(m_devices.get(), &DeviceManager::changed, this, &Daemon::restoreDevices);
    connect(m_devices.get(), &DeviceManager::changed, this, [this] {
        if (m_identify.prune(m_devices->devices(), monotonicMs())) {
            scheduleIdentifyTimer();
        }
    });
    connect(m_devices.get(), &DeviceManager::changed, this, &Daemon::wake);
    m_renderer.setTheme(m_theme.palette());
    m_color = QColor(m_theme.accent());
    connect(&m_theme, &Theme::changed, this, [this] {
        m_renderer.setTheme(m_theme.palette());
        if (m_renderer.id() == "solid") {
            m_color = QColor(m_renderer.state().value("parameters").toArray().first()
                             .toObject().value("value").toString());
        }
        wake();
    });
    connect(&m_frames, &QTimer::timeout, this, &Daemon::renderFrame);
    m_frames.setSingleShot(true);
    m_frames.setTimerType(Qt::PreciseTimer);
    m_refresh.setSingleShot(true);
    connect(&m_refresh, &QTimer::timeout, this, &Daemon::wake);
    m_identifyTimer.setSingleShot(true);
    m_identifyTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_identifyTimer, &QTimer::timeout, this, &Daemon::onIdentifyTimer);
    if (m_ownedEnumerator) {
        setSleepNotifier(new LogindSleepNotifier(this));
    }
    registerMethods();
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (auto *socket = m_server.nextPendingConnection()) {
            socket->setReadBufferSize(MaxLine + 2);
            auto buffer = std::make_shared<QByteArray>();
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QLocalSocket::readyRead, this, [this, socket, buffer] {
                buffer->append(socket->readAll());
                while (!buffer->isEmpty()) {
                    const qsizetype newline = buffer->indexOf('\n');
                    if (newline > MaxLine || (newline < 0 && buffer->size() > MaxLine)) {
                        const auto error = failure(QJsonValue::Null, "line_too_long",
                                                   tr("Request exceeds 1 MiB."));
                        socket->write(QJsonDocument(error).toJson(QJsonDocument::Compact) + '\n');
                        socket->disconnectFromServer();
                        buffer->clear();
                        return;
                    }
                    if (newline < 0) {
                        return;
                    }
                    const QByteArray line = buffer->left(newline);
                    buffer->remove(0, newline + 1);
                    // Property replies can outlive both the request and its connection.
                    dispatch(line, [guard = QPointer<QLocalSocket>(socket)](const QJsonObject &response) {
                        if (guard && guard->state() == QLocalSocket::ConnectedState) {
                            guard->write(QJsonDocument(response).toJson(QJsonDocument::Compact) + '\n');
                        }
                    }, socket);
                }
            });
        }
    });
}

Daemon::~Daemon()
{
    m_frames.stop();
    m_refresh.stop();
    m_identifyTimer.stop();
    for (const auto &subscriber : m_previewSubscribers) {
        disconnect(subscriber.bytesWritten);
        disconnect(subscriber.disconnected);
        disconnect(subscriber.destroyed);
    }
    m_previewSubscribers.clear();
    stopAudio();
    stopScreen();
    m_server.close();
    m_devices->shutdown();
    m_settings.flush();
}

bool Daemon::start(QString *error)
{
    if (m_path.isEmpty()) {
        *error = tr("XDG_RUNTIME_DIR is not set.");
        return false;
    }
    const QString directory = QFileInfo(m_path).absolutePath();
    if (!QDir().mkpath(directory)) {
        *error = tr("Cannot create socket directory.");
        return false;
    }
    struct stat info {};
    // Refuse symlinks and foreign directories before changing permissions.
    if (::lstat(QFile::encodeName(directory).constData(), &info) || !S_ISDIR(info.st_mode)
        || info.st_uid != ::getuid() || ::chmod(QFile::encodeName(directory).constData(), 0700)) {
        *error = tr("Socket directory must be owned by the current user.");
        return false;
    }
    m_lock = std::make_unique<QLockFile>(m_path + ".lock");
    m_lock->setStaleLockTime(0);
    if (!m_lock->tryLock()) {
        *error = tr("Another daemon owns the control socket.");
        return false;
    }
    QLocalSocket probe;
    probe.connectToServer(m_path);
    if (probe.waitForConnected(250)) {
        *error = tr("A daemon is already listening on the control socket.");
        m_lock.reset();
        return false;
    }
    if (probe.error() != QLocalSocket::ServerNotFoundError
        && probe.error() != QLocalSocket::ConnectionRefusedError) {
        *error = tr("Cannot check the existing control socket: %1").arg(probe.errorString());
        m_lock.reset();
        return false;
    }
    if (QFileInfo::exists(m_path) && !QLocalServer::removeServer(m_path)) {
        *error = tr("Cannot remove stale control socket.");
        m_lock.reset();
        return false;
    }
    if (!m_server.listen(m_path)) {
        *error = m_server.errorString();
        m_lock.reset();
        return false;
    }
    if (!m_renderer.initialize(error)) {
        m_server.close();
        return false;
    }
    auto paths = EffectRenderer::effectPaths();
    const QString userEffects = EffectRenderer::userEffectPath();
    paths.append(":/effects");
    m_renderer.discover(paths, userEffects);
    const auto savedId = m_settings.state().value("activeEffect").toString("solid");
    if (!selectEffect(savedId, {}, error)) {
        qWarning().noquote() << tr("Cannot restore effect: %1").arg(*error);
        m_renderer.loadFallback(error);
        // The fallback borrows the solid effect's ID; keep the values remembered for the real one.
        const auto remembered = m_effectValues;
        effectLoaded(false);
        m_effectValues = remembered;
    }
    updateCanvas(m_renderer.render(0, audioValues(), screenFrame()));
    m_uptime.start();
    m_frameRate.reset(0);
    m_devices->start();
    m_frames.start((1000 + m_targetFps - 1) / m_targetFps);
    return true;
}

void Daemon::setFrameSource(FrameSource source)
{
    m_frameSource = std::move(source);
    wake();
}

void Daemon::setAudioSource(std::unique_ptr<AudioSource> source)
{
    stopAudio();
    m_audioSource = std::move(source);
    restartAudio();
    wake();
}

void Daemon::stopAudio()
{
    if (m_audioBuffer) {
        m_audioSource->stop();
        m_audioBuffer.reset();
    }
    m_audioAnalyzer.reset();
    m_audioLastData.invalidate();
    m_audioQuietSeconds = 0;
    m_audioHasSignal = m_audioReceived = false;
    m_audioStartError.clear();
}

void Daemon::restartAudio()
{
    stopAudio();
    if (!m_audioSource || !m_renderer.usesAudio() || m_sleeping) {
        return;
    }
    auto buffer = std::make_shared<AudioBuffer>();
    QString error;
    if (!m_audioSource->start([buffer](const float *data, std::size_t frames, int channels, int rate) {
        buffer->push(data, frames, channels, rate);
    }, &error)) {
        m_audioSource->stop();
        m_audioStartError = error.isEmpty() ? tr("Audio capture could not start.") : error;
        qWarning().noquote() << tr("Cannot start audio capture: %1").arg(error);
        return;
    }
    m_audioBuffer = std::move(buffer);
}

AudioValues Daemon::audioValues()
{
    if (!m_audioBuffer) {
        return {};
    }
    std::vector<float> interleaved;
    int rate, channels;
    bool discontinuity;
    {
        std::lock_guard<std::mutex> lock(m_audioBuffer->mutex);
        rate = m_audioBuffer->rate;
        channels = m_audioBuffer->channels;
        discontinuity = m_audioBuffer->discontinuity;
        const auto size = m_audioBuffer->size;
        const auto first = (m_audioBuffer->next + AudioBuffer::Capacity - size) % AudioBuffer::Capacity;
        const auto count = std::min(size, AudioBuffer::Capacity - first);
        interleaved.resize(size * channels);
        if (size) {
            std::memcpy(interleaved.data(), m_audioBuffer->pcm.data() + first * channels,
                        count * channels * sizeof(float));
            std::memcpy(interleaved.data() + count * channels, m_audioBuffer->pcm.data(),
                        (size - count) * channels * sizeof(float));
        }
        m_audioBuffer->size = 0;
        m_audioBuffer->discontinuity = false;
    }
    const auto sourceState = m_audioSource->status().state;
    if (discontinuity || sourceState != AudioSource::State::Streaming) {
        m_audioAnalyzer.reset();
        m_audioQuietSeconds = 0;
        m_audioHasSignal = false;
        m_audioLastData.invalidate();
        if (sourceState != AudioSource::State::Streaming) {
            return {};
        }
    }
    if (!interleaved.empty()) {
        std::vector<float> mono(interleaved.size() / channels);
        for (std::size_t frame = 0; frame < mono.size(); ++frame) {
            double sum = 0;
            bool loud = false;
            for (int channel = 0; channel < channels; ++channel) {
                const float raw = interleaved[frame * channels + channel];
                const float sample = std::isfinite(raw) ? std::clamp(raw, -1.0f, 1.0f) : 0;
                sum += sample;
                loud |= std::abs(sample) > 0.001f;
            }
            mono[frame] = float(sum / channels);
            // Use all channels before downmixing: opposite phases are still sound.
            if (loud) {
                m_audioHasSignal = true;
                m_audioQuietSeconds = 0;
            } else {
                m_audioQuietSeconds += 1.0 / rate;
                if (m_audioQuietSeconds >= 0.250) {
                    m_audioHasSignal = false;
                }
            }
        }
        m_audioAnalyzer.add(mono.data(), mono.size(), rate);
        if (!m_audioHasSignal && m_audioQuietSeconds >= 0.250) {
            m_audioAnalyzer.reset();
        }
        m_audioReceived = true;
        m_audioLastData.start();
    } else if (m_audioLastData.isValid() && m_audioLastData.elapsed() >= 250) {
        // A vanished/stalled source must never leave a bright frozen spectrum.
        m_audioAnalyzer.reset();
        m_audioLastData.invalidate();
        m_audioHasSignal = false;
        m_audioQuietSeconds = 0;
    }
    return m_audioAnalyzer.values();
}

QJsonObject Daemon::audioStatus()
{
    if (!m_renderer.usesAudio() || m_sleeping) {
        return {{"state", "inactive"}};
    }
    if (!m_audioBuffer) {
        return {{"state", "unavailable"}, {"error", m_audioStartError.isEmpty()
            ? tr("No audio capture source is available.") : m_audioStartError}};
    }
    audioValues();
    const auto source = m_audioSource->status();
    switch (source.state) {
    case AudioSource::State::Unavailable:
        return {{"state", "unavailable"}, {"error", source.error.isEmpty()
            ? tr("Audio capture is unavailable.") : source.error}};
    case AudioSource::State::Connecting:
        return {{"state", "connecting"}};
    case AudioSource::State::NoSink:
        return {{"state", "no-sink"}};
    case AudioSource::State::Streaming:
        if (!m_audioLastData.isValid()) {
            return {{"state", m_audioReceived ? "no-sink" : "connecting"}};
        }
        return {{"state", m_audioHasSignal ? "capturing" : "silent"}};
    }
    Q_UNREACHABLE();
}

void Daemon::setIdlePolicy(int settleFrames, int refreshMs)
{
    m_settleFrames = qMax(1, settleFrames);
    m_refreshMs = qMax(1, refreshMs);
    wake();
}

void Daemon::setIdentifyPolicy(int durationMs, int phaseMs)
{
    m_identify.setPolicy(durationMs, phaseMs);
}

void Daemon::scheduleIdentifyTimer()
{
    const int delay = m_identify.nextTransitionMs(monotonicMs());
    if (delay > 0 && !m_sleeping) {
        m_identifyTimer.start(delay);
    } else {
        m_identifyTimer.stop();
    }
}

void Daemon::stopIdentify(bool wakeAfter)
{
    const bool wasActive = m_identify.stop(monotonicMs());
    m_identifyTimer.stop();
    if (wasActive && wakeAfter) {
        wake();
        if (m_uptime.isValid() && !m_sleeping) {
            m_frames.start(0);
        }
    }
}

void Daemon::onIdentifyTimer()
{
    if (m_sleeping) {
        return;
    }
    const qint64 now = monotonicMs();
    const bool expired = m_identify.advance(now);
    scheduleIdentifyTimer();
    if (expired) {
        wake();
        if (m_uptime.isValid()) {
            m_frames.start(0);
        }
    } else if (m_identify.active() && m_uptime.isValid()) {
        // Trigger an immediate frame on phase boundaries even when fps is low.
        m_frames.start(0);
    }
}

void Daemon::setScreenSource(std::unique_ptr<ScreenSource> source)
{
    stopScreen();
    m_screenSource = std::move(source);
    m_screenDenied = false;
    restartScreen();
    wake();
}

void Daemon::stopScreen()
{
    if (m_screenBuffer) {
        m_screenSource->stop();
        m_screenBuffer.reset();
        m_renderer.clearScreen();
    }
    m_screenStartError.clear();
}

void Daemon::restartScreen()
{
    stopScreen();
    if (!m_screenSource || !m_renderer.usesScreen() || m_sleeping || m_screenDenied) {
        return;
    }
    auto buffer = std::make_shared<ScreenBuffer>();
    // A retained callback cannot keep frames from a previous session alive.
    const auto receive = [weak = std::weak_ptr<ScreenBuffer>(buffer)](const QImage &frame) {
        if (const auto mailbox = weak.lock()) {
            mailbox->copy(frame);
        }
    };
    if (!m_screenSource->start(receive, &m_screenStartError)) {
        m_screenSource->stop();
        if (m_screenStartError.isEmpty()) {
            m_screenStartError = tr("Screen capture could not start.");
        }
        return;
    }
    m_screenBuffer = std::move(buffer);
}

QImage Daemon::screenFrame()
{
    if (!m_screenBuffer) {
        return {};
    }
    const auto state = m_screenSource->status().state;
    std::lock_guard<std::mutex> lock(m_screenBuffer->mutex);
    if (state == ScreenSource::State::Streaming) {
        return m_screenBuffer->latest;
    }
    if (state == ScreenSource::State::Denied || state == ScreenSource::State::Unavailable) {
        m_screenBuffer->latest = {};
    }
    return {};
}

QJsonObject Daemon::screenStatus() const
{
    if (!m_renderer.usesScreen() || m_sleeping) {
        return {{"state", "inactive"}};
    }
    if (m_screenDenied) {
        return {{"state", "denied"}};
    }
    if (!m_screenBuffer) {
        return {{"state", "unavailable"}, {"error", m_screenStartError.isEmpty()
            ? tr("No screen capture source is available.") : m_screenStartError}};
    }
    const auto status = m_screenSource->status();
    switch (status.state) {
    case ScreenSource::State::Requesting:
        return {{"state", "requesting"}};
    case ScreenSource::State::Streaming:
        return {{"state", "capturing"}};
    case ScreenSource::State::Denied:
        return {{"state", "denied"}};
    case ScreenSource::State::Unavailable:
        break;
    }
    return {{"state", "unavailable"}, {"error", status.error.isEmpty()
        ? tr("Screen capture is unavailable.") : status.error}};
}

void Daemon::setResumePolicy(int settleMs, const QList<int> &retryMs)
{
    m_devices->setResumePolicy(settleMs, retryMs);
}

void Daemon::wake()
{
    m_quietFrames = 0;
    m_settleBaselines.clear();
    m_idle = false;
    m_refresh.stop();
    if (m_uptime.isValid() && !m_sleeping && !m_frames.isActive()) {
        m_frames.start(0);
    }
}

void Daemon::renderFrame()
{
    if (m_sleeping) {
        return;
    }
    const qint64 nowMs = monotonicMs();
    if (m_identify.advance(nowMs)) {
        m_identifyTimer.stop();
        m_quietFrames = 0;
        m_settleBaselines.clear();
    }
    const auto devices = m_devices->devices();
    const auto audio = m_frameSource ? AudioValues{} : audioValues();
    const auto screen = m_frameSource ? QImage{} : screenFrame();
    QElapsedTimer renderTimer;
    renderTimer.start();
    const auto image = m_frameSource ? QImage() : m_renderer.render(m_uptime.elapsed() / 1000.0, audio, screen);
    const double renderMs = renderTimer.nsecsElapsed() / 1e6;
    m_renderSamples = qMin(m_renderSamples + 1, 30);
    m_renderMs += (renderMs - m_renderMs) / m_renderSamples;
    if (!image.isNull()) {
        updateCanvas(image);
    }
    QHash<QString, QList<QRgb>> frames;
    for (const auto &value : devices) {
        const auto device = value.toObject();
        if (device.value("state") == "running") {
            const auto id = device.value("id").toString();
            const Placement whole = m_layout.placement(id, devices);
            const auto zoneIt = m_layout.zones.constFind(id);
            const bool hasZones = !device.value("zones").toArray().isEmpty();
            const bool split = zoneIt != m_layout.zones.cend() && zoneIt->split && hasZones;
            auto colors = m_frameSource ? m_frameSource(device)
                : split ? Sampler::sampleZones(image, device, zoneIt->placements, whole,
                                               m_zoneShapes.value(id))
                        : (!hasZones && m_deviceShapes.contains(id))
                              ? Sampler::sample(image, device, whole, m_deviceShapes.value(id))
                              : Sampler::sample(image, device, whole);
            if (!m_corrections.contains(id)) {
                auto values = m_output;
                const auto overrides = m_output.value("devices").toObject().value(id).toObject();
                for (auto it = overrides.begin(); it != overrides.end(); ++it) {
                    values.insert(it.key(), it.value());
                }
                m_corrections[id].configure(values);
            }
            m_corrections[id].apply(colors);
            if (m_identify.active()) {
                m_identify.apply(id, device, colors, nowMs);
            }
            m_devices->setFrame(id, colors);
            frames.insert(id, std::move(colors));
        }
    }
    if (!image.isNull() || m_frameSource) {
        m_frameRate.record(m_uptime.elapsed());
    }
    m_quietFrames = frames == m_lastFrames ? qMin(m_quietFrames + 1, m_settleFrames) : 0;
    bool settled = true;
    QHash<QString, quint64> baselines;
    for (auto it = frames.cbegin(); it != frames.cend(); ++it) {
        const auto rendered = m_devices->renderedFrames(it.key());
        const auto baseline = m_quietFrames == 0 ? rendered
            : m_settleBaselines.value(it.key(), rendered);
        baselines.insert(it.key(), baseline);
        // setFrame has replaced any pending old colors, but one old Render may
        // still be in progress. Exclude that completion from the settle run.
        settled &= rendered - baseline >= quint64(m_settleFrames) + 1;
    }
    // Only running devices retain baselines; wake() also resets unchanged colors.
    m_settleBaselines = std::move(baselines);
    m_lastFrames = std::move(frames);
    if (!m_frameSource && !m_renderer.animated() && !m_identify.active()
        && m_quietFrames >= m_settleFrames && settled) {
        m_idle = true;
        m_refresh.start(m_refreshMs);
        return;
    }
    // Schedule the next future deadline; missed frames never accumulate in the event queue.
    const qint64 now = m_uptime.nsecsElapsed();
    const qint64 next = (now * m_targetFps / 1000000000 + 1) * 1000000000 / m_targetFps;
    m_frames.start(int((next - now + 999999) / 1000000));
}

void Daemon::registerMethods()
{
    for (const QString action : {"list", "save", "update", "apply", "rename", "duplicate", "delete"}) {
        m_methods.insert("profile." + action, [this, action](const QJsonObject &params, Reply reply) {
            reply(profileCommand(action, params));
        });
    }
    m_methods.insert("output.get", [this](const QJsonObject &, Reply reply) {
        reply({m_output, {}, {}});
    });
    m_methods.insert("output.set", [this](const QJsonObject &params, Reply reply) {
        const bool perDevice = params.contains("device");
        const auto id = params.value("device").toString();
        bool found = false;
        for (const auto &value : m_devices->devices()) {
            found |= value.toObject().value("id") == id;
        }
        if (params.isEmpty() || (perDevice && (id.isEmpty() || !found))) {
            reply({{}, "invalid_params", tr("Expected output values and a known device id.")});
            return;
        }
        auto devices = m_output.value("devices").toObject();
        auto candidate = perDevice ? devices.value(id).toObject() : m_output;
        int updates = 0;
        for (auto it = params.begin(); it != params.end(); ++it) {
            if (it.key() == "device") {
                continue;
            }
            if (perDevice && it.value().isNull() && OutputCorrection::defaults().contains(it.key())) {
                candidate.remove(it.key());
            } else if (OutputCorrection::valid(it.key(), it.value())) {
                candidate.insert(it.key(), it.value());
            } else {
                reply({{}, "invalid_params", tr("Invalid output parameter: %1").arg(it.key())});
                return;
            }
            ++updates;
        }
        if (!updates) {
            reply({{}, "invalid_params", tr("Expected output values.")});
            return;
        }
        if (perDevice) {
            if (candidate.isEmpty()) {
                devices.remove(id);
            } else {
                devices.insert(id, candidate);
            }
            m_output.insert("devices", devices);
        } else {
            m_output = candidate;
        }
        for (auto it = m_corrections.begin(); it != m_corrections.end(); ++it) {
            auto values = m_output;
            const auto overrides = m_output.value("devices").toObject().value(it.key()).toObject();
            for (auto v = overrides.begin(); v != overrides.end(); ++v) {
                values.insert(v.key(), v.value());
            }
            it.value().configure(values);
        }
        saveState();
        wake();
        reply({m_output, {}, {}});
    });
    m_methods.insert("theme.get", [this](const QJsonObject &, Reply reply) {
        auto result = m_theme.palette();
        QJsonObject colors;
        for (const auto &key : Theme::colorKeys()) {
            colors.insert(key, result.take(key));
        }
        result.insert("palette", colors);
        reply({result, {}, {}});
    });
    m_methods.insert("effects.list", [this](const QJsonObject &, Reply reply) {
        reply({m_renderer.catalog(m_effectValues), {}, {}});
    });
    for (const QString action : {"import", "export", "delete"}) {
        m_methods.insert("effects." + action, [this, action](const QJsonObject &params, Reply reply) {
            reply(effectFileCommand(action, params));
        });
    }
    m_methods.insert("canvas.get", [this](const QJsonObject &, Reply reply) {
        QByteArray bytes;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::WriteOnly);
        if (!m_canvas.save(&buffer, "PNG")) {
            reply({{}, "canvas_unavailable", tr("Canvas is not available.")});
            return;
        }
        reply({QJsonObject{{"width", m_canvas.width()}, {"height", m_canvas.height()},
                           {"format", "png"}, {"data", QString::fromLatin1(bytes.toBase64())}}, {}, {}});
    });
    m_methods.insert("canvas.subscribe", [this](const QJsonObject &params, Reply reply) {
        if (!params.value("enabled").isBool()) {
            reply({{}, "invalid_params", tr("Expected boolean enabled.")});
            return;
        }
        const bool enabled = params.value("enabled").toBool();
        auto *socket = m_dispatchSocket.data();
        if (socket) {
            setPreviewSubscribed(socket, enabled);
        }
        reply({QJsonObject{{"subscribed", enabled && socket != nullptr}}, {}, {}});
        if (enabled && socket) {
            sendCanvasTo(socket);
        }
    });
    m_methods.insert("layout.get", [this](const QJsonObject &params, Reply reply) {
        if (params.contains("includeZones") && !params.value("includeZones").isBool()) {
            reply({{}, "invalid_params", tr("Expected a boolean for includeZones.")});
            return;
        }
        if (params.contains("includeGroups") && !params.value("includeGroups").isBool()) {
            reply({{}, "invalid_params", tr("Expected a boolean for includeGroups.")});
            return;
        }
        if (params.contains("includeOrder") && !params.value("includeOrder").isBool()) {
            reply({{}, "invalid_params", tr("Expected a boolean for includeOrder.")});
            return;
        }
        if (params.contains("includeHidden") && !params.value("includeHidden").isBool()) {
            reply({{}, "invalid_params", tr("Expected a boolean for includeHidden.")});
            return;
        }
        const bool groups = params.value("includeGroups").toBool();
        const bool includeOrder = params.value("includeOrder").toBool();
        const bool includeHidden = params.value("includeHidden").toBool();
        const bool includeZones = params.value("includeZones").toBool();
        const auto zones = includeZones ? m_layout.zonesToJson() : QJsonObject{};
        Layout effective = m_layout;
        const auto devices = m_devices->devices();
        for (const auto &value : devices) {
            const auto id = value.toObject().value("id").toString();
            effective.placements.insert(id, m_layout.placement(id, devices));
        }
        // A device remembered only for its shape still needs a layout entry while unplugged.
        for (const auto &id : m_deviceShapes.keys()) {
            if (!effective.placements.contains(id)) {
                effective.placements.insert(id, {});
            }
        }
        // A zone can be named, shaped or placed without ever storing a whole placement.
        if (includeZones) {
            for (const auto &id : zones.keys() + m_customZoneNames.keys() + m_zoneShapes.keys()) {
                if (!effective.placements.contains(id)) {
                    effective.placements.insert(id, {});
                }
            }
        }
        if (groups) {
            // Even an automatic member needs a list entry while unplugged.
            for (const auto &group : std::as_const(m_layout.groups)) {
                for (const auto &target : group.members) {
                    if (!effective.placements.contains(target.device)) {
                        effective.placements.insert(target.device, {});
                    }
                }
            }
        }
        if (includeHidden) {
            for (const auto &target : std::as_const(m_layout.hidden)) {
                if (!effective.placements.contains(target.device)) {
                    effective.placements.insert(target.device, {});
                }
            }
        }
        auto result = effective.toJson();
        for (auto it = result.begin(); it != result.end(); ++it) {
            auto entry = it.value().toObject();
            entry.insert("automatic", !m_layout.placements.contains(it.key()));
            bool connected = false;
            bool hasZones = false;
            QString name = m_layoutSettings.state().value("names").toObject().value(it.key()).toString(it.key());
            for (const auto &value : devices) {
                const auto device = value.toObject();
                if (device.value("id") == it.key()) {
                    connected = true;
                    hasZones = !device.value("zones").toArray().isEmpty();
                    name = device.value("name").toString();
                    break;
                }
            }
            entry.insert("name", name);
            entry.insert("connected", connected);
            if (!hasZones && m_deviceShapes.contains(it.key())) {
                entry.insert("shape", m_deviceShapes.value(it.key()).toJson());
            }
            if (includeZones && (zones.contains(it.key()) || m_customZoneNames.contains(it.key())
                                 || m_zoneShapes.contains(it.key()))) {
                entry.insert("zoneLayout", zones.value(it.key()));
                entry.insert("customZoneNames", m_customZoneNames.value(it.key()));
                if ((!connected || hasZones) && m_zoneShapes.contains(it.key())) {
                    entry.insert("zoneShapes", zoneShapesJson(m_zoneShapes.value(it.key())));
                }
                if (!connected || includeHidden) {
                    entry.insert("zoneNames", m_layoutSettings.state().value("zoneNames")
                        .toObject().value(it.key()));
                }
            }
            it.value() = entry;
        }
        if (groups || includeOrder || includeHidden) {
            QJsonObject wrapped{{"devices", result}};
            if (groups) {
                wrapped.insert("groups", Layout::groupsToJson(m_layout.groups));
            }
            if (includeOrder) {
                wrapped.insert("order", Layout::orderToJson(m_layout.order));
            }
            if (includeHidden) {
                wrapped.insert("hidden", Layout::hiddenToJson(m_layout.hidden));
            }
            result = wrapped;
        }
        reply({result, {}, {}});
    });
    m_methods.insert("layout.restore", [this](const QJsonObject &params, Reply reply) {
        const auto entries = params.value("devices").toObject();
        const auto placements = params.value("placements").toArray();
        const auto rotations = params.value("groupRotations").toObject();
        const bool patchGeometry = !placements.isEmpty() || !rotations.isEmpty();
        if ((params.contains("placements") && (placements.isEmpty() || placements.size() > Layout::MaxMembers))
            || (params.contains("groupRotations") && (rotations.isEmpty() || rotations.size() > Layout::MaxGroups
                                                     || params.contains("groups")))
            || (!params.value("devices").isObject() && (!patchGeometry || params.contains("devices")))
            || (!patchGeometry && entries.isEmpty() && !params.contains("groups") && !params.contains("order")
                && !params.contains("hidden"))) {
            reply({{}, "invalid_params", tr("Expected device layouts.")});
            return;
        }
        auto names = m_layoutSettings.state().value("names").toObject();
        auto zoneNames = m_layoutSettings.state().value("zoneNames").toObject();
        auto candidate = m_layout;
        auto custom = m_customZoneNames;
        auto candidateDeviceShapes = m_deviceShapes;
        auto candidateZoneShapes = m_zoneShapes;
        bool hasShapeChanges = false;
        const auto devices = m_devices->devices();
        for (auto it = entries.begin(); it != entries.end(); ++it) {
            const auto id = it.key();
            auto entry = it.value().toObject();
            const auto patch = entry.take("customZoneNames");
            const auto deviceShapePatch = entry.take("shape");
            const auto zoneShapePatch = entry.take("zoneShapes");
            const bool geometry = entry.size() == 2 && entry.contains("placement") && entry.contains("zones");
            if (id.isEmpty()
                || (!patch.isUndefined() && (!patch.isObject() || patch.toObject().isEmpty()))
                || (!zoneShapePatch.isUndefined()
                    && (!zoneShapePatch.isObject() || zoneShapePatch.toObject().isEmpty()))
                || (!deviceShapePatch.isUndefined() && !zoneShapePatch.isUndefined())
                || (!geometry && (!entry.isEmpty()
                    || (patch.isUndefined() && deviceShapePatch.isUndefined()
                        && zoneShapePatch.isUndefined())))) {
                reply({{}, "invalid_params", tr("Expected device layouts.")});
                return;
            }
            QJsonObject device;
            for (const auto &value : devices) {
                if (value.toObject().value("id") == id) {
                    device = value.toObject();
                    break;
                }
            }
            if (device.isEmpty() && !m_layout.placements.contains(id) && !m_layout.zones.contains(id)
                && !names.contains(id) && !zoneNames.contains(id)
                && !m_deviceShapes.contains(id) && !m_zoneShapes.contains(id)) {
                reply({{}, "device_not_found", tr("Unknown device.")});
                return;
            }
            if (!device.isEmpty()) {
                names.insert(id, device.value("name"));
            }
            QMap<QString, ZoneLayout> parsed;
            if (geometry) {
                candidate.placements.remove(id);
                candidate.zones.remove(id);
                QString error;
                if (!entry.value("placement").isNull()) {
                    Placement p;
                    if (!Layout::placementFromJson(entry.value("placement").toObject(), &p, &error)) {
                        reply({{}, "invalid_params", error});
                        return;
                    }
                    candidate.placements.insert(id, p);
                }
                if (!entry.value("zones").isNull()) {
                    const auto zones = entry.value("zones").toObject();
                    if (zones.size() != 2 || !Layout::zonesFromJson({{id, zones}}, &parsed, &error)) {
                        reply({{}, "invalid_params", tr("Invalid zone layout: %1").arg(id)});
                        return;
                    }
                    if (parsed.value(id).split || !parsed.value(id).placements.isEmpty()) {
                        candidate.zones.insert(id, parsed.value(id));
                    }
                }
            }
            const auto [known, remembered] = zoneLabels(
                id, device, zoneNames.value(id).toObject(), m_layout,
                m_zoneShapes.value(id), custom.value(id).toObject());
            if (!deviceShapePatch.isUndefined()) {
                hasShapeChanges = true;
                const bool zoned = !device.isEmpty() ? !known.isEmpty()
                    : (!known.isEmpty() || candidate.zones.contains(id)
                       || custom.contains(id) || candidateZoneShapes.contains(id));
                if (zoned) {
                    reply({{}, "invalid_params", tr("Choose a zone for a device that declares zones.")});
                    return;
                }
                if (deviceShapePatch.isNull()) {
                    candidateDeviceShapes.remove(id);
                } else {
                    Shape parsedShape;
                    QString shapeError;
                    if (!Shape::fromJson(deviceShapePatch, &parsedShape, &shapeError)) {
                        reply({{}, "invalid_params", shapeError});
                        return;
                    }
                    if (parsedShape.isDefault()) {
                        candidateDeviceShapes.remove(id);
                    } else {
                        candidateDeviceShapes.insert(id, parsedShape);
                    }
                }
            }
            if (parsed.isEmpty() && patch.isUndefined() && zoneShapePatch.isUndefined()) {
                continue;
            }
            if (known.isEmpty()) {
                reply({{}, "invalid_params", tr("Device does not declare zones.")});
                return;
            }
            // Restoring another member carries the whole controller's saved geometry.
            const auto stored = m_layout.zones.value(id).placements;
            for (const auto &key : parsed.value(id).placements.keys()) {
                if (!known.contains(key) && !(stored.contains(key)
                    && stored.value(key) == parsed.value(id).placements.value(key))) {
                    reply({{}, "invalid_params", tr("Unknown zone: %1").arg(key)});
                    return;
                }
            }
            zoneNames.insert(id, remembered);
            if (!patch.isUndefined()) {
                const auto changes = patch.toObject();
                auto labels = custom.value(id).toObject();
                for (auto z = changes.begin(); z != changes.end(); ++z) {
                    const auto name = z.value().toString();
                    if (z.key().isEmpty() || z.key().size() > 64 || !known.value(z.key()).isString()) {
                        reply({{}, "invalid_params", tr("Unknown zone: %1").arg(z.key())});
                        return;
                    }
                    if (z.value().isNull() || (z.value().isString() && name.isEmpty())) {
                        labels.remove(z.key());
                    } else if (Profiles::validName(name)) {
                        labels.insert(z.key(), name.trimmed());
                    } else {
                        reply({{}, "invalid_params", tr("Use a zone name of 1 to 64 characters without control characters.")});
                        return;
                    }
                }
                if (labels.isEmpty()) {
                    custom.remove(id);
                } else {
                    custom.insert(id, labels);
                }
            }
            if (!zoneShapePatch.isUndefined()) {
                hasShapeChanges = true;
                const auto changes = zoneShapePatch.toObject();
                auto shapes = candidateZoneShapes.value(id);
                for (auto z = changes.begin(); z != changes.end(); ++z) {
                    if (z.key().isEmpty() || z.key().size() > 64 || !known.value(z.key()).isString()) {
                        reply({{}, "invalid_params", tr("Unknown zone: %1").arg(z.key())});
                        return;
                    }
                    if (z.value().isNull()) {
                        shapes.remove(z.key());
                    } else {
                        Shape parsedShape;
                        QString shapeError;
                        if (!Shape::fromJson(z.value(), &parsedShape, &shapeError)) {
                            reply({{}, "invalid_params", shapeError});
                            return;
                        }
                        if (parsedShape.isDefault()) {
                            shapes.remove(z.key());
                        } else {
                            shapes.insert(z.key(), parsedShape);
                        }
                    }
                }
                if (shapes.isEmpty()) {
                    candidateZoneShapes.remove(id);
                } else {
                    candidateZoneShapes.insert(id, std::move(shapes));
                }
            }
        }
        qsizetype count = 0;
        for (const auto &labels : custom) {
            count += labels.toObject().size();
            if (labels.toObject().size() > MaxNamesPerDevice || count > MaxCustomNames) {
                reply({{}, "invalid_params", tr("Too many custom zone names.")});
                return;
            }
        }
        if (candidateDeviceShapes.size() > MaxDeviceShapes) {
            reply({{}, "invalid_params", tr("Too many device shapes.")});
            return;
        }
        qsizetype zoneShapeCount = 0;
        for (auto it = candidateZoneShapes.cbegin(); it != candidateZoneShapes.cend(); ++it) {
            zoneShapeCount += it->size();
            if (it->size() > MaxShapesPerDevice || zoneShapeCount > MaxZoneShapes) {
                reply({{}, "invalid_params", tr("Too many zone shapes.")});
                return;
            }
        }
        if (patchGeometry || params.contains("groups") || params.contains("order") || params.contains("hidden")) {
            const auto remembered = [&](const Layout::Target &target) {
                const auto &id = target.device;
                const auto saved = candidate.zones.value(id);
                if (saved.split == target.zone.isEmpty()) {
                    return false;
                }
                return target.zone.isEmpty()
                    ? names.value(id).isString() || candidate.placements.contains(id) || candidate.zones.contains(id)
                    : saved.placements.contains(target.zone) || zoneNames.value(id).toObject().contains(target.zone);
            };
            const auto known = [&](const Layout::Target &target) {
                const auto &id = target.device;
                if (candidate.zones.value(id).split == target.zone.isEmpty()) {
                    return false;
                }
                for (const auto &value : devices) {
                    const auto device = value.toObject();
                    if (device.value("id") != id) {
                        continue;
                    }
                    names.insert(id, device.value("name"));
                    if (target.zone.isEmpty()) {
                        return true;
                    }
                    for (const auto &z : device.value("zones").toArray()) {
                        if (z.toObject().value("id") == target.zone) {
                            auto labels = zoneNames.value(id).toObject();
                            labels.insert(target.zone, z.toObject().value("name"));
                            zoneNames.insert(id, labels);
                            return true;
                        }
                    }
                    return false;
                }
                return remembered(target);
            };
            // Resolve individual edits against the live layout. A connected plugin
            // must still report a zone before a client can change its placement.
            std::set<Layout::Target> seen;
            for (const auto &value : placements) {
                auto entry = value.toObject();
                const auto placement = entry.take("placement");
                Layout::Target target;
                Placement parsed;
                if (!Layout::targetFromJson(entry, &target) || !seen.insert(target).second
                    || entries.value(target.device).toObject().contains("placement") || !known(target)
                    || (!placement.isNull() && !Layout::placementFromJson(placement.toObject(), &parsed,
                                                                          nullptr, !target.zone.isEmpty()))) {
                    reply({{}, "invalid_params", tr("Invalid placement patch.")});
                    return;
                }
                auto &map = target.zone.isEmpty() ? candidate.placements : candidate.zones[target.device].placements;
                const auto &key = target.zone.isEmpty() ? target.device : target.zone;
                if (placement.isNull()) {
                    // The placement may be all that identifies an unplugged target. Groups,
                    // stacking and hidden items need another record to survive a restart.
                    if (target.zone.isEmpty()) {
                        if (!names.contains(key)) {
                            names.insert(key, key);
                        }
                    } else {
                        auto labels = zoneNames.value(target.device).toObject();
                        if (!labels.contains(key)) {
                            labels.insert(key, key);
                            zoneNames.insert(target.device, labels);
                        }
                    }
                    map.remove(key);
                } else {
                    map.insert(key, parsed);
                }
            }
            // Splitting or rejoining in the same request can dissolve a group.
            Layout::removeMembers(candidate.groups, [&candidate](const Layout::Target &target) {
                return candidate.zones.value(target.device).split == target.zone.isEmpty();
            });
            for (auto it = rotations.begin(); it != rotations.end(); ++it) {
                auto group = candidate.groups.find(it.key());
                if (group == candidate.groups.end() || !it.value().isDouble() || !std::isfinite(it.value().toDouble())) {
                    reply({{}, "invalid_params", tr("Invalid layout groups.")});
                    return;
                }
                group->rotation = Layout::rotate({}, it.value().toDouble(), false).rotation;
            }
            // These updates send the whole set. A zone its plugin no longer reports
            // must not reject the rest.
            const auto knownOrRemembered = [&](const Layout::Target &target) {
                return known(target) || remembered(target);
            };
            if (params.contains("groups")
                && !Layout::groupsFromJson(params.value("groups"), &candidate.groups, knownOrRemembered)) {
                reply({{}, "invalid_params", tr("Invalid layout groups.")});
                return;
            }
            if (params.contains("order")
                && !Layout::orderFromJson(params.value("order"), &candidate.order, knownOrRemembered)) {
                reply({{}, "invalid_params", tr("Invalid layout order.")});
                return;
            }
            if (params.contains("hidden")
                && !Layout::hiddenFromJson(params.value("hidden"), &candidate.hidden, knownOrRemembered)) {
                reply({{}, "invalid_params", tr("Invalid hidden items.")});
                return;
            }
        }
        if (hasShapeChanges || patchGeometry) {
            if (!commitLayout(std::move(candidate), names, zoneNames, custom,
                              candidateDeviceShapes, candidateZoneShapes)) {
                reply({{}, "layout_io_error", tr("Cannot save layout changes.")});
                return;
            }
        } else {
            m_layout = std::move(candidate);
            m_customZoneNames = custom;
            saveLayout(names, zoneNames);
            wake();
        }
        reply({});
    });
    m_methods.insert("layout.setShape", [this](const QJsonObject &params, Reply reply) {
        const auto id = params.value("id").toString();
        if (!params.value("id").isString() || id.isEmpty() || !params.contains("shape")) {
            reply({{}, "invalid_params", tr("Expected device id and shape.")});
            return;
        }
        const bool hasZone = params.contains("zone");
        const auto zoneId = params.value("zone").toString();
        if (hasZone && (!params.value("zone").isString() || zoneId.isEmpty())) {
            reply({{}, "invalid_params", tr("Expected zone id.")});
            return;
        }
        Shape parsed;
        if (!params.value("shape").isNull()) {
            QString shapeError;
            if (!Shape::fromJson(params.value("shape"), &parsed, &shapeError)) {
                reply({{}, "invalid_params", shapeError});
                return;
            }
        }
        const auto devices = m_devices->devices();
        auto names = m_layoutSettings.state().value("names").toObject();
        auto zoneNames = m_layoutSettings.state().value("zoneNames").toObject();
        QJsonObject connectedDevice;
        for (const auto &value : devices) {
            if (value.toObject().value("id") == id) {
                connectedDevice = value.toObject();
                break;
            }
        }
        const bool found = !connectedDevice.isEmpty() || m_layout.placements.contains(id)
            || m_layout.zones.contains(id) || names.contains(id) || zoneNames.contains(id)
            || m_customZoneNames.contains(id) || m_deviceShapes.contains(id)
            || m_zoneShapes.contains(id);
        if (!found) {
            reply({{}, "device_not_found", tr("Unknown device.")});
            return;
        }
        if (!connectedDevice.isEmpty()) {
            names.insert(id, connectedDevice.value("name"));
        }
        const auto [knownZones, remembered] = zoneLabels(
            id, connectedDevice, zoneNames.value(id).toObject(), m_layout,
            m_zoneShapes.value(id), m_customZoneNames.value(id).toObject());
        const bool zoned = !connectedDevice.isEmpty() ? !knownZones.isEmpty()
            : (!knownZones.isEmpty() || m_layout.zones.contains(id)
               || m_customZoneNames.contains(id) || m_zoneShapes.contains(id));
        auto candidateLayout = m_layout;
        auto candidateDeviceShapes = m_deviceShapes;
        auto candidateZoneShapes = m_zoneShapes;
        if (hasZone) {
            if (!zoned) {
                reply({{}, "invalid_params", tr("Device does not declare zones.")});
                return;
            }
            if (zoneId.size() > 64 || !knownZones.value(zoneId).isString()) {
                reply({{}, "invalid_params", tr("Unknown zone: %1").arg(zoneId)});
                return;
            }
            zoneNames.insert(id, remembered);
            const Shape previous = candidateZoneShapes.value(id).value(zoneId);
            auto shapes = candidateZoneShapes.value(id);
            if (parsed.isDefault()) {
                shapes.remove(zoneId);
            } else {
                shapes.insert(zoneId, parsed);
            }
            if (shapes.isEmpty()) {
                candidateZoneShapes.remove(id);
            } else {
                candidateZoneShapes.insert(id, std::move(shapes));
            }
            qsizetype total = 0;
            for (auto it = candidateZoneShapes.cbegin(); it != candidateZoneShapes.cend(); ++it) {
                total += it->size();
                if (it->size() > MaxShapesPerDevice || total > MaxZoneShapes) {
                    reply({{}, "invalid_params", tr("Too many zone shapes.")});
                    return;
                }
            }
            // Adjust the zone's own placement when choosing Ring, also while rejoined: a stored
            // placement returns on the next split. Never touch the whole device's placement.
            if (parsed.kind == Shape::Kind::Ring && previous.kind != Shape::Kind::Ring
                && (candidateLayout.zones.value(id).split
                    || candidateLayout.zones.value(id).placements.contains(zoneId))) {
                Placement current;
                if (candidateLayout.zones[id].placements.contains(zoneId)) {
                    current = candidateLayout.zones[id].placements.value(zoneId);
                } else if (!connectedDevice.isEmpty()) {
                    const Placement whole = candidateLayout.placement(id, devices);
                    QJsonObject zoneObj;
                    for (const auto &value : connectedDevice.value("zones").toArray()) {
                        if (value.toObject().value("id") == zoneId) {
                            zoneObj = value.toObject();
                            break;
                        }
                    }
                    current = Layout::zonePlacementFromWhole(connectedDevice, zoneObj, whole);
                } else {
                    current = candidateLayout.placements.value(id);
                }
                candidateLayout.zones[id].placements.insert(
                    zoneId, Shape::roundPlacement(current, true));
            }
        } else {
            if (zoned) {
                reply({{}, "invalid_params", tr("Choose a zone for a device that declares zones.")});
                return;
            }
            const Shape previous = candidateDeviceShapes.value(id);
            if (parsed.isDefault()) {
                candidateDeviceShapes.remove(id);
            } else {
                candidateDeviceShapes.insert(id, parsed);
            }
            if (candidateDeviceShapes.size() > MaxDeviceShapes) {
                reply({{}, "invalid_params", tr("Too many device shapes.")});
                return;
            }
            if (parsed.kind == Shape::Kind::Ring && previous.kind != Shape::Kind::Ring) {
                const Placement current = !connectedDevice.isEmpty()
                    ? candidateLayout.placement(id, devices)
                    : candidateLayout.placements.value(id);
                candidateLayout.placements.insert(id, Shape::roundPlacement(current, false));
            }
        }
        if (!commitLayout(std::move(candidateLayout), names, zoneNames, m_customZoneNames,
                          candidateDeviceShapes, candidateZoneShapes)) {
            reply({{}, "layout_io_error", tr("Cannot save layout changes.")});
            return;
        }
        reply({hasZone ? deviceZonesJson(id, devices) : deviceLayoutJson(id, devices), {}, {}});
    });
    m_methods.insert("layout.zones", [this](const QJsonObject &params, Reply reply) {
        const auto devices = m_devices->devices();
        if (params.contains("id")) {
            const auto idValue = params.value("id");
            if (!idValue.isString() || idValue.toString().isEmpty()) {
                reply({{}, "invalid_params", tr("Expected device id.")});
                return;
            }
            const auto id = idValue.toString();
            bool found = m_layout.zones.contains(id) || m_layout.placements.contains(id)
                || m_customZoneNames.contains(id) || m_zoneShapes.contains(id);
            for (const auto &value : devices) {
                found |= value.toObject().value("id") == id;
            }
            if (!found) {
                reply({{}, "device_not_found", tr("Unknown device.")});
                return;
            }
            reply({QJsonObject{{id, deviceZonesJson(id, devices)}}, {}, {}});
            return;
        }
        QSet<QString> ids;
        for (const auto &value : devices) {
            const auto device = value.toObject();
            const auto id = device.value("id").toString();
            if (!device.value("zones").toArray().isEmpty() || m_layout.zones.contains(id)) {
                ids.insert(id);
            }
        }
        for (auto it = m_layout.zones.cbegin(); it != m_layout.zones.cend(); ++it) {
            if (it->split || !it->placements.isEmpty()) {
                ids.insert(it.key());
            }
        }
        for (const auto &id : m_customZoneNames.keys() + m_zoneShapes.keys()) {
            ids.insert(id);
        }
        QJsonObject result;
        for (const auto &id : ids) {
            result.insert(id, deviceZonesJson(id, devices));
        }
        reply({result, {}, {}});
    });
    m_methods.insert("layout.split", [this](const QJsonObject &params, Reply reply) {
        const auto idValue = params.value("id");
        if (!idValue.isString() || idValue.toString().isEmpty()) {
            reply({{}, "invalid_params", tr("Expected device id.")});
            return;
        }
        const auto id = idValue.toString();
        const auto devices = m_devices->devices();
        QJsonObject connectedDevice;
        for (const auto &value : devices) {
            if (value.toObject().value("id") == id) {
                connectedDevice = value.toObject();
                break;
            }
        }
        auto names = m_layoutSettings.state().value("names").toObject();
        auto zoneNames = m_layoutSettings.state().value("zoneNames").toObject();
        if (!connectedDevice.isEmpty()) {
            const auto zones = connectedDevice.value("zones").toArray();
            if (zones.isEmpty()) {
                reply({{}, "invalid_params", tr("Device does not declare zones.")});
                return;
            }
            const Placement whole = m_layout.placement(id, devices);
            auto &state = m_layout.zones[id];
            state.split = true;
            names.insert(id, connectedDevice.value("name"));
            auto deviceZoneNames = zoneNames.value(id).toObject();
            for (const auto &zoneValue : zones) {
                const auto zone = zoneValue.toObject();
                const auto zoneId = zone.value("id").toString();
                deviceZoneNames.insert(zoneId, zone.value("name"));
                if (!state.placements.contains(zoneId)) {
                    Placement seeded = Layout::zonePlacementFromWhole(connectedDevice, zone, whole);
                    if (m_zoneShapes.value(id).value(zoneId).kind == Shape::Kind::Ring) {
                        seeded = Shape::roundPlacement(seeded, true);
                    }
                    state.placements.insert(zoneId, seeded);
                }
            }
            zoneNames.insert(id, deviceZoneNames);
            saveLayout(names, zoneNames);
            wake();
            reply({deviceZonesJson(id, devices), {}, {}});
            return;
        }
        if (m_layout.zones.contains(id) && !m_layout.zones[id].placements.isEmpty()) {
            m_layout.zones[id].split = true;
            saveLayout(names, zoneNames);
            wake();
            reply({deviceZonesJson(id, devices), {}, {}});
            return;
        }
        if (m_layout.placements.contains(id) || m_deviceShapes.contains(id)) {
            reply({{}, "invalid_params", tr("Device does not declare zones.")});
            return;
        }
        reply({{}, "device_not_found", tr("Unknown device.")});
    });
    m_methods.insert("layout.rejoin", [this](const QJsonObject &params, Reply reply) {
        const auto idValue = params.value("id");
        if (!idValue.isString() || idValue.toString().isEmpty()) {
            reply({{}, "invalid_params", tr("Expected device id.")});
            return;
        }
        const auto id = idValue.toString();
        const auto devices = m_devices->devices();
        bool connected = false;
        for (const auto &value : devices) {
            const auto device = value.toObject();
            if (device.value("id") == id) {
                connected = true;
                break;
            }
        }
        if (!connected && !m_layout.placements.contains(id) && !m_layout.zones.contains(id)
            && !m_deviceShapes.contains(id) && !m_zoneShapes.contains(id)) {
            reply({{}, "device_not_found", tr("Unknown device.")});
            return;
        }
        if (m_layout.zones.contains(id)) {
            m_layout.zones[id].split = false;
            if (m_layout.zones[id].placements.isEmpty()) {
                m_layout.zones.remove(id);
            }
        }
        const auto names = m_layoutSettings.state().value("names").toObject();
        const auto zoneNames = m_layoutSettings.state().value("zoneNames").toObject();
        saveLayout(names, zoneNames);
        wake();
        reply({deviceLayoutJson(id, devices), {}, {}});
    });
    m_methods.insert("layout.set", [this](const QJsonObject &params, Reply reply) {
        const auto id = params.value("id").toString();
        if (!params.value("id").isString() || id.isEmpty() || !params.value("placement").isObject()) {
            reply({{}, "invalid_params", tr("Expected device id and placement.")});
            return;
        }
        const bool hasZone = params.contains("zone");
        const auto zoneId = params.value("zone").toString();
        if (hasZone && (!params.value("zone").isString() || zoneId.isEmpty())) {
            reply({{}, "invalid_params", tr("Expected zone id.")});
            return;
        }
        const auto devices = m_devices->devices();
        bool found = m_layout.placements.contains(id) || m_layout.zones.contains(id)
            || m_deviceShapes.contains(id) || m_zoneShapes.contains(id);
        for (const auto &group : std::as_const(m_layout.groups)) {
            found |= group.members.contains({id, {}});
        }
        for (const auto &target : std::as_const(m_layout.order)) {
            found |= target.device == id && target.zone.isEmpty();
        }
        for (const auto &target : std::as_const(m_layout.hidden)) {
            found |= target.device == id && target.zone.isEmpty();
        }
        QJsonObject connectedDevice;
        auto names = m_layoutSettings.state().value("names").toObject();
        auto zoneNames = m_layoutSettings.state().value("zoneNames").toObject();
        for (const auto &device : devices) {
            if (device.toObject().value("id") == id) {
                found = true;
                connectedDevice = device.toObject();
                names.insert(id, connectedDevice.value("name"));
                break;
            }
        }
        if (!found) {
            reply({{}, "device_not_found", tr("Unknown device.")});
            return;
        }
        if (hasZone) {
            bool zoneFound = false;
            QString zoneName;
            if (!connectedDevice.isEmpty()) {
                for (const auto &z : connectedDevice.value("zones").toArray()) {
                    const auto zone = z.toObject();
                    if (zone.value("id") == zoneId) {
                        zoneFound = true;
                        zoneName = zone.value("name").toString();
                        break;
                    }
                }
            } else {
                zoneFound = m_layout.zones.value(id).placements.contains(zoneId)
                    || m_zoneShapes.value(id).contains(zoneId);
            }
            if (!zoneFound) {
                reply({{}, "invalid_params", tr("Unknown zone: %1").arg(zoneId)});
                return;
            }
            Placement parsed;
            QString error;
            if (!Layout::placementFromJson(params.value("placement").toObject(), &parsed, &error, true)) {
                reply({{}, "invalid_params", error});
                return;
            }
            m_layout.zones[id].placements.insert(zoneId, parsed);
            if (!zoneName.isEmpty()) {
                auto deviceZoneNames = zoneNames.value(id).toObject();
                deviceZoneNames.insert(zoneId, zoneName);
                zoneNames.insert(id, deviceZoneNames);
            }
            saveLayout(names, zoneNames);
            wake();
            reply({Layout::json(parsed), {}, {}});
            return;
        }
        Layout candidate;
        QString error;
        if (!Layout::fromJson({{id, params.value("placement")}}, &candidate, &error)) {
            reply({{}, "invalid_params", error});
            return;
        }
        m_layout.placements.insert(id, candidate.placements.value(id));
        saveLayout(names, zoneNames);
        wake();
        reply({Layout::json(m_layout.placements.value(id)), {}, {}});
    });
    m_methods.insert("layout.reset", [this](const QJsonObject &params, Reply reply) {
        const auto devices = m_devices->devices();
        const auto names = m_layoutSettings.state().value("names").toObject();
        const auto zoneNames = m_layoutSettings.state().value("zoneNames").toObject();
        if (params.contains("zone")) {
            if (!params.value("id").isString() || params.value("id").toString().isEmpty()
                || !params.value("zone").isString() || params.value("zone").toString().isEmpty()) {
                reply({{}, "invalid_params", tr("Expected device id and zone id.")});
                return;
            }
            const auto id = params.value("id").toString();
            const auto zoneId = params.value("zone").toString();
            QJsonObject connectedDevice;
            for (const auto &device : devices) {
                if (device.toObject().value("id") == id) {
                    connectedDevice = device.toObject();
                    break;
                }
            }
            if (connectedDevice.isEmpty() && !m_layout.placements.contains(id)
                && !m_layout.zones.contains(id) && !m_zoneShapes.contains(id)) {
                reply({{}, "device_not_found", tr("Unknown device.")});
                return;
            }
            if (!connectedDevice.isEmpty()) {
                QJsonObject zoneObj;
                for (const auto &z : connectedDevice.value("zones").toArray()) {
                    if (z.toObject().value("id") == zoneId) {
                        zoneObj = z.toObject();
                        break;
                    }
                }
                if (zoneObj.isEmpty()) {
                    reply({{}, "invalid_params", tr("Unknown zone: %1").arg(zoneId)});
                    return;
                }
                if (m_layout.zones.value(id).split) {
                    const Placement whole = m_layout.placement(id, devices);
                    m_layout.zones[id].placements.insert(
                        zoneId, Layout::zonePlacementFromWhole(connectedDevice, zoneObj, whole));
                } else if (m_layout.zones.contains(id)) {
                    m_layout.zones[id].placements.remove(zoneId);
                    if (m_layout.zones[id].placements.isEmpty()) {
                        m_layout.zones.remove(id);
                    }
                }
            } else {
                if (!m_layout.zones.value(id).placements.contains(zoneId)) {
                    reply({{}, "invalid_params", tr("Unknown zone: %1").arg(zoneId)});
                    return;
                }
                m_layout.zones[id].placements[zoneId] = Placement{};
            }
            saveLayout(names, zoneNames);
            wake();
            reply({});
            return;
        }
        if (params.contains("id")) {
            if (!params.value("id").isString() || params.value("id").toString().isEmpty()) {
                reply({{}, "invalid_params", tr("Expected device id.")});
                return;
            }
            const auto id = params.value("id").toString();
            bool connected = false;
            for (const auto &device : devices) {
                connected |= device.toObject().value("id") == id;
            }
            // Reset geometry without making an unplugged device impossible to arrange.
            if (!connected && m_layout.placements.contains(id)) {
                m_layout.placements[id] = Placement{};
            } else {
                m_layout.placements.remove(id);
            }
            if (!connected && m_layout.zones.contains(id)) {
                for (auto &placement : m_layout.zones[id].placements) {
                    placement = Placement{};
                }
            } else {
                m_layout.zones.remove(id);
            }
        } else {
            for (auto &group : m_layout.groups) {
                group.rotation = 0;
            }
            const auto remembered = m_layout.placements.keys();
            m_layout.placements.clear();
            for (const auto &id : remembered) {
                bool connected = false;
                for (const auto &device : devices) {
                    connected |= device.toObject().value("id") == id;
                }
                if (!connected) {
                    m_layout.placements[id] = Placement{};
                }
            }
            const auto rememberedZones = m_layout.zones.keys();
            for (const auto &id : rememberedZones) {
                bool connected = false;
                for (const auto &device : devices) {
                    connected |= device.toObject().value("id") == id;
                }
                if (!connected) {
                    for (auto &placement : m_layout.zones[id].placements) {
                        placement = Placement{};
                    }
                } else {
                    m_layout.zones.remove(id);
                }
            }
        }
        saveLayout(names, zoneNames);
        wake();
        reply({});
    });
    m_methods.insert("ping", [](const QJsonObject &, Reply reply) { reply({}); });
    m_methods.insert("status", [this](const QJsonObject &, Reply reply) {
        if (m_identify.advance(monotonicMs())) {
            m_identifyTimer.stop();
            wake();
            if (m_uptime.isValid() && !m_sleeping) {
                m_frames.start(0);
            }
        }
        const auto devices = m_devices->devices();
        QJsonObject deviceStates;
        for (const auto &value : devices) {
            const auto state = value.toObject().value("state").toString();
            if (!state.isEmpty()) {
                deviceStates.insert(state, deviceStates.value(state).toInt() + 1);
            }
        }
        const auto profiles = profileStatus();
        reply({QJsonObject{{"activeProfile", profiles.value("activeProfile")},
                           {"unsavedChanges", profiles.value("unsavedChanges")},
                           {"profileApplyCount", m_profileApplyCount},
                           {"conflicts", m_conflicts.conflicts()}, {"version", Cli::Version}, {"protocol", 1},
                           {"pid", QCoreApplication::applicationPid()},
                           {"uptimeSeconds", m_uptime.elapsed() / 1000},
                           {"devices", devices.size()}, {"deviceStates", deviceStates},
                           {"fps", m_targetFps},
                           {"measuredFps", m_frameRate.measured(m_uptime.elapsed())}, {"idle", m_idle},
                           {"theme", m_theme.name()}, {"effect", m_renderer.id()}, {"audio", audioStatus()},
                           {"screen", screenStatus()}, {"identify", m_identify.status()},
                           {"renderBackend", m_renderer.backend()}, {"renderMs", m_renderMs}}, {}, {}});
    });
    m_methods.insert("devices.list", [this](const QJsonObject &, Reply reply) {
        QJsonArray summaries;
        for (const auto &value : m_devices->devices()) {
            auto device = value.toObject();
            device.insert("ledCount", device.value("leds").toArray().size());
            device.remove("leds");
            if (device.contains("zones")) {
                const auto custom = m_customZoneNames.value(device.value("id").toString()).toObject();
                QJsonArray compactZones;
                for (const auto &z : device.value("zones").toArray()) {
                    auto zone = z.toObject();
                    zone.insert("customName", custom.value(zone.value("id").toString()));
                    zone.insert("ledCount", zone.value("leds").toArray().size());
                    zone.remove("leds");
                    zone.remove("positions");
                    compactZones.append(zone);
                }
                device.insert("zones", compactZones);
            }
            summaries.append(device);
        }
        reply({summaries, {}, {}});
    });
    m_methods.insert("devices.get", [this](const QJsonObject &params, Reply reply) {
        if (!params.value("id").isString()) {
            reply({{}, "invalid_params", tr("Device ID must be a string.")});
            return;
        }
        for (const auto &value : m_devices->devices()) {
            auto device = value.toObject();
            if (device.value("id") == params.value("id")) {
                device.insert("ledCount", device.value("leds").toArray().size());
                if (device.contains("zones")) {
                    const auto custom = m_customZoneNames.value(device.value("id").toString()).toObject();
                    QJsonArray fullZones;
                    for (const auto &z : device.value("zones").toArray()) {
                        auto zone = z.toObject();
                        zone.insert("customName", custom.value(zone.value("id").toString()));
                        zone.insert("ledCount", zone.value("leds").toArray().size());
                        fullZones.append(zone);
                    }
                    device.insert("zones", fullZones);
                }
                reply({device, {}, {}});
                return;
            }
        }
        reply({{}, "device_not_found", tr("Device is unavailable.")});
    });
    m_methods.insert("plugins.list", [this](const QJsonObject &, Reply reply) {
        reply({m_devices->plugins(), {}, {}});
    });
    m_methods.insert("color.get", [this](const QJsonObject &, Reply reply) {
        reply({QJsonObject{{"color", m_color.name()}}, {}, {}});
    });
    m_methods.insert("color.set", [this](const QJsonObject &params, Reply reply) {
        const auto color = params.value("color");
        if (!color.isString() || !QRegularExpression("^#[0-9a-fA-F]{6}$")
            .match(color.toString()).hasMatch()) {
            reply({{}, "invalid_params", tr("Color must be #rrggbb.")});
            return;
        }
        QString error;
        if (!selectEffect("solid", {{"color", color}}, &error)) {
            reply({{}, "invalid_params", error});
            return;
        }
        m_color = QColor(color.toString());
        reply({QJsonObject{{"color", m_color.name()}}, {}, {}});
    });
    m_methods.insert("effect.get", [this](const QJsonObject &, Reply reply) {
        reply({m_renderer.state(), {}, {}});
    });
    m_methods.insert("effect.set", [this](const QJsonObject &params, Reply reply) {
        if ((!params.contains("id") && !params.contains("parameters"))
            || (params.contains("id") && (!params.value("id").isString()
                || params.value("id").toString().isEmpty()))
            || (params.contains("parameters") && !params.value("parameters").isObject())) {
            reply({{}, "invalid_params", tr("Expected effect id and optional parameters object.")});
            return;
        }
        QString error;
        if (!selectEffect(params.value("id").toString(m_renderer.id()),
                          params.value("parameters").toObject(), &error)) {
            reply({{}, "invalid_params", error});
            return;
        }
        if (m_renderer.id() == "solid") {
            m_color = QColor(m_renderer.state().value("parameters").toArray().first()
                             .toObject().value("value").toString());
        }
        reply({m_renderer.state(), {}, {}});
    });
    m_methods.insert("devices.setProperty", [this](const QJsonObject &params, Reply reply) {
        const auto id = params.value("id");
        const auto property = params.value("property");
        if (!id.isString() || id.toString().isEmpty() || !property.isString()
            || property.toString().isEmpty() || !params.contains("value")) {
            reply({{}, "invalid_params", tr("Expected id, property and value.")});
            return;
        }
        m_devices->setProperty(id.toString(), property.toString(), params.value("value").toVariant(),
                              [this, reply, params](const QString &code, const QString &message) {
            if (code.isEmpty()) {
                const auto id = params.value("id").toString();
                auto values = m_deviceValues.value(id).toObject();
                values.insert(params.value("property").toString(), params.value("value"));
                m_deviceValues.insert(id, values);
                saveState();
                wake();
            }
            reply({QJsonObject{}, code, message});
        });
    });
    m_methods.insert("identify.start", [this](const QJsonObject &params, Reply reply) {
        if (m_sleeping) {
            reply({{}, "device_unavailable", tr("Daemon is suspending.")});
            return;
        }
        const auto rawTargets = params.value("targets");
        if (!rawTargets.isArray()) {
            reply({{}, "invalid_params", tr("Expected a non-empty targets array.")});
            return;
        }
        const auto array = rawTargets.toArray();
        if (array.isEmpty() || array.size() > Layout::MaxMembers) {
            reply({{}, "invalid_params", tr("Expected between 1 and %1 targets.").arg(Layout::MaxMembers)});
            return;
        }
        QList<Layout::Target> requested;
        requested.reserve(array.size());
        std::set<Layout::Target> seen;
        QSet<QString> wholeDevices;
        QSet<QString> zonedDevices;
        for (const auto &entry : array) {
            Layout::Target target;
            if (!Layout::targetFromJson(entry, &target) || target.zone.size() > 64) {
                reply({{}, "invalid_params", tr("Invalid identify target.")});
                return;
            }
            if (!seen.insert(target).second
                || (target.zone.isEmpty() && zonedDevices.contains(target.device))
                || (!target.zone.isEmpty() && wholeDevices.contains(target.device))) {
                reply({{}, "invalid_params", tr("Duplicate or overlapping identify target.")});
                return;
            }
            if (target.zone.isEmpty()) {
                wholeDevices.insert(target.device);
            } else {
                zonedDevices.insert(target.device);
            }
            requested.append(std::move(target));
        }
        QHash<QString, QJsonObject> byId;
        for (const auto &value : m_devices->devices()) {
            const auto device = value.toObject();
            byId.insert(device.value("id").toString(), device);
        }
        QList<Layout::Target> blinking;
        blinking.reserve(requested.size());
        QJsonArray skipped;
        QString firstUnavailableState;
        for (const auto &target : std::as_const(requested)) {
            const auto it = byId.constFind(target.device);
            if (it == byId.cend()) {
                reply({{}, "device_not_found", tr("Unknown device: %1").arg(target.device)});
                return;
            }
            const auto &device = it.value();
            if (!target.zone.isEmpty()) {
                const auto zones = device.value("zones").toArray();
                if (zones.isEmpty()) {
                    reply({{}, "invalid_params", tr("Device does not declare zones.")});
                    return;
                }
                const bool zoneFound = std::any_of(zones.cbegin(), zones.cend(),
                    [&target](const QJsonValue &z) { return z.toObject().value("id") == target.zone; });
                if (!zoneFound) {
                    reply({{}, "invalid_params", tr("Unknown zone: %1").arg(target.zone)});
                    return;
                }
            }
            const auto state = device.value("state").toString();
            if (state == "running") {
                blinking.append(target);
            } else {
                if (firstUnavailableState.isEmpty()) {
                    firstUnavailableState = state;
                }
                auto entry = Layout::targetToJson(target);
                entry.insert("state", state);
                skipped.append(entry);
            }
        }
        if (blinking.isEmpty()) {
            QString message;
            if (requested.size() == 1) {
                if (firstUnavailableState == "absent") {
                    message = tr("Device is off.");
                } else if (firstUnavailableState == "starting") {
                    message = tr("Device is still starting.");
                } else if (firstUnavailableState == "failed") {
                    message = tr("Device has failed.");
                } else {
                    message = tr("Device is unavailable.");
                }
            } else {
                message = tr("No target device is running.");
            }
            reply({{}, "device_unavailable", message});
            return;
        }
        m_identify.start(monotonicMs(), std::move(blinking));
        scheduleIdentifyTimer();
        wake();
        if (m_uptime.isValid() && !m_sleeping) {
            m_frames.start(0);
        }
        auto result = m_identify.status();
        result.insert("skipped", skipped);
        reply({result, {}, {}});
    });
    m_methods.insert("identify.stop", [this](const QJsonObject &, Reply reply) {
        stopIdentify(true);
        reply({m_identify.status(), {}, {}});
    });
}

void Daemon::updateCanvas(const QImage &image)
{
    if (image.isNull()) {
        return;
    }
    const bool unchanged = m_canvasRevision > 0
        && image.size() == m_canvas.size()
        && image.format() == m_canvas.format()
        && image.bytesPerLine() == m_canvas.bytesPerLine()
        && std::memcmp(image.constBits(), m_canvas.constBits(),
                       size_t(image.sizeInBytes())) == 0;
    m_canvas = image;
    if (unchanged) {
        return;
    }
    ++m_canvasRevision;
    m_encodedCanvas.clear();
    m_encodedCanvasRevision = 0;
    broadcastCanvas();
}

void Daemon::setPreviewSubscribed(QLocalSocket *socket, bool enabled)
{
    if (!socket) {
        return;
    }
    if (!enabled) {
        removePreviewSubscriber(socket);
        return;
    }
    auto it = m_previewSubscribers.find(socket);
    if (it != m_previewSubscribers.end()) {
        it->lastSentRevision = 0;
        return;
    }
    PreviewSubscriber subscriber;
    subscriber.bytesWritten = connect(socket, &QLocalSocket::bytesWritten, this,
        [this, guard = QPointer<QLocalSocket>(socket)] {
            if (guard && guard->bytesToWrite() == 0) {
                sendCanvasTo(guard);
            }
        });
    subscriber.disconnected = connect(socket, &QLocalSocket::disconnected, this,
        [this, socket] { removePreviewSubscriber(socket); });
    subscriber.destroyed = connect(socket, &QObject::destroyed, this,
        [this, socket] { removePreviewSubscriber(socket); });
    m_previewSubscribers.insert(socket, std::move(subscriber));
}

void Daemon::removePreviewSubscriber(QLocalSocket *socket)
{
    auto it = m_previewSubscribers.find(socket);
    if (it == m_previewSubscribers.end()) {
        return;
    }
    disconnect(it->bytesWritten);
    disconnect(it->disconnected);
    disconnect(it->destroyed);
    m_previewSubscribers.erase(it);
    if (m_previewSubscribers.isEmpty()) {
        m_encodedCanvas.clear();
        m_encodedCanvasRevision = 0;
    }
}

QByteArray Daemon::encodedCanvasFrame()
{
    if (m_encodedCanvasRevision == m_canvasRevision && !m_encodedCanvas.isEmpty()) {
        return m_encodedCanvas;
    }
    if (m_canvas.isNull()) {
        return {};
    }
    const QImage rgb32 = m_canvas.format() == QImage::Format_RGB32
        ? m_canvas : m_canvas.convertToFormat(QImage::Format_RGB32);
    const int width = rgb32.width();
    const int height = rgb32.height();
    QByteArray raw;
    raw.resize(qsizetype(width) * height * 3);
    auto *dst = reinterpret_cast<uchar *>(raw.data());
    for (int y = 0; y < height; ++y) {
        const auto *src = reinterpret_cast<const QRgb *>(rgb32.constScanLine(y));
        for (int x = 0; x < width; ++x) {
            const QRgb px = src[x];
            *dst++ = uchar(qRed(px));
            *dst++ = uchar(qGreen(px));
            *dst++ = uchar(qBlue(px));
        }
    }
    const QByteArray encoded = raw.toBase64();
    QByteArray line;
    line.reserve(128 + encoded.size());
    line.append("{\"event\":\"canvas.frame\",\"params\":{\"width\":");
    line.append(QByteArray::number(width));
    line.append(",\"height\":");
    line.append(QByteArray::number(height));
    line.append(",\"format\":\"rgb888\",\"data\":\"");
    line.append(encoded);
    line.append("\"}}\n");
    m_encodedCanvas = std::move(line);
    m_encodedCanvasRevision = m_canvasRevision;
    return m_encodedCanvas;
}

void Daemon::sendCanvasTo(QLocalSocket *socket)
{
    auto it = m_previewSubscribers.find(socket);
    if (it == m_previewSubscribers.end() || !socket
        || socket->state() != QLocalSocket::ConnectedState) {
        return;
    }
    if (m_canvasRevision == 0 || it->lastSentRevision == m_canvasRevision) {
        return;
    }
    // Drop frames while previous bytes are still queued so a slow or stuck
    // client cannot make the daemon buffer frames without limit.
    if (socket->bytesToWrite() > 0) {
        return;
    }
    const QByteArray frame = encodedCanvasFrame();
    if (frame.isEmpty()) {
        return;
    }
    const quint64 previous = it->lastSentRevision;
    it->lastSentRevision = m_canvasRevision;
    if (socket->write(frame) != frame.size()) {
        it = m_previewSubscribers.find(socket);
        if (it != m_previewSubscribers.end()) {
            it->lastSentRevision = previous;
        }
    }
}

void Daemon::broadcastCanvas()
{
    if (m_previewSubscribers.isEmpty()) {
        return;
    }
    const auto sockets = m_previewSubscribers.keys();
    for (auto *socket : sockets) {
        sendCanvasTo(socket);
    }
}

void Daemon::dispatch(const QByteArray &line, std::function<void(const QJsonObject &)> reply,
                      QLocalSocket *socket)
{
    QJsonParseError error;
    // Wrapping distinguishes valid scalar JSON from malformed JSON.
    const auto wrapped = QJsonDocument::fromJson("[" + line + "]", &error);
    if (error.error != QJsonParseError::NoError || wrapped.array().size() != 1) {
        reply(failure(QJsonValue::Null, "malformed_json", tr("Malformed JSON.")));
        return;
    }
    if (!wrapped.array().first().isObject()) {
        reply(failure(QJsonValue::Null, "non_object", tr("Request must be an object.")));
        return;
    }
    const auto request = wrapped.array().first().toObject();
    const auto id = request.contains("id") ? request.value("id") : QJsonValue(QJsonValue::Null);
    if (!request.value("method").isString() || request.value("method").toString().isEmpty()) {
        reply(failure(id, "missing_method", tr("Request requires a method string.")));
        return;
    }
    const auto method = m_methods.constFind(request.value("method").toString());
    if (method == m_methods.cend()) {
        reply(failure(id, "unknown_method", tr("Unknown method.")));
        return;
    }
    if (request.contains("params") && !request.value("params").isObject()) {
        reply(failure(id, "invalid_params", tr("Params must be an object.")));
        return;
    }
    struct SocketScope {
        QPointer<QLocalSocket> &slot;
        QPointer<QLocalSocket> previous;
        ~SocketScope() { slot = previous; }
    } scope{m_dispatchSocket, m_dispatchSocket};
    m_dispatchSocket = socket;
    (*method)(request.value("params").toObject(), [id, reply](Result result) {
        if (!result.code.isEmpty()) {
            reply(failure(id, result.code, result.message));
        } else {
            reply({{"id", id}, {"result", result.value}});
        }
    });
}

void Daemon::saveState()
{
    m_settings.setState(currentState(m_activeProfile));
}

void Daemon::saveLayout(const QJsonObject &names, const QJsonObject &zoneNames)
{
    const auto stale = [this](const Layout::Target &target) {
        return m_layout.zones.value(target.device).split == target.zone.isEmpty();
    };
    Layout::removeMembers(m_layout.groups, stale);
    Layout::removeTargets(m_layout.order, stale);
    Layout::removeTargets(m_layout.hidden, stale);
    m_layoutSettings.setState(layoutState(names, zoneNames));
}

QJsonObject Daemon::currentLayout() const
{
    const auto stored = m_layoutSettings.state();
    return layoutState(stored.value("names").toObject(), stored.value("zoneNames").toObject());
}

QJsonObject Daemon::zoneShapesJson(const QMap<QString, Shape> &shapes)
{
    QJsonObject result;
    for (auto it = shapes.cbegin(); it != shapes.cend(); ++it) {
        if (!it->isDefault()) {
            result.insert(it.key(), it->toJson());
        }
    }
    return result;
}

QJsonObject Daemon::buildLayoutState(const Layout &layout, const QJsonObject &names,
                                     const QJsonObject &zoneNames,
                                     const QJsonObject &customZoneNames,
                                     const QMap<QString, Shape> &deviceShapes,
                                     const QMap<QString, QMap<QString, Shape>> &zoneShapes)
{
    auto deviceNames = names;
    QJsonObject state{{"version", 1}, {"placements", layout.toJson()}};
    if (!layout.groups.isEmpty()) {
        state.insert("groups", Layout::groupsToJson(layout.groups));
    }
    if (!layout.order.isEmpty()) {
        state.insert("order", Layout::orderToJson(layout.order));
    }
    if (!layout.hidden.empty()) {
        state.insert("hidden", Layout::hiddenToJson(layout.hidden));
    }
    const auto zones = layout.zonesToJson();
    if (!zones.isEmpty()) {
        state.insert("zones", zones);
    }
    if (!zoneNames.isEmpty()) {
        state.insert("zoneNames", zoneNames);
    }
    if (!customZoneNames.isEmpty()) {
        state.insert("customZoneNames", customZoneNames);
    }
    if (!deviceShapes.isEmpty()) {
        QJsonObject shapes;
        for (auto it = deviceShapes.cbegin(); it != deviceShapes.cend(); ++it) {
            if (!it->isDefault()) {
                shapes.insert(it.key(), it->toJson());
                // Restoring automatic placement can remove the last reference to an unplugged device.
                if (!deviceNames.value(it.key()).isString()) {
                    deviceNames.insert(it.key(), it.key());
                }
            }
        }
        if (!shapes.isEmpty()) {
            state.insert("shapes", shapes);
        }
    }
    state.insert("names", deviceNames);
    if (!zoneShapes.isEmpty()) {
        QJsonObject allZones;
        for (auto it = zoneShapes.cbegin(); it != zoneShapes.cend(); ++it) {
            const auto entries = zoneShapesJson(it.value());
            if (!entries.isEmpty()) {
                allZones.insert(it.key(), entries);
            }
        }
        if (!allZones.isEmpty()) {
            state.insert("zoneShapes", allZones);
        }
    }
    return state;
}

bool Daemon::commitLayout(Layout candidateLayout, const QJsonObject &names,
                          const QJsonObject &zoneNames, const QJsonObject &customZoneNames,
                          const QMap<QString, Shape> &deviceShapes,
                          const QMap<QString, QMap<QString, Shape>> &zoneShapes)
{
    const auto stale = [&candidateLayout](const Layout::Target &target) {
        return candidateLayout.zones.value(target.device).split == target.zone.isEmpty();
    };
    Layout::removeMembers(candidateLayout.groups, stale);
    Layout::removeTargets(candidateLayout.order, stale);
    Layout::removeTargets(candidateLayout.hidden, stale);
    const auto state = buildLayoutState(candidateLayout, names, zoneNames, customZoneNames,
                                        deviceShapes, zoneShapes);
    if (!m_layoutSettings.commit(state, [] { return true; })) {
        return false;
    }
    m_layout = std::move(candidateLayout);
    m_customZoneNames = customZoneNames;
    m_deviceShapes = deviceShapes;
    m_zoneShapes = zoneShapes;
    wake();
    return true;
}

QJsonObject Daemon::layoutState(const QJsonObject &names, const QJsonObject &zoneNames) const
{
    return buildLayoutState(m_layout, names, zoneNames, m_customZoneNames,
                            m_deviceShapes, m_zoneShapes);
}

QJsonObject Daemon::deviceLayoutJson(const QString &id, const QJsonArray &devices) const
{
    bool connected = false;
    bool hasZones = false;
    QString name = m_layoutSettings.state().value("names").toObject().value(id).toString(id);
    for (const auto &value : devices) {
        const auto device = value.toObject();
        if (device.value("id") == id) {
            connected = true;
            hasZones = !device.value("zones").toArray().isEmpty();
            name = device.value("name").toString();
            break;
        }
    }
    const Placement whole = connected ? m_layout.placement(id, devices)
                                      : m_layout.placements.value(id);
    auto entry = Layout::json(whole);
    entry.insert("automatic", !m_layout.placements.contains(id));
    entry.insert("name", name);
    entry.insert("connected", connected);
    if (!hasZones && m_deviceShapes.contains(id)) {
        entry.insert("shape", m_deviceShapes.value(id).toJson());
    }
    return entry;
}

QJsonObject Daemon::deviceZonesJson(const QString &id, const QJsonArray &devices) const
{
    QJsonObject connectedDevice;
    for (const auto &value : devices) {
        if (value.toObject().value("id") == id) {
            connectedDevice = value.toObject();
            break;
        }
    }
    const bool connected = !connectedDevice.isEmpty();
    const QString name = connected ? connectedDevice.value("name").toString()
        : m_layoutSettings.state().value("names").toObject().value(id).toString(id);
    const auto zoneState = m_layout.zones.value(id);
    const Placement whole = connected ? m_layout.placement(id, devices)
                                      : m_layout.placements.value(id);
    const auto savedZoneNames = m_layoutSettings.state().value("zoneNames").toObject()
        .value(id).toObject();
    const auto custom = m_customZoneNames.value(id).toObject();
    const auto shapes = m_zoneShapes.value(id);
    QJsonArray zonesArray;
    if (connected) {
        for (const auto &zoneValue : connectedDevice.value("zones").toArray()) {
            const auto zone = zoneValue.toObject();
            const auto zoneId = zone.value("id").toString();
            const bool stored = zoneState.placements.contains(zoneId);
            const Placement placement = stored ? zoneState.placements.value(zoneId)
                : Layout::zonePlacementFromWhole(connectedDevice, zone, whole);
            auto entry = Layout::json(placement);
            entry.insert("id", zoneId);
            entry.insert("name", zone.value("name").toString());
            entry.insert("customName", custom.value(zoneId));
            if (shapes.contains(zoneId)) {
                entry.insert("shape", shapes.value(zoneId).toJson());
            }
            entry.insert("size", zone.value("size").toArray());
            entry.insert("ledCount", zone.value("leds").toArray().size());
            entry.insert("automatic", !stored);
            zonesArray.append(entry);
        }
    } else {
        auto keys = zoneState.placements.keys() + savedZoneNames.keys() + shapes.keys();
        keys.removeDuplicates();
        keys.sort();
        for (const auto &key : keys) {
            auto entry = Layout::json(zoneState.placements.value(key, whole));
            entry.insert("id", key);
            entry.insert("name", savedZoneNames.value(key).toString(key));
            entry.insert("customName", custom.value(key));
            if (shapes.contains(key)) {
                entry.insert("shape", shapes.value(key).toJson());
            }
            entry.insert("size", QJsonArray{1, 1});
            entry.insert("ledCount", 0);
            entry.insert("automatic", !zoneState.placements.contains(key));
            zonesArray.append(entry);
        }
    }
    return {{"name", name}, {"connected", connected}, {"split", zoneState.split},
            {"zones", zonesArray}};
}

bool Daemon::selectEffect(const QString &id, const QJsonObject &updates, QString *error)
{
    const bool editingActiveEffect = id == m_renderer.id() && !updates.isEmpty();
    auto values = m_effectValues.value(id).toObject();
    for (auto it = updates.begin(); it != updates.end(); ++it) {
        values.insert(it.key(), it.value());
    }
    if (!m_renderer.load(id, values, error)) {
        return false;
    }
    effectLoaded(editingActiveEffect);
    saveState();
    return true;
}

void Daemon::effectLoaded(bool editingActiveEffect)
{
    const auto id = m_renderer.id();
    restartAudio();
    // Parameter edits keep the grant and any denial. A reloaded effect can
    // only keep capturing if it still declares the screen input.
    if (!editingActiveEffect || !m_renderer.usesScreen()) {
        m_screenDenied = false;
        restartScreen();
    }
    QJsonObject values;
    m_activeParameters = {};
    const auto specs = m_renderer.state().value("parameters").toArray();
    for (const auto &value : specs) {
        const auto spec = value.toObject();
        const auto key = spec.value("property").toString();
        const auto parameter = spec.contains("linked") ? spec.value("linked") : spec.value("value");
        // Profiles keep even default links explicit in case an effect changes its defaults.
        m_activeParameters.insert(key, parameter);
        if (!spec.contains("linked") || parameter != spec.value("default")) {
            values.insert(key, parameter);
        }
    }
    if (id == "solid") {
        m_color = QColor(specs.first().toObject().value("value").toString());
    }
    m_effectValues.insert(id, values);
    wake();
}

void Daemon::restoreDevices()
{
    QSet<QString> present;
    for (const auto &value : m_devices->devices()) {
        const auto device = value.toObject();
        const auto id = device.value("id").toString();
        present.insert(id);
        if (device.value("state") != "running" || m_restoredDevices.contains(id)) {
            continue;
        }
        m_restoredDevices.insert(id);
        const auto values = m_deviceValues.value(id).toObject();
        for (auto it = values.begin(); it != values.end(); ++it) {
            const auto property = it.key();
            m_devices->setProperty(id, property, it.value().toVariant(),
                [this, id, property](const QString &code, const QString &message) {
                    if (code == "invalid_params") {
                        qWarning().noquote() << tr("Discarding saved device parameter: %1").arg(message);
                        auto values = m_deviceValues.value(id).toObject();
                        values.remove(property);
                        m_deviceValues.insert(id, values);
                        saveState();
                    }
                });
        }
    }
    m_restoredDevices.intersect(present);
}

void Daemon::setSleepNotifier(SleepNotifier *notifier)
{
    m_sleep = notifier;
    m_sleepDeadline.setSingleShot(true);
    connect(&m_sleepDeadline, &QTimer::timeout, notifier, &SleepNotifier::release);
    connect(m_devices.get(), &DeviceManager::suspended, this, [this] {
        m_sleepDeadline.stop();
        if (m_sleeping) {
            m_sleep->release();
        }
    });
    connect(notifier, &SleepNotifier::preparingForSleep, this, [this](bool sleeping) {
        if (m_sleeping == sleeping) {
            return;
        }
        m_sleeping = sleeping;
        if (sleeping) {
            stopIdentify(false);
            stopAudio();
            if (m_screenBuffer && m_screenSource->status().state == ScreenSource::State::Denied) {
                m_screenDenied = true;
            }
            stopScreen();
            m_frames.stop();
            m_refresh.stop();
            m_idle = false;
            m_sleepDeadline.start(3000);
            m_devices->suspend();
        } else {
            m_sleepDeadline.stop();
            m_sleep->inhibit();
            // Discovery wakes rendering when the settle timer and worker cleanup are done.
            m_devices->resume();
            restartAudio();
            restartScreen();
        }
    });
    notifier->inhibit();
}

QJsonObject Daemon::currentState(const QString &active) const
{
    QJsonObject state{{"version", 1}, {"activeEffect", m_renderer.id()},
                      {"effects", m_effectValues}, {"devices", m_deviceValues}, {"output", m_output}};
    if (!active.isEmpty()) {
        state.insert("activeProfile", active);
    }
    return state;
}

QJsonObject Daemon::profileStatus() const
{
    const auto profile = m_profiles.get(m_activeProfile);
    if (profile.isEmpty()) {
        return {{"activeProfile", QJsonValue::Null}, {"unsavedChanges", false}};
    }
    bool changed = profile.value("effect") != m_renderer.id()
        || !Profiles::matches(profile, m_output, currentLayout());
    auto parameters = profile.value("parameters").toObject();
    const auto specs = m_renderer.state().value("parameters").toArray();
    for (const auto &value : specs) {
        const auto spec = value.toObject();
        const auto key = spec.value("property").toString();
        // An older profile lacks parameters the effect gained later; applying it uses defaults.
        auto saved = parameters.contains(key) ? parameters.take(key) : spec.value("default");
        if (spec.value("type") == "color" && saved.toString().startsWith('#')) {
            saved = saved.toString().toLower();
        }
        changed = changed || saved != m_activeParameters.value(key);
    }
    changed = changed || !parameters.isEmpty();
    return {{"activeProfile", QJsonObject{{"id", m_activeProfile}, {"name", profile.value("name")}}},
            {"unsavedChanges", changed}};
}

QJsonObject Daemon::snapshot(const QString &name) const
{
    auto layout = currentLayout();
    layout.remove("customZoneNames");
    layout.remove("shapes");
    layout.remove("zoneShapes");
    QStringList known = m_deviceValues.keys() + m_output.value("devices").toObject().keys();
    for (const auto &field : {"placements", "zones"}) {
        known += layout.value(field).toObject().keys();
    }
    for (const auto &device : m_devices->devices()) {
        known.append(device.toObject().value("id").toString());
    }
    for (const auto &group : m_layout.groups) {
        for (const auto &member : group.members) {
            known.append(member.device);
        }
    }
    for (const auto &target : m_layout.order) {
        known.append(target.device);
    }
    for (const auto &target : m_layout.hidden) {
        known.append(target.device);
    }
    // An unplugged device remembered only for its zone names or shapes has no look to save.
    for (const auto &field : {"names", "zoneNames"}) {
        auto entries = layout.value(field).toObject();
        for (const auto &id : entries.keys()) {
            if ((m_customZoneNames.contains(id) || m_deviceShapes.contains(id)
                 || m_zoneShapes.contains(id)) && !known.contains(id)) {
                entries.remove(id);
            }
        }
        if (layout.contains(field)) {
            layout.insert(field, entries);
        }
    }
    known += layout.value("names").toObject().keys() + layout.value("zoneNames").toObject().keys();
    known.removeDuplicates();
    known.sort();
    return {{"version", 1}, {"name", name}, {"knownDevices", QJsonArray::fromStringList(known)},
            {"effect", m_renderer.id()}, {"parameters", m_activeParameters},
            {"layout", layout}, {"output", m_output}};
}

Daemon::Result Daemon::profileCommand(const QString &action, const QJsonObject &params)
{
    const auto list = [this]() -> Result {
        auto result = profileStatus();
        result.insert("profiles", m_profiles.list());
        return {result, {}, {}};
    };
    if (action == "list") {
        return list();
    }
    const auto raw = params.value("name").toString();
    const auto name = raw.trimmed();
    const auto other = params.value("newName").toString();
    const bool copy = action == "duplicate";
    if (!Profiles::validName(raw) || ((copy || action == "rename") && !Profiles::validName(other))) {
        return {{}, "invalid_params", tr("Use a profile name of 1 to 64 characters without control characters.")};
    }
    if (action == "save" && params.contains("replace") && !params.value("replace").isBool()) {
        return {{}, "invalid_params", tr("Expected a boolean replace flag.")};
    }
    auto id = m_profiles.find(name);
    if (action != "save" && id.isEmpty()) {
        return {{}, "profile_not_found", tr("Unknown profile: %1").arg(name)};
    }
    if (action == "apply") {
        const auto result = applyProfile(id);
        return result.code.isEmpty() ? list() : result;
    }

    auto profile = m_profiles.get(id);
    auto active = m_activeProfile;
    if (action == "delete") {
        if (id == active) {
            active.clear();
        }
    } else if (action == "rename" || copy) {
        const auto existing = m_profiles.find(other.trimmed());
        if (!existing.isEmpty() && (copy || existing != id)) {
            return {{}, "profile_exists", tr("Profile already exists: %1").arg(other.trimmed())};
        }
        if (copy) {
            id = QUuid::createUuid().toString(QUuid::Id128);
        }
        profile.insert("name", other.trimmed());
    } else {
        if (action == "save") {
            if (!id.isEmpty() && !params.value("replace").toBool()) {
                return {{}, "profile_exists", tr("Profile already exists: %1").arg(name)};
            }
            if (id.isEmpty()) {
                id = QUuid::createUuid().toString(QUuid::Id128);
            }
            active = id;
        }
        profile = snapshot(profile.value("name").toString(name));
    }
    const auto persist = [&] {
        return action == "delete" ? m_profiles.remove(id) : m_profiles.store(id, profile);
    };
    const bool saved = active == m_activeProfile ? persist()
        : m_settings.commit(currentState(active), persist);
    if (!saved) {
        return {{}, "profile_io_error", tr("Cannot save profile changes.")};
    }
    m_activeProfile = active;
    return list();
}

Daemon::Result Daemon::applyProfile(const QString &id)
{
    const auto profile = m_profiles.get(id);
    const auto effect = profile.value("effect").toString();
    const auto parameters = profile.value("parameters").toObject();
    QJsonObject metadata;
    for (const auto &entry : m_renderer.catalog()) {
        const auto candidate = entry.toObject();
        if (candidate.value("id") == effect && candidate.value("error").toString().isEmpty()) {
            metadata = candidate;
            break;
        }
    }
    if (metadata.isEmpty()) {
        return {{}, "invalid_profile", tr("Unknown effect: %1").arg(effect)};
    }
    auto remaining = parameters;
    auto remembered = parameters;
    for (const auto &value : metadata.value("parameters").toArray()) {
        const auto spec = value.toObject();
        const auto key = spec.value("property").toString();
        if (!remaining.contains(key)) {
            // The effect gained this parameter after the profile was saved; use its default.
            continue;
        }
        const auto saved = remaining.take(key);
        if (!Parameters::effectValue(spec.toVariantMap(), saved.toVariant())) {
            return {{}, "invalid_profile", tr("Invalid parameter value: %1").arg(key)};
        }
        if (spec.value("type") == "color" && saved == spec.value("default")
            && Parameters::themeKey(saved.toVariant())) {
            remembered.remove(key);
        }
    }
    if (!remaining.isEmpty()) {
        return {{}, "invalid_profile", tr("Unknown parameter: %1").arg(remaining.begin().key())};
    }
    auto output = m_output;
    auto layout = currentLayout();
    Profiles::restore(profile, &output, &layout, m_devices->devices());
    Layout parsed;
    QString error;
    if (!Layout::fromJson(layout.value("placements").toObject(), &parsed, &error)
        || !Layout::zonesFromJson(layout.value("zones").toObject(), &parsed.zones, &error)) {
        return {{}, "invalid_profile", error};
    }
    if (!parsed.loadGroups(layout)) {
        return {{}, "invalid_profile", tr("Invalid layout groups.")};
    }
    if (!parsed.loadOrder(layout)) {
        return {{}, "invalid_profile", tr("Invalid layout order.")};
    }
    if (!parsed.loadHidden(layout)) {
        return {{}, "invalid_profile", tr("Invalid hidden items.")};
    }
    auto state = currentState(id);
    auto effects = m_effectValues;
    effects.insert(effect, remembered);
    state.insert("activeEffect", effect);
    state.insert("effects", effects);
    state.insert("output", output);

    // Restarting a live capture would ask for the screen again and blank the lights.
    const auto capture = m_screenBuffer ? m_screenSource->status().state : ScreenSource::State::Denied;
    const bool keepCapture = effect == m_renderer.id() && capture != ScreenSource::State::Denied
        && capture != ScreenSource::State::Unavailable;

    // load() builds a candidate before replacing the live effect. It must be
    // the last fallible step, as even a previously valid QML file may disappear.
    const bool committed = m_settings.commit(state, [&] {
        return m_layoutSettings.commit(layout, [&] {
            return m_renderer.load(effect, parameters, &error);
        });
    });
    if (!committed) {
        if (!error.isEmpty()) {
            return {{}, "invalid_profile", error};
        }
        return {{}, "profile_io_error", tr("Cannot save the applied setup.")};
    }
    ++m_profileApplyCount;
    m_activeProfile = id;
    m_output = output;
    m_corrections.clear();
    m_layout = std::move(parsed);
    effectLoaded(keepCapture);
    return {};
}

Daemon::Result Daemon::effectFileCommand(const QString &action, const QJsonObject &params)
{
    if (action == "import") {
        if (params.contains("trust") && !params.value("trust").isBool()) {
            return {{}, "invalid_params", tr("Expected a boolean trust flag.")};
        }
        if (!params.value("trust").toBool()) {
            return {{}, "effect_untrusted", tr("Importing an effect requires explicit trust confirmation.")};
        }
        if (!params.value("id").isString() || !params.value("data").isString()) {
            return {{}, "invalid_params", tr("Expected effect id and base64 source data.")};
        }
        if (params.contains("replace") && !params.value("replace").isBool()) {
            return {{}, "invalid_params", tr("Expected a boolean replace flag.")};
        }
        QByteArray bytes;
        QString error;
        if (!EffectFiles::decodeBase64Source(params.value("data").toString(), &bytes, &error)) {
            return {{}, "invalid_params", error};
        }
        const QString id = params.value("id").toString();
        const bool replace = params.value("replace").toBool(false);
        QJsonObject entry;
        bool reloadedActive = false;
        QString code;
        if (!m_renderer.importEffect(id, bytes, replace, m_effectValues.value(id).toObject(),
                                     &entry, &reloadedActive, &code, &error)) {
            return {{}, code, error};
        }
        if (reloadedActive) {
            effectLoaded(false);
            saveState();
            m_settings.flush();
        } else if (m_effectValues.contains(id)) {
            const auto filtered = m_renderer.filterRemembered(id, m_effectValues.value(id).toObject());
            if (filtered != m_effectValues.value(id).toObject()) {
                if (filtered.isEmpty()) {
                    m_effectValues.remove(id);
                } else {
                    m_effectValues.insert(id, filtered);
                }
                saveState();
                m_settings.flush();
            }
        }
        return {entry, {}, {}};
    }
    if (action == "export") {
        const auto idValue = params.value("id");
        if (!idValue.isString() || idValue.toString().isEmpty()) {
            return {{}, "invalid_params", tr("Expected effect id.")};
        }
        const QString id = idValue.toString();
        const QString path = m_renderer.exportPath(id);
        if (path.isEmpty()) {
            return {{}, "effect_not_found", tr("Unknown effect: %1").arg(id)};
        }
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            return {{}, "effect_io_error", tr("Cannot read effect source.")};
        }
        const QByteArray bytes = file.read(EffectFiles::MaxBytes + 1);
        if (file.error() != QFileDevice::NoError) {
            return {{}, "effect_io_error", tr("Cannot read effect source.")};
        }
        QString error;
        if (!EffectFiles::validateSourceBytes(bytes, &error)) {
            return {{}, "effect_io_error", error};
        }
        return {QJsonObject{{"id", id}, {"data", QString::fromLatin1(bytes.toBase64())}}, {}, {}};
    }
    if (action == "delete") {
        const auto idValue = params.value("id");
        if (!idValue.isString() || idValue.toString().isEmpty()) {
            return {{}, "invalid_params", tr("Expected effect id.")};
        }
        const QString id = idValue.toString();
        bool revealedBundled = false;
        QString code;
        QString error;
        if (!m_renderer.deleteEffect(id, &revealedBundled, &code, &error)) {
            return {{}, code, error};
        }
        if (m_effectValues.contains(id)) {
            if (revealedBundled) {
                const auto filtered = m_renderer.filterRemembered(id, m_effectValues.value(id).toObject());
                if (filtered.isEmpty()) {
                    m_effectValues.remove(id);
                } else {
                    m_effectValues.insert(id, filtered);
                }
                saveState();
                m_settings.flush();
            } else if (m_renderer.filePath(id).isEmpty()) {
                m_effectValues.remove(id);
                saveState();
                m_settings.flush();
            }
        }
        return {QJsonObject{{"id", id}}, {}, {}};
    }
    return {{}, "unknown_method", tr("Unknown method.")};
}
