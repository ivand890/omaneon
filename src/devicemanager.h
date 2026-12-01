#pragma once

#include "deviceenumerator.h"
#include "pluginhost.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QTimer>
#include <functional>

struct DevicePlugin
{
    QString path;
    PluginMetadata metadata;
};

class DeviceWorker;

class DeviceManager final : public QObject
{
    Q_OBJECT
public:
    using PropertyReply = std::function<void(const QString &code, const QString &message)>;
    // The enumerator must outlive the manager and all of its workers.
    explicit DeviceManager(DeviceEnumerator *enumerator, const QStringList &pluginPaths,
                           QObject *parent = nullptr);
    ~DeviceManager() override;
    static QStringList pluginPaths();
    void start();
    void shutdown();
    void suspend();
    void resume();
    void setResumePolicy(int settleMs, const QList<int> &retryMs);
    QJsonArray devices() const;
    QJsonArray plugins() const;
    void setFrame(const QString &id, const QList<QRgb> &colors);
    // Completed mailbox frames only; worker refreshes cannot advance static settling.
    quint64 renderedFrames(const QString &id) const;
    void setProperty(const QString &id, const QString &name, const QVariant &value, PropertyReply reply);

signals:
    void changed();
    void suspended();

private:
    struct Device {
        DeviceWorker *worker = nullptr;
        QJsonObject snapshot;
    };
    void discover(const QSet<QString> *retryIds = nullptr);
    void finishResume();
    void scheduleSmbusRetry();
    void retrySmbus();
    void remove(const QString &id);
    void finishWorker(const QString &id, DeviceWorker *worker);
    void stopWorker(DeviceWorker *worker, bool suspending = false);
    DeviceEnumerator *m_enumerator;
    QStringList m_paths;
    QList<DevicePlugin> m_plugins;
    QJsonArray m_pluginList;
    QMap<QString, Device> m_devices;
    QSet<DeviceWorker *> m_workers;
    // A worker's finished handler releases ownership only after joining its thread.
    // Includes retiring workers: probes and sessions share this one exclusive registry.
    QMap<QString, DeviceWorker *> m_smbusOwners;
    QSet<QString> m_smbusBlocked;
    QSet<QString> m_smbusSeen;
    QMap<QString, QVariantMap> m_smbusAdapters;
    QTimer m_resumeSettle;
    QTimer m_smbusRetry;
    QList<int> m_smbusRetryMs{1000, 2000, 4000, 8000, 16000};
    qsizetype m_nextSmbusRetry = 0;
    QSet<QString> m_resumeMissing;
    struct PendingProperty {
        DeviceWorker *worker = nullptr;
        PropertyReply callback;
    };
    QMap<quint64, PendingProperty> m_replies;
    quint64 m_ticket = 0;
    bool m_resumePending = false;
    bool m_rescanningSmbus = false;
    bool m_suspended = false;
    bool m_started = false;
    bool m_stopping = false;
};
