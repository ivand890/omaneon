// Source: original work for Omaneon; capture interface for injectable PCM sources.
#pragma once

#include <QString>
#include <cstddef>
#include <functional>

class AudioSource
{
public:
    // Interleaved float PCM, frames * channels samples, at the reported rate.
    // The buffer lives for the callback only. Callbacks may run on another thread;
    // serialize them in sample order. A null buffer reports a discontinuity/lost stream.
    using Callback = std::function<void(const float *, std::size_t frames, int channels, int sampleRate)>;
    enum class State { Connecting, Streaming, NoSink, Unavailable };
    struct Status {
        State state = State::Connecting;
        QString error;
    };
    // A thread-safe snapshot; never calls back into daemon/Qt objects.
    virtual Status status() const = 0;
    virtual ~AudioSource() = default;
    // Called on the daemon thread. Failure is non-fatal to the active effect.
    virtual bool start(Callback callback, QString *error) = 0;
    // Must quiesce callbacks before returning, including after a failed start.
    virtual void stop() = 0;
};
