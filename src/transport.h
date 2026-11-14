#pragma once

#include <QByteArray>
#include <QString>

// Implementations must bound blocking operations so an interrupted host can return.
class Transport
{
public:
    virtual ~Transport() = default;
    virtual qint64 write(const QByteArray &bytes, QString *error) = 0;
    virtual QByteArray read(int length, int timeoutMs, QString *error) = 0;
    virtual qint64 sendFeatureReport(const QByteArray &bytes, QString *error) = 0;
    virtual QByteArray getFeatureReport(int reportId, int length, QString *error) = 0;
};
