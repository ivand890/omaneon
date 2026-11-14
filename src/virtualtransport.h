#pragma once

#include "transport.h"
#include <QList>
#include <QQueue>

class VirtualTransport final : public Transport
{
public:
    struct Packet {
        enum Kind { Write, Read, SendFeature, GetFeature } kind;
        QByteArray bytes;
        int length = 0;
        int timeoutMs = 0;
        int reportId = 0;
    };

    QList<Packet> packets;
    QQueue<QByteArray> replies;
    QQueue<QByteArray> featureReplies;
    QString nextError;

    qint64 write(const QByteArray &bytes, QString *error) override;
    QByteArray read(int length, int timeoutMs, QString *error) override;
    qint64 sendFeatureReport(const QByteArray &bytes, QString *error) override;
    QByteArray getFeatureReport(int reportId, int length, QString *error) override;

private:
    bool fail(QString *error);
};
