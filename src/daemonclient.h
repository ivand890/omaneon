#pragma once

#include <QJsonObject>
#include <QLocalSocket>
#include <QObject>
#include <QTimer>
#include <QVariantMap>
#include <functional>

class DaemonClient : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool connected READ connected NOTIFY changed)
    Q_PROPERTY(QVariantMap status READ status NOTIFY changed)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY changed)
    Q_PROPERTY(QString fillColor READ fillColor NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
public:
    using Reply = std::function<void(const QJsonObject &, const QString &)>;
    using ValueReply = std::function<void(const QJsonValue &, const QString &)>;
    explicit DaemonClient(const QString &socketPath, QObject *parent = nullptr);
    ~DaemonClient() override;
    bool connected() const { return m_socket.state() == QLocalSocket::ConnectedState; }
    QVariantMap status() const { return m_status.toVariantMap(); }
    QVariantList devices() const { return m_devices; }
    QString fillColor() const { return m_color; }
    QString error() const { return m_error; }
    void connectToDaemon();
    void startMonitoring(int intervalMs = 1000);
    void request(const QString &method, const QJsonObject &params, Reply reply, int timeoutMs = 2000);
    void requestValue(const QString &method, const QJsonObject &params, ValueReply reply, int timeoutMs = 2000);
    Q_INVOKABLE void setFillColor(const QString &color);

signals:
    void changed();
    void connectionFailed(bool unavailable, const QString &message);

private:
    struct Pending {
        ValueReply reply;
        QTimer *timer;
        QString method;
    };
    void refresh();
    void failAll(const QString &message);
    void readReplies();
    QString m_path;
    QLocalSocket m_socket;
    QTimer m_retry;
    QHash<QString, Pending> m_pending;
    quint64 m_nextId = 0;
    QByteArray m_buffer;
    QJsonObject m_status;
    QVariantList m_devices;
    QString m_color;
    QString m_error;
};
