#pragma once

#include "transport.h"
#include <QJSValue>
#include <QObject>
#include <QPoint>
#include <QSize>
#include <QVariant>
#include <chrono>
#include <functional>
#include <memory>
#include <QRgb>

class QJSEngine;

struct PluginZone
{
    QString id;
    QString name;
    QSize size;
    QList<int> leds;
    QList<QPoint> positions;
};

struct PluginMetadata
{
    QString name;
    QString publisher;
    QString type;
    QList<int> addresses;
    int vendorId = 0;
    int productId = 0;
    int refreshIntervalMs = 0;
    QSize size;
    QStringList ledNames;
    QList<QPoint> ledPositions;
    QList<PluginZone> zones;
    QList<QVariantMap> parameters;
};

class PluginHost final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString name READ name WRITE setName)

public:
    explicit PluginHost(Transport *transport = nullptr, int budgetMs = 1000,
                        QObject *parent = nullptr);
    ~PluginHost() override;
    bool load(const QString &path);
    // Probe engines have no transport and cannot perform device I/O.
    static bool probe(const QString &path, PluginMetadata *metadata, QString *error,
                      const QVariantMap &endpoint = {}, bool *accepted = nullptr, int budgetMs = 1000);
    bool matchAdapter(const QVariantMap &adapter, bool *accepted);
    bool probeSmbus();
    bool validateEndpoint(const QVariantMap &endpoint, bool *accepted);
    void attachTransport(Transport *transport);
    bool initialize();
    bool render(const QList<QList<int>> &colors);
    bool renderFrame(const QList<QRgb> &colors, bool *pendingWrites = nullptr);
    QVariantMap values() const { return m_values; }
    bool shutdown(bool suspending);
    bool setProperty(const QString &property, const QVariant &value);
    const PluginMetadata &metadata() const;
    QString error() const;
    bool failed() const;
    bool absent() const;
    QString name() const;
    void setName(const QString &name);
    QString deviceId() const;
    void setDeviceId(const QString &id);

    Q_INVOKABLE bool smbusAvailable() const;
    Q_INVOKABLE QJSValue smbusOperation(int kind, QJSValue command, QJSValue value);
    Q_INVOKABLE QJSValue write(QJSValue bytes, QJSValue length);
    Q_INVOKABLE QJSValue read(QJSValue length, QJSValue timeoutMs);
    Q_INVOKABLE QJSValue sendFeatureReport(QJSValue bytes, QJSValue length);
    Q_INVOKABLE QJSValue getFeatureReport(QJSValue reportId, QJSValue length);
    Q_INVOKABLE QJSValue color(QJSValue x, QJSValue y);
    Q_INVOKABLE QJSValue colors();
    Q_INVOKABLE void setLeds(QJSValue names, QJSValue positions);
    Q_INVOKABLE void setSize(QJSValue size);
    Q_INVOKABLE void setZones(QJSValue zones);
    Q_INVOKABLE void setAbsent(QJSValue absent);
    Q_INVOKABLE void pause(QJSValue ms);
    Q_INVOKABLE void log(const QString &message);
    Q_INVOKABLE QJSValue property(const QString &name);

signals:
    void messageLogged(const QString &message);

private:
    struct Watchdog;
    struct CallTelemetry
    {
        std::chrono::steady_clock::time_point started;
        int busOperations = 0;
        QString slowestKind;
        qint64 slowestNs = -1;
    };
    QJSEngine *m_engine;
    std::unique_ptr<Watchdog> m_watchdog;
    Transport *m_transport;
    QJSValue m_module;
    QJSValue m_helpers;
    PluginMetadata m_metadata;
    QVariantMap m_values;
    QList<QRgb> m_colors;
    QString m_error;
    QString m_name;
    QString m_deviceId;
    QString m_path;
    QString m_activeCall;
    CallTelemetry m_telemetry;
    int m_budgetMs;
    bool m_probeAttempted = false;
    bool m_probeActive = false;
    bool m_probeError = false;
    int m_probeReads = 0;
    bool m_initializeAttempted = false;
    bool m_guardActive = false;
    bool m_budgetExpired = false;
    bool m_loaded = false;
    bool m_initialized = false;
    bool m_stopped = false;
    bool m_failed = false;
    bool m_canSetAbsent = false;
    bool m_absent = false;
    bool m_zonesDirty = false;

    bool loadMetadata(const QString &path);
    bool fail(const QString &message);
    QString deviceLabel() const;
    void recordBusOperation(const QString &kind, std::chrono::steady_clock::time_point started);
    bool guarded(const QString &callName, const std::function<QJSValue()> &operation, QJSValue *result);
    bool call(const QString &exportName, QJSValue *result, const QJSValueList &args = {});
    bool layout(QJSValue size, QJSValue names, QJSValue positions, PluginMetadata *out);
    bool parseZones(QJSValue value, const PluginMetadata &layoutMeta, QList<PluginZone> *out);
    QJSValue jsError(const QString &message, const QString &code = {});
    QJSValue transfer(QJSValue bytes, QJSValue length, bool feature);
    QJSValue byteArray(const QByteArray &bytes);
};
