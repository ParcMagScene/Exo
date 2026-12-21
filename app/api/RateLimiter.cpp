#include "RateLimiter.h"

#include <QtGlobal>

RateLimiter::RateLimiter(int maxEvents, qint64 windowMs)
{
    setLimit(maxEvents, windowMs);
}

void RateLimiter::setLimit(int maxEvents, qint64 windowMs)
{
    m_maxEvents = maxEvents;
    m_windowMs = windowMs > 0 ? windowMs : 0;
    m_events.clear();
}

int RateLimiter::maxEvents() const
{
    return m_maxEvents;
}

qint64 RateLimiter::windowMs() const
{
    return m_windowMs;
}

int RateLimiter::secondsUntilRetry(qint64 retryAfterMs)
{
    if (retryAfterMs <= 0)
        return 0;
    return static_cast<int>((retryAfterMs + 999) / 1000);
}

void RateLimiter::prune(QList<qint64> &events, qint64 nowMs, qint64 windowMs)
{
    for (int i = events.size() - 1; i >= 0; --i) {
        if (nowMs - events.at(i) >= windowMs)
            events.removeAt(i);
    }
}

RateLimiter::Decision RateLimiter::decide(const QList<qint64> &events, qint64 nowMs) const
{
    Decision decision;
    if (m_maxEvents <= 0 || m_windowMs <= 0)
        return decision;

    int inWindow = 0;
    qint64 oldest = 0;
    bool hasOldest = false;
    for (qint64 timestamp : events) {
        if (nowMs - timestamp < m_windowMs) {
            ++inWindow;
            if (!hasOldest || timestamp < oldest) {
                oldest = timestamp;
                hasOldest = true;
            }
        }
    }

    if (inWindow < m_maxEvents)
        return decision;

    decision.allowed = false;
    const qint64 remaining = qBound<qint64>(0, m_windowMs - (nowMs - oldest), m_windowMs);
    decision.retryAfterSeconds = qMax(1, secondsUntilRetry(remaining));
    return decision;
}

RateLimiter::Decision RateLimiter::probe(const QString &key, const QDateTime &now) const
{
    const auto it = m_events.constFind(key);
    if (it == m_events.constEnd())
        return Decision();
    return decide(it.value(), now.toMSecsSinceEpoch());
}

RateLimiter::Decision RateLimiter::consume(const QString &key, const QDateTime &now)
{
    const qint64 nowMs = now.toMSecsSinceEpoch();
    QList<qint64> &events = m_events[key];
    prune(events, nowMs, m_windowMs);
    const Decision decision = decide(events, nowMs);
    if (decision.allowed)
        events.append(nowMs);
    return decision;
}

void RateLimiter::record(const QString &key, const QDateTime &now)
{
    const qint64 nowMs = now.toMSecsSinceEpoch();
    QList<qint64> &events = m_events[key];
    prune(events, nowMs, m_windowMs);
    events.append(nowMs);
}

int RateLimiter::count(const QString &key, const QDateTime &now) const
{
    const auto it = m_events.constFind(key);
    if (it == m_events.constEnd() || m_windowMs <= 0)
        return 0;

    const qint64 nowMs = now.toMSecsSinceEpoch();
    int inWindow = 0;
    for (qint64 timestamp : it.value()) {
        if (nowMs - timestamp < m_windowMs)
            ++inWindow;
    }
    return inWindow;
}

void RateLimiter::reset(const QString &key)
{
    m_events.remove(key);
}

void RateLimiter::clear()
{
    m_events.clear();
}
