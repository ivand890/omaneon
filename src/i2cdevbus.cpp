#include "i2cdevbus.h"

#include <QCoreApplication>
#include <QFile>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fcntl.h>
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
#include <mutex>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {
QString failure(int code)
{
    const char *text = "SMBus operation failed: %1";
    if (code == EBUSY) {
        text = "SMBus address is claimed by a kernel driver (busy): %1";
    } else if (code == ENXIO || code == EREMOTEIO) {
        text = "SMBus slave did not acknowledge (NACK): %1";
    } else if (code == ETIMEDOUT) {
        text = "SMBus operation timed out: %1";
    } else if (code == EACCES || code == EPERM) {
        text = "SMBus access denied; install the Omaneon GPU udev rules: %1";
    }
    return QCoreApplication::translate("I2cDevBus", text)
        .arg(QString::fromLocal8Bit(std::strerror(code)));
}

constexpr unsigned long required = I2C_FUNC_SMBUS_READ_BYTE_DATA | I2C_FUNC_SMBUS_WRITE_BYTE_DATA
    | I2C_FUNC_SMBUS_WRITE_WORD_DATA | I2C_FUNC_SMBUS_WRITE_BLOCK_DATA;
}

struct I2cDevBus::Helper
{
    QString node;
    SystemCalls calls;
    std::mutex mutex;
    std::condition_variable changed;
    bool stop = false;
    bool pending = false;
    bool complete = false;
    std::atomic<bool> retired{false};
    int address = 0;
    int command = 0;
    int size = 0;
    bool read = false;
    union i2c_smbus_data data{};
    SmbusResult result;
};

I2cDevBus::I2cDevBus(const QString &node)
    : I2cDevBus(node, {
        [](const QString &path) {
            return ::open(QFile::encodeName(path).constData(), O_RDWR | O_CLOEXEC | O_NONBLOCK);
        },
        [](int fd, unsigned long request, unsigned long arg) { return ::ioctl(fd, request, arg); },
        [](int fd) { ::close(fd); }
    })
{
}

I2cDevBus::I2cDevBus(const QString &node, SystemCalls calls, int timeoutMs)
    : m_helper(std::make_shared<Helper>()), m_timeoutMs(qBound(1, timeoutMs, 1000))
{
    m_helper->node = node;
    m_helper->calls = std::move(calls);
    // Only this helper owns the descriptor and kernel buffers. On a deadline it
    // may outlive the caller, but must never start another transaction.
    m_thread = std::thread([state = m_helper] {
        int fd = -1;
        bool checked = false;
        QString setupError;
        const auto invoke = [&](unsigned long request, unsigned long arg) {
            int result;
            do {
                result = state->calls.ioctl(fd, request, arg);
                if (result < 0 && errno == EINTR) {
                    std::lock_guard<std::mutex> lock(state->mutex);
                    if (state->stop) {
                        return -1;
                    }
                }
            } while (result < 0 && errno == EINTR);
            return result;
        };
        std::unique_lock<std::mutex> lock(state->mutex);
        for (;;) {
            state->changed.wait(lock, [&] { return state->stop || state->pending; });
            if (state->stop) {
                break;
            }
            const int address = state->address;
            const int command = state->command;
            const int size = state->size;
            const bool read = state->read;
            auto data = state->data;
            state->pending = false;
            lock.unlock();
            if (!checked) {
                checked = true;
                do {
                    fd = state->calls.open(state->node);
                    std::lock_guard<std::mutex> guard(state->mutex);
                    if (state->stop) {
                        break;
                    }
                } while (fd < 0 && errno == EINTR);
                unsigned long functions = 0;
                bool cancelled;
                {
                    std::lock_guard<std::mutex> guard(state->mutex);
                    cancelled = state->stop;
                }
                if (fd < 0 || cancelled
                    || invoke(I2C_FUNCS, reinterpret_cast<unsigned long>(&functions)) < 0) {
                    setupError = failure(errno);
                } else if ((functions & required) != required) {
                    setupError = QCoreApplication::translate("I2cDevBus",
                        "Adapter lacks required SMBus byte read, byte/word/block write functionality.");
                }
            }
            SmbusResult result{false, 0, setupError};
            // Check cancellation between setup, selection and transfer. A timed
            // out helper cannot issue a delayed payload after returning to its caller.
            const auto stopped = [&] {
                std::lock_guard<std::mutex> guard(state->mutex);
                return state->stop;
            };
            if (setupError.isEmpty() && !stopped()) {
                if (invoke(I2C_SLAVE, unsigned(address)) < 0) {
                    result.error = failure(errno);
                } else if (!stopped()) {
                    i2c_smbus_ioctl_data request{};
                    request.read_write = read ? I2C_SMBUS_READ : I2C_SMBUS_WRITE;
                    request.command = command;
                    request.size = size;
                    request.data = &data;
                    if (invoke(I2C_SMBUS, reinterpret_cast<unsigned long>(&request)) < 0) {
                        result.error = failure(errno);
                    } else {
                        result = {true, read ? int(data.byte) : 0, {}};
                    }
                }
            }
            lock.lock();
            state->result = result;
            state->complete = true;
            state->changed.notify_one();
        }
        lock.unlock();
        if (fd >= 0) {
            state->calls.close(fd);
        }
        state->retired = true;
    });
}

I2cDevBus::~I2cDevBus()
{
    if (m_thread.joinable()) {
        {
            std::lock_guard<std::mutex> lock(m_helper->mutex);
            m_helper->stop = true;
        }
        m_helper->changed.notify_one();
        m_thread.join();
    }
}

SmbusBus::State I2cDevBus::state() const
{
    if (!m_failed) {
        return State::Ready;
    }
    return m_helper->retired ? State::Failed : State::Retiring;
}

SmbusResult I2cDevBus::operation(int address, int command, int size, bool read,
                                int value, const QByteArray &bytes)
{
    if (address < 0x08 || address > 0x77 || command < 0 || command > 255
        || value < 0 || value > (size == I2C_SMBUS_WORD_DATA ? 65535 : 255)
        || (size == I2C_SMBUS_BLOCK_DATA && (bytes.isEmpty() || bytes.size() > 32))) {
        return {false, 0, QCoreApplication::translate("I2cDevBus", "Invalid SMBus operation arguments.")};
    }
    if (m_failed) {
        return {false, 0, failure(ETIMEDOUT)};
    }
    std::unique_lock<std::mutex> lock(m_helper->mutex);
    m_helper->address = address;
    m_helper->command = command;
    m_helper->size = size;
    m_helper->read = read;
    m_helper->data = {};
    if (size == I2C_SMBUS_BLOCK_DATA) {
        m_helper->data.block[0] = bytes.size();
        for (qsizetype i = 0; i < bytes.size(); ++i) {
            m_helper->data.block[i + 1] = quint8(bytes[i]);
        }
    } else if (size == I2C_SMBUS_WORD_DATA) {
        m_helper->data.word = value;
    } else {
        m_helper->data.byte = value;
    }
    m_helper->pending = true;
    m_helper->complete = false;
    m_helper->changed.notify_one();
    if (!m_helper->changed.wait_for(lock, std::chrono::milliseconds(m_timeoutMs),
                                   [&] { return m_helper->complete; })) {
        m_failed = true;
        m_helper->stop = true;
        m_helper->changed.notify_one();
        m_thread.detach();
        return {false, 0, failure(ETIMEDOUT)};
    }
    return m_helper->result;
}

SmbusResult I2cDevBus::readByteData(int address, int command)
{
    return operation(address, command, I2C_SMBUS_BYTE_DATA, true);
}

SmbusResult I2cDevBus::writeByteData(int address, int command, int value)
{
    return operation(address, command, I2C_SMBUS_BYTE_DATA, false, value);
}

SmbusResult I2cDevBus::writeWordData(int address, int command, int word)
{
    return operation(address, command, I2C_SMBUS_WORD_DATA, false, word);
}

SmbusResult I2cDevBus::writeBlockData(int address, int command, const QByteArray &bytes)
{
    return operation(address, command, I2C_SMBUS_BLOCK_DATA, false, 0, bytes);
}
