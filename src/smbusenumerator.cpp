#include "smbusenumerator.h"
#include "i2cdevbus.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QMutexLocker>
#include <QRegularExpression>
#include <algorithm>

namespace {
QString contents(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.read(4096)).trimmed() : QString();
}

bool busy(const std::shared_ptr<SmbusAdapter> &adapter)
{
    std::unique_lock<std::timed_mutex> lock(adapter->mutex, std::try_to_lock);
    return !lock || (adapter->bus && adapter->bus->state() == SmbusBus::State::Retiring);
}
}

SmbusEnumerator::SmbusEnumerator(const QString &sysRoot, const QString &devRoot,
                               BusFactory factory, QObject *parent)
    : DeviceEnumerator(parent), m_sysRoot(sysRoot), m_devRoot(devRoot), m_factory(std::move(factory))
{
    if (!m_factory) {
        m_factory = [](const QString &node) { return std::make_shared<I2cDevBus>(node); };
    }
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(250);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_debounce.start(); });
    connect(&m_debounce, &QTimer::timeout, this, &SmbusEnumerator::rescan);
    rescan();
}

void SmbusEnumerator::rescan()
{
    const QString root = m_sysRoot + "/bus/i2c/devices";
    for (const auto &path : {m_sysRoot, m_sysRoot + "/bus/i2c", root}) {
        if (QFileInfo(path).isDir() && !m_watcher.directories().contains(path)) {
            m_watcher.addPath(path);
        }
    }
    QList<DeviceEndpoint> endpoints;
    QMap<QString, QString> nodes;
    for (const auto &node : QDir(root).entryList({"i2c-*"}, QDir::Dirs, QDir::Name)) {
        if (!QRegularExpression("^i2c-[0-9]+$").match(node).hasMatch()) {
            continue;
        }
        const QString resolved = QFileInfo(root + '/' + node).canonicalFilePath();
        if (resolved.isEmpty()) {
            continue;
        }
        QDir ancestor(resolved);
        QVariantMap pci;
        QString pciAddress;
        while (ancestor.cdUp()) {
            // Stop at the nearest PCI function, even when its identity is incomplete.
            if (!QRegularExpression("^[0-9a-fA-F]{4}:[0-9a-fA-F]{2}:[0-9a-fA-F]{2}\\.[0-7]$")
                     .match(ancestor.dirName()).hasMatch()) {
                continue;
            }
            pciAddress = ancestor.dirName().toLower();
            const QStringList fields{"vendor", "device", "subsystem_vendor", "subsystem_device", "class"};
            const QStringList keys{"pciVendor", "pciDevice", "pciSubsystemVendor",
                                   "pciSubsystemDevice", "pciClass"};
            for (int i = 0; i < fields.size(); ++i) {
                bool ok = false;
                const uint value = contents(ancestor.filePath(fields[i])).toUInt(&ok, 16);
                if (!ok || value > (i == 4 ? 0xffffffu : 0xffffu)) {
                    pci.clear();
                    break;
                }
                pci.insert(keys[i], value);
            }
            break;
        }
        // Display controllers only: this also excludes chipset SMBus and orphan adapters.
        if (pci.size() != 5 || (pci.value("pciClass").toUInt() >> 16) != 0x03) {
            continue;
        }
        const QString name = contents(resolved + "/name");
        if (name.isEmpty()) {
            continue;
        }
        // NVIDIA names contain the GPU-local adapter index, rather than i2c-N.
        const QString hash = QString::fromLatin1(QCryptographicHash::hash(name.toUtf8(),
                                                QCryptographicHash::Sha256).toHex().left(16));
        DeviceEndpoint endpoint;
        endpoint.bus = "smbus";
        endpoint.path = pciAddress + ':' + hash;
        endpoint.name = name;
        endpoint.adapter = pci;
        endpoint.adapter.insert("name", name);
        if (nodes.contains(endpoint.path)) {
            // Indistinguishable names cannot safely receive a reboot-stable identity.
            nodes[endpoint.path].clear();
            continue;
        }
        endpoints.append(endpoint);
        nodes.insert(endpoint.path, m_devRoot + '/' + node);
    }
    endpoints.erase(std::remove_if(endpoints.begin(), endpoints.end(), [&](const DeviceEndpoint &ep) {
        return nodes.value(ep.path).isEmpty();
    }), endpoints.end());
    bool different = false;
    {
        QMutexLocker lock(&m_mutex);
        QMap<QString, QVariantMap> before;
        QMap<QString, QVariantMap> after;
        for (const auto &ep : m_endpoints) {
            before.insert(ep.path, ep.properties());
        }
        QMap<QString, std::shared_ptr<SmbusAdapter>> adapters;
        for (const auto &ep : endpoints) {
            after.insert(ep.path, ep.properties());
            auto adapter = m_adapters.value(ep.path);
            if (adapter && (before.value(ep.path) != ep.properties()
                || adapter->node != nodes.value(ep.path))) {
                retire(ep.path, adapter);
                adapter.reset();
                different = true;
            }
            if (!adapter) {
                adapter = std::make_shared<SmbusAdapter>();
                adapter->factory = m_factory;
                adapter->generation = ++m_generation;
            }
            {
                std::lock_guard<std::mutex> route(adapter->routeMutex);
                adapter->node = nodes.value(ep.path);
            }
            adapters.insert(ep.path, adapter);
        }
        for (auto it = m_adapters.cbegin(); it != m_adapters.cend(); ++it) {
            if (!adapters.contains(it.key())) {
                retire(it.key(), it.value());
            }
        }
        different = different || before != after;
        m_endpoints = endpoints;
        m_adapters = adapters;
    }
    if (different) {
        emit changed();
    }
}

QList<DeviceEndpoint> SmbusEnumerator::endpoints() const
{
    QMutexLocker lock(&m_mutex);
    return m_endpoints;
}

std::unique_ptr<Transport> SmbusEnumerator::open(const DeviceEndpoint &endpoint, QString *error)
{
    QMutexLocker lock(&m_mutex);
    const auto adapter = m_adapters.value(endpoint.path);
    if (!adapter || endpoint.address < 0x08 || endpoint.address > 0x77) {
        *error = tr("SMBus adapter went away or address is invalid.");
        return {};
    }
    if (auto previous = m_retiring.value(endpoint.path)) {
        if (busy(previous)) {
            *error = tr("Previous SMBus transfer is still in progress.");
            return {};
        }
        m_retiring.remove(endpoint.path);
    }
    error->clear();
    return std::make_unique<SmbusTransport>(adapter, endpoint.address);
}

QString SmbusEnumerator::nodePath(const DeviceEndpoint &endpoint) const
{
    QMutexLocker lock(&m_mutex);
    const auto adapter = m_adapters.value(endpoint.path);
    return adapter ? adapter->node : QString();
}

quint64 SmbusEnumerator::connectionGeneration(const QString &path) const
{
    QMutexLocker lock(&m_mutex);
    const auto adapter = m_adapters.value(path);
    return adapter ? adapter->generation : 0;
}

void SmbusEnumerator::retire(const QString &path, const std::shared_ptr<SmbusAdapter> &adapter)
{
    adapter->present = false;
    // A suspend or route change must not discard the only record of a detached ioctl.
    if (busy(adapter)) {
        m_retiring.insert(path, adapter);
    }
}

void SmbusEnumerator::invalidateBackends()
{
    QMutexLocker lock(&m_mutex);
    for (auto it = m_adapters.begin(); it != m_adapters.end(); ++it) {
        auto &adapter = it.value();
        // Retire the entire connection so no retained transport can use an old descriptor.
        retire(it.key(), adapter);
        auto fresh = std::make_shared<SmbusAdapter>();
        fresh->node = adapter->node;
        fresh->factory = m_factory;
        fresh->generation = ++m_generation;
        adapter = std::move(fresh);
    }
}

bool SmbusEnumerator::prepareRecovery(const QString &path, bool unused)
{
    QMutexLocker lock(&m_mutex);
    const auto adapter = m_adapters.value(path);
    if (!adapter) {
        return true;
    }
    std::unique_lock<std::timed_mutex> guard(adapter->mutex, std::try_to_lock);
    if (!guard || (adapter->bus && adapter->bus->state() == SmbusBus::State::Retiring)) {
        return false;
    }
    // An unused backend may also cache a failed open. Leave teardown to the next worker.
    adapter->reopen = unused;
    return true;
}
