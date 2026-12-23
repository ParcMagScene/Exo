#pragma once

#include "ApiAuth.h"

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QUrl>

#include <functional>

class WsTicketStore;

// Sessions micro de l'API v1 (T-32).
//
// - Une session est créée pour une platine (deviceType "panel", contrôlé par
//   VoiceController) et un jeton donné, pour 60 s, uniquement en mémoire.
// - Une seule session active par platine (clé deviceId, ou tokenId si vide).
// - Un ticket voix court ("vct_", 60 s) est émis par WsTicketStore et placé
//   dans wsUrl. Le ticket et wsUrl ne sont jamais journalisés.
// - Une session n'est lisible ou fermée que par le jeton qui l'a créée.
// - Fermer une session libère la place et émet sessionStopped (T-33 branche
//   l'audio et les commandes plus tard).
class VoiceSessionManager : public QObject
{
    Q_OBJECT

public:
    static constexpr int kTtlSeconds = 60;

    enum class Outcome {
        Created,
        Conflict,
        Unavailable,
    };

    struct CreateResult {
        Outcome outcome = Outcome::Unavailable;
        QString voiceSessionId;
        QJsonObject session;
        QString message;
    };

    explicit VoiceSessionManager(WsTicketStore *ticketStore = nullptr,
                                 QObject *parent = nullptr);

    void setPublicBaseUrl(const QUrl &baseUrl);
    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;

    CreateResult create(const ApiAuth::Identity &identity);

    // Retourne la représentation VoiceSession pour le jeton créateur.
    // found vaut false si la session est inconnue, expirée ou d'un autre jeton.
    QJsonObject sessionJson(const QString &voiceSessionId,
                            const QString &tokenId,
                            bool *found = nullptr) const;

    // Ferme une session du jeton créateur. Retourne false si la session est
    // inconnue, expirée ou appartient à un autre jeton.
    bool close(const QString &voiceSessionId,
               const QString &tokenId,
               const QString &reason = QStringLiteral("cancelled"));

    // Met à jour l'état d'une session du jeton créateur (idle, listening,
    // processing, speaking, ended). Utilisé par T-33.
    bool setState(const QString &voiceSessionId,
                  const QString &tokenId,
                  const QString &state);

    // Jeton propriétaire de la session active, ou chaîne vide si inconnue
    // ou expirée. Sert au contrôle d'accès du WebSocket voix.
    QString sessionOwner(const QString &voiceSessionId) const;
    // Temps restant avant expiration de la session (0 si absente ou expirée).
    int remainingMs(const QString &voiceSessionId, const QString &tokenId) const;

    int activeSessionCount() const;

signals:
    void sessionStopped(const QString &voiceSessionId,
                        const QString &tokenId,
                        const QString &reason);

private:
    struct Session {
        QString tokenId;
        QString panelKey;
        QString state;
        QString wsUrl;
        QDateTime expiresAt;
    };

    QString generateSessionId() const;
    QString buildWsUrl(const QString &ticket) const;
    static QString panelKeyFor(const ApiAuth::Identity &identity);
    static bool isKnownState(const QString &state);
    static QJsonObject sessionToJson(const QString &voiceSessionId,
                                     const Session &session,
                                     int expiresIn);
    void purgeExpired() const;

    WsTicketStore *m_ticketStore = nullptr;
    QUrl m_publicBaseUrl = QUrl(QStringLiteral("https://exo.hal9000.local"));
    std::function<QDateTime()> m_clock;
    mutable QHash<QString, Session> m_sessions;
};
