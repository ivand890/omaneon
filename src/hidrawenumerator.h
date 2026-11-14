#pragma once

#include "deviceenumerator.h"
#include <QFileSystemWatcher>
#include <QMap>
#include <QMutex>
#include <QTimer>

class HidrawEnumerator : public DeviceEnumerator
{
    Q_OBJECT
public:
    explicit HidrawEnumerator(const QString &sysRoot = "/sys", const QString &devRoot = "/dev",
                              QObject *parent = nullptr);
    QList<DeviceEndpoint> endpoints() const override;
    std::unique_ptr<Transport> open(const DeviceEndpoint &endpoint, QString *error) override;
    static QPair<int, int> collectionUsage(const QByteArray &descriptor);

private:
    void rescan();
    const QString m_sysRoot;
    const QString m_devRoot;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    mutable QMutex m_mutex;
    QList<DeviceEndpoint> m_endpoints;
    QMap<QString, QString> m_nodes;
};
