#pragma once
#include <QtGlobal>
#include <deque>

// Timestamps are monotonic milliseconds, supplied by the caller so tests need no clock.
class FrameRate
{
public:
    void reset(qint64 now) { m_start = now; m_frames.clear(); }
    void record(qint64 now) { prune(now); m_frames.push_back(now); }
    double measured(qint64 now)
    {
        prune(now);
        const auto duration = qMin(WindowMs, now - m_start);
        return duration > 0 ? m_frames.size() * 1000.0 / duration : 0;
    }

private:
    void prune(qint64 now)
    {
        while (!m_frames.empty() && m_frames.front() <= now - WindowMs) {
            m_frames.pop_front();
        }
    }
    static constexpr qint64 WindowMs = 2000;
    qint64 m_start = 0;
    std::deque<qint64> m_frames;
};
