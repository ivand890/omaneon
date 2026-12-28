#include "devicemanager.h"
#include "smbustransport.h"
#include "smbusenumerator.h"
#include <QDebug>

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QThread>
#include <QPointer>
#include <QScopedValueRollback>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>

namespace {
QList<SmbusEnumerator *> smbusEnumerators(DeviceEnumerator *root)
{
    auto result = root->findChildren<SmbusEnumerator *>();
    if (auto *bus = qobject_cast<SmbusEnumerator *>(root)) {
        result.prepend(bus);
    }
    return result;
}

QString smbusAudit(const DeviceEndpoint &endpoint, const QString &path)
{
    const auto &pci = endpoint.adapter;
    return QObject::tr("adapter \"%1\" pci %2:%3 subsystem %4:%5 class %6 address 0x%7 plugin %8")
        .arg(endpoint.name)
        .arg(pci.value("pciVendor").toUInt(), 4, 16, QChar('0'))
        .arg(pci.value("pciDevice").toUInt(), 4, 16, QChar('0'))
        .arg(pci.value("pciSubsystemVendor").toUInt(), 4, 16, QChar('0'))
        .arg(pci.value("pciSubsystemDevice").toUInt(), 4, 16, QChar('0'))
        .arg(pci.value("pciClass").toUInt(), 6, 16, QChar('0'))
        .arg(endpoint.address, 2, 16, QChar('0'))
        .arg(QFileInfo(path).fileName());
}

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
    QJsonObject result{{"id", id}, {"name", host ? host->name() : metadata.name},
            {"plugin", QFileInfo(plugin.path).fileName()}, {"type", metadata.type},
            {"state", state}, {"error", error},
            {"size", QJsonArray{metadata.size.width(), metadata.size.height()}},
            {"leds", leds}, {"parameters", parameters}};
    if (!metadata.zones.isEmpty()) {
        QJsonArray zones;
        for (const auto &zone : metadata.zones) {
            QJsonArray zoneLeds;
            for (int index : zone.leds) {
                zoneLeds.append(index);
            }
            QJsonArray zonePositions;
            for (const auto &position : zone.positions) {
                zonePositions.append(QJsonArray{position.x(), position.y()});
            }
            zones.append(QJsonObject{
                {"id", zone.id}, {"name", zone.name},
                {"size", QJsonArray{zone.size.width(), zone.size.height()}},
                {"leds", zoneLeds}, {"positions", zonePositions}
            });
        }
        result.insert("zones", zones);
    }
    return result;
}
}

// No worker event queue is used for frames. The mailbox owns exactly one pending
// frame, and its mutex is released before any JavaScript or transport operation.
class DeviceWorker final : public QThread
{
    Q_OBJECT
public:
    DeviceWorker(DeviceEnumerator *enumerator, DeviceEndpoint endpoint, QList<DevicePlugin> plugins)
        : m_enumerator(enumerator), m_endpoint(std::move(endpoint)), m_candidates(std::move(plugins)) {}

    void stop(bool suspending = false)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stopping = true;
            m_suspending = m_suspending || suspending;
            m_frame.reset();
        }
        m_ready.notify_one();
    }

    void frame(const QList<QRgb> &colors)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_stopping && !m_absent) {
            m_frame = colors;
            m_ready.notify_one();
        }
    }

    quint64 renderedFrames() const
    {
        return m_renderedFrames.load(std::memory_order_relaxed);
    }

    QString property(quint64 ticket, const QString &name, const QVariant &value)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_absent) {
            return DeviceManager::tr("Device is off.");
        }
        if (m_stopping || m_properties.size() >= 256) {
            return DeviceManager::tr("Device is busy or stopping.");
        }
        m_properties.push_back({ticket, name, value});
        m_ready.notify_one();
        return {};
    }

signals:
    void updated(const QJsonObject &snapshot);
    void propertyDone(quint64 ticket, const QString &code, const QString &message);

protected:
    void run() override
    {
        // Locals are destroyed in reverse order, all on this thread.
        std::unique_ptr<Transport> transport;
        std::unique_ptr<PluginHost> host;
        DevicePlugin selected;
        bool ok = false;
        QString error;
        for (const auto &plugin : m_candidates) {
            if (stopping()) {
                return;
            }
            host = std::make_unique<PluginHost>();
            bool accepted = true;
            ok = host->load(plugin.path);
            if (m_endpoint.bus == "smbus") {
                ok = ok && host->matchAdapter(m_endpoint.adapter, &accepted);
            } else if (ok) {
                ok = host->validateEndpoint(m_endpoint.properties(), &accepted);
            }
            if (stopping()) {
                return;
            }
            if (m_endpoint.bus == "smbus" && (!ok || !accepted)) {
                continue;
            }
            if (ok && !accepted) {
                emit updated({});
                return;
            }
            if (ok) {
                transport = m_enumerator->open(m_endpoint, &error);
                ok = bool(transport);
            }
            if (m_endpoint.bus == "smbus") {
                bool identified = false;
                if (ok) {
                    auto *bus = dynamic_cast<SmbusTransport *>(transport.get());
                    auto lock = bus ? bus->probeLock() : std::unique_lock<std::timed_mutex>();
                    while (bus && !lock.owns_lock() && !stopping()) {
                        lock = bus->probeLock();
                    }
                    if (lock.owns_lock() && !stopping()) {
                        host->attachTransport(transport.get());
                        identified = host->probeSmbus();
                    }
                }
                // Identity and outcome only: never include reply bytes or plugin diagnostics.
                qInfo().noquote() << tr("SMBus probe: %1 -> %2")
                    .arg(smbusAudit(m_endpoint, plugin.path), identified ? tr("match") : tr("no match"));
                if (!identified) {
                    host.reset();
                    transport.reset();
                    continue;
                }
                qInfo().noquote() << tr("SMBus device created: %1").arg(smbusAudit(m_endpoint, plugin.path));
            }
            selected = plugin;
            break;
        }
        if (selected.path.isEmpty()) {
            emit updated({});
            return;
        }
        auto &device = *host;
        connect(&device, &PluginHost::messageLogged, &device, [this](const QString &message) {
            qInfo().noquote() << m_endpoint.id() + ":" << message;
        });
        if (!ok) {
            emit updated(snapshot(m_endpoint.id(), selected, nullptr, "failed",
                                  error.isEmpty() ? device.error() : error));
            return;
        }
        if (stopping()) {
            return;
        }
        if (m_endpoint.bus != "smbus") {
            device.attachTransport(transport.get());
        }
        using Clock = std::chrono::steady_clock;
        ok = device.initialize() && !device.failed();
        const auto initializedAt = Clock::now();
        QJsonObject last;
        auto publish = [&] {
            const bool absent = ok && device.absent();
            if (absent != m_absent) {
                // Fence off submissions that still see the previous snapshot.
                std::lock_guard<std::mutex> lock(m_mutex);
                m_absent = absent;
                if (absent) {
                    m_frame.reset();
                }
            }
            const QString state = !ok ? "failed" : absent ? "absent" : "running";
            auto current = snapshot(m_endpoint.id(), selected, &device,
                                    state, ok ? QString() : device.error());
            if (m_endpoint.bus == "smbus") {
                current.insert("adapter", m_endpoint.name);
            }
            if (current != last) {
                last = current;
                emit updated(current);
            }
        };
        publish();
        // One timed mailbox wait serves both running refreshes and absent polls.
        std::optional<Clock::time_point> renderDeadline;
        QList<QRgb> lastColors;
        const auto refreshInterval = std::chrono::milliseconds(device.metadata().refreshIntervalMs);
        const auto pollInterval = refreshInterval.count() > 0 ? refreshInterval
                                                              : std::chrono::milliseconds(1000);
        if (m_absent) {
            renderDeadline = initializedAt + pollInterval;
        }
        while (ok) {
            std::optional<QList<QRgb>> colors;
            std::optional<Property> property;
            bool fromMailbox = false;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                const auto ready = [this] {
                    return m_stopping || m_frame || !m_properties.empty();
                };
                if (renderDeadline) {
                    m_ready.wait_until(lock, *renderDeadline, ready);
                } else {
                    m_ready.wait(lock, ready);
                }
                if (m_stopping) {
                    break;
                }
                if (!m_properties.empty()) {
                    property = std::move(m_properties.front());
                    m_properties.pop_front();
                } else if (m_frame) {
                    // Even at the deadline, deliver a waiting frame only once.
                    colors.swap(m_frame);
                    fromMailbox = true;
                } else {
                    colors = lastColors;
                }
            }
            if (property) {
                if (m_absent) {
                    emit propertyDone(property->ticket, "device_unavailable", DeviceManager::tr("Device is off."));
                    continue;
                }
                const bool applied = device.setProperty(property->name, property->value);
                publish();
                emit propertyDone(property->ticket, applied ? QString() : "invalid_params",
                                  applied ? QString() : device.error());
            } else if (colors) {
                const bool polling = m_absent;
                const auto ledCount = device.metadata().ledNames.size();
                if (polling) {
                    colors->resize(ledCount, qRgb(0, 0, 0));
                }
                // A layout update can overtake a pending frame. Drop that stale frame.
                if (colors->size() == ledCount) {
                    ok = device.renderFrame(*colors) && !device.failed();
                    const auto completedAt = Clock::now();
                    if (ok) {
                        // Settle counts only mailbox completions: repeating old colors
                        // must not advance the daemon's run for a newly submitted frame.
                        if (fromMailbox) {
                            lastColors = *colors;
                            m_renderedFrames.fetch_add(1, std::memory_order_relaxed);
                        }
                        if (device.absent()) {
                            renderDeadline = completedAt + pollInterval;
                        } else if (!polling && refreshInterval.count() > 0) {
                            renderDeadline = completedAt + refreshInterval;
                        } else {
                            // Recovery waits for a new delivered frame before refreshing.
                            renderDeadline.reset();
                        }
                    }
                } else if (lastColors.size() != ledCount) {
                    // A changed LED count needs a fresh sample, not an old-layout refresh.
                    renderDeadline.reset();
                }
                // A poll wakes the daemon only if the device recovers or fails.
                if (!polling || !ok || !device.absent()) {
                    publish();
                }
            }
        }
        bool suspending;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            suspending = m_suspending;
        }
        device.shutdown(suspending);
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
    QList<DevicePlugin> m_candidates;
    std::mutex m_mutex;
    std::condition_variable m_ready;
    std::optional<QList<QRgb>> m_frame;
    std::deque<Property> m_properties;
    std::atomic<quint64> m_renderedFrames{0};
    bool m_absent = false;
    bool m_stopping = false;
    bool m_suspending = false;
};

DeviceManager::DeviceManager(DeviceEnumerator *enumerator, const QStringList &pluginPaths, QObject *parent)
    : QObject(parent), m_enumerator(enumerator), m_paths(pluginPaths)
{
    connect(enumerator, &DeviceEnumerator::changed, this, [this] { discover(); });
    for (auto *timer : {&m_resumeSettle, &m_smbusRetry}) {
        timer->setSingleShot(true);
        timer->setTimerType(Qt::PreciseTimer);
    }
    m_resumeSettle.setInterval(2000);
    connect(&m_resumeSettle, &QTimer::timeout, this, &DeviceManager::finishResume);
    connect(&m_smbusRetry, &QTimer::timeout, this, &DeviceManager::retrySmbus);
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
            const bool conflict = loaded && plugin.metadata.type != "smbus" && claims.contains(claim);
            if (conflict) {
                error = tr("An earlier plugin already claims this bus and VID/PID.");
            }
            m_pluginList.append(QJsonObject{{"name", loaded ? plugin.metadata.name : file},
                                           {"path", plugin.path}, {"type", plugin.metadata.type}, {"error", error},
                                           {"state", loaded && !conflict ? "loaded" : "rejected"}});
            if (loaded && !conflict) {
                claims.insert(claim);
                m_plugins.append(plugin);
            }
        }
    }
    discover();
}

void DeviceManager::discover(const QSet<QString> *retryIds)
{
    if (!m_started || m_stopping || m_suspended) {
        return;
    }
    const auto endpoints = m_enumerator->endpoints();
    QMap<QString, QVariantMap> adapters;
    for (const auto &endpoint : endpoints) {
        if (endpoint.bus == "smbus") {
            auto properties = endpoint.properties();
            for (auto *bus : smbusEnumerators(m_enumerator)) {
                const auto generation = bus->connectionGeneration(endpoint.path);
                if (generation) {
                    properties.insert("connectionGeneration", QVariant::fromValue(generation));
                }
            }
            adapters.insert(endpoint.path, properties);
        }
    }
    if (adapters != m_smbusAdapters) {
        const auto previous = m_smbusAdapters;
        m_smbusAdapters = adapters;
        if (!m_rescanningSmbus) {
            m_smbusSeen.clear();
        }
        const auto ids = m_devices.keys();
        for (auto it = previous.cbegin(); it != previous.cend(); ++it) {
            if (adapters.value(it.key()) == it.value()) {
                continue;
            }
            const auto prefix = "smbus:" + it.key() + ":0x";
            for (const auto &id : ids) {
                if (id.startsWith(prefix)) {
                    // A retry rescan leaves rejected addresses alone, but live sessions
                    // whose route changed still need to be rediscovered after they exit.
                    m_smbusSeen.remove(id);
                    remove(id);
                }
            }
        }
    }
    QList<DeviceEndpoint> candidates;
    for (const auto &endpoint : endpoints) {
        if (endpoint.bus != "smbus") {
            candidates.append(endpoint);
            continue;
        }
        QSet<int> addresses;
        for (const auto &plugin : m_plugins) {
            if (plugin.metadata.type == "smbus") {
                for (int address : plugin.metadata.addresses) {
                    addresses.insert(address);
                }
            }
        }
        auto sorted = addresses.values();
        std::sort(sorted.begin(), sorted.end());
        for (int address : sorted) {
            auto bound = endpoint;
            bound.address = address;
            candidates.append(bound);
        }
    }
    QSet<QString> present;
    for (const auto &endpoint : candidates) {
        const QString id = endpoint.id();
        present.insert(id);
        if ((retryIds && !retryIds->contains(id)) || (m_rescanningSmbus && endpoint.bus != "smbus")
            || m_devices.contains(id) || (endpoint.bus == "smbus"
            && (m_smbusSeen.contains(id) || m_smbusOwners.contains(id) || m_smbusBlocked.contains(id)))) {
            continue;
        }
        QList<DevicePlugin> matching;
        for (const auto &plugin : m_plugins) {
            const auto &metadata = plugin.metadata;
            if (metadata.type != endpoint.bus || (endpoint.bus == "hid"
                && (metadata.vendorId != endpoint.vendorId || metadata.productId != endpoint.productId))
                || (endpoint.bus == "smbus" && !metadata.addresses.contains(endpoint.address))) {
                continue;
            }
            matching.append(plugin);
            if (endpoint.bus != "smbus") {
                break;
            }
        }
        if (!matching.isEmpty()) {
            const auto &plugin = matching.first();
            if (endpoint.bus == "smbus") {
                m_smbusSeen.insert(id);
            }
            auto *worker = new DeviceWorker(m_enumerator, endpoint, matching);
            m_workers.insert(worker);
            if (endpoint.bus == "smbus") {
                Q_ASSERT(!m_smbusOwners.contains(id));
                m_smbusOwners.insert(id, worker);
                if (m_resumeMissing.contains(id)) {
                    m_smbusRetry.stop();
                }
            }
            m_devices.insert(id, {worker, snapshot(id, plugin, nullptr, "starting")});
            connect(worker, &DeviceWorker::updated, this, [this, id, worker](const QJsonObject &value) {
                if (!m_devices.contains(id) || m_devices[id].worker != worker) {
                    return;
                }
                if (value.isEmpty()) {
                    remove(id);
                } else {
                    m_devices[id].snapshot = value;
                    if (m_resumeMissing.remove(id)) {
                        if (m_nextSmbusRetry > 0) {
                            qInfo().noquote() << tr("SMBus device found on resume retry: %1").arg(id);
                        }
                        scheduleSmbusRetry();
                    }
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
            connect(worker, &QThread::finished, this, [this, id, worker] {
                finishWorker(id, worker);
            });
            worker->start();
        }
    }
    const auto ids = m_devices.keys();
    for (const auto &id : ids) {
        if (!present.contains(id)) {
            remove(id);
        }
    }
    scheduleSmbusRetry();
    emit changed();
}

void DeviceManager::finishWorker(const QString &id, DeviceWorker *worker)
{
    if (!m_workers.contains(worker)) {
        return;
    }
    // finished precedes TLS destruction. Keep the reservation until a successful join,
    // without making a stuck native cleanup block the daemon's event loop.
    if (m_smbusOwners.value(id) == worker && !worker->wait(0)) {
        const QPointer<DeviceWorker> retiring(worker);
        QTimer::singleShot(m_smbusBlocked.contains(id) ? 100 : 10, this, [this, id, retiring] {
            if (retiring) {
                finishWorker(id, retiring);
            }
        });
        return;
    }
    if (!worker->wait(3000)) {
        qFatal("Device worker did not finish thread-local cleanup");
    }
    const auto tickets = m_replies.keys();
    for (auto ticket : tickets) {
        if (m_replies[ticket].worker == worker) {
            auto reply = m_replies.take(ticket).callback;
            reply("device_unavailable", tr("Device stopped before applying the parameter."));
        }
    }
    for (auto &device : m_devices) {
        if (device.worker == worker) {
            device.worker = nullptr;
        }
    }
    if (m_smbusOwners.value(id) == worker) {
        m_smbusOwners.remove(id);
    }
    m_workers.remove(worker);
    delete worker;
    if (m_suspended && m_workers.isEmpty()) {
        emit suspended();
        if (m_resumePending) {
            finishResume();
        }
    } else if (!m_suspended && id.startsWith("smbus:")) {
        // An adapter change may have made this ID eligible while it was still owned.
        if (!m_smbusSeen.contains(id)) {
            discover();
        }
        scheduleSmbusRetry();
    }
}

void DeviceManager::stopWorker(DeviceWorker *worker, bool suspending)
{
    worker->stop(suspending);
    const auto owner = std::find(m_smbusOwners.cbegin(), m_smbusOwners.cend(), worker);
    if (owner == m_smbusOwners.cend()) {
        return;
    }
    const auto id = owner.key();
    const QPointer<DeviceWorker> retiring(worker);
    QTimer::singleShot(3000, Qt::PreciseTimer, this, [this, id, retiring] {
        if (retiring && m_smbusOwners.value(id) == retiring && !retiring->wait(0)) {
            m_smbusBlocked.insert(id);
            qWarning().noquote() << tr("SMBus worker stop timed out; replacement blocked: %1").arg(id);
        }
    });
}

void DeviceManager::remove(const QString &id)
{
    const auto device = m_devices.take(id);
    if (m_workers.contains(device.worker)) {
        stopWorker(device.worker);
    }
}

void DeviceManager::shutdown()
{
    if (m_stopping) {
        return;
    }
    m_stopping = true;
    m_resumeSettle.stop();
    m_smbusRetry.stop();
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
    m_smbusOwners.clear();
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
        if (device.snapshot.value("type") == "smbus" && device.snapshot.value("state") == "starting") {
            continue;
        }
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

quint64 DeviceManager::renderedFrames(const QString &id) const
{
    const auto it = m_devices.constFind(id);
    if (it != m_devices.cend() && m_workers.contains(it->worker)
        && it->snapshot.value("state") == "running") {
        return it->worker->renderedFrames();
    }
    return 0;
}

void DeviceManager::setProperty(const QString &id, const QString &name, const QVariant &value,
                                PropertyReply reply)
{
    const auto it = m_devices.constFind(id);
    if (it == m_devices.cend()) {
        reply("device_not_found", tr("Unknown device: %1").arg(id));
        return;
    }
    if (it->snapshot.value("state") == "absent") {
        reply("device_unavailable", tr("Device is off."));
        return;
    }
    if (it->snapshot.value("state") != "running" || !m_workers.contains(it->worker)) {
        reply("device_unavailable", tr("Device is not running."));
        return;
    }
    const quint64 ticket = ++m_ticket;
    m_replies.insert(ticket, {it->worker, std::move(reply)});
    const auto error = it->worker->property(ticket, name, value);
    if (!error.isEmpty()) {
        auto rejected = m_replies.take(ticket).callback;
        rejected("device_unavailable", error);
    }
}

#include "devicemanager.moc"

void DeviceManager::suspend()
{
    m_resumeSettle.stop();
    m_smbusRetry.stop();
    m_resumePending = false;
    m_suspended = true;
    // Keep missing IDs from a resume interrupted by another sleep.
    for (auto it = m_devices.cbegin(); it != m_devices.cend(); ++it) {
        if (it->snapshot.value("type") == "smbus" && it->snapshot.value("state") != "starting") {
            m_resumeMissing.insert(it.key());
        }
    }
    m_devices.clear();
    for (auto *worker : m_workers) {
        stopWorker(worker, true);
    }
    emit changed();
    if (m_workers.isEmpty()) {
        emit suspended();
    }
}

void DeviceManager::resume()
{
    if (m_suspended && !m_stopping && !m_resumeSettle.isActive() && !m_resumePending) {
        m_resumeSettle.start();
    }
}

void DeviceManager::setResumePolicy(int settleMs, const QList<int> &retryMs)
{
    m_resumeSettle.setInterval(qMax(0, settleMs));
    m_smbusRetryMs = retryMs;
}

void DeviceManager::finishResume()
{
    // Finish old sessions before reopening an endpoint; never overlap writers.
    if (!m_workers.isEmpty()) {
        m_resumePending = true;
        return;
    }
    m_resumePending = false;
    m_nextSmbusRetry = 0;
    for (auto *bus : smbusEnumerators(m_enumerator)) {
        bus->invalidateBackends();
    }
    m_enumerator->rescan();
    m_suspended = false;
    m_smbusSeen.clear();
    m_smbusAdapters.clear();
    discover();
}

void DeviceManager::scheduleSmbusRetry()
{
    if (m_resumeMissing.isEmpty()) {
        m_smbusRetry.stop();
        return;
    }
    if (m_suspended || m_stopping || m_rescanningSmbus || m_smbusRetry.isActive()) {
        return;
    }
    // Wait for the current probes to report their outcomes before spending another attempt.
    for (const auto &id : m_resumeMissing) {
        if (m_smbusOwners.contains(id)) {
            return;
        }
    }
    if (m_nextSmbusRetry < m_smbusRetryMs.size()) {
        m_smbusRetry.start(qMax(0, m_smbusRetryMs[m_nextSmbusRetry]));
    } else {
        auto ids = m_resumeMissing.values();
        ids.sort();
        qWarning().noquote() << tr("SMBus resume retries exhausted: %1").arg(ids.join(", "));
        m_resumeMissing.clear();
    }
}

void DeviceManager::retrySmbus()
{
    ++m_nextSmbusRetry;
    const auto retryIds = m_resumeMissing;
    m_smbusSeen.subtract(retryIds);
    QSet<QString> paths;
    for (auto it = m_smbusAdapters.cbegin(); it != m_smbusAdapters.cend(); ++it) {
        const auto prefix = "smbus:" + it.key() + ":0x";
        const auto onAdapter = [&prefix](const QString &id) { return id.startsWith(prefix); };
        if (std::any_of(retryIds.cbegin(), retryIds.cend(), onAdapter)
            && std::none_of(m_smbusOwners.keyBegin(), m_smbusOwners.keyEnd(), onAdapter)) {
            paths.insert(it.key());
        }
    }
    // A failed open or timed-out backend may never recover on its own. Drop it
    // only on routes without workers, so an identified neighbor keeps its session.
    {
        // A rescan can synchronously announce a route change before this round is issued.
        const QScopedValueRollback rescanning(m_rescanningSmbus, true);
        for (auto *bus : smbusEnumerators(m_enumerator)) {
            bus->resetUnusedBackends(paths);
            bus->rescan();
        }
    }
    discover(&retryIds);
}
