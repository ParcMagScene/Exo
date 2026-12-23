#pragma once

#include "ApiAuth.h"
#include "EventBus.h"
#include "RateLimiter.h"

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

#include <QHttpServerResponse>

struct ApiRequestContext;
class HttpRouter;
class QHttpServer;
class QWebSocket;
class TokenStore;
class VoiceSessionManager;
class VoiceWsHandler;
class WsTicketStore;

// WebSocket d'état de l'API v1 (T-14, contrat api-v1-websocket.md).
//
// - POST /api/v1/ws-tickets (rôle lecture) : ticket d'état à usage unique,
//   durée 30 s, limite 20 tickets/minute/appareil (429 rate_limited).
// - wss://.../api/v1/ws?ticket=... : connexion d'état.
// - wss://.../api/v1/voice/ws?ticket=... : connexion voix (T-32/T-33).
// - 20 sessions d'état simultanées au maximum (429 session_limit_reached).
// - hello -> snapshot (seq, ts, topics, data), puis événements filtrés.
// - hello avec since : rejeu ordonné des événements manquants (sans
//   doublon) si le tampon de 5 min les contient encore. Sinon, snapshot
//   complet puis événement resync.required (topic "tous", reason
//   "gap_too_old") ; le client remplace son état et ne redemande pas de
//   snapshot.
// - ping serveur toutes les 15 s, pong attendu sous 30 s (sinon 4408).
// - Client lent : plus de 1000 événements en attente -> fermeture 4429.
// - Codes de fermeture : 4401, 4403, 4408, 4429.
// - Le jeton est vérifié à la connexion, à chaque message, à chaque
//   événement et au battement de cœur ; un changement de rôle, une
//   désactivation ou une révocation ferme les sessions avec 4401.
class WsHub : public QObject
{
    Q_OBJECT

public:
    static constexpr int kStateTicketTtlSeconds = 30;
    static constexpr int kVoiceTicketTtlSeconds = 60;
    static constexpr int kDefaultMaxStateSessions = 20;
    static constexpr int kDefaultTicketsPerMinute = 20;
    static constexpr int kDefaultHeartbeatIntervalMs = 15000;
    static constexpr int kDefaultPongTimeoutMs = 30000;
    static constexpr int kDefaultMaxPendingEvents = 1000;
    static constexpr qint64 kDefaultMaxOutboundBytes = 1024 * 1024;
    static constexpr int kMaxIncomingMessageBytes = 16 * 1024;
    // Le WebSocket voix accepte jusqu'à 256 Ko pour que VoiceWsHandler
    // refuse proprement les trames de plus de 64 Ko.
    static constexpr int kVoiceMaxIncomingMessageBytes = 256 * 1024;
    static constexpr int kMaxInvalidMessages = 100;

    static constexpr int kCloseUnauthorized = 4401;
    static constexpr int kCloseForbidden = 4403;
    static constexpr int kCloseHeartbeatTimeout = 4408;
    static constexpr int kCloseTooMany = 4429;

    // Fournit les données de snapshot pour les sujets demandés, avec le
    // mode déclaré par la session (facultatif).
    using SnapshotProvider =
        std::function<QJsonObject(const QStringList &topics,
                                  const ApiAuth::Identity &identity,
                                  const QString &mode)>;
    // Résout l'écran d'un appareil pour pousser ui.layout (T-37).
    using LayoutResolver =
        std::function<QJsonObject(const ApiAuth::Identity &identity,
                                  const QString &mode)>;

    explicit WsHub(EventBus *eventBus = nullptr,
                   TokenStore *tokenStore = nullptr,
                   WsTicketStore *ticketStore = nullptr,
                   QObject *parent = nullptr);
    ~WsHub() override;

    void setEventBus(EventBus *eventBus);
    EventBus *eventBus() const;
    void setTokenStore(TokenStore *tokenStore);
    TokenStore *tokenStore() const;
    void setTicketStore(WsTicketStore *ticketStore);
    WsTicketStore *ticketStore() const;
    void setVoiceSessionManager(VoiceSessionManager *manager);
    void setVoiceWsHandler(VoiceWsHandler *handler);

    void setSnapshotProvider(SnapshotProvider provider);
    SnapshotProvider snapshotProvider() const;
    void setLayoutResolver(LayoutResolver resolver);
    LayoutResolver layoutResolver() const;

    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;

    void setHeartbeatIntervalMs(int ms);
    int heartbeatIntervalMs() const;
    void setPongTimeoutMs(int ms);
    int pongTimeoutMs() const;
    void setMaxStateSessions(int max);
    int maxStateSessions() const;
    void setTicketRateLimit(int maxPerMinute);
    int ticketRateLimit() const;
    void setMaxPendingEvents(int max);
    int maxPendingEvents() const;
    void setMaxOutboundBytes(qint64 maxBytes);
    qint64 maxOutboundBytes() const;

    // Enregistre POST /api/v1/ws-tickets dans le routeur HTTP.
    void registerRoutes(HttpRouter &router);
    // Accepte les mises à niveau WebSocket et suit les nouvelles connexions.
    void attach(QHttpServer &server);

    int activeSessionCount() const;
    // Ferme les sessions d'état d'un jeton (changement de rôle, révocation...).
    void closeSessionsForToken(const QString &tokenId, int closeCode = kCloseUnauthorized);
    void closeAll();

private:
    struct Session;

    void handleNewConnection(QWebSocket *socket);
    void handleStateSocket(QWebSocket *socket);
    void handleVoiceSocket(QWebSocket *socket);
    void handleClientMessage(QWebSocket *socket, const QString &message);
    void handleHello(Session &session, const QJsonObject &message);
    void handleSubscribe(Session &session, const QJsonObject &message);
    void handleUnsubscribe(Session &session, const QJsonObject &message);
    void invalidMessage(Session &session, const QString &message);
    void onEventPublished(const EventBus::Event &event);
    void pushResolvedLayouts();
    void heartbeat(Session &session);
    bool validateToken(Session &session, bool closeIfInvalid = true);
    void sendSnapshot(Session &session);
    void sendResyncRequired(Session &session, quint64 seq);
    QJsonObject buildSnapshotData(const QStringList &topics,
                                  const ApiAuth::Identity &identity,
                                  const QString &mode) const;
    void sendText(Session &session, const QString &text);
    void sendJson(Session &session, const QJsonObject &json);
    void sendError(Session &session, const QString &code, const QString &message);
    void enqueueEvent(Session &session, const QString &text);
    void scheduleFlush(QWebSocket *socket);
    void flushOutbox(QWebSocket *socket);
    void closeSession(QWebSocket *socket, int code, const QString &reason);
    void cleanupSession(QWebSocket *socket);
    Session *sessionFor(QWebSocket *socket) const;
    QHttpServerResponse createTicket(const ApiRequestContext &context);

    QHash<QWebSocket *, Session *> m_sessions;
    EventBus *m_eventBus = nullptr;
    TokenStore *m_tokenStore = nullptr;
    WsTicketStore *m_ticketStore = nullptr;
    VoiceSessionManager *m_voiceSessionManager = nullptr;
    VoiceWsHandler *m_voiceWsHandler = nullptr;
    QHttpServer *m_server = nullptr;
    SnapshotProvider m_snapshotProvider;
    LayoutResolver m_layoutResolver;
    RateLimiter m_ticketLimiter;
    std::function<QDateTime()> m_clock;
    int m_heartbeatIntervalMs = kDefaultHeartbeatIntervalMs;
    int m_pongTimeoutMs = kDefaultPongTimeoutMs;
    int m_maxStateSessions = kDefaultMaxStateSessions;
    int m_maxPendingEvents = kDefaultMaxPendingEvents;
    qint64 m_maxOutboundBytes = kDefaultMaxOutboundBytes;
};
