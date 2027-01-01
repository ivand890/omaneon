#pragma once

#include "layout.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QRgb>
#include <QString>
#include <map>

class Identify
{
public:
    static constexpr int DefaultDurationMs = 5000;
    // 500 ms lit / 500 ms off is 1 flash per second, well below the 3 Hz threshold.
    static constexpr int DefaultPhaseMs = 500;
    // Half-intensity white keeps power draw bounded on long LED strips while staying visible.
    static constexpr QRgb OnColor = qRgb(128, 128, 128);
    static constexpr QRgb OffColor = qRgb(0, 0, 0);

    void setPolicy(int durationMs, int phaseMs);
    int durationMs() const { return m_durationMs; }
    int phaseMs() const { return m_phaseMs; }

    bool active() const { return !m_targets.isEmpty(); }
    const QList<Layout::Target> &targets() const { return m_targets; }
    QJsonObject status() const;

    // Starts or replaces the active blink at monotonic time nowMs.
    // Preserves flash cadence across replacements and rapid restarts so the flash rate
    // never exceeds 1 / (2 * phaseMs).
    void start(qint64 nowMs, QList<Layout::Target> targets);

    // Stops the active blink if running. Returns true if it was active.
    bool stop(qint64 nowMs);

    // Advances monotonic time. Returns true if an active blink just expired.
    bool advance(qint64 nowMs);

    // Drops targets whose device is no longer running or whose zone disappeared.
    // Returns true if targets changed (including ending the blink when none remain).
    bool prune(const QJsonArray &devices, qint64 nowMs);

    // Returns milliseconds until the next phase boundary, cooldown expiry, or blink end,
    // or -1 when inactive.
    int nextTransitionMs(qint64 nowMs) const;

    // Overwrites targeted LEDs in colors (already output-corrected) for the current phase.
    void apply(const QString &deviceId, const QJsonObject &device, QList<QRgb> &colors, qint64 nowMs);

private:
    static bool targetsOverlap(const Layout::Target &a, const Layout::Target &b);
    bool phaseLit(qint64 nowMs) const;
    bool inCooldown(const Layout::Target &target, qint64 nowMs) const;
    bool targetLit(const Layout::Target &target, qint64 nowMs) const;
    void recordLitIfNeeded(qint64 nowMs);
    void expireCooldowns(qint64 nowMs);
    void coolDown(const Layout::Target &target, qint64 nowMs);

    int m_durationMs = DefaultDurationMs;
    int m_phaseMs = DefaultPhaseMs;
    QList<Layout::Target> m_targets;
    qint64 m_phaseOriginMs = 0;
    qint64 m_endsAtMs = 0;
    bool m_hasLastLitCycle = false;
    qint64 m_lastLitCycleStartMs = 0;
    std::map<Layout::Target, qint64> m_cooldownUntilMs;
};
