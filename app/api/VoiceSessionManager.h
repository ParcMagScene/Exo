#pragma once

#include "ApiAuth.h"

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QUrl>

#include <functional>

class QTimer;
class WsTicketStore;

// Sessions micro de l'API v1 (T-32).
//
// - Une session est créée pour une platine (deviceType "panel") et un jeton
//   donné, avec une durée courte (60 s par défaut), uniquement en mémoire.
// - Une seule session active par platine (clé deviceId, ou tokenId si vide).
//   Une deuxième demande renvoie Conflict (409 conflict côté API).
// - Un ticket voix court ("vct_", 60 s) est émis par WsTicketStore et placé
//   dans wsUrl. Le ticket et wsUrl ne sont jamais journalisés.
// - Une session n'est lisible, modifiable ou fermée que par le jeton qui
//   l'a créée. Fermer une session libère aussitôt la place de la platine et
//   émet sessionStopped (T-33 branche l'audio et les commandes plus tard).
class VoiceSessionManager : public QObject
{
    Q_OBJECT

public:
    static constexpr int kDefaultTtlSeconds = 60;
    static constexpr int kMaxTtlSeconds = 600;

    enum class Outcome {
        Created,
        Conflict,
        PanelRequired,
        Unavailable,
    };

    struct CreateResult {
        Outcome outcome = Outcome::Unavailable;
        QString voiceSessionId;
        QString ticket;
        QString wsUrl;
        int expiresIn = 0;
        QJsonObject session;
        QString message;
    };

    explicit VoiceSessionManager(WsTicketStore *ticketStore = nullptr,
                                 QObject *parent = nullptr);
    ~VoiceSessionManager() override;

    void setPublicBaseUrl(const QUrl &baseUrl);
    void setTtlSeconds(int seconds);
    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;

    // Démarre le nettoyage périodique des sessions expirées.
    void start();
    // Arrête le nettoyage et retire toutes les sessions actives.
    void stop();

    CreateResult create(const ApiAuth::Identity &identity,
                        const QString &deviceName,
                        const QString &language = QStringLiteral("fr-FR"),
                        const QString &mode = QStringLiteral("push_to_talk"));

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

    int activeSessionCount() const;

signals:
    void sessionStopped(const QString &voiceSessionId,
                        const QString &tokenId,
                        const QString &reason);

private:
    struct Session {
        QString voiceSessionId;
        QString tokenId;
        QString panelKey;
        QString deviceName;
        QString language;
        QString mode;
        QString state;
        QString wsUrl;
        QDateTime createdAt;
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
    int m_ttlSeconds = kDefaultTtlSeconds;
    std::function<QDateTime()> m_clock;
    QTimer *m_purgeTimer = nullptr;
    mutable QHash<QString, Session> m_sessions;
};
