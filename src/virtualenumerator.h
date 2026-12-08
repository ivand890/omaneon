#pragma once

#include "deviceenumerator.h"
#include "virtualtransport.h"
#include <QMutex>
#include <QMap>

class VirtualEnumerator final : public DeviceEnumerator
{
    Q_OBJECT
public:
    explicit VirtualEnumerator(int count = 0, QObject *parent = nullptr);
    QList<DeviceEndpoint> endpoints() const override;
    std::unique_ptr<Transport> open(const DeviceEndpoint &endpoint, QString *error) override;
    // Mutations belong on the enumerator's main thread. Opens may race removal.
    void addEndpoint(const DeviceEndpoint &endpoint);
    void removeEndpoint(const QString &id);
    QList<VirtualTransport::Packet> packets(const QString &id) const;
    bool queueReadReply(const QString &id, const QByteArray &reply);

private:
    mutable QMutex m_mutex;
    QMap<QString, DeviceEndpoint> m_endpoints;
    QMap<QString, std::shared_ptr<VirtualTransport::Recording>> m_recordings;
};
