// Source: original work for Omaneon; PipeWire/SPA public MIT-licensed headers.
#include "pipewireaudiosource.h"
#include <QObject>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/utils/result.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <mutex>

struct PipeWireAudioSource::Impl
{
    pw_thread_loop *loop = nullptr;
    pw_context *context = nullptr;
    pw_core *core = nullptr;
    pw_stream *stream = nullptr;
    spa_hook coreListener{};
    spa_hook streamListener{};
    spa_audio_info_raw format{};
    Callback callback;
    mutable std::mutex mutex;
    Status status{State::NoSink, {}};
    // Accessed only with the loop lock, to preserve fatal errors across teardown events.
    bool failed = false;

    void setStatus(State state, const QString &error = {})
    {
        std::lock_guard<std::mutex> lock(mutex);
        status = {state, error};
    }

    void fail(const QString &error)
    {
        failed = true;
        setStatus(State::Unavailable, error);
        if (callback) {
            callback(nullptr, 0, 0, 0);
        }
    }

    static void coreError(void *data, uint32_t id, int, int result, const char *message)
    {
        auto *self = static_cast<Impl *>(data);
        if (id == PW_ID_CORE || result == -EPIPE) {
            self->fail(QObject::tr("PipeWire connection failed: %1")
                .arg(QString::fromUtf8(message ? message : spa_strerror(result))));
        }
    }

    static void stateChanged(void *data, pw_stream_state, pw_stream_state state, const char *error)
    {
        auto *self = static_cast<Impl *>(data);
        if (self->failed) {
            return;
        }
        switch (state) {
        case PW_STREAM_STATE_ERROR:
            self->fail(QObject::tr("PipeWire stream failed: %1")
                .arg(error ? QString::fromUtf8(error) : QObject::tr("Unknown error")));
            break;
        case PW_STREAM_STATE_STREAMING:
            self->setStatus(State::Streaming);
            break;
        case PW_STREAM_STATE_CONNECTING:
            self->setStatus(State::Connecting);
            break;
        default:
            // A paused/unconnected capture stream has no running monitor link.
            self->setStatus(State::NoSink);
            if (self->callback) {
                self->callback(nullptr, 0, 0, 0);
            }
            break;
        }
    }

    static void paramChanged(void *data, uint32_t id, const spa_pod *param)
    {
        if (id != SPA_PARAM_Format) {
            return;
        }
        auto *self = static_cast<Impl *>(data);
        self->format = {};
        if (self->callback) {
            self->callback(nullptr, 0, 0, 0);
        }
        if (!param) {
            return;
        }
        spa_audio_info_raw negotiated{};
        if (spa_format_audio_raw_parse(param, &negotiated) < 0
            || negotiated.format != SPA_AUDIO_FORMAT_F32 || negotiated.channels == 0
            || negotiated.channels > 64 || negotiated.rate == 0 || negotiated.rate > 768000) {
            self->fail(QObject::tr("PipeWire negotiated an unsupported audio format."));
            return;
        }
        self->format = negotiated;
    }

    static void process(void *data)
    {
        auto *self = static_cast<Impl *>(data);
        auto *buffer = pw_stream_dequeue_buffer(self->stream);
        if (!buffer) {
            return;
        }
        auto *spa = buffer->buffer;
        const auto &format = self->format;
        // No RT_PROCESS: this callback holds the loop lock. It only hands off a
        // bounded copy; downmixing, silence detection and FFT run on the daemon.
        if (!self->failed && self->callback && format.rate && format.channels && spa->n_datas == 1) {
            const auto &plane = spa->datas[0];
            const auto *chunk = plane.chunk;
            const uint32_t stride = format.channels * sizeof(float);
            if (plane.data && chunk && chunk->offset <= plane.maxsize
                && chunk->offset % alignof(float) == 0
                && (chunk->stride == 0 || chunk->stride == int32_t(stride))
                && !(chunk->flags & SPA_CHUNK_FLAG_CORRUPTED)) {
                const auto bytes = std::min(chunk->size, plane.maxsize - chunk->offset);
                const auto *pcm = reinterpret_cast<const float *>(
                    static_cast<const uint8_t *>(plane.data) + chunk->offset);
                self->callback(pcm, bytes / stride, int(format.channels), int(format.rate));
            } else {
                self->callback(nullptr, 0, 0, 0);
            }
        }
        pw_stream_queue_buffer(self->stream, buffer);
    }
};

PipeWireAudioSource::PipeWireAudioSource() : m_impl(std::make_unique<Impl>()) {}
PipeWireAudioSource::~PipeWireAudioSource() { stop(); }

AudioSource::Status PipeWireAudioSource::status() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->status;
}

bool PipeWireAudioSource::start(Callback callback, QString *error)
{
    stop();
    auto &d = *m_impl;
    // PipeWire initialization is process-wide; nothing connects until an audio effect starts.
    static std::once_flag initialized;
    std::call_once(initialized, [] { pw_init(nullptr, nullptr); });
    d.failed = false;
    d.format = {};
    d.callback = std::move(callback);
    d.setStatus(State::Connecting);
    const auto failure = [&](const QString &message) {
        stop();
        d.setStatus(State::Unavailable, message);
        if (error) {
            *error = message;
        }
        return false;
    };
    d.loop = pw_thread_loop_new("omaneon-audio", nullptr);
    if (!d.loop) {
        return failure(QObject::tr("Cannot create the PipeWire loop: %1").arg(QString::fromLocal8Bit(strerror(errno))));
    }
    const int started = pw_thread_loop_start(d.loop);
    if (started < 0) {
        return failure(QObject::tr("Cannot start the PipeWire loop: %1").arg(QString::fromUtf8(spa_strerror(started))));
    }
    pw_thread_loop_lock(d.loop);
    QString problem;
    d.context = pw_context_new(pw_thread_loop_get_loop(d.loop), nullptr, 0);
    if (!d.context) {
        problem = QObject::tr("Cannot create the PipeWire context: %1").arg(QString::fromLocal8Bit(strerror(errno)));
    } else if (!(d.core = pw_context_connect(d.context, nullptr, 0))) {
        problem = QObject::tr("Cannot connect to PipeWire: %1").arg(QString::fromLocal8Bit(strerror(errno)));
    } else {
        static const pw_core_events coreEvents = [] {
            pw_core_events events{};
            events.version = PW_VERSION_CORE_EVENTS;
            events.error = Impl::coreError;
            return events;
        }();
        pw_core_add_listener(d.core, &d.coreListener, &coreEvents, &d);
        // Capture-sink with no target lets the session manager link the default
        // sink's monitor and move this stream when the default sink changes.
        d.stream = pw_stream_new(d.core, QObject::tr("Omaneon audio").toUtf8().constData(), pw_properties_new(
            PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
            PW_KEY_MEDIA_ROLE, "Music", PW_KEY_STREAM_CAPTURE_SINK, "true", nullptr));
        if (!d.stream) {
            problem = QObject::tr("Cannot create the PipeWire stream: %1").arg(QString::fromLocal8Bit(strerror(errno)));
        } else {
            static const pw_stream_events streamEvents = [] {
                pw_stream_events events{};
                events.version = PW_VERSION_STREAM_EVENTS;
                events.state_changed = Impl::stateChanged;
                events.param_changed = Impl::paramChanged;
                events.process = Impl::process;
                return events;
            }();
            pw_stream_add_listener(d.stream, &d.streamListener, &streamEvents, &d);
            uint8_t storage[1024];
            spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
            spa_audio_info_raw requested{};
            requested.format = SPA_AUDIO_FORMAT_F32;
            requested.rate = 48000;
            requested.channels = 2;
            requested.position[0] = SPA_AUDIO_CHANNEL_FL;
            requested.position[1] = SPA_AUDIO_CHANNEL_FR;
            const spa_pod *params[] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &requested)};
            const int result = pw_stream_connect(d.stream, PW_DIRECTION_INPUT, PW_ID_ANY,
                pw_stream_flags(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), params, 1);
            if (result < 0) {
                problem = QObject::tr("Cannot connect the PipeWire stream: %1").arg(QString::fromUtf8(spa_strerror(result)));
            }
        }
    }
    pw_thread_loop_unlock(d.loop);
    return problem.isEmpty() ? true : failure(problem);
}

void PipeWireAudioSource::stop()
{
    auto &d = *m_impl;
    if (d.loop) {
        pw_thread_loop_lock(d.loop);
        // Destroy with the lock held, then join without it: no callback can
        // outlive stop(), including when start only partly initialized the loop.
        if (d.stream) {
            spa_hook_remove(&d.streamListener);
            pw_stream_disconnect(d.stream);
            pw_stream_destroy(d.stream);
            d.stream = nullptr;
        }
        if (d.core) {
            spa_hook_remove(&d.coreListener);
            pw_core_disconnect(d.core);
            d.core = nullptr;
        }
        if (d.context) {
            pw_context_destroy(d.context);
            d.context = nullptr;
        }
        pw_thread_loop_unlock(d.loop);
        pw_thread_loop_stop(d.loop);
        pw_thread_loop_destroy(d.loop);
        d.loop = nullptr;
    }
    d.callback = {};
    d.setStatus(State::NoSink);
}
