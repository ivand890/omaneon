#pragma once

#include "audiosource.h"
#include "screensource.h"
#include "devicemanager.h"
#include "effectrenderer.h"
#include "layout.h"
#include "identify.h"
#include "shape.h"
#include "settings.h"
#include "profiles.h"
#include "outputcorrection.h"
#include "theme.h"
#include "framerate.h"
#include "sleepnotifier.h"
#include "conflictdetector.h"
#include <QSet>
#include <QColor>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QLocalServer>
#include <QLockFile>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <memory>

class QLocalSocket;

QString daemonSocketPath();

class Daemon : public QObject
{
    Q_OBJECT
public:
    static constexpr qsizetype MaxLine = 1024 * 1024;
    using FrameSource = std::function<QList<QRgb>(const QJsonObject &device)>;
    explicit Daemon(const QString &socketPath, QObject *parent = nullptr);
    // Injected enumerators must outlive the daemon. Tests never need device nodes.
    Daemon(const QString &socketPath, DeviceEnumerator *enumerator, const QStringList &pluginPaths,
           QObject *parent = nullptr);
    ~Daemon() override;
    bool start(QString *error);
    void setFrameSource(FrameSource source);
    void setAudioSource(std::unique_ptr<AudioSource> source);
    void setScreenSource(std::unique_ptr<ScreenSource> source);
    void setIdlePolicy(int settleFrames, int refreshMs);
    void setIdentifyPolicy(int durationMs, int phaseMs);
    void setResumePolicy(int settleMs, const QList<int> &retryMs);
    void setConflictProcRoot(const QString &root) { m_conflicts.setProcRoot(root); }
    void setSleepNotifier(SleepNotifier *notifier);

private:
    friend class ProductTests;
    friend class AudioTests;
    friend class ScreenTests;
    friend class ShapeTests;
    friend class OrderTests;
    friend class HiddenTests;
    friend class GroupTests;
    friend class IdentifyTests;
    struct Result {
        QJsonValue value = QJsonObject{};
        QString code;
        QString message;
    };
    using Reply = std::function<void(Result)>;
    using Handler = std::function<void(const QJsonObject &, Reply)>;
    void registerMethods();
    void dispatch(const QByteArray &line, std::function<void(const QJsonObject &)> reply,
                  QLocalSocket *socket = nullptr);
    void updateCanvas(const QImage &image);
    void setPreviewSubscribed(QLocalSocket *socket, bool enabled);
    void removePreviewSubscriber(QLocalSocket *socket);
    void sendCanvasTo(QLocalSocket *socket);
    void broadcastCanvas();
    QByteArray encodedCanvasFrame();
    void renderFrame();
    void restartAudio();
    void stopAudio();
    AudioValues audioValues();
    QJsonObject audioStatus();
    struct AudioBuffer;
    std::unique_ptr<AudioSource> m_audioSource;
    std::shared_ptr<AudioBuffer> m_audioBuffer;
    AudioAnalyzer m_audioAnalyzer;
    QElapsedTimer m_audioLastData;
    QString m_audioStartError;
    double m_audioQuietSeconds = 0;
    bool m_audioHasSignal = false;
    bool m_audioReceived = false;
    void restartScreen();
    void stopScreen();
    QImage screenFrame();
    QJsonObject screenStatus() const;
    struct ScreenBuffer;
    std::unique_ptr<ScreenSource> m_screenSource;
    std::shared_ptr<ScreenBuffer> m_screenBuffer;
    QString m_screenStartError;
    // Keep a denial after suspend tears down the source, until a new selection.
    bool m_screenDenied = false;
    void wake();
    qint64 monotonicMs() const { return m_uptime.isValid() ? m_uptime.elapsed() : 0; }
    void scheduleIdentifyTimer();
    void stopIdentify(bool wakeAfter);
    void onIdentifyTimer();
    QJsonObject currentState(const QString &active) const;
    QJsonObject currentLayout() const;
    QJsonObject layoutState(const QJsonObject &names, const QJsonObject &zoneNames) const;
    static QJsonObject buildLayoutState(const Layout &layout, const QJsonObject &names,
                                        const QJsonObject &zoneNames,
                                        const QJsonObject &customZoneNames,
                                        const QMap<QString, Shape> &deviceShapes,
                                        const QMap<QString, QMap<QString, Shape>> &zoneShapes);
    static QJsonObject zoneShapesJson(const QMap<QString, Shape> &shapes);
    bool commitLayout(Layout candidateLayout, const QJsonObject &names,
                      const QJsonObject &zoneNames, const QJsonObject &customZoneNames,
                      const QMap<QString, Shape> &deviceShapes,
                      const QMap<QString, QMap<QString, Shape>> &zoneShapes);
    QJsonObject deviceLayoutJson(const QString &id, const QJsonArray &devices) const;
    QJsonObject profileStatus() const;
    QJsonObject snapshot(const QString &name) const;
    Result profileCommand(const QString &action, const QJsonObject &params);
    Result effectFileCommand(const QString &action, const QJsonObject &params);
    Result applyProfile(const QString &id);
    void effectLoaded(bool editingActiveEffect);
    void saveState();
    void saveLayout(const QJsonObject &names, const QJsonObject &zoneNames);
    QJsonObject deviceZonesJson(const QString &id, const QJsonArray &devices) const;
    bool selectEffect(const QString &id, const QJsonObject &updates, QString *error);
    void restoreDevices();
    SleepNotifier *m_sleep = nullptr;
    QTimer m_sleepDeadline;
    bool m_sleeping = false;
    ConflictDetector m_conflicts;
    Theme m_theme{{}, nullptr, {}, false};
    Settings m_settings;
    Settings m_layoutSettings{nullptr, "layout.json"};
    QJsonObject m_output = OutputCorrection::defaults();
    QHash<QString, OutputCorrection> m_corrections;
    Profiles m_profiles;
    QString m_activeProfile;
    qint64 m_profileApplyCount = 0;
    QJsonObject m_activeParameters;
    QJsonObject m_effectValues;
    QJsonObject m_deviceValues;
    QSet<QString> m_restoredDevices;
    struct PreviewSubscriber {
        quint64 lastSentRevision = 0;
        QMetaObject::Connection bytesWritten;
        QMetaObject::Connection disconnected;
        QMetaObject::Connection destroyed;
    };
    QHash<QLocalSocket *, PreviewSubscriber> m_previewSubscribers;
    QPointer<QLocalSocket> m_dispatchSocket;
    QImage m_canvas;
    quint64 m_canvasRevision = 0;
    quint64 m_encodedCanvasRevision = 0;
    QByteArray m_encodedCanvas;
    QString m_path;
    QLocalServer m_server;
    QElapsedTimer m_uptime;
    std::unique_ptr<QLockFile> m_lock;
    std::unique_ptr<DeviceEnumerator> m_ownedEnumerator;
    std::unique_ptr<DeviceManager> m_devices;
    QHash<QString, Handler> m_methods;
    QTimer m_frames;
    QTimer m_refresh;
    QTimer m_identifyTimer;
    Identify m_identify;
    QHash<QString, QList<QRgb>> m_lastFrames;
    QHash<QString, quint64> m_settleBaselines;
    int m_quietFrames = 0;
    // Plugins need up to 60 Render calls plus 30 calls at 1 update/s to flush
    // and rewrite fully; settling waits for completed calls on every worker.
    int m_settleFrames = 100;
    int m_refreshMs = 60000;
    bool m_idle = false;
    int m_targetFps = 30;
    FrameRate m_frameRate;
    QColor m_color;
    EffectRenderer m_renderer;
    double m_renderMs = 0;
    int m_renderSamples = 0;
    Layout m_layout;
    QJsonObject m_customZoneNames;
    QMap<QString, Shape> m_deviceShapes;
    QMap<QString, QMap<QString, Shape>> m_zoneShapes;
    FrameSource m_frameSource;
};
