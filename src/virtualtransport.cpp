#include "virtualtransport.h"
#include <QMutexLocker>

void VirtualTransport::record(const Packet &packet)
{
    // Standalone hosts keep their original log; worker tests read the synchronized recording.
    if (m_recording) {
        QMutexLocker lock(&m_recording->mutex);
        m_recording->packets.append(packet);
    } else {
        packets.append(packet);
    }
}


bool VirtualTransport::fail(QString *error)
{
    *error = nextError;
    nextError.clear();
    return !error->isEmpty();
}

qint64 VirtualTransport::write(const QByteArray &bytes, QString *error)
{
    record({Packet::Write, bytes, int(bytes.size()), 0, 0});
    return fail(error) ? -1 : bytes.size();
}

QByteArray VirtualTransport::read(int length, int timeoutMs, QString *error)
{
    record({Packet::Read, {}, length, timeoutMs, 0});
    if (fail(error)) {
        return {};
    }
    QMutexLocker lock(m_recording ? &m_recording->mutex : nullptr);
    auto &queue = m_recording && !m_recording->replies.isEmpty() ? m_recording->replies : replies;
    return queue.isEmpty() ? QByteArray() : queue.dequeue().left(length);
}

qint64 VirtualTransport::sendFeatureReport(const QByteArray &bytes, QString *error)
{
    record({Packet::SendFeature, bytes, int(bytes.size()), 0, 0});
    if (fail(error)) {
        return -1;
    }
    return featureResults.isEmpty() ? bytes.size() : featureResults.dequeue();
}

QByteArray VirtualTransport::getFeatureReport(int reportId, int length, QString *error)
{
    record({Packet::GetFeature, {}, length, 0, reportId});
    if (fail(error) || featureReplies.isEmpty()) {
        return {};
    }
    return featureReplies.dequeue().left(length);
}
