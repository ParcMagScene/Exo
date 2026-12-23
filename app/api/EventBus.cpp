#include "EventBus.h"

#include <QJsonValue>
#include <QLoggingCategory>
#include <QMetaType>

#include <utility>

Q_LOGGING_CATEGORY(lcEventBus, "exo.api.eventbus")

QJsonObject EventBus::Event::toJson() const
{
    QJsonObject object;
    object.insert(QStringLiteral("seq"), static_cast<qint64>(seq));
    object.insert(QStringLiteral("ts"), ts.toUTC().toString(Qt::ISODate));
    object.insert(QStringLiteral("topic"), topic);
    object.insert(QStringLiteral("type"), type);
    object.insert(QStringLiteral("data"), data);
    return object;
}

EventBus::Event EventBus::Event::fromJson(const QJsonObject &object)
{
    Event event;
    const qint64 seqValue = object.value(QStringLiteral("seq")).toInteger(0);
    if (seqValue <= 0)
        return Event();

    const QString topic = object.value(QStringLiteral("topic")).toString();
    const QString type = object.value(QStringLiteral("type")).toString();
    if (!EventBus::isValidTopic(topic) || !EventBus::isValidType(type))
        return Event();

    const QDateTime ts =
        QDateTime::fromString(object.value(QStringLiteral("ts")).toString(), Qt::ISODate);
    if (!ts.isValid())
        return Event();

    const QJsonValue dataValue = object.value(QStringLiteral("data"));
    if (!dataValue.isUndefined() && !dataValue.isNull() && !dataValue.isObject())
        return Event();

    event.seq = static_cast<quint64>(seqValue);
    event.ts = ts.toUTC();
    event.topic = topic;
    event.type = type;
    event.data = dataValue.toObject();
    return event;
}

EventBus::EventBus(QObject *parent)
    : QObject(parent)
{
    qRegisterMetaType<EventBus::Event>("EventBus::Event");
}

void EventBus::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime EventBus::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

void EventBus::setRetentionMs(qint64 ms)
{
    if (ms <= 0)
        return;
    m_retentionMs = ms;
    pruneExpired();
}

qint64 EventBus::retentionMs() const
{
    return m_retentionMs;
}

void EventBus::setMaxEvents(int maxEvents)
{
    if (maxEvents < 1)
        return;
    m_maxEvents = maxEvents;
    pruneExpired();
}

int EventBus::maxEvents() const
{
    return m_maxEvents;
}

quint64 EventBus::lastSeq() const
{
    return m_lastSeq;
}

int EventBus::bufferedCount() const
{
    pruneExpired();
    return m_buffer.size();
}

QList<EventBus::Event> EventBus::bufferedEvents() const
{
    pruneExpired();
    return m_buffer;
}

EventBus::Event EventBus::publish(const QString &topic,
                                  const QString &type,
                                  const QJsonObject &data)
{
    return publishInternal(topic, type, data, QString());
}

EventBus::Event EventBus::publishTargeted(const QString &topic,
                                          const QString &type,
                                          const QJsonObject &data,
                                          const QString &targetTokenId)
{
    const QString target = targetTokenId.trimmed();
    if (target.isEmpty()) {
        qCWarning(lcEventBus) << "Événement ciblé refusé : jeton destinataire vide";
        return Event();
    }
    return publishInternal(topic, type, data, target);
}

EventBus::Event EventBus::publishInternal(const QString &topic,
                                          const QString &type,
                                          const QJsonObject &data,
                                          const QString &targetTokenId)
{
    if (!isValidTopic(topic) || !isValidType(type)) {
        qCWarning(lcEventBus) << "Événement refusé : sujet ou type invalide";
        return Event();
    }

    pruneExpired();

    Event event;
    event.seq = ++m_lastSeq;
    event.ts = now();
    event.topic = topic;
    event.type = type;
    event.data = data;
    event.targetTokenId = targetTokenId;
    m_buffer.append(event);

    while (m_buffer.size() > m_maxEvents)
        m_buffer.removeFirst();

    emit eventPublished(event);
    return event;
}

EventBus::ReplayResult EventBus::replaySince(quint64 since) const
{
    pruneExpired();

    ReplayResult result;
    result.lastSeq = m_lastSeq;
    result.oldestSeq = m_buffer.isEmpty() ? 0 : m_buffer.first().seq;

    if (since == m_lastSeq) {
        // Le client est exactement à jour : rien à rejouer.
        result.complete = true;
        return result;
    }
    if (since > m_lastSeq) {
        // Seq futur (compteur réinitialisé ou incohérent) : trou de séquence,
        // il faut un snapshot complet puis resync.required.
        result.complete = false;
        return result;
    }

    // Aucun trou si le premier événement encore gardé suit directement since.
    result.complete = !m_buffer.isEmpty() && result.oldestSeq <= since + 1;
    for (const Event &event : m_buffer) {
        if (event.seq > since)
            result.events.append(event);
    }
    return result;
}

bool EventBus::isValidTopic(const QString &topic)
{
    return isValidText(topic, kMaxTopicLength);
}

bool EventBus::isValidType(const QString &type)
{
    return isValidText(type, kMaxTypeLength);
}

bool EventBus::isValidText(const QString &value, int maxLength)
{
    if (value.isEmpty() || value.size() > maxLength)
        return false;
    if (value.trimmed() != value)
        return false;
    for (const QChar ch : value) {
        if (ch.isSpace() || !ch.isPrint())
            return false;
    }
    return true;
}

void EventBus::pruneExpired() const
{
    if (m_buffer.isEmpty())
        return;

    const QDateTime cutoff = now().addMSecs(-m_retentionMs);
    while (!m_buffer.isEmpty() && m_buffer.first().ts < cutoff)
        m_buffer.removeFirst();
    while (m_buffer.size() > m_maxEvents)
        m_buffer.removeFirst();
}
