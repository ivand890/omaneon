#pragma once

#include "transport.h"
#include <QList>
#include <QQueue>
#include <QMutex>
#include <memory>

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

    struct Recording {
        QMutex mutex;
        QList<Packet> packets;
        QQueue<QByteArray> replies;
    };

    explicit VirtualTransport(std::shared_ptr<Recording> recording = {}) : m_recording(recording) {}
    QList<Packet> packets;
    QQueue<QByteArray> replies;
    QQueue<QByteArray> featureReplies;
    // Script exact transfer counts, including short writes, without touching hardware.
    QQueue<qint64> featureResults;
    QString nextError;

    qint64 write(const QByteArray &bytes, QString *error) override;
    QByteArray read(int length, int timeoutMs, QString *error) override;
    qint64 sendFeatureReport(const QByteArray &bytes, QString *error) override;
    QByteArray getFeatureReport(int reportId, int length, QString *error) override;

private:
    std::shared_ptr<Recording> m_recording;
    void record(const Packet &packet);
    bool fail(QString *error);
};
