#pragma once

#include "deviceenumerator.h"
#include "smbustransport.h"
#include <QFileSystemWatcher>
#include <QMap>
#include <QMutex>
#include <QSet>
#include <QTimer>

class SmbusEnumerator final : public DeviceEnumerator
{
    Q_OBJECT
public:
    using BusFactory = std::function<std::shared_ptr<SmbusBus>(const QString &node)>;
    explicit SmbusEnumerator(const QString &sysRoot = "/sys", const QString &devRoot = "/dev",
                             BusFactory factory = {}, QObject *parent = nullptr);
    QList<DeviceEndpoint> endpoints() const override;
    QString nodePath(const DeviceEndpoint &endpoint) const;
    std::unique_ptr<Transport> open(const DeviceEndpoint &endpoint, QString *error) override;
    void rescan() override;
    quint64 connectionGeneration(const QString &path) const;
    // Call only after all pre-suspend workers have ended.
    void invalidateBackends();
    // The daemon must never wait for an adapter or a timed-out helper.
    bool prepareRecovery(const QString &path, bool unused);

private:
    void retire(const QString &path, const std::shared_ptr<SmbusAdapter> &adapter);
    quint64 m_generation = 0;
    QString m_sysRoot;
    QString m_devRoot;
    BusFactory m_factory;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    mutable QMutex m_mutex;
    QList<DeviceEndpoint> m_endpoints;
    QMap<QString, std::shared_ptr<SmbusAdapter>> m_adapters;
    QMap<QString, std::shared_ptr<SmbusAdapter>> m_retiring;
};
