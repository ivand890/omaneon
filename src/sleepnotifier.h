#pragma once
#include <QObject>
#include <QDBusUnixFileDescriptor>

class SleepNotifier : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    virtual void inhibit() = 0;
    virtual void release() = 0;
signals:
    void preparingForSleep(bool sleeping);
};

class LogindSleepNotifier final : public SleepNotifier
{
    Q_OBJECT
public:
    explicit LogindSleepNotifier(QObject *parent = nullptr);
    void inhibit() override;
    void release() override;
private slots:
    void prepare(bool sleeping);
private:
    QDBusUnixFileDescriptor m_lock;
    bool m_warned = false;
    bool m_wanted = false;
    quint64 m_generation = 0;
};
