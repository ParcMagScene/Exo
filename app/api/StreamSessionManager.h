#pragma once

#include "ApiAuth.h"

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>
#include <QUrl>

#include <functional>

class MediaGatewayClient;
class QTimer;

// Sessions de flux vidéo de l'API v1 (T-29).
//
// - Une session est créée pour une caméra et un jeton donnés.
// - Durée courte (60 s par défaut), uniquement en mémoire.
// - Limite : 2 sessions par caméra et par jeton, 1 seule en mode kiosque
//   (appareil de type "panel").
// - Chaque session porte un flux go2rtc au nom opaque "stream_...", sans
//   identifiant de caméra. L'URL source ne sort jamais de la passerelle.
// - Une session n'est fermable que par le jeton qui l'a créée.
// - À la fermeture ou à l'expiration, le flux est retiré de go2rtc.
class StreamSessionManager : public QObject
{
    Q_OBJECT

public:
    static constexpr int kDefaultTtlSeconds = 60;
    static constexpr int kSessionsPerDevice = 2;
    static constexpr int kSessionsKiosk = 1;
    static constexpr int kEndingNoticeSeconds = 5;

    enum class Outcome {
        Created,
        LimitReached,
        Unavailable,
    };

    struct CreateResult {
        Outcome outcome = Outcome::Unavailable;
        QJsonObject session;
        QString message;
        int retryAfterSeconds = -1;
    };

    // Résout l'URL source de la caméra côté serveur. L'URL n'est jamais
    // renvoyée au client ni journalisée.
    using SourceResolver =
        std::function<bool(const QString &cameraId, QString *sourceUrl, QString *error)>;

    explicit StreamSessionManager(MediaGatewayClient *gateway = nullptr,
                                  QObject *parent = nullptr);
    ~StreamSessionManager() override;

    void setPublicBaseUrl(const QUrl &baseUrl);
    void setTtlSeconds(int seconds);
    void setClock(std::function<QDateTime()> clock);

    // Démarre le nettoyage périodique des sessions expirées.
    void start();
    // Arrête le nettoyage et retire tous les flux actifs de la passerelle.
    void stop();

    // Crée une session : contrôle de la limite, résolution de la source,
    // ajout du flux dans go2rtc, puis stockage en mémoire.
    CreateResult create(const QString &cameraId,
                        const ApiAuth::Identity &identity,
                        const SourceResolver &resolver);

    // Ferme une session du jeton créateur. Retourne false si la session est
    // inconnue, expirée ou appartient à un autre jeton.
    bool close(const QString &cameraId,
               const QString &sessionId,
               const QString &tokenId);

signals:
    // Émis une seule fois, kEndingNoticeSeconds avant l'expiration d'une
    // session active. Aucune URL source ni playUrl dans les données.
    void sessionEnding(const QString &cameraId,
                       const QString &sessionId,
                       const QDateTime &expiresAt);

private:
    struct Session {
        QString cameraId;
        QString tokenId;
        QString playUrl;
        QDateTime createdAt;
        QDateTime expiresAt;
    };

    QString generateSessionId() const;
    QString buildPlayUrl(const QString &sessionId) const;
    static QJsonObject sessionToJson(const QString &sessionId, const Session &session);
    void purgeExpired();
    void deleteStreamBestEffort(const QString &streamName);
    QDateTime now() const;

    MediaGatewayClient *m_gateway = nullptr;
    QUrl m_publicBaseUrl = QUrl(QStringLiteral("https://exo.hal9000.local"));
    int m_ttlSeconds = kDefaultTtlSeconds;
    std::function<QDateTime()> m_clock;
    QTimer *m_purgeTimer = nullptr;
    QHash<QString, Session> m_sessions;
    QSet<QString> m_endingAnnounced;
};
