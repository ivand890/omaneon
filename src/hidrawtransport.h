#pragma once

#include "transport.h"

#include <memory>
#include <thread>

class HidrawTransport final : public Transport
{
public:
    explicit HidrawTransport(int fd);
    ~HidrawTransport() override;
    qint64 write(const QByteArray &bytes, QString *error) override;
    QByteArray read(int length, int timeoutMs, QString *error) override;
    qint64 sendFeatureReport(const QByteArray &bytes, QString *error) override;
    QByteArray getFeatureReport(int reportId, int length, QString *error) override;

private:
    struct Helper;
    struct OperationResult {
        qint64 count;
        int code;
        QByteArray bytes;
    };
    enum class Operation { Write, GetFeature, SendFeature };
    OperationResult boundedOperation(QByteArray bytes, int timeout, Operation operation);
    int feature(QByteArray *bytes, bool get, QString *error);
    int m_fd;
    bool m_failed = false;
    bool m_socket = false;
    std::shared_ptr<Helper> m_helper;
    std::thread m_thread;
};
