#pragma once
#include <QObject>
#include <QLocalServer>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QLockFile>
#include <memory>
QString daemonSocketPath();
class Daemon : public QObject {
    Q_OBJECT
public:
    static constexpr qsizetype MaxLine = 1024 * 1024;
    explicit Daemon(const QString &socketPath, QObject *parent = nullptr);
    ~Daemon() override;
    bool start(QString *error);
private:
    QJsonObject dispatch(const QByteArray &line) const;
    QString m_path;
    QLocalServer m_server;
    QElapsedTimer m_uptime;
    std::unique_ptr<QLockFile> m_lock;
};
