#include "virtualenumerator.h"
#include <QMutexLocker>

VirtualEnumerator::VirtualEnumerator(int count, QObject *parent) : DeviceEnumerator(parent)
{
    for (int i = 0; i < count; ++i) {
        DeviceEndpoint endpoint;
        endpoint.bus = "virtual";
        endpoint.path = QString::number(i);
        endpoint.name = tr("Virtual device %1").arg(i);
        addEndpoint(endpoint);
    }
}

QList<DeviceEndpoint> VirtualEnumerator::endpoints() const
{
    QMutexLocker lock(&m_mutex);
    return m_endpoints.values();
}

void VirtualEnumerator::addEndpoint(const DeviceEndpoint &endpoint)
{
    {
        QMutexLocker lock(&m_mutex);
        m_endpoints.insert(endpoint.id(), endpoint);
        m_recordings.insert(endpoint.id(), std::make_shared<VirtualTransport::Recording>());
    }
    emit changed();
}

void VirtualEnumerator::removeEndpoint(const QString &id)
{
    {
        QMutexLocker lock(&m_mutex);
        m_endpoints.remove(id);
    }
    emit changed();
}

std::unique_ptr<Transport> VirtualEnumerator::open(const DeviceEndpoint &endpoint, QString *error)
{
    QMutexLocker lock(&m_mutex);
    if (!m_endpoints.contains(endpoint.id())) {
        *error = tr("Endpoint was removed.");
        return {};
    }
    return std::make_unique<VirtualTransport>(m_recordings.value(endpoint.id()));
}

QList<VirtualTransport::Packet> VirtualEnumerator::packets(const QString &id) const
{
    std::shared_ptr<VirtualTransport::Recording> recording;
    {
        QMutexLocker lock(&m_mutex);
        recording = m_recordings.value(id);
    }
    if (!recording) {
        return {};
    }
    QMutexLocker lock(&recording->mutex);
    return recording->packets;
}

bool VirtualEnumerator::queueReadReply(const QString &id, const QByteArray &reply)
{
    QMutexLocker lock(&m_mutex);
    if (!m_endpoints.contains(id)) {
        return false;
    }
    const auto recording = m_recordings.value(id);
    QMutexLocker recordingLock(&recording->mutex);
    recording->replies.enqueue(reply);
    return true;
}
