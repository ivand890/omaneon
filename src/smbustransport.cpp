#include "smbustransport.h"
#include <QCoreApplication>
#include <chrono>

SmbusTransport::SmbusTransport(std::shared_ptr<SmbusAdapter> adapter, int address)
    : m_adapter(std::move(adapter)), m_address(address)
{
}

std::unique_lock<std::timed_mutex> SmbusTransport::probeLock()
{
    std::unique_lock<std::timed_mutex> lock(m_adapter->probes, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(10))) {
        return lock;
    }
    return lock;
}

SmbusResult SmbusTransport::operation(int kind, int command, int value, const QByteArray &bytes)
{
    if (m_address < 0x08 || m_address > 0x77 || (kind != 0 && !m_authorized)) {
        return {false, 0, QCoreApplication::translate("SmbusTransport", "SMBus address is not identified.")};
    }
    std::unique_lock<std::timed_mutex> lock(m_adapter->mutex, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(250))) {
        return {false, 0, QCoreApplication::translate("SmbusTransport", "SMBus adapter lock timed out.")};
    }
    if (!m_adapter->present.load()) {
        return {false, 0, QCoreApplication::translate("SmbusTransport", "SMBus adapter went away.")};
    }
    if (!m_adapter->bus) {
        std::lock_guard<std::mutex> route(m_adapter->routeMutex);
        m_adapter->bus = m_adapter->factory(m_adapter->node);
    }
    if (!m_adapter->bus) {
        return {false, 0, QCoreApplication::translate("SmbusTransport", "SMBus backend unavailable.")};
    }
    switch (kind) {
    case 0:
        return m_adapter->bus->readByteData(m_address, command);
    case 1:
        return m_adapter->bus->writeByteData(m_address, command, value);
    case 2:
        return m_adapter->bus->writeWordData(m_address, command, value);
    case 3:
        return m_adapter->bus->writeBlockData(m_address, command, bytes);
    }
    return {};
}

qint64 SmbusTransport::write(const QByteArray &, QString *error)
{
    *error = QCoreApplication::translate("SmbusTransport",
                                         "HID operations are unavailable on SMBus devices.");
    return -1;
}

QByteArray SmbusTransport::read(int, int, QString *error)
{
    write({}, error);
    return {};
}

qint64 SmbusTransport::sendFeatureReport(const QByteArray &, QString *error)
{
    return write({}, error);
}

QByteArray SmbusTransport::getFeatureReport(int, int, QString *error)
{
    return read(0, 0, error);
}
