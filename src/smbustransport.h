#pragma once

#include "smbusbus.h"
#include "transport.h"
#include <functional>
#include <atomic>
#include <memory>
#include <mutex>

struct SmbusAdapter
{
    std::atomic<bool> present{true};
    quint64 generation = 0;
    std::timed_mutex mutex;
    std::timed_mutex probes;
    std::shared_ptr<SmbusBus> bus;
    bool reopen = false;
    std::mutex routeMutex;
    QString node;
    std::function<std::shared_ptr<SmbusBus>(const QString &)> factory;
};

class PluginHost;

// One address and one adapter for this entire session. Only PluginHost can grant writes.
class SmbusTransport final : public Transport
{
public:
    SmbusTransport(std::shared_ptr<SmbusAdapter> adapter, int address);
    std::unique_lock<std::timed_mutex> probeLock();
    bool prepareProbe();
    qint64 write(const QByteArray &, QString *error) override;
    QByteArray read(int, int, QString *error) override;
    qint64 sendFeatureReport(const QByteArray &, QString *error) override;
    QByteArray getFeatureReport(int, int, QString *error) override;

private:
    friend class PluginHost;
    std::shared_ptr<SmbusAdapter> m_adapter;
    const int m_address;
    bool m_authorized = false;
    bool m_timedOut = false;
    SmbusResult operation(int kind, int command, int value = 0, const QByteArray &bytes = {});
};
