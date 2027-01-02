#pragma once

#include "layout.h"
#include "shape.h"
#include <memory>
#include <optional>
#include <QImage>
#include <QJsonObject>
#include <QLocalSocket>
#include <QObject>
#include <QTimer>
#include <QProcess>
#include <QUrl>
#include <QVariantMap>
#include <functional>
#include <sys/types.h>

class DaemonClient : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool connected READ connected NOTIFY changed)
    Q_PROPERTY(QVariantMap status READ status NOTIFY changed)
    Q_PROPERTY(QVariantList profiles READ profiles NOTIFY profilesChanged)
    Q_PROPERTY(bool profileBusy READ profileBusy NOTIFY profileBusyChanged)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY changed)
    Q_PROPERTY(QString fillColor READ fillColor NOTIFY changed)
    Q_PROPERTY(QVariantList effects READ effects NOTIFY effectsChanged)
    Q_PROPERTY(QVariantMap effect READ effect NOTIFY changed)
    Q_PROPERTY(bool effectFileBusy READ effectFileBusy NOTIFY effectFileBusyChanged)
    Q_PROPERTY(int maxEffectIdLength READ maxEffectIdLength CONSTANT)
    Q_PROPERTY(QVariantMap output READ output NOTIFY changed)
    Q_PROPERTY(QVariantMap layout READ layout NOTIFY changed)
    Q_PROPERTY(QString preview READ preview NOTIFY previewChanged)
    Q_PROPERTY(bool previewEnabled READ previewEnabled WRITE setPreviewEnabled)
    Q_PROPERTY(QString error READ error NOTIFY changed)
public:
    Q_INVOKABLE void startDaemon();
    Q_INVOKABLE static bool integerParameter(const QVariantMap &spec);
    void setStartCommand(const QString &binary, const QStringList &arguments);
    using Reply = std::function<void(const QJsonObject &, const QString &)>;
    using ValueReply = std::function<void(const QJsonValue &, const QString &)>;
    explicit DaemonClient(const QString &socketPath, QObject *parent = nullptr);
    ~DaemonClient() override;
    bool connected() const { return m_socket.state() == QLocalSocket::ConnectedState; }
    QVariantMap status() const { return m_status.toVariantMap(); }
    QVariantList profiles() const { return m_profiles; }
    bool profileBusy() const { return m_profileBusy; }
    Q_INVOKABLE void profile(const QString &action, const QString &name = {}, const QString &newName = {});
    QVariantList devices() const { return m_devices; }
    QString fillColor() const { return m_color; }
    QString error() const { return m_startError.isEmpty() ? m_error : m_startError; }
    QVariantList effects() const { return m_effects; }
    QVariantMap effect() const { return m_effect; }
    bool effectFileBusy() const { return m_effectFileBusy; }
    int maxEffectIdLength() const;
    Q_INVOKABLE QString effectTrustWarning() const;
    Q_INVOKABLE static QString sanitizeDisplayText(const QString &text);
    Q_INVOKABLE QUrl defaultEffectFolder() const;
    Q_INVOKABLE QUrl suggestedExportUrl(const QString &id, const QUrl &folder = {}) const;
    Q_INVOKABLE QVariantMap prepareEffectImport(const QUrl &fileUrl);
    Q_INVOKABLE QVariantMap acceptEffectImportTrust();
    Q_INVOKABLE QVariantMap submitEffectImport(const QString &id, bool replace = false);
    Q_INVOKABLE QVariantMap exportEffect(const QString &id, const QUrl &destinationUrl);
    Q_INVOKABLE QVariantMap confirmExportOverwrite();
    Q_INVOKABLE QVariantMap deleteEffect(const QString &id);
    Q_INVOKABLE void cancelEffectOperation();
    QVariantMap output() const { return m_output; }
    Q_INVOKABLE void setOutput(const QString &device, const QString &key, const QVariant &value);
    Q_INVOKABLE void resetOutput();
    Q_INVOKABLE void resetDeviceOutput(const QString &device);
    Q_INVOKABLE void resetWhiteBalance();
    QVariantMap layout() const { return m_layout; }
    QString preview() const;
    QImage previewImage() const { return m_previewImage; }
    bool previewEnabled() const { return m_previewEnabled; }
    void setPreviewEnabled(bool enabled);
    Q_INVOKABLE void setPlacement(const QString &id, const QVariantMap &placement, bool commit = true,
                                  const QString &zone = {});
    Q_INVOKABLE void resetPlacement(const QString &id = {}, const QString &zone = {});
    Layout::Groups groups() const { return m_groups; }
    Layout::Order order() const { return m_order; }
    const Layout::Hidden &hidden() const { return m_hidden; }
    void renameZone(const Layout::Target &target, const QString &name);
    void setShape(const Layout::Target &target, const Shape &shape);
    void setItemsAndShapes(const Layout::Items &items, const QMap<Layout::Target, Shape> &shapes = {});
    void setGroups(const Layout::Groups &groups);
    void setOrder(const Layout::Order &order);
    void setHidden(const Layout::Hidden &hidden);
    void setItems(const Layout::Items &items, bool commit, const QStringList &rotatedGroups = {},
                  double degrees = 0);
    void resetItems(const QList<Layout::Target> &targets, const QStringList &groups = {});
    void toggleSplit(const QString &id);
    Q_INVOKABLE void undoLayout();
    Q_INVOKABLE void redoLayout();
    bool canUndoLayout() const { return !m_undo.isEmpty(); }
    bool canRedoLayout() const { return !m_redo.isEmpty(); }
    bool layoutDragging() const { return m_dragging; }
    Q_INVOKABLE void beginLayoutDrag();
    Q_INVOKABLE void endLayoutDrag();
    Q_INVOKABLE void cancelLayoutDrag();
    Q_INVOKABLE void selectEffect(const QString &id);
    Q_INVOKABLE void setParameter(const QString &device, const QString &property, const QVariant &value);
    void connectToDaemon();
    void startMonitoring(int intervalMs = 1000);
    void request(const QString &method, const QJsonObject &params, Reply reply, int timeoutMs = 2000);
    void requestValue(const QString &method, const QJsonObject &params, ValueReply reply, int timeoutMs = 2000);
    Q_INVOKABLE void setFillColor(const QString &color);

signals:
    void changed();
    void profilesChanged();
    void profileBusyChanged();
    void profileFinished(const QString &action, const QString &error);
    void previewChanged();
    void effectsChanged();
    void effectFileBusyChanged();
    void effectImportFinished(const QString &state, const QString &id, const QString &error);
    void effectExportFinished(const QString &state, const QString &id, const QString &path,
                              const QString &error);
    void effectDeleteFinished(const QString &state, const QString &id, const QString &error);
    void connectionFailed(bool unavailable, const QString &message);

private:
    friend class ProductTests;
    friend class OrderTests;
    friend class ShapeTests;
    friend class HiddenTests;
    friend class GroupTests;
    friend class CopySizeTests;
    friend class EffectWindowTests;
    using DetailedValueReply = std::function<void(const QJsonValue &, const QString &, const QString &)>;
    struct Pending {
        DetailedValueReply reply;
        QTimer *timer;
        QString method;
    };
    struct ExportTargetSnapshot {
        bool valid = false;
        dev_t dev = 0;
        ino_t ino = 0;
        off_t size = 0;
        mode_t mode = 0;
        time_t mtimeSec = 0;
        long mtimeNsec = 0;
        time_t ctimeSec = 0;
        long ctimeNsec = 0;
        bool matches(const ExportTargetSnapshot &other) const
        {
            return valid && other.valid
                && dev == other.dev && ino == other.ino
                && size == other.size && mode == other.mode
                && mtimeSec == other.mtimeSec && mtimeNsec == other.mtimeNsec
                && ctimeSec == other.ctimeSec && ctimeNsec == other.ctimeNsec;
        }
    };
    enum class ExportTargetState { Exists, Missing, IsDir, Error };
    static ExportTargetState snapshotExportTarget(const QString &path, ExportTargetSnapshot *out,
                                                  QString *error);
    void requestDetailed(const QString &method, const QJsonObject &params, DetailedValueReply reply,
                         int timeoutMs = 2000);
    void refreshEffects(const QString &reloadedActiveId = {}, std::function<void()> done = {});
    void clearPendingImport();
    void clearPendingExport();
    void requestLighting(const QString &method, const QJsonObject &params, Reply reply);
    void acceptProfileState(const QJsonObject &result, const QString &action);
    void sendOutputEdits();
    void refresh();
    void failAll(const QString &message);
    void readReplies();
    void handleEvent(const QString &event, const QJsonObject &params);
    void syncPreviewSubscription();
    void pollPreview();
    void applyQueued();
    void sendPlacements();
    struct LayoutState {
        QVariantMap devices;
        std::optional<Layout::Groups> groups;
        std::optional<Layout::Order> order;
        std::optional<Layout::Hidden> hidden;
        Layout::Target renamed = {};
        QString name = {};
        QMap<Layout::Target, Shape> shapes = {};
        // Automatic devices retain effective geometry for preview. Automatic zones have an empty map.
        QMap<Layout::Target, QVariantMap> placements = {};
        QMap<QString, double> rotations = {};
    };
    struct LayoutEdit {
        LayoutState before;
        LayoutState after;
        bool waitForReply = false;
    };
    enum class HistoryAction { Add, Undo, Redo };
    struct PendingRestore {
        LayoutEdit edit;
        HistoryAction action;
        std::optional<bool> accepted;
        QList<LayoutEdit> following;
    };
    QList<std::shared_ptr<PendingRestore>> m_pendingRestores;
    static Shape shapeForLayout(const QVariantMap &layout, const Layout::Target &target);
    static void applyShape(QVariantMap &layout, const Layout::Target &target, const Shape &shape);
    void submitRestore(const LayoutEdit &edit, HistoryAction action, const LayoutState &state);
    void finishRestores();
    void rejectRestore(PendingRestore &step);
    void pushLayoutEdit(const LayoutEdit &edit);
    void commitLayoutEdit(const LayoutEdit &edit);
    void rememberLayout(const QVariantMap &before, std::optional<Layout::Groups> groups = {},
                        std::optional<Layout::Order> order = {},
                        std::optional<Layout::Hidden> hidden = {});
    void rememberTransform(const QVariantMap &before, const Layout::Groups &groups,
                           const QList<Layout::Target> &targets, bool acknowledged);
    void restoreLayout(LayoutEdit edit, HistoryAction action);
    void sendRestore(const LayoutState &state, std::function<void(bool)> done = {});
    void updateZones(const QString &id, const QString &resetZone);
    void resetDevice(const QString &id);
    Layout::Groups m_groups;
    Layout::Order m_order;
    Layout::Hidden m_hidden;
    QList<LayoutEdit> m_undo, m_redo;
    void writeLayout(const QString &method, const QJsonObject &params, std::function<void(bool)> done = {});
    void changeZones(const QString &id, const QString &resetZone);
    QString m_startError;
    QProcess m_startProcess;
    QString m_startBinary = "systemctl";
    QStringList m_startArguments{"--user", "start", "omaneon"};
    QTimer m_outputTimer;
    QMap<QString, QJsonObject> m_outputEdits;
    QTimer m_layoutTimer;
    QMap<Layout::Target, QVariantMap> m_layoutEdits;
    quint64 m_layoutRevision = 0;
    int m_layoutPending = 0;
    bool m_dragging = false;
    QVariantMap m_dragOrigin;
    Layout::Groups m_dragGroups;
    QTimer m_editTimer;
    bool m_previewEnabled = false;
    QTimer m_previewPoll;
    QVariantList m_effects;
    QVariantMap m_effect;
    QVariantMap m_layout;
    QVariantMap m_output;
    QImage m_previewImage;
    mutable QString m_preview;
    QMap<QString, QJsonObject> m_edits;
    QString m_path;
    QLocalSocket m_socket;
    QTimer m_retry;
    QHash<QString, Pending> m_pending;
    quint64 m_nextId = 0;
    QByteArray m_buffer;
    QJsonObject m_status;
    QVariantList m_profiles;
    bool m_profileBusy = false;
    bool m_effectFileBusy = false;
    quint64 m_effectFileGeneration = 0;
    bool m_hasPendingImport = false;
    bool m_pendingImportTrusted = false;
    QByteArray m_pendingImportBytes;
    QString m_pendingImportFileName;
    QString m_pendingImportId;
    bool m_hasPendingExport = false;
    QString m_pendingExportId;
    QString m_pendingExportPath;
    QByteArray m_pendingExportBytes;
    ExportTargetSnapshot m_pendingExportSnapshot;
    quint64 m_statusFloor = 0;
    quint64 m_lightingRevision = 0;
    QVariantList m_devices;
    QString m_color;
    QString m_error;
};
