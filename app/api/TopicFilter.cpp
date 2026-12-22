#include "TopicFilter.h"

#include <QJsonArray>

QStringList TopicFilter::defaultTopics()
{
    return { QStringLiteral("house"), QStringLiteral("status"),
             QStringLiteral("commands"), QStringLiteral("ui.layout") };
}

bool TopicFilter::isValidTopic(const QString &topic)
{
    return EventBus::isValidTopic(topic);
}

QStringList TopicFilter::normalize(const QStringList &topics)
{
    QStringList result;
    for (const QString &topic : topics) {
        const QString trimmed = topic.trimmed();
        if (trimmed.isEmpty() || result.contains(trimmed))
            continue;
        result.append(trimmed);
    }
    return result;
}

bool TopicFilter::parseTopics(const QJsonValue &value,
                              QStringList *topics,
                              QString *error,
                              bool defaultWhenMissing)
{
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };

    if (!topics)
        return fail(QStringLiteral("Liste de sujets manquante"));

    if (value.isUndefined() || value.isNull()
        || (value.isArray() && value.toArray().isEmpty())) {
        if (!defaultWhenMissing)
            return fail(QStringLiteral("Au moins un sujet est requis"));
        *topics = defaultTopics();
        return true;
    }
    if (!value.isArray())
        return fail(QStringLiteral("Tableau de sujets attendu"));

    const QJsonArray array = value.toArray();
    if (array.size() > kMaxTopics)
        return fail(QStringLiteral("Trop de sujets (maximum %1)").arg(kMaxTopics));

    QStringList parsed;
    for (const QJsonValue &item : array) {
        if (!item.isString())
            return fail(QStringLiteral("Sujet invalide : chaîne attendue"));
        const QString topic = item.toString();
        if (!isValidTopic(topic))
            return fail(QStringLiteral("Sujet invalide"));
        if (!parsed.contains(topic))
            parsed.append(topic);
    }
    if (parsed.isEmpty())
        return fail(QStringLiteral("Au moins un sujet est requis"));
    *topics = parsed;
    return true;
}

QStringList TopicFilter::routingTopics(const EventBus::Event &event)
{
    QStringList result;
    result.append(event.topic);
    if (event.type == QLatin1String("state.changed")
        && event.topic.startsWith(QLatin1String("device:"))) {
        result.append(QStringLiteral("house"));
    } else if (event.type == QLatin1String("command.updated")
               && event.topic.startsWith(QLatin1String("command:"))) {
        result.append(QStringLiteral("commands"));
    } else if (event.type == QLatin1String("camera.state.changed")
               && event.topic.startsWith(QLatin1String("camera:"))) {
        result.append(QStringLiteral("cameras"));
    }
    return result;
}

bool TopicFilter::isSubscribed(const QStringList &subscriptions, const QString &topic)
{
    return subscriptions.contains(topic);
}

bool TopicFilter::matches(const QStringList &subscriptions, const EventBus::Event &event)
{
    const QStringList delivery = routingTopics(event);
    for (const QString &topic : delivery) {
        if (subscriptions.contains(topic))
            return true;
    }
    return false;
}
