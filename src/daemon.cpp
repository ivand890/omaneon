#include "daemon.h"
#include "cli.h"
#include "theme.h"
#include "sampler.h"
#include "virtualenumerator.h"
#include "hidrawenumerator.h"
#include "compositeenumerator.h"
#include "smbusenumerator.h"
#include "hostconfig.h"
#include <QCoreApplication>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QPointer>
#include <QRegularExpression>
#include <sys/stat.h>
#include <unistd.h>

QString daemonSocketPath()
{
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    return runtime.isEmpty() ? QString() : runtime + "/omaneon/daemon.sock";
}

static QJsonObject failure(const QJsonValue &id, const QString &code, const QString &message)
{
    return {{"id", id}, {"error", QJsonObject{{"code", code}, {"message", message}}}};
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
    QString layoutError;
    Layout::fromJson(m_layoutSettings.state().value("placements").toObject(), &m_layout, &layoutError);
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
    m_effectValues = m_settings.state().value("effects").toObject();
    m_deviceValues = m_settings.state().value("devices").toObject();
    connect(m_devices.get(), &DeviceManager::changed, this, &Daemon::restoreDevices);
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
                    });
                }
            });
        }
    });
}

Daemon::~Daemon()
{
    m_frames.stop();
    m_refresh.stop();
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
    paths.append(":/effects");
    m_renderer.discover(paths);
    const auto savedId = m_settings.state().value("activeEffect").toString("solid");
    if (!selectEffect(savedId, {}, error)) {
        qWarning().noquote() << tr("Cannot restore effect: %1").arg(*error);
        m_renderer.loadFallback(error);
    }
    m_canvas = m_renderer.render(0);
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

void Daemon::setIdlePolicy(int settleFrames, int refreshMs)
{
    m_settleFrames = qMax(1, settleFrames);
    m_refreshMs = qMax(1, refreshMs);
    wake();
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
    const auto devices = m_devices->devices();
    QElapsedTimer renderTimer;
    renderTimer.start();
    const auto image = m_frameSource ? QImage() : m_renderer.render(m_uptime.elapsed() / 1000.0);
    const double renderMs = renderTimer.nsecsElapsed() / 1e6;
    m_renderSamples = qMin(m_renderSamples + 1, 30);
    m_renderMs += (renderMs - m_renderMs) / m_renderSamples;
    if (!image.isNull()) {
        m_canvas = image;
    }
    QHash<QString, QList<QRgb>> frames;
    for (const auto &value : devices) {
        const auto device = value.toObject();
        if (device.value("state") == "running") {
            const auto id = device.value("id").toString();
            auto colors = m_frameSource ? m_frameSource(device)
                : Sampler::sample(image, device, m_layout.placement(id, devices));
            if (!m_corrections.contains(id)) {
                auto values = m_output;
                const auto overrides = m_output.value("devices").toObject().value(id).toObject();
                for (auto it = overrides.begin(); it != overrides.end(); ++it) {
                    values.insert(it.key(), it.value());
                }
                m_corrections[id].configure(values);
            }
            m_corrections[id].apply(colors);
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
    if (!m_frameSource && !m_renderer.animated() && m_quietFrames >= m_settleFrames && settled) {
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
    m_methods.insert("layout.get", [this](const QJsonObject &, Reply reply) {
        Layout effective = m_layout;
        const auto devices = m_devices->devices();
        for (const auto &value : devices) {
            const auto id = value.toObject().value("id").toString();
            effective.placements.insert(id, m_layout.placement(id, devices));
        }
        auto result = effective.toJson();
        for (auto it = result.begin(); it != result.end(); ++it) {
            auto entry = it.value().toObject();
            entry.insert("automatic", !m_layout.placements.contains(it.key()));
            bool connected = false;
            QString name = m_layoutSettings.state().value("names").toObject().value(it.key()).toString(it.key());
            for (const auto &value : devices) {
                const auto device = value.toObject();
                if (device.value("id") == it.key()) {
                    connected = true;
                    name = device.value("name").toString();
                }
            }
            entry.insert("name", name);
            entry.insert("connected", connected);
            it.value() = entry;
        }
        reply({result, {}, {}});
    });
    m_methods.insert("layout.set", [this](const QJsonObject &params, Reply reply) {
        const auto id = params.value("id").toString();
        if (id.isEmpty() || !params.value("placement").isObject()) {
            reply({{}, "invalid_params", tr("Expected device id and placement.")});
            return;
        }
        bool found = m_layout.placements.contains(id);
        auto names = m_layoutSettings.state().value("names").toObject();
        for (const auto &device : m_devices->devices()) {
            if (device.toObject().value("id") == id) {
                found = true;
                names.insert(id, device.toObject().value("name"));
            }
        }
        if (!found) {
            reply({{}, "device_not_found", tr("Unknown device.")});
            return;
        }
        Layout candidate;
        QString error;
        if (!Layout::fromJson({{id, params.value("placement")}}, &candidate, &error)) {
            reply({{}, "invalid_params", error});
            return;
        }
        m_layout.placements.insert(id, candidate.placements.value(id));
        m_layoutSettings.setState({{"version", 1}, {"placements", m_layout.toJson()},
                                   {"names", names}});
        wake();
        reply({Layout::json(m_layout.placements.value(id)), {}, {}});
    });
    m_methods.insert("layout.reset", [this](const QJsonObject &params, Reply reply) {
        if (params.contains("id")) {
            if (!params.value("id").isString() || params.value("id").toString().isEmpty()) {
                reply({{}, "invalid_params", tr("Expected device id.")});
                return;
            }
            const auto id = params.value("id").toString();
            bool connected = false;
            for (const auto &device : m_devices->devices()) {
                connected |= device.toObject().value("id") == id;
            }
            // Reset geometry without making an unplugged device impossible to arrange.
            if (!connected && m_layout.placements.contains(id)) {
                m_layout.placements[id] = Placement{};
            } else {
                m_layout.placements.remove(id);
            }
        } else {
            const auto remembered = m_layout.placements.keys();
            m_layout.placements.clear();
            for (const auto &id : remembered) {
                bool connected = false;
                for (const auto &device : m_devices->devices()) {
                    connected |= device.toObject().value("id") == id;
                }
                if (!connected) {
                    m_layout.placements[id] = Placement{};
                }
            }
        }
        const auto names = m_layoutSettings.state().value("names").toObject();
        m_layoutSettings.setState({{"version", 1}, {"placements", m_layout.toJson()}, {"names", names}});
        wake();
        reply({});
    });
    m_methods.insert("ping", [](const QJsonObject &, Reply reply) { reply({}); });
    m_methods.insert("status", [this](const QJsonObject &, Reply reply) {
        reply({QJsonObject{{"conflicts", m_conflicts.conflicts()}, {"version", Cli::Version}, {"protocol", 1},
                           {"pid", QCoreApplication::applicationPid()},
                           {"uptimeSeconds", m_uptime.elapsed() / 1000},
                           {"devices", m_devices->devices().size()}, {"fps", m_targetFps},
                           {"measuredFps", m_frameRate.measured(m_uptime.elapsed())}, {"idle", m_idle},
                           {"theme", m_theme.name()}, {"effect", m_renderer.id()},
                           {"renderBackend", m_renderer.backend()}, {"renderMs", m_renderMs}}, {}, {}});
    });
    m_methods.insert("devices.list", [this](const QJsonObject &, Reply reply) {
        QJsonArray summaries;
        for (const auto &value : m_devices->devices()) {
            auto device = value.toObject();
            device.insert("ledCount", device.value("leds").toArray().size());
            device.remove("leds");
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
}

void Daemon::dispatch(const QByteArray &line, std::function<void(const QJsonObject &)> reply)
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
    m_settings.setState({{"version", 1}, {"activeEffect", m_renderer.id()},
                         {"effects", m_effectValues}, {"devices", m_deviceValues}, {"output", m_output}});
}

bool Daemon::selectEffect(const QString &id, const QJsonObject &updates, QString *error)
{
    auto values = m_effectValues.value(id).toObject();
    for (auto it = updates.begin(); it != updates.end(); ++it) {
        values.insert(it.key(), it.value());
    }
    if (!m_renderer.load(id, values, error)) {
        return false;
    }
    values = {};
    for (const auto &value : m_renderer.state().value("parameters").toArray()) {
        const auto spec = value.toObject();
        if (!spec.contains("linked")) {
            values.insert(spec.value("property").toString(), spec.value("value"));
        } else if (spec.value("linked") != spec.value("default")) {
            values.insert(spec.value("property").toString(), spec.value("linked"));
        }
    }
    if (id == "solid") {
        m_color = QColor(m_renderer.state().value("parameters").toArray().first()
                         .toObject().value("value").toString());
    }
    m_effectValues.insert(id, values);
    saveState();
    wake();
    return true;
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
            m_frames.stop();
            m_refresh.stop();
            m_idle = false;
            m_sleepDeadline.start(3000);
            m_devices->suspend();
        } else {
            m_sleepDeadline.stop();
            m_sleep->inhibit();
            m_devices->resume();
            wake();
        }
    });
    notifier->inhibit();
}
