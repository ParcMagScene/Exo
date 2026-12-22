#pragma once

#include "EventBus.h"

#include <QJsonValue>
#include <QString>
#include <QStringList>

// Filtre de sujets du WebSocket d'état (T-14, contrat api-v1-websocket.md).
//
// - Sujets par défaut : house, status, commands, ui.layout.
// - Routage : state.changed sur device:<id> va aussi aux abonnés de house ;
//   command.updated sur command:<id> va aussi à commands ;
//   camera.state.changed sur camera:<id> va aussi à cameras.
//   Le champ topic de l'événement ne change pas.
class TopicFilter
{
public:
    static constexpr int kMaxTopics = 64;

    static QStringList defaultTopics();
    static bool isValidTopic(const QString &topic);
    static QStringList normalize(const QStringList &topics);

    // Lit une liste JSON de sujets.
    // defaultWhenMissing=true : champ absent ou tableau vide -> sujets par défaut.
    // defaultWhenMissing=false : champ requis et non vide (subscribe/unsubscribe).
    static bool parseTopics(const QJsonValue &value,
                            QStringList *topics,
                            QString *error = nullptr,
                            bool defaultWhenMissing = true);

    // Sujets de livraison d'un événement (sujet propre + sujets secondaires).
    static QStringList routingTopics(const EventBus::Event &event);
    static bool isSubscribed(const QStringList &subscriptions, const QString &topic);
    static bool matches(const QStringList &subscriptions, const EventBus::Event &event);
};
