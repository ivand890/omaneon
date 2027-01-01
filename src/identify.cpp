#include "identify.h"
#include <QHash>
#include <algorithm>
#include <limits>

void Identify::setPolicy(int durationMs, int phaseMs)
{
    m_durationMs = qMax(1, durationMs);
    m_phaseMs = qMax(1, phaseMs);
}

QJsonObject Identify::status() const
{
    QJsonArray list;
    for (const auto &target : m_targets) {
        list.append(Layout::targetToJson(target));
    }
    return {{"active", !m_targets.isEmpty()}, {"targets", list}};
}

bool Identify::targetsOverlap(const Layout::Target &a, const Layout::Target &b)
{
    return a.device == b.device && (a.zone.isEmpty() || b.zone.isEmpty() || a.zone == b.zone);
}

bool Identify::phaseLit(qint64 nowMs) const
{
    if (m_targets.isEmpty() || nowMs >= m_endsAtMs || nowMs < m_phaseOriginMs) {
        return false;
    }
    return ((nowMs - m_phaseOriginMs) / m_phaseMs) % 2 == 0;
}

bool Identify::inCooldown(const Layout::Target &target, qint64 nowMs) const
{
    for (const auto &[key, until] : m_cooldownUntilMs) {
        if (until > nowMs && targetsOverlap(key, target)) {
            return true;
        }
    }
    return false;
}

bool Identify::targetLit(const Layout::Target &target, qint64 nowMs) const
{
    return phaseLit(nowMs) && !inCooldown(target, nowMs);
}

void Identify::recordLitIfNeeded(qint64 nowMs)
{
    if (!phaseLit(nowMs)) {
        return;
    }
    const qint64 step = (nowMs - m_phaseOriginMs) / m_phaseMs;
    const qint64 cycleStart = m_phaseOriginMs + step * m_phaseMs;
    if (!m_hasLastLitCycle || cycleStart > m_lastLitCycleStartMs) {
        m_hasLastLitCycle = true;
        m_lastLitCycleStartMs = cycleStart;
    }
}

void Identify::expireCooldowns(qint64 nowMs)
{
    for (auto it = m_cooldownUntilMs.begin(); it != m_cooldownUntilMs.end();) {
        it = it->second <= nowMs ? m_cooldownUntilMs.erase(it) : std::next(it);
    }
}

void Identify::coolDown(const Layout::Target &target, qint64 nowMs)
{
    const qint64 periodMs = qint64(m_phaseMs) * 2;
    if (!m_hasLastLitCycle || nowMs >= m_lastLitCycleStartMs + periodMs) {
        return;
    }
    const qint64 until = m_lastLitCycleStartMs + periodMs;
    auto &slot = m_cooldownUntilMs[target];
    slot = qMax(slot, until);
}

void Identify::start(qint64 nowMs, QList<Layout::Target> targets)
{
    expireCooldowns(nowMs);
    const bool wasActive = active() && nowMs < m_endsAtMs;
    const qint64 periodMs = qint64(m_phaseMs) * 2;
    if (wasActive) {
        recordLitIfNeeded(nowMs);
        // Any target dropped by a replacement returns to the effect immediately;
        // cooling it down prevents rapid alternating requests from flashing it > 1 Hz.
        for (const auto &oldTarget : std::as_const(m_targets)) {
            const bool kept = std::any_of(targets.cbegin(), targets.cend(),
                [&oldTarget](const Layout::Target &next) {
                    return next == oldTarget || (next.device == oldTarget.device && next.zone.isEmpty());
                });
            if (!kept) {
                coolDown(oldTarget, nowMs);
            }
        }
    } else {
        if (active()) {
            recordLitIfNeeded(m_endsAtMs - 1);
            m_targets.clear();
        }
        if (m_hasLastLitCycle && nowMs < m_lastLitCycleStartMs + periodMs) {
            // Stay off until the next full cycle boundary after a recent lit phase.
            m_phaseOriginMs = m_lastLitCycleStartMs + periodMs;
        } else {
            m_phaseOriginMs = nowMs;
        }
    }
    m_targets = std::move(targets);
    m_endsAtMs = nowMs + m_durationMs;
    recordLitIfNeeded(nowMs);
}

bool Identify::stop(qint64 nowMs)
{
    expireCooldowns(nowMs);
    if (m_targets.isEmpty()) {
        return false;
    }
    recordLitIfNeeded(qMin(nowMs, m_endsAtMs - 1));
    for (const auto &target : std::as_const(m_targets)) {
        coolDown(target, nowMs);
    }
    m_targets.clear();
    m_endsAtMs = 0;
    return true;
}

bool Identify::advance(qint64 nowMs)
{
    expireCooldowns(nowMs);
    if (m_targets.isEmpty()) {
        return false;
    }
    if (nowMs >= m_endsAtMs) {
        recordLitIfNeeded(m_endsAtMs - 1);
        m_targets.clear();
        m_endsAtMs = 0;
        return true;
    }
    recordLitIfNeeded(nowMs);
    return false;
}

bool Identify::prune(const QJsonArray &devices, qint64 nowMs)
{
    expireCooldowns(nowMs);
    if (m_targets.isEmpty()) {
        return false;
    }
    recordLitIfNeeded(qMin(nowMs, m_endsAtMs - 1));
    QHash<QString, QJsonObject> running;
    for (const auto &value : devices) {
        const auto device = value.toObject();
        if (device.value("state") == "running") {
            running.insert(device.value("id").toString(), device);
        }
    }
    QList<Layout::Target> kept;
    kept.reserve(m_targets.size());
    bool changed = false;
    for (const auto &target : std::as_const(m_targets)) {
        const auto it = running.constFind(target.device);
        bool valid = it != running.cend();
        if (valid && !target.zone.isEmpty()) {
            const auto zones = it->value("zones").toArray();
            valid = std::any_of(zones.cbegin(), zones.cend(), [&target](const QJsonValue &z) {
                return z.toObject().value("id") == target.zone;
            });
        }
        if (valid) {
            kept.append(target);
        } else {
            coolDown(target, nowMs);
            changed = true;
        }
    }
    if (!changed) {
        return false;
    }
    m_targets = std::move(kept);
    if (m_targets.isEmpty()) {
        m_endsAtMs = 0;
    }
    return true;
}

int Identify::nextTransitionMs(qint64 nowMs) const
{
    if (m_targets.isEmpty() || nowMs >= m_endsAtMs) {
        return -1;
    }
    qint64 next = m_endsAtMs;
    if (nowMs < m_phaseOriginMs) {
        next = qMin(next, m_phaseOriginMs);
    } else {
        const qint64 step = (nowMs - m_phaseOriginMs) / m_phaseMs + 1;
        next = qMin(next, m_phaseOriginMs + step * m_phaseMs);
    }
    for (const auto &target : m_targets) {
        for (const auto &[key, until] : m_cooldownUntilMs) {
            if (until > nowMs && targetsOverlap(key, target)) {
                next = qMin(next, until);
            }
        }
    }
    return int(std::clamp<qint64>(next - nowMs, 1, std::numeric_limits<int>::max()));
}

void Identify::apply(const QString &deviceId, const QJsonObject &device,
                     QList<QRgb> &colors, qint64 nowMs)
{
    if (m_targets.isEmpty() || colors.isEmpty() || nowMs >= m_endsAtMs) {
        return;
    }
    recordLitIfNeeded(nowMs);
    for (const auto &target : std::as_const(m_targets)) {
        if (target.device != deviceId) {
            continue;
        }
        const QRgb color = targetLit(target, nowMs) ? OnColor : OffColor;
        if (target.zone.isEmpty()) {
            colors.fill(color);
            return;
        }
        for (const auto &value : device.value("zones").toArray()) {
            const auto zone = value.toObject();
            if (zone.value("id") != target.zone) {
                continue;
            }
            for (const auto &indexValue : zone.value("leds").toArray()) {
                const int index = indexValue.toInt(-1);
                if (index >= 0 && index < colors.size()) {
                    colors[index] = color;
                }
            }
            break;
        }
    }
}
