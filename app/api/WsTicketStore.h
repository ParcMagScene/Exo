#pragma once

#include "ApiAuth.h"

#include <QDateTime>
#include <QHash>
#include <QString>

#include <functional>

// Tickets courts à usage unique pour les WebSockets de l'API v1 (T-14).
//
// - État : POST /api/v1/ws-tickets, préfixe "wst_", durée 30 s.
// - Voix : fourni par la session voix (T-32), préfixe "vct_", durée 60 s.
// - Un ticket est opaque, lié au jeton (tokenId, rôle, appareil) et stocké
//   seulement en mémoire. Il est consommé au premier usage, valable ou non.
// - Aucun ticket n'est journalisé ni écrit sur disque.
class WsTicketStore
{
public:
    enum class Kind {
        State,
        Voice,
    };

    struct Ticket {
        QString tokenId;
        QString deviceName;
        QString deviceId;
        QString deviceType;
        QString role;
        Kind kind = Kind::State;
        QString voiceSessionId;
        QDateTime expiresAt;

        bool isValid() const { return !tokenId.isEmpty(); }
    };

    struct IssueResult {
        bool ok = false;
        QString ticket;
        QDateTime expiresAt;
        int expiresIn = 0;
        QString error;
    };

    static constexpr int kStateTtlSeconds = 30;
    static constexpr int kVoiceTtlSeconds = 60;

    WsTicketStore();

    // Horloge injectable pour les tests. Par défaut, heure UTC courante.
    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;

    // Crée un ticket d'état à usage unique pour l'identité donnée.
    IssueResult issue(const ApiAuth::Identity &identity,
                      int ttlSeconds = kStateTtlSeconds);
    // Crée un ticket voix lié à une session voix (T-32).
    IssueResult issueVoice(const ApiAuth::Identity &identity,
                           const QString &voiceSessionId,
                           int ttlSeconds = kVoiceTtlSeconds);

    // Consomme un ticket : il est retiré du magasin dans tous les cas.
    // Retourne true seulement s'il existe et n'est pas expiré.
    bool consume(const QString &ticket, Ticket *ticketInfo = nullptr);

    int size() const;
    void clear();

private:
    struct Entry {
        Ticket ticket;
    };

    IssueResult issueInternal(const ApiAuth::Identity &identity,
                              Kind kind,
                              const QString &voiceSessionId,
                              int ttlSeconds,
                              const QString &prefix);
    void purgeExpired() const;

    mutable QHash<QString, Entry> m_entries;
    std::function<QDateTime()> m_clock;
};
