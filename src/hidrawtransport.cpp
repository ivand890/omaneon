#include "hidrawtransport.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <linux/hidraw.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace {
QString failure(int code)
{
    if (code == ENODEV || code == ENOENT || code == EIO || code == EPIPE) {
        return QCoreApplication::translate("HidrawTransport", "HID device went away.");
    }
    return QCoreApplication::translate("HidrawTransport", "HID operation failed: %1")
        .arg(QString::fromLocal8Bit(std::strerror(code)));
}

int ready(int fd, short events, int timeout, QElapsedTimer &timer, QString *error)
{
    for (;;) {
        pollfd descriptor{fd, events, 0};
        const int remaining = qMax(0, timeout - int(timer.elapsed()));
        const int result = ::poll(&descriptor, 1, remaining);
        if (result < 0 && errno == EINTR && timer.elapsed() < timeout) {
            continue;
        }
        if (result < 0) {
            *error = failure(errno);
            return -1;
        }
        if (descriptor.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            *error = failure(ENODEV);
            return -1;
        }
        return result;
    }
}
}

// Only the mailbox is locked: a stuck syscall must never hold the caller's lock.
struct HidrawTransport::Helper {
    explicit Helper(int descriptor) : fd(descriptor) {}
    ~Helper() { ::close(fd); }

    const int fd;
    std::mutex mutex;
    std::condition_variable changed;
    bool stop = false;
    bool pending = false;
    bool complete = false;
    Operation operation = Operation::Write;
    OperationResult result{-1, 0, {}};
};

HidrawTransport::OperationResult HidrawTransport::boundedOperation(
    QByteArray bytes, int timeout, Operation operation)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout);
    if (!m_helper) {
        const int fd = ::fcntl(m_fd, F_DUPFD_CLOEXEC, 0);
        if (fd < 0) {
            return {-1, errno, {}};
        }
        auto helper = std::make_shared<Helper>(fd);
        try {
            m_thread = std::thread([helper, socket = m_socket] {
                std::unique_lock<std::mutex> lock(helper->mutex);
                for (;;) {
                    helper->changed.wait(lock, [&] { return helper->stop || helper->pending; });
                    if (helper->stop) {
                        return;
                    }
                    auto data = std::move(helper->result.bytes);
                    const auto request = helper->operation;
                    helper->pending = false;
                    lock.unlock();
                    qint64 count;
                    if (request == Operation::Write) {
                        // Real hidraw descriptors need no speculative socket syscall.
                        count = socket
                            ? ::send(helper->fd, data.constData(), size_t(data.size()), MSG_NOSIGNAL)
                            : ::write(helper->fd, data.constData(), size_t(data.size()));
                    } else {
                        const auto ioctlRequest = request == Operation::GetFeature
                            ? HIDIOCGFEATURE(data.size()) : HIDIOCSFEATURE(data.size());
                        count = ::ioctl(helper->fd, ioctlRequest, data.data());
                    }
                    const int code = errno;
                    lock.lock();
                    if (helper->stop) {
                        return;
                    }
                    helper->result = {count, code, std::move(data)};
                    helper->complete = true;
                    helper->changed.notify_one();
                }
            });
        } catch (const std::system_error &) {
            return {-1, EAGAIN, {}};
        }
        m_helper = std::move(helper);
    }
    std::unique_lock<std::mutex> lock(m_helper->mutex);
    m_helper->operation = operation;
    m_helper->result.bytes = std::move(bytes);
    m_helper->complete = false;
    m_helper->pending = true;
    m_helper->changed.notify_one();
    if (!m_helper->changed.wait_until(lock, deadline, [&] { return m_helper->complete; })) {
        m_failed = true;
        m_helper->stop = true;
        m_helper->changed.notify_one();
        // The thread retains its fd and buffer until the kernel returns. It never
        // touches this transport, and no further operation can be submitted.
        m_thread.detach();
        return {-1, ETIMEDOUT, {}};
    }
    return std::move(m_helper->result);
}

HidrawTransport::HidrawTransport(int fd) : m_fd(fd)
{
    struct stat status{};
    m_socket = ::fstat(fd, &status) == 0 && S_ISSOCK(status.st_mode);
    // Injected descriptors must also be nonblocking after readiness races.
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        m_failed = true;
    }
}

HidrawTransport::~HidrawTransport()
{
    if (m_thread.joinable()) {
        {
            std::lock_guard<std::mutex> lock(m_helper->mutex);
            m_helper->stop = true;
        }
        m_helper->changed.notify_one();
        m_thread.join();
    }
    ::close(m_fd);
}

qint64 HidrawTransport::write(const QByteArray &bytes, QString *error)
{
    error->clear();
    if (m_failed) {
        *error = failure(ENODEV);
        return -1;
    }
    if (bytes.isEmpty()) {
        return 0;
    }
    QElapsedTimer timer;
    timer.start();
    for (;;) {
        const int state = ready(m_fd, POLLOUT, 250, timer, error);
        if (state <= 0) {
            if (!state) {
                m_failed = true;
                *error = QCoreApplication::translate("HidrawTransport", "HID write timed out.");
            }
            return -1;
        }
        // Some HID drivers also perform synchronous USB output from write().
        const auto result = boundedOperation(bytes, qMax(0, 250 - int(timer.elapsed())),
                                             Operation::Write);
        if (result.count < 0 && (result.code == EINTR || result.code == EAGAIN)
            && timer.elapsed() < 250) {
            continue;
        }
        if (result.code == ETIMEDOUT && result.count < 0) {
            m_failed = true;
            *error = QCoreApplication::translate("HidrawTransport", "HID write timed out.");
        } else if (result.count < 0) {
            *error = failure(result.code);
        } else if (result.count != bytes.size()) {
            *error = QCoreApplication::translate("HidrawTransport", "Short HID report write.");
        }
        return error->isEmpty() ? result.count : -1;
    }
}

QByteArray HidrawTransport::read(int length, int timeoutMs, QString *error)
{
    error->clear();
    if (m_failed) {
        *error = failure(ENODEV);
        return {};
    }
    if (length <= 0) {
        return {};
    }
    QByteArray bytes(qMin(length, 1048576), '\0');
    QElapsedTimer timer;
    timer.start();
    const int timeout = qBound(0, timeoutMs, 1000);
    for (;;) {
        if (ready(m_fd, POLLIN, timeout, timer, error) <= 0) {
            return {};
        }
        // hidraw honors O_NONBLOCK for reads, so readiness races cannot block
        // this thread. Only output and feature ioctls need the helper.
        const auto count = ::read(m_fd, bytes.data(), size_t(bytes.size()));
        if (count < 0 && (errno == EINTR || errno == EAGAIN)) {
            if (timer.elapsed() < timeout) {
                continue;
            }
            return {};
        }
        if (count <= 0) {
            *error = failure(count == 0 ? ENODEV : errno);
            return {};
        }
        bytes.resize(count);
        return bytes;
    }
}

int HidrawTransport::feature(QByteArray *bytes, bool get, QString *error)
{
    error->clear();
    if (m_failed || bytes->isEmpty() || bytes->size() >= (1 << _IOC_SIZEBITS)) {
        *error = QCoreApplication::translate("HidrawTransport", "Invalid or unavailable HID feature report.");
        return -1;
    }
    // Feature ioctls ignore O_NONBLOCK; the persistent helper bounds the wait.
    const auto value = boundedOperation(*bytes, 250,
                                       get ? Operation::GetFeature : Operation::SendFeature);
    if (value.count < 0 && value.code == ETIMEDOUT) {
        // At most one abandoned request per transport; never retry after timeout.
        m_failed = true;
        *error = QCoreApplication::translate("HidrawTransport", "HID feature report timed out.");
        return -1;
    }
    if (value.count < 0) {
        *error = failure(value.code);
        return -1;
    }
    *bytes = value.bytes.left(value.count);
    return int(value.count);
}

qint64 HidrawTransport::sendFeatureReport(const QByteArray &bytes, QString *error)
{
    auto data = bytes;
    return feature(&data, false, error);
}

QByteArray HidrawTransport::getFeatureReport(int reportId, int length, QString *error)
{
    QByteArray bytes(qBound(0, length, 1048576), '\0');
    if (!bytes.isEmpty()) {
        bytes[0] = char(reportId);
    }
    return feature(&bytes, true, error) < 0 ? QByteArray() : bytes;
}
