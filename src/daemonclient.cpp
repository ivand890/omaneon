#include "daemonclient.h"
#include "daemon.h"
#include <QJsonDocument>
DaemonClient::DaemonClient(const QString &socketPath, QObject *parent) : QObject(parent), m_path(socketPath) {
    connect(&m_socket, &QLocalSocket::connected, this, &DaemonClient::changed);
    connect(&m_socket, &QLocalSocket::readyRead, this, &DaemonClient::readReplies);
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        m_buffer.clear(); m_status = {}; emit changed(); failAll(tr("Daemon disconnected."));
    });
    connect(&m_socket, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError error) {
        const QString message = m_socket.errorString();
        failAll(message);
        emit connectionFailed(error == QLocalSocket::ServerNotFoundError || error == QLocalSocket::ConnectionRefusedError, message);
    });
    connect(&m_retry, &QTimer::timeout, this, [this] {
        connectToDaemon();
        if (connected() && m_pending.isEmpty()) request("status", {}, [](const QJsonObject &, const QString &) {});
    });
    connect(&m_socket, &QLocalSocket::connected, this, [this] {
        if (m_retry.isActive()) request("status", {}, [](const QJsonObject &, const QString &) {});
    });
}
DaemonClient::~DaemonClient() {
    // QLocalSocket emits disconnected during destruction, after our reply storage is gone.
    m_socket.disconnect(this);
    m_socket.abort();
}
void DaemonClient::connectToDaemon() {
    if (m_socket.state() == QLocalSocket::UnconnectedState) m_socket.connectToServer(m_path);
}
void DaemonClient::startMonitoring(int intervalMs) { m_retry.start(intervalMs); connectToDaemon(); }
void DaemonClient::request(const QString &method, const QJsonObject &params, Reply reply, int timeoutMs) {
    if (!connected()) { reply({}, tr("Daemon is not connected.")); return; }
    const QString id = QString::number(++m_nextId);
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    m_pending.insert(id, {std::move(reply), timer, method});
    connect(timer, &QTimer::timeout, this, [this, id] {
        if (!m_pending.contains(id)) return;
        const auto pending = m_pending.take(id); pending.timer->deleteLater();
        pending.reply({}, tr("Daemon request timed out."));
    });
    timer->start(timeoutMs);
    m_socket.write(QJsonDocument(QJsonObject{{"id", id}, {"method", method}, {"params", params}}).toJson(QJsonDocument::Compact) + '\n');
}
void DaemonClient::failAll(const QString &message) {
    const auto pending = m_pending; m_pending.clear();
    for (const auto &item : pending) { item.timer->stop(); item.timer->deleteLater(); item.reply({}, message); }
}
void DaemonClient::readReplies() {
    m_buffer += m_socket.readAll();
    while (!m_buffer.isEmpty()) {
        const qsizetype newline = m_buffer.indexOf('\n');
        if (newline > Daemon::MaxLine || (newline < 0 && m_buffer.size() > Daemon::MaxLine)) {
            failAll(tr("Daemon response exceeds 1 MiB.")); m_socket.abort(); return;
        }
        if (newline < 0) return;
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(m_buffer.left(newline), &parseError);
        m_buffer.remove(0, newline + 1);
        const auto object = document.object();
        const QString id = object.value("id").toString();
        if (parseError.error != QJsonParseError::NoError || !document.isObject() || !object.value("id").isString()
            || (object.value("result").isObject() == object.value("error").isObject())) {
            failAll(tr("Invalid daemon response.")); m_socket.abort(); return;
        }
        if (!m_pending.contains(id)) continue; // A reply can arrive after its timeout.
        const auto pending = m_pending.take(id); pending.timer->stop(); pending.timer->deleteLater();
        if (object.contains("error")) { pending.reply({}, object.value("error").toObject().value("message").toString(tr("Daemon request failed."))); continue; }
        const auto result = object.value("result").toObject();
        if (pending.method == "status") {
            if (!result.value("version").isString() || result.value("protocol").toInt() != 1
                || !result.value("pid").isDouble() || !result.value("uptimeSeconds").isDouble()) {
                pending.reply({}, tr("Invalid daemon status.")); continue;
            }
            m_status = result; emit changed();
        }
        pending.reply(result, {});
    }
}
