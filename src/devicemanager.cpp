#include "devicemanager.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QThread>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>

namespace {
QJsonObject snapshot(const QString &id, const DevicePlugin &plugin, const PluginHost *host,
                     const QString &state, const QString &error = {})
{
    const auto &metadata = host ? host->metadata() : plugin.metadata;
    QJsonArray leds;
    for (qsizetype i = 0; i < metadata.ledNames.size(); ++i) {
        const auto position = metadata.ledPositions[i];
        leds.append(QJsonObject{{"name", metadata.ledNames[i]}, {"x", position.x()}, {"y", position.y()}});
    }
    QJsonArray parameters;
    const auto values = host ? host->values() : QVariantMap{};
    for (auto spec : metadata.parameters) {
        spec.insert("value", values.value(spec.value("property").toString(), spec.value("default")));
        parameters.append(QJsonObject::fromVariantMap(spec));
    }
    return {{"id", id}, {"name", host ? host->name() : metadata.name},
            {"plugin", QFileInfo(plugin.path).fileName()}, {"type", metadata.type},
            {"state", state}, {"error", error},
            {"size", QJsonArray{metadata.size.width(), metadata.size.height()}},
            {"leds", leds}, {"parameters", parameters}};
}
}

// No worker event queue is used for frames. The mailbox owns exactly one pending
// frame, and its mutex is released before any JavaScript or transport operation.
class DeviceWorker final : public QThread
{
    Q_OBJECT
public:
    DeviceWorker(DeviceEnumerator *enumerator, DeviceEndpoint endpoint, DevicePlugin plugin)
        : m_enumerator(enumerator), m_endpoint(std::move(endpoint)), m_plugin(std::move(plugin)) {}

    void stop()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stopping = true;
            m_frame.reset();
        }
        m_ready.notify_one();
    }

    void frame(const QList<QRgb> &colors)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_stopping) {
            m_frame = colors;
            m_ready.notify_one();
        }
    }

    bool property(quint64 ticket, const QString &name, const QVariant &value)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stopping || m_properties.size() >= 256) {
            return false;
        }
        m_properties.push_back({ticket, name, value});
        m_ready.notify_one();
        return true;
    }

signals:
    void updated(const QJsonObject &snapshot);
    void propertyDone(quint64 ticket, const QString &code, const QString &message);

protected:
    void run() override
    {
        // Locals are destroyed in reverse order, all on this thread.
        std::unique_ptr<Transport> transport;
        PluginHost device;
        // Plugin log lines go to the journal, tagged with the device they came from.
        connect(&device, &PluginHost::messageLogged, &device, [this](const QString &message) {
            qInfo().noquote() << m_endpoint.id() + ":" << message;
        });
        bool accepted = true;
        bool ok = device.load(m_plugin.path);
        if (stopping()) {
            return;
        }
        if (ok) {
            ok = device.validateEndpoint(m_endpoint.properties(), &accepted);
        }
        if (stopping()) {
            return;
        }
        if (ok && !accepted) {
            emit updated({});
            return;
        }
        QString error;
        if (ok) {
            transport = m_enumerator->open(m_endpoint, &error);
            ok = bool(transport);
        }
        if (!ok) {
            emit updated(snapshot(m_endpoint.id(), m_plugin, nullptr, "failed",
                                  error.isEmpty() ? device.error() : error));
            return;
        }
        if (stopping()) {
            return;
        }
        device.attachTransport(transport.get());
        ok = device.initialize();
        QJsonObject last;
        auto publish = [&] {
            auto current = snapshot(m_endpoint.id(), m_plugin, &device,
                                    ok ? "running" : "failed", ok ? QString() : device.error());
            if (current != last) {
                last = current;
                emit updated(current);
            }
        };
        publish();
        while (ok) {
            std::optional<QList<QRgb>> colors;
            std::optional<Property> property;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_ready.wait(lock, [this] {
                    return m_stopping || m_frame || !m_properties.empty();
                });
                if (m_stopping) {
                    break;
                }
                if (!m_properties.empty()) {
                    property = std::move(m_properties.front());
                    m_properties.pop_front();
                } else {
                    colors.swap(m_frame);
                }
            }
            if (property) {
                const bool applied = device.setProperty(property->name, property->value);
                publish();
                emit propertyDone(property->ticket, applied ? QString() : "invalid_params",
                                  applied ? QString() : device.error());
            } else if (colors) {
                // A layout update can overtake a pending frame. Drop that stale frame.
                if (colors->size() == device.metadata().ledNames.size()) {
                    ok = device.renderFrame(*colors);
                }
                publish();
            }
        }
        device.shutdown(false);
    }

private:
    bool stopping()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_stopping;
    }

    struct Property {
        quint64 ticket;
        QString name;
        QVariant value;
    };
    DeviceEnumerator *m_enumerator;
    DeviceEndpoint m_endpoint;
    DevicePlugin m_plugin;
    std::mutex m_mutex;
    std::condition_variable m_ready;
    std::optional<QList<QRgb>> m_frame;
    std::deque<Property> m_properties;
    bool m_stopping = false;
};

DeviceManager::DeviceManager(DeviceEnumerator *enumerator, const QStringList &pluginPaths, QObject *parent)
    : QObject(parent), m_enumerator(enumerator), m_paths(pluginPaths)
{
    connect(enumerator, &DeviceEnumerator::changed, this, &DeviceManager::discover);
}

DeviceManager::~DeviceManager()
{
    shutdown();
}

QStringList DeviceManager::pluginPaths()
{
    if (qEnvironmentVariableIsSet("OMANEON_PLUGIN_PATH")) {
        return qEnvironmentVariable("OMANEON_PLUGIN_PATH").split(':', Qt::SkipEmptyParts);
    }
    return {QDir::homePath() + "/.config/omaneon/plugins", "/usr/share/omaneon/plugins"};
}

void DeviceManager::start()
{
    if (m_started || m_stopping) {
        return;
    }
    m_started = true;
    QSet<QString> claims;
    for (const auto &path : m_paths) {
        const QDir directory(path);
        for (const auto &file : directory.entryList({"*.js"}, QDir::Files, QDir::Name)) {
            DevicePlugin plugin{directory.absoluteFilePath(file), {}};
            QString error;
            const bool loaded = PluginHost::probe(plugin.path, &plugin.metadata, &error);
            const QString claim = QString("%1:%2:%3").arg(plugin.metadata.type)
                .arg(plugin.metadata.vendorId).arg(plugin.metadata.productId);
            const bool conflict = loaded && claims.contains(claim);
            if (conflict) {
                error = tr("An earlier plugin already claims this bus and VID/PID.");
            }
            m_pluginList.append(QJsonObject{{"name", loaded ? plugin.metadata.name : file},
                                           {"path", plugin.path}, {"error", error},
                                           {"state", loaded && !conflict ? "loaded" : "rejected"}});
            if (loaded && !conflict) {
                claims.insert(claim);
                m_plugins.append(plugin);
            }
        }
    }
    discover();
}

void DeviceManager::discover()
{
    if (!m_started || m_stopping) {
        return;
    }
    QSet<QString> present;
    for (const auto &endpoint : m_enumerator->endpoints()) {
        const QString id = endpoint.id();
        present.insert(id);
        if (m_devices.contains(id)) {
            continue;
        }
        for (const auto &plugin : m_plugins) {
            const auto &metadata = plugin.metadata;
            if (metadata.type != endpoint.bus || (endpoint.bus == "hid"
                && (metadata.vendorId != endpoint.vendorId || metadata.productId != endpoint.productId))) {
                continue;
            }
            auto *worker = new DeviceWorker(m_enumerator, endpoint, plugin);
            m_workers.insert(worker);
            m_devices.insert(id, {worker, snapshot(id, plugin, nullptr, "starting")});
            connect(worker, &DeviceWorker::updated, this, [this, id, worker](const QJsonObject &value) {
                if (!m_devices.contains(id) || m_devices[id].worker != worker) {
                    return;
                }
                if (value.isEmpty()) {
                    remove(id);
                } else {
                    m_devices[id].snapshot = value;
                }
                emit changed();
            });
            connect(worker, &DeviceWorker::propertyDone, this,
                    [this](quint64 ticket, const QString &code, const QString &message) {
                auto reply = m_replies.take(ticket).callback;
                if (reply) {
                    reply(code, message);
                }
            });
            connect(worker, &QThread::finished, this, [this, worker] {
                if (!m_workers.contains(worker)) {
                    return;
                }
                const auto tickets = m_replies.keys();
                for (auto ticket : tickets) {
                    if (m_replies[ticket].worker == worker) {
                        auto reply = m_replies.take(ticket).callback;
                        reply("device_unavailable", tr("Device stopped before applying the parameter."));
                    }
                }
                // The finished signal precedes final thread-local cleanup; join before deleting.
                if (!worker->wait(3000)) {
                    qFatal("Device worker did not finish thread-local cleanup");
                }
                for (auto &device : m_devices) {
                    if (device.worker == worker) {
                        device.worker = nullptr;
                    }
                }
                m_workers.remove(worker);
                delete worker;
            });
            worker->start();
            break;
        }
    }
    const auto ids = m_devices.keys();
    for (const auto &id : ids) {
        if (!present.contains(id)) {
            remove(id);
        }
    }
    emit changed();
}

void DeviceManager::remove(const QString &id)
{
    const auto device = m_devices.take(id);
    if (m_workers.contains(device.worker)) {
        device.worker->stop();
    }
}

void DeviceManager::shutdown()
{
    if (m_stopping) {
        return;
    }
    m_stopping = true;
    for (auto *worker : m_workers) {
        worker->stop();
    }
    for (auto *worker : m_workers) {
        worker->disconnect(this);
        // At most an active call and Shutdown, each with a 1000 ms watchdog budget.
        if (!worker->wait(3000)) {
            qFatal("Device worker violated its bounded-operation contract");
        }
        delete worker;
    }
    m_workers.clear();
    m_devices.clear();
    const auto replies = std::move(m_replies);
    for (const auto &reply : replies) {
        reply.callback("device_unavailable", tr("Device manager stopped."));
    }
}

QJsonArray DeviceManager::devices() const
{
    QJsonArray result;
    for (const auto &device : m_devices) {
        result.append(device.snapshot);
    }
    return result;
}

QJsonArray DeviceManager::plugins() const
{
    return m_pluginList;
}

void DeviceManager::setFrame(const QString &id, const QList<QRgb> &colors)
{
    const auto it = m_devices.constFind(id);
    if (it != m_devices.cend() && m_workers.contains(it->worker)
        && it->snapshot.value("state") == "running") {
        it->worker->frame(colors);
    }
}

void DeviceManager::setProperty(const QString &id, const QString &name, const QVariant &value,
                                PropertyReply reply)
{
    const auto it = m_devices.constFind(id);
    if (it == m_devices.cend()) {
        reply("device_not_found", tr("Unknown device: %1").arg(id));
        return;
    }
    if (it->snapshot.value("state") != "running" || !m_workers.contains(it->worker)) {
        reply("device_unavailable", tr("Device is not running."));
        return;
    }
    const quint64 ticket = ++m_ticket;
    m_replies.insert(ticket, {it->worker, std::move(reply)});
    if (!it->worker->property(ticket, name, value)) {
        auto rejected = m_replies.take(ticket).callback;
        rejected("device_unavailable", tr("Device is busy or stopping."));
    }
}

#include "devicemanager.moc"
