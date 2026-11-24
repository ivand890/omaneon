// Source: original work for Omaneon; capture interface for injectable screen sources.
#pragma once

#include <QImage>
#include <QString>
#include <functional>

class ScreenSource
{
public:
    // A CPU-readable frame in display orientation. Its pixels are valid for the
    // callback only. Serialize callbacks in frame order, including null images
    // that invalidate the previous frame after a stream discontinuity.
    using Callback = std::function<void(const QImage &)>;
    enum class State { Requesting, Streaming, Denied, Unavailable };
    struct Status {
        State state = State::Requesting;
        QString error;
    };

    virtual ~ScreenSource() = default;
    // A thread-safe snapshot. Denied and Unavailable end the session.
    virtual Status status() const = 0;
    // Called on the daemon thread. Return false for a setup failure. A true
    // return leaves permission and streaming progress to status().
    virtual bool start(Callback callback, QString *error) = 0;
    // Quiesce callbacks before returning, including after a failed start.
    virtual void stop() = 0;
};
