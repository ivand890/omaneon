#include "sleepnotifier.h"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDebug>

LogindSleepNotifier::LogindSleepNotifier(QObject *parent) : SleepNotifier(parent)
{
    QDBusConnection::systemBus().connect("org.freedesktop.login1", "/org/freedesktop/login1",
        "org.freedesktop.login1.Manager", "PrepareForSleep", this, SLOT(prepare(bool)));
}

void LogindSleepNotifier::inhibit()
{
    m_wanted = true;
    const auto generation = ++m_generation;
    auto message = QDBusMessage::createMethodCall("org.freedesktop.login1", "/org/freedesktop/login1",
        "org.freedesktop.login1.Manager", "Inhibit");
    message.setArguments({"sleep", "Omaneon", "Restore device lighting state", "delay"});
    auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::systemBus().asyncCall(message), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, generation] {
        QDBusPendingReply<QDBusUnixFileDescriptor> reply = *watcher;
        if (reply.isError() && !m_warned) {
            m_warned = true;
            qWarning().noquote() << tr("Sleep integration unavailable: %1").arg(reply.error().message());
        } else if (!reply.isError() && m_wanted && generation == m_generation) {
            m_lock = reply.value();
        }
        watcher->deleteLater();
    });
}

void LogindSleepNotifier::release()
{
    m_wanted = false;
    ++m_generation;
    m_lock = QDBusUnixFileDescriptor();
}

void LogindSleepNotifier::prepare(bool sleeping)
{
    emit preparingForSleep(sleeping);
}
