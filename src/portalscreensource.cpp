// Source: original work for Omaneon; xdg-desktop-portal ScreenCast and PipeWire/SPA public APIs.
#include "portalscreensource.h"
#include "portalscreenhelpers.h"

#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QDBusUnixFileDescriptor>
#include <QElapsedTimer>
#include <QTimer>
#include <QUuid>
#include <pipewire/pipewire.h>
#include <spa/param/buffers.h>
#include <spa/param/video/format-utils.h>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <mutex>

namespace {
const QString Service = QStringLiteral("org.freedesktop.portal.Desktop");
const QString DesktopPath = QStringLiteral("/org/freedesktop/portal/desktop");
const QString ScreenCast = QStringLiteral("org.freedesktop.portal.ScreenCast");
const QString Request = QStringLiteral("org.freedesktop.portal.Request");
const QString Session = QStringLiteral("org.freedesktop.portal.Session");

QString handleToken()
{
    return QStringLiteral("omaneon_") + QUuid::createUuid().toString(QUuid::Id128);
}
}

struct PortalScreenSource::Impl final : QObject
{
    Q_OBJECT
public:
    enum class Step { Create, Select, Start };
    using Clock = std::chrono::steady_clock;

    explicit Impl(QString path) : tokenPath(std::move(path))
    {
        portalWatcher.setWatchMode(QDBusServiceWatcher::WatchForUnregistration);
        connect(&portalWatcher, &QDBusServiceWatcher::serviceUnregistered, this, [this] {
            if (!sessionPath.isEmpty()) {
                finish(State::Unavailable, tr("The screen capture portal disconnected."));
            }
        });
        connect(&captureCheck, &QTimer::timeout, this, [this] {
            const auto current = snapshot();
            if (current.state == State::Unavailable) {
                closeSession();
            } else if (current.state == State::Streaming) {
                connectingTime.restart();
            } else if (connectingTime.hasExpired(10000)) {
                finish(State::Unavailable, tr("Timed out waiting for a PipeWire video frame."));
            }
        });
        captureCheck.setInterval(1000);
    }

    const QString tokenPath;
    std::optional<QDBusConnection> bus;
    QDBusServiceWatcher portalWatcher;
    QTimer captureCheck;
    QElapsedTimer connectingTime;
    QString sender;
    QString sessionPath;
    QString requestPath;
    Step step = Step::Create;

    mutable std::mutex mutex;
    Status currentStatus;
    Callback callback;

    // The PipeWire loop lock serializes access to capture state and frame callbacks.
    pw_thread_loop *loop = nullptr;
    bool loopStarted = false;
    pw_context *context = nullptr;
    pw_core *core = nullptr;
    pw_stream *stream = nullptr;
    spa_hook coreListener{};
    spa_hook streamListener{};
    spa_video_info_raw format{};
    QString streamError;
    QString formatError;
    Clock::time_point lastFrame = Clock::time_point::min();
    bool failed = false;

    Status snapshot() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return currentStatus;
    }

    void setStatus(State state, const QString &error = {})
    {
        std::lock_guard<std::mutex> lock(mutex);
        currentStatus = {state, error};
    }

    bool begin(Callback receive, QString *error)
    {
        bus = QDBusConnection::sessionBus();
        if (!bus->isConnected()) {
            const auto message = tr("Cannot connect to the session bus for screen capture.");
            setStatus(State::Unavailable, message);
            if (error) {
                *error = message;
            }
            return false;
        }
        callback = std::move(receive);
        setStatus(State::Requesting);
        sender = bus->baseService().mid(1).replace('.', '_');
        const auto token = handleToken();
        sessionPath = DesktopPath + "/session/" + sender + "/" + token;
        portalWatcher.setConnection(*bus);
        portalWatcher.setWatchedServices({Service});
        // Subscribe before CreateSession so an early revocation also ends this attempt.
        if (!bus->connect(Service, sessionPath, Session, "Closed", this,
                          SLOT(sessionClosed(QVariantMap,QDBusMessage)))) {
            finish(State::Unavailable, tr("Cannot watch the screen capture portal session."));
        } else {
            request(Step::Create, token);
        }
        return true;
    }

    QDBusPendingCall call(const QString &method, const QVariantList &arguments)
    {
        auto message = QDBusMessage::createMethodCall(Service, DesktopPath, ScreenCast, method);
        message.setArguments(arguments);
        return bus->asyncCall(message);
    }

    void close(const QString &path, const QString &interface)
    {
        bus->asyncCall(QDBusMessage::createMethodCall(Service, path, interface, "Close"));
    }

    void detachRequest()
    {
        bus->disconnect(Service, requestPath, Request, "Response", this,
                        SLOT(response(uint,QVariantMap,QDBusMessage)));
        requestPath.clear();
    }

    void request(Step next, const QString &sessionToken = {})
    {
        step = next;
        const auto token = handleToken();
        requestPath = DesktopPath + "/request/" + sender + "/" + token;
        if (!bus->connect(Service, requestPath, Request, "Response", this,
                          SLOT(response(uint,QVariantMap,QDBusMessage)))) {
            finish(State::Unavailable, tr("Cannot watch the screen capture portal request."));
            return;
        }
        const auto session = QVariant::fromValue(QDBusObjectPath(sessionPath));
        QString method;
        QVariantList arguments;
        switch (step) {
        case Step::Create:
            method = QStringLiteral("CreateSession");
            arguments = {PortalScreen::createOptions(token, sessionToken)};
            break;
        case Step::Select:
            method = QStringLiteral("SelectSources");
            arguments = {session, PortalScreen::selectOptions(token, PortalScreen::takeRestoreToken(tokenPath))};
            break;
        case Step::Start:
            method = QStringLiteral("Start");
            arguments = {session, QString{}, PortalScreen::requestOptions(token)};
            break;
        }
        auto *watcher = new QDBusPendingCallWatcher(call(method, arguments), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, path = requestPath](auto *reply) {
            const QDBusPendingReply<QDBusObjectPath> result = *reply;
            reply->deleteLater();
            // A response can arrive before the method reply. Unique paths also
            // keep late replies from reviving a stopped or superseded session.
            if (path != requestPath) {
                return;
            }
            if (result.isError()) {
                const auto error = result.error();
                if (error.type() == QDBusError::AccessDenied
                    || error.name() == QStringLiteral("org.freedesktop.portal.Error.NotAllowed")) {
                    finish(State::Denied);
                } else {
                    finish(State::Unavailable, tr("The screen capture portal request failed."));
                }
            } else if (result.value().path() != path) {
                if (!result.value().path().isEmpty()) {
                    close(result.value().path(), Request);
                }
                finish(State::Unavailable, tr("The screen capture portal returned an unexpected request path."));
            }
        });
    }

    void openRemote(const PortalScreen::Stream &target)
    {
        auto *watcher = new QDBusPendingCallWatcher(call(QStringLiteral("OpenPipeWireRemote"),
            {QVariant::fromValue(QDBusObjectPath(sessionPath)), QVariantMap{}}), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, path = sessionPath, target](auto *reply) {
            const QDBusPendingReply<QDBusUnixFileDescriptor> result = *reply;
            reply->deleteLater();
            if (path != sessionPath) {
                return;
            }
            if (result.isError() || !result.value().isValid()) {
                finish(State::Unavailable, tr("The screen capture portal could not open a PipeWire connection."));
                return;
            }
            const auto fd = result.value();
            if (!startCapture(fd.fileDescriptor(), target)) {
                finish(State::Unavailable, tr("Cannot start the PipeWire screen capture stream."));
                return;
            }
            connectingTime.start();
            captureCheck.start();
        });
    }

private slots:
    void response(uint code, const QVariantMap &results, const QDBusMessage &message)
    {
        if (requestPath != message.path()) {
            return;
        }
        detachRequest();
        switch (PortalScreen::requestResult(code)) {
        case PortalScreen::RequestResult::Denied:
            finish(State::Denied);
            return;
        case PortalScreen::RequestResult::Failed:
            finish(State::Unavailable, tr("The screen capture portal could not grant capture."));
            return;
        case PortalScreen::RequestResult::Granted:
            break;
        }
        switch (step) {
        case Step::Create:
            // The portal returns the session handle as a string for compatibility.
            if (results.value("session_handle").toString() != sessionPath) {
                finish(State::Unavailable, tr("The screen capture portal returned an unexpected session path."));
            } else {
                request(Step::Select);
            }
            break;
        case Step::Select:
            request(Step::Start);
            break;
        case Step::Start: {
            const auto grant = PortalScreen::startResult(code, results);
            if (!grant.stream) {
                finish(State::Unavailable, tr("The screen capture portal returned no usable monitor stream."));
                return;
            }
            PortalScreen::saveRestoreToken(tokenPath, grant.restoreToken);
            openRemote(*grant.stream);
            break;
        }
        }
    }

    void sessionClosed(const QVariantMap &, const QDBusMessage &message)
    {
        if (sessionPath == message.path()) {
            finish(State::Unavailable, tr("The screen capture portal session ended."));
        }
    }

public:
    void closeSession()
    {
        captureCheck.stop();
        stopCapture();
        if (!requestPath.isEmpty()) {
            close(requestPath, Request);
            detachRequest();
        }
        if (!sessionPath.isEmpty()) {
            bus->disconnect(Service, sessionPath, Session, "Closed", this,
                            SLOT(sessionClosed(QVariantMap,QDBusMessage)));
            close(sessionPath, Session);
            sessionPath.clear();
        }
        portalWatcher.setWatchedServices({});
    }

    void finish(State state, const QString &error = {})
    {
        closeSession();
        setStatus(state, error);
        publish({});
        callback = {};
    }

    void publish(const QImage &image)
    {
        if (callback) {
            callback(image);
        }
    }

    void captureFailed(const QString &error)
    {
        if (!failed) {
            failed = true;
            setStatus(State::Unavailable, error);
            publish({});
        }
    }

    static void coreError(void *data, uint32_t id, int, int result, const char *)
    {
        auto *self = static_cast<Impl *>(data);
        if (id == PW_ID_CORE || result == -EPIPE) {
            self->captureFailed(self->streamError);
        }
    }

    static void stateChanged(void *data, pw_stream_state, pw_stream_state state, const char *)
    {
        auto *self = static_cast<Impl *>(data);
        if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED) {
            self->captureFailed(self->streamError);
        } else if (!self->failed && state != PW_STREAM_STATE_STREAMING) {
            self->lastFrame = Clock::time_point::min();
            self->setStatus(State::Requesting);
            self->publish({});
        }
    }

    static void paramChanged(void *data, uint32_t id, const spa_pod *param)
    {
        auto *self = static_cast<Impl *>(data);
        if (id != SPA_PARAM_Format || self->failed) {
            return;
        }
        self->format = {};
        self->lastFrame = Clock::time_point::min();
        self->setStatus(State::Requesting);
        self->publish({});
        if (!param) {
            return;
        }
        spa_video_info_raw format{};
        if (spa_format_video_raw_parse(param, &format) < 0 || (format.flags & SPA_VIDEO_FLAG_MODIFIER)
            || !format.size.width || !format.size.height
            || (format.format != SPA_VIDEO_FORMAT_BGRx && format.format != SPA_VIDEO_FORMAT_RGBx
                && format.format != SPA_VIDEO_FORMAT_BGRA && format.format != SPA_VIDEO_FORMAT_RGBA)) {
            self->captureFailed(self->formatError);
            return;
        }
        self->format = format;
        uint8_t storage[512];
        spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
        const spa_pod *params[] = {
            static_cast<spa_pod *>(spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamBuffers,
                SPA_PARAM_Buffers,
                SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 16),
                SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
                SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr)))),
            static_cast<spa_pod *>(spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamMeta,
                SPA_PARAM_Meta, SPA_PARAM_META_type, SPA_POD_Id(SPA_META_VideoCrop),
                SPA_PARAM_META_size, SPA_POD_Int(sizeof(spa_meta_region)))),
            static_cast<spa_pod *>(spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamMeta,
                SPA_PARAM_Meta, SPA_PARAM_META_type, SPA_POD_Id(SPA_META_VideoTransform),
                SPA_PARAM_META_size, SPA_POD_Int(sizeof(spa_meta_videotransform))))
        };
        if (pw_stream_update_params(self->stream, params, 3) < 0) {
            self->captureFailed(self->formatError);
        }
    }

    static void process(void *data)
    {
        auto *self = static_cast<Impl *>(data);
        auto *buffer = pw_stream_dequeue_buffer(self->stream);
        if (!buffer) {
            return;
        }
        // Keep only the latest queued frame and return every dequeued buffer.
        while (auto *next = pw_stream_dequeue_buffer(self->stream)) {
            pw_stream_queue_buffer(self->stream, buffer);
            buffer = next;
        }
        const auto now = Clock::now();
        // The negotiated maximum frame rate is the limit. Dropping a frame here
        // could leave a stale image on a screen that then stays still.
        if (!self->failed && self->format.size.width && buffer->buffer) {
            const auto image = PortalScreen::screenImage(*buffer->buffer, self->format);
            if (!image.isNull()) {
                if (self->lastFrame == Clock::time_point::min()) {
                    self->setStatus(State::Streaming);
                }
                self->lastFrame = now;
            }
            self->publish(image);
        }
        pw_stream_queue_buffer(self->stream, buffer);
    }

    bool connectStream(const PortalScreen::Stream &target)
    {
        static const pw_core_events coreEvents = [] {
            pw_core_events events{};
            events.version = PW_VERSION_CORE_EVENTS;
            events.error = Impl::coreError;
            return events;
        }();
        pw_core_add_listener(core, &coreListener, &coreEvents, this);

        auto *props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
                                       PW_KEY_MEDIA_ROLE, "Screen", nullptr);
        if (!props) {
            return false;
        }
        if (target.serial && pw_properties_setf(props, PW_KEY_TARGET_OBJECT, "%llu",
                                                static_cast<unsigned long long>(target.serial)) < 0) {
            pw_properties_free(props);
            return false;
        }
        stream = pw_stream_new(core, tr("Omaneon screen capture").toUtf8().constData(), props);
        if (!stream) {
            return false;
        }
        static const pw_stream_events streamEvents = [] {
            pw_stream_events events{};
            events.version = PW_VERSION_STREAM_EVENTS;
            events.state_changed = Impl::stateChanged;
            events.param_changed = Impl::paramChanged;
            events.process = Impl::process;
            return events;
        }();
        pw_stream_add_listener(stream, &streamListener, &streamEvents, this);

        uint8_t storage[1024];
        spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
        const spa_fraction fps{30, 1}, variable{0, 1};
        const spa_pod *params[] = {static_cast<spa_pod *>(spa_pod_builder_add_object(&builder,
            SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx,
                SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBA),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&variable, &variable, &fps),
            SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&fps, &variable, &fps)))};
        return pw_stream_connect(stream, PW_DIRECTION_INPUT, target.serial ? PW_ID_ANY : target.node,
            pw_stream_flags(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_DONT_RECONNECT),
            params, 1) >= 0;
    }

    bool startCapture(int fd, const PortalScreen::Stream &target)
    {
        static std::once_flag initialized;
        std::call_once(initialized, [] { pw_init(nullptr, nullptr); });
        streamError = tr("The PipeWire screen capture stream disconnected or failed.");
        formatError = tr("PipeWire negotiated an unsupported screen capture format.");
        format = {};
        lastFrame = Clock::time_point::min();
        failed = false;
        loop = pw_thread_loop_new("omaneon-screen", nullptr);
        if (!loop || pw_thread_loop_start(loop) < 0) {
            return false;
        }
        loopStarted = true;
        pw_thread_loop_lock(loop);
        context = pw_context_new(pw_thread_loop_get_loop(loop), nullptr, 0);
        if (context) {
            // The D-Bus reply owns its descriptor. PipeWire takes the duplicate,
            // including when pw_context_connect_fd fails.
            const int ownedFd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
            if (ownedFd >= 0) {
                core = pw_context_connect_fd(context, ownedFd, nullptr, 0);
            }
        }
        const bool connected = core && connectStream(target);
        pw_thread_loop_unlock(loop);
        return connected;
    }

    void stopCapture()
    {
        if (!loop) {
            return;
        }
        pw_thread_loop_lock(loop);
        // Remove listeners before disconnecting. Join after releasing the lock so
        // the loop can exit and no borrowed frame callback can outlive this call.
        if (stream) {
            spa_hook_remove(&streamListener);
            pw_stream_disconnect(stream);
            pw_stream_destroy(stream);
            stream = nullptr;
        }
        if (core) {
            spa_hook_remove(&coreListener);
            pw_core_disconnect(core);
            core = nullptr;
        }
        if (context) {
            pw_context_destroy(context);
            context = nullptr;
        }
        pw_thread_loop_unlock(loop);
        if (loopStarted) {
            pw_thread_loop_stop(loop);
            loopStarted = false;
        }
        pw_thread_loop_destroy(loop);
        loop = nullptr;
    }
};

PortalScreenSource::PortalScreenSource(const QString &tokenPath)
    : m_impl(std::make_unique<Impl>(tokenPath.isEmpty() ? PortalScreen::defaultTokenPath() : tokenPath))
{
}

PortalScreenSource::~PortalScreenSource()
{
    stop();
}

bool PortalScreenSource::start(Callback callback, QString *error)
{
    stop();
    return m_impl->begin(std::move(callback), error);
}

void PortalScreenSource::stop()
{
    m_impl->closeSession();
    m_impl->callback = {};
}

ScreenSource::Status PortalScreenSource::status() const
{
    return m_impl->snapshot();
}

#include "portalscreensource.moc"
