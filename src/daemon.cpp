#include "daemon.h"
#include "cli.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QLocalSocket>
#include <functional>
#include <sys/stat.h>
#include <unistd.h>

QString daemonSocketPath() {
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    return runtime.isEmpty() ? QString() : runtime + "/omaneon/daemon.sock";
}
static QJsonObject failure(const QJsonValue &id, const QString &code, const QString &message) {
    return {{"id", id}, {"error", QJsonObject{{"code", code}, {"message", message}}}};
}
Daemon::Daemon(const QString &socketPath, QObject *parent) : QObject(parent), m_path(socketPath) {
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (auto *socket = m_server.nextPendingConnection()) {
            socket->setReadBufferSize(MaxLine + 2);
            auto buffer = std::make_shared<QByteArray>();
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QLocalSocket::readyRead, this, [this, socket, buffer] {
                buffer->append(socket->readAll());
                while (!buffer->isEmpty()) {
                    const qsizetype newline = buffer->indexOf('\n');
                    if (newline > MaxLine || (newline < 0 && buffer->size() > MaxLine)) {
                        socket->write(QJsonDocument(failure(QJsonValue::Null, "line_too_long", tr("Request exceeds 1 MiB."))).toJson(QJsonDocument::Compact) + '\n');
                        socket->disconnectFromServer();
                        buffer->clear();
                        return;
                    }
                    if (newline < 0) return;
                    const QByteArray line = buffer->left(newline);
                    buffer->remove(0, newline + 1);
                    socket->write(QJsonDocument(dispatch(line)).toJson(QJsonDocument::Compact) + '\n');
                }
            });
        }
    });
}
Daemon::~Daemon() { m_server.close(); }
bool Daemon::start(QString *error) {
    if (m_path.isEmpty()) { *error = tr("XDG_RUNTIME_DIR is not set."); return false; }
    const QString directory = QFileInfo(m_path).absolutePath();
    if (!QDir().mkpath(directory)) { *error = tr("Cannot create socket directory."); return false; }
    struct stat info {};
    // Refuse symlinks and foreign directories before changing permissions.
    if (::lstat(QFile::encodeName(directory).constData(), &info) || !S_ISDIR(info.st_mode) || info.st_uid != ::getuid()
        || ::chmod(QFile::encodeName(directory).constData(), 0700)) {
        *error = tr("Socket directory must be owned by the current user."); return false;
    }
    m_lock = std::make_unique<QLockFile>(m_path + ".lock");
    m_lock->setStaleLockTime(0);
    if (!m_lock->tryLock()) { *error = tr("Another daemon owns the control socket."); return false; }
    QLocalSocket probe;
    probe.connectToServer(m_path);
    if (probe.waitForConnected(250)) {
        *error = tr("A daemon is already listening on the control socket."); m_lock.reset(); return false;
    }
    if (probe.error() != QLocalSocket::ServerNotFoundError && probe.error() != QLocalSocket::ConnectionRefusedError) {
        *error = tr("Cannot check the existing control socket: %1").arg(probe.errorString()); m_lock.reset(); return false;
    }
    if (QFileInfo::exists(m_path) && !QLocalServer::removeServer(m_path)) {
        *error = tr("Cannot remove stale control socket."); m_lock.reset(); return false;
    }
    if (!m_server.listen(m_path)) { *error = m_server.errorString(); m_lock.reset(); return false; }
    m_uptime.start();
    return true;
}
QJsonObject Daemon::dispatch(const QByteArray &line) const {
    QJsonParseError error;
    // Wrapping permits valid scalar JSON to be distinguished from malformed JSON.
    const auto wrapped = QJsonDocument::fromJson("[" + line + "]", &error);
    if (error.error != QJsonParseError::NoError || wrapped.array().size() != 1)
        return failure(QJsonValue::Null, "malformed_json", tr("Malformed JSON."));
    if (!wrapped.array().first().isObject()) return failure(QJsonValue::Null, "non_object", tr("Request must be an object."));
    const auto request = wrapped.array().first().toObject();
    const auto id = request.value("id").isUndefined() ? QJsonValue(QJsonValue::Null) : request.value("id");
    if (!request.value("method").isString() || request.value("method").toString().isEmpty())
        return failure(id, "missing_method", tr("Request requires a method string."));
    const QHash<QString, std::function<QJsonObject()>> methods{
        {"ping", [] { return QJsonObject{}; }},
        {"status", [this] { return QJsonObject{{"version", Cli::Version}, {"protocol", 1}, {"pid", QCoreApplication::applicationPid()}, {"uptimeSeconds", m_uptime.elapsed() / 1000}}; }}
    };
    const auto method = methods.constFind(request.value("method").toString());
    if (method == methods.cend()) return failure(id, "unknown_method", tr("Unknown method."));
    return {{"id", id}, {"result", (*method)()}};
}
