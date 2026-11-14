#pragma once
#include <QObject>
#include <QLocalSocket>
#include <QJsonObject>
#include <QTimer>
#include <QVariantMap>
#include <functional>
class DaemonClient : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool connected READ connected NOTIFY changed)
    Q_PROPERTY(QVariantMap status READ status NOTIFY changed)
public:
    using Reply = std::function<void(const QJsonObject &, const QString &)>;
    explicit DaemonClient(const QString &socketPath, QObject *parent = nullptr);
    ~DaemonClient() override;
    bool connected() const { return m_socket.state() == QLocalSocket::ConnectedState; }
    QVariantMap status() const { return m_status.toVariantMap(); }
    void connectToDaemon();
    void startMonitoring(int intervalMs = 1000);
    void request(const QString &method, const QJsonObject &params, Reply reply, int timeoutMs = 2000);
signals:
    void changed();
    void connectionFailed(bool unavailable, const QString &message);
private:
    struct Pending { Reply reply; QTimer *timer; QString method; };
    void failAll(const QString &message);
    void readReplies();
    QString m_path;
    QLocalSocket m_socket;
    QTimer m_retry;
    QHash<QString, Pending> m_pending;
    quint64 m_nextId = 0;
    QByteArray m_buffer;
    QJsonObject m_status;
};
