#include "virtualtransport.h"

bool VirtualTransport::fail(QString *error)
{
    *error = nextError;
    nextError.clear();
    return !error->isEmpty();
}

qint64 VirtualTransport::write(const QByteArray &bytes, QString *error)
{
    packets.append({Packet::Write, bytes, int(bytes.size()), 0, 0});
    return fail(error) ? -1 : bytes.size();
}

QByteArray VirtualTransport::read(int length, int timeoutMs, QString *error)
{
    packets.append({Packet::Read, {}, length, timeoutMs, 0});
    if (fail(error) || replies.isEmpty()) {
        return {};
    }
    return replies.dequeue().left(length);
}

qint64 VirtualTransport::sendFeatureReport(const QByteArray &bytes, QString *error)
{
    packets.append({Packet::SendFeature, bytes, int(bytes.size()), 0, 0});
    return fail(error) ? -1 : bytes.size();
}

QByteArray VirtualTransport::getFeatureReport(int reportId, int length, QString *error)
{
    packets.append({Packet::GetFeature, {}, length, 0, reportId});
    if (fail(error) || featureReplies.isEmpty()) {
        return {};
    }
    return featureReplies.dequeue().left(length);
}
