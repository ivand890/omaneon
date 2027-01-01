#pragma once

#include "smbusbus.h"
#include <functional>
#include <memory>
#include <thread>

class I2cDevBus final : public SmbusBus
{
public:
    struct SystemCalls {
        std::function<int(const QString &)> open;
        std::function<int(int, unsigned long, unsigned long)> ioctl;
        std::function<void(int)> close;
    };
    explicit I2cDevBus(const QString &node);
    I2cDevBus(const QString &node, SystemCalls calls, int timeoutMs = 250);
    ~I2cDevBus() override;
    State state() const override;
    SmbusResult readByteData(int address, int command) override;
    SmbusResult writeByteData(int address, int command, int value) override;
    SmbusResult writeWordData(int address, int command, int word) override;
    SmbusResult writeBlockData(int address, int command, const QByteArray &bytes) override;

private:
    struct Helper;
    std::shared_ptr<Helper> m_helper;
    std::thread m_thread;
    int m_timeoutMs;
    bool m_failed = false;
    SmbusResult operation(int address, int command, int size, bool read,
                          int value = 0, const QByteArray &bytes = {});
};
