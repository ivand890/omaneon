#include "daemonclient.h"
#include "daemon.h"
#include <QJsonArray>
#include <QJsonDocument>

DaemonClient::DaemonClient(const QString &socketPath, QObject *parent)
    : QObject(parent), m_path(socketPath)
{
    connect(&m_socket, &QLocalSocket::connected, this, &DaemonClient::changed);
    connect(&m_socket, &QLocalSocket::readyRead, this, &DaemonClient::readReplies);
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        m_buffer.clear();
        m_status = {};
        m_devices.clear();
        m_color.clear();
        emit changed();
        failAll(tr("Daemon disconnected."));
    });
    connect(&m_socket, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError error) {
        const QString message = m_socket.errorString();
        failAll(message);
        emit connectionFailed(error == QLocalSocket::ServerNotFoundError
                              || error == QLocalSocket::ConnectionRefusedError, message);
    });
    connect(&m_retry, &QTimer::timeout, this, [this] {
        connectToDaemon();
        if (connected() && m_pending.isEmpty()) {
            refresh();
        }
    });
    connect(&m_socket, &QLocalSocket::connected, this, [this] {
        if (m_retry.isActive()) {
            refresh();
        }
    });
}

DaemonClient::~DaemonClient()
{
    // QLocalSocket emits disconnected after our reply storage has been destroyed.
    m_socket.disconnect(this);
    m_socket.abort();
}

void DaemonClient::connectToDaemon()
{
    if (m_socket.state() == QLocalSocket::UnconnectedState) {
        m_socket.connectToServer(m_path);
    }
}

void DaemonClient::startMonitoring(int intervalMs)
{
    m_retry.start(intervalMs);
    connectToDaemon();
}

void DaemonClient::refresh()
{
    request("status", {}, [](const QJsonObject &, const QString &) {});
    requestValue("devices.list", {}, [this](const QJsonValue &value, const QString &error) {
        if (error.isEmpty() && value.isArray()) {
            m_devices = value.toArray().toVariantList();
            emit changed();
        }
    });
    request("color.get", {}, [this](const QJsonObject &value, const QString &error) {
        if (error.isEmpty()) {
            m_color = value.value("color").toString();
            emit changed();
        }
    });
}

void DaemonClient::setFillColor(const QString &color)
{
    request("color.set", {{"color", color}}, [this](const QJsonObject &value, const QString &error) {
        m_error = error;
        if (error.isEmpty()) {
            m_color = value.value("color").toString();
        }
        emit changed();
    });
}

void DaemonClient::request(const QString &method, const QJsonObject &params, Reply reply, int timeoutMs)
{
    requestValue(method, params, [reply](const QJsonValue &value, const QString &error) {
        reply(value.toObject(), error);
    }, timeoutMs);
}

void DaemonClient::requestValue(const QString &method, const QJsonObject &params, ValueReply reply,
                                int timeoutMs)
{
    if (!connected()) {
        reply({}, tr("Daemon is not connected."));
        return;
    }
    const QString id = QString::number(++m_nextId);
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    m_pending.insert(id, {std::move(reply), timer, method});
    connect(timer, &QTimer::timeout, this, [this, id] {
        if (!m_pending.contains(id)) {
            return;
        }
        const auto pending = m_pending.take(id);
        pending.timer->deleteLater();
        pending.reply({}, tr("Daemon request timed out."));
    });
    timer->start(timeoutMs);
    const QJsonObject request{{"id", id}, {"method", method}, {"params", params}};
    m_socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
}

void DaemonClient::failAll(const QString &message)
{
    const auto pending = m_pending;
    m_pending.clear();
    for (const auto &item : pending) {
        item.timer->stop();
        item.timer->deleteLater();
        item.reply({}, message);
    }
}

void DaemonClient::readReplies()
{
    m_buffer += m_socket.readAll();
    while (!m_buffer.isEmpty()) {
        const qsizetype newline = m_buffer.indexOf('\n');
        if (newline > Daemon::MaxLine || (newline < 0 && m_buffer.size() > Daemon::MaxLine)) {
            failAll(tr("Daemon response exceeds 1 MiB."));
            m_socket.abort();
            return;
        }
        if (newline < 0) {
            return;
        }
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(m_buffer.left(newline), &parseError);
        m_buffer.remove(0, newline + 1);
        const auto object = document.object();
        const QString id = object.value("id").toString();
        const bool result = object.contains("result");
        const bool error = object.value("error").isObject();
        if (parseError.error != QJsonParseError::NoError || !document.isObject()
            || !object.value("id").isString() || result == error
            || (result && !object.value("result").isObject() && !object.value("result").isArray())) {
            failAll(tr("Invalid daemon response."));
            m_socket.abort();
            return;
        }
        if (!m_pending.contains(id)) {
            // A reply can arrive after its timeout.
            continue;
        }
        const auto pending = m_pending.take(id);
        pending.timer->stop();
        pending.timer->deleteLater();
        if (error) {
            pending.reply({}, object.value("error").toObject().value("message")
                          .toString(tr("Daemon request failed.")));
            continue;
        }
        const auto value = object.value("result");
        if (pending.method == "status") {
            const auto status = value.toObject();
            if (!status.value("version").isString() || status.value("protocol").toInt() != 1
                || !status.value("pid").isDouble() || !status.value("uptimeSeconds").isDouble()) {
                pending.reply({}, tr("Invalid daemon status."));
                continue;
            }
            m_status = status;
            emit changed();
        }
        pending.reply(value, {});
    }
}
