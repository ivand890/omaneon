#pragma once
#include <QJsonObject>
#include <QTimer>

class Settings : public QObject
{
public:
    explicit Settings(QObject *parent = nullptr, const QString &fileName = "state.json");
    ~Settings() override;
    QJsonObject state() const { return m_state; }
    void setState(const QJsonObject &state);
    void flush();
    int writes() const { return m_writes; }
private:
    void warn(const QString &message);
    QString m_path;
    QJsonObject m_state;
    QTimer m_timer;
    bool m_dirty = false;
    bool m_warned = false;
    int m_writes = 0;
};
