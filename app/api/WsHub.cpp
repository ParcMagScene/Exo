#include "WsHub.h"

#include "ApiErrors.h"
#include "HttpRouter.h"
#include "TokenStore.h"
#include "TopicFilter.h"
#include "VoiceSessionManager.h"
#include "VoiceWsHandler.h"
#include "WsTicketStore.h"

#include <QAbstractHttpServer>
#include <QHttpServer>
#include <QHttpServerRequest>
#include <QHttpServerResponse>
#include <QHttpServerWebSocketUpgradeResponse>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QSet>
#include <QTimer>
#include <QUrlQuery>
#include <QWebSocket>

#include <cmath>
#include <utility>

Q_LOGGING_CATEGORY(lcWsHub, "exo.api.ws")

namespace {

constexpr int kMaxModeLength = 32;

const QString &closeReason(int code)
{
    static const QString unauthorized =
        QStringLiteral("Jeton ou ticket invalide, expiré, révoqué ou changé de rôle");
    static const QString forbidden =
        QStringLiteral("Rôle insuffisant ou session d'un autre appareil");
    static const QString heartbeat = QStringLiteral("Battement de cœur dépassé");
    static const QString tooMany = QStringLiteral("Trop de sessions ou de messages");
    static const QString shutdown = QStringLiteral("Arrêt du service");

    switch (code) {
    case 4401:
        return unauthorized;
    case 4403:
        return forbidden;
    case 4408:
        return heartbeat;
    case 4429:
        return tooMany;
    default:
        return shutdown;
    }
}

QWebSocketProtocol::CloseCode closeCodeFor(int code)
{
    return static_cast<QWebSocketProtocol::CloseCode>(code);
}

// Lit le champ facultatif "since" (entier >= 0). Absent ou null : pas de reprise.
bool parseSince(const QJsonObject &message,
                bool *hasSince,
                quint64 *since,
                QString *error)
{
    *hasSince = false;
    *since = 0;
    if (!message.contains(QStringLiteral("since")))
        return true;
    const QJsonValue value = message.value(QStringLiteral("since"));
    if (value.isNull() || value.isUndefined())
        return true;
    if (!value.isDouble()) {
        if (error)
            *error = QStringLiteral("since invalide : entier positif ou nul attendu");
        return false;
    }
    const double raw = value.toDouble();
    if (!std::isfinite(raw) || raw < 0 || std::floor(raw) != raw
        || raw > 9007199254740991.0) {
        if (error)
            *error = QStringLiteral("since invalide : entier positif ou nul attendu");
        return false;
    }
    *hasSince = true;
    *since = static_cast<quint64>(raw);
    return true;
}

QString eventToCompactJson(const EventBus::Event &event)
{
    return QString::fromUtf8(
        QJsonDocument(event.toJson()).toJson(QJsonDocument::Compact));
}

QString layoutKey(const QJsonObject &layout)
{
    if (layout.isEmpty())
        return QString();
    return layout.value(QStringLiteral("layoutId")).toString() + QLatin1Char(':')
        + QString::number(layout.value(QStringLiteral("revision")).toInt());
}

// Nettoie un mode texte. Retourne false si la valeur n'est pas une chaîne
// ou dépasse la longueur maximale. Une chaîne vide reste valide ici.
bool normalizeMode(const QJsonValue &value, QString *mode)
{
    if (!value.isString())
        return false;
    const QString text = value.toString().trimmed();
    if (text.size() > kMaxModeLength)
        return false;
    *mode = text;
    return true;
}

// Lit le mode d'un événement mode.changed valide.
bool parseModeChange(const EventBus::Event &event, QString *mode)
{
    if (event.type != QLatin1String("mode.changed"))
        return false;
    return normalizeMode(event.data.value(QStringLiteral("mode")), mode)
        && !mode->isEmpty();
}

// Clé de livraison ciblée d'un écran : jeton et mode de la session.
QString layoutTargetKey(const QString &tokenId, const QString &mode)
{
    return tokenId + QLatin1Char('\n') + mode;
}

} // namespace

struct WsHub::Session {
    QWebSocket *socket = nullptr;
    ApiAuth::Identity identity;
    QStringList topics;
    bool helloDone = false;
    QTimer *heartbeatTimer = nullptr;
    QDateTime lastPong;
    QStringList outbox;
    bool flushScheduled = false;
    int invalidMessages = 0;
    bool closing = false;
    // Mode déclaré dans hello (vide si absent).
    QString mode;
    // Dernier écran reçu par la session (layoutId:revision).
    QString lastLayoutKey;
};

WsHub::WsHub(EventBus *eventBus,
             TokenStore *tokenStore,
             WsTicketStore *ticketStore,
             QObject *parent)
    : QObject(parent)
    , m_ticketStore(ticketStore)
{
    m_ticketLimiter.setLimit(kDefaultTicketsPerMinute, 60000);
    setEventBus(eventBus);
    setTokenStore(tokenStore);
}

WsHub::~WsHub()
{
    closeAll();
}

void WsHub::setEventBus(EventBus *eventBus)
{
    if (m_eventBus == eventBus)
        return;
    if (m_eventBus)
        disconnect(m_eventBus, nullptr, this, nullptr);
    m_eventBus = eventBus;
    if (m_eventBus) {
        connect(m_eventBus, &EventBus::eventPublished, this, &WsHub::onEventPublished);
    }
}

EventBus *WsHub::eventBus() const
{
    return m_eventBus;
}

void WsHub::setTokenStore(TokenStore *tokenStore)
{
    m_tokenStore = tokenStore;
}

TokenStore *WsHub::tokenStore() const
{
    return m_tokenStore;
}

void WsHub::setTicketStore(WsTicketStore *ticketStore)
{
    m_ticketStore = ticketStore;
    if (m_ticketStore && m_clock)
        m_ticketStore->setClock(m_clock);
}

WsTicketStore *WsHub::ticketStore() const
{
    return m_ticketStore;
}

void WsHub::setVoiceSessionManager(VoiceSessionManager *manager)
{
    m_voiceSessionManager = manager;
}

void WsHub::setVoiceWsHandler(VoiceWsHandler *handler)
{
    m_voiceWsHandler = handler;
}

void WsHub::setSnapshotProvider(SnapshotProvider provider)
{
    m_snapshotProvider = std::move(provider);
}

WsHub::SnapshotProvider WsHub::snapshotProvider() const
{
    return m_snapshotProvider;
}

void WsHub::setLayoutResolver(LayoutResolver resolver)
{
    m_layoutResolver = std::move(resolver);
}

WsHub::LayoutResolver WsHub::layoutResolver() const
{
    return m_layoutResolver;
}

void WsHub::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
    if (m_ticketStore)
        m_ticketStore->setClock(m_clock);
}

QDateTime WsHub::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

void WsHub::setHeartbeatIntervalMs(int ms)
{
    if (ms < 10)
        return;
    m_heartbeatIntervalMs = ms;
    for (Session *session : m_sessions) {
        if (session && session->heartbeatTimer)
            session->heartbeatTimer->setInterval(ms);
    }
}

int WsHub::heartbeatIntervalMs() const
{
    return m_heartbeatIntervalMs;
}

void WsHub::setPongTimeoutMs(int ms)
{
    if (ms < 10)
        return;
    m_pongTimeoutMs = ms;
}

int WsHub::pongTimeoutMs() const
{
    return m_pongTimeoutMs;
}

void WsHub::setMaxStateSessions(int max)
{
    if (max < 1)
        return;
    m_maxStateSessions = max;
}

int WsHub::maxStateSessions() const
{
    return m_maxStateSessions;
}

void WsHub::setTicketRateLimit(int maxPerMinute)
{
    if (maxPerMinute < 1)
        return;
    m_ticketLimiter.setLimit(maxPerMinute, 60000);
}

int WsHub::ticketRateLimit() const
{
    return m_ticketLimiter.maxEvents();
}

void WsHub::setMaxPendingEvents(int max)
{
    if (max < 1)
        return;
    m_maxPendingEvents = max;
}

int WsHub::maxPendingEvents() const
{
    return m_maxPendingEvents;
}

void WsHub::setMaxOutboundBytes(qint64 maxBytes)
{
    if (maxBytes < 1)
        return;
    m_maxOutboundBytes = maxBytes;
}

qint64 WsHub::maxOutboundBytes() const
{
    return m_maxOutboundBytes;
}

void WsHub::registerRoutes(HttpRouter &router)
{
    router.route(
        QStringLiteral("/api/v1/ws-tickets"), QHttpServerRequest::Method::Post,
        QStringLiteral("lecture"),
        [this](const ApiRequestContext &context) { return createTicket(context); });
}

void WsHub::attach(QHttpServer &server)
{
    m_server = &server;
    server.addWebSocketUpgradeVerifier(
        this, [](const QHttpServerRequest &request) -> QHttpServerWebSocketUpgradeResponse {
            const QString path = request.url().path();
            if (path == QLatin1String("/api/v1/ws")
                || path == QLatin1String("/api/v1/voice/ws")) {
                return QHttpServerWebSocketUpgradeResponse::accept();
            }
            return QHttpServerWebSocketUpgradeResponse::passToNext();
        });
    connect(&server, &QAbstractHttpServer::newWebSocketConnection, this, [this, &server]() {
        while (server.hasPendingWebSocketConnections()) {
            std::unique_ptr<QWebSocket> pending = server.nextPendingWebSocketConnection();
            if (!pending)
                break;
            handleNewConnection(pending.release());
        }
    });
}

int WsHub::activeSessionCount() const
{
    int count = 0;
    for (Session *session : m_sessions) {
        if (session && !session->closing)
            ++count;
    }
    return count;
}

QHttpServerResponse WsHub::createTicket(const ApiRequestContext &context)
{
    // La limite de sessions est vérifiée avant la limite de débit des tickets
    // (cas WS-15).
    if (activeSessionCount() >= m_maxStateSessions) {
        return ApiErrors::response(
            429, QStringLiteral("session_limit_reached"),
            QStringLiteral("Limite de %1 sessions WebSocket atteinte").arg(m_maxStateSessions),
            context.requestId, QJsonObject(), 30);
    }

    const RateLimiter::Decision decision =
        m_ticketLimiter.consume(context.identity.tokenId, now());
    if (!decision.allowed) {
        return ApiErrors::rateLimited(
            context.requestId, decision.retryAfterSeconds,
            QStringLiteral("Limite de %1 tickets WebSocket par minute atteinte")
                .arg(m_ticketLimiter.maxEvents()));
    }

    if (!m_ticketStore) {
        return ApiErrors::response(500, QStringLiteral("internal_error"),
                                   QStringLiteral("Magasin de tickets indisponible"),
                                   context.requestId);
    }

    const WsTicketStore::IssueResult issued =
        m_ticketStore->issue(context.identity, kStateTicketTtlSeconds);
    if (!issued.ok) {
        return ApiErrors::response(500, QStringLiteral("internal_error"),
                                   QStringLiteral("Génération du ticket WebSocket impossible"),
                                   context.requestId);
    }

    QJsonObject body;
    body.insert(QStringLiteral("ticket"), issued.ticket);
    body.insert(QStringLiteral("expiresIn"), issued.expiresIn);
    return QHttpServerResponse(body, QHttpServerResponse::StatusCode::Created);
}

void WsHub::handleNewConnection(QWebSocket *socket)
{
    if (!socket)
        return;
    socket->setParent(this);

    const QString path = socket->requestUrl().path();
    if (path == QLatin1String("/api/v1/voice/ws")) {
        socket->setMaxAllowedIncomingMessageSize(kVoiceMaxIncomingMessageBytes);
        socket->setMaxAllowedIncomingFrameSize(kVoiceMaxIncomingMessageBytes);
        handleVoiceSocket(socket);
        return;
    }
    socket->setMaxAllowedIncomingMessageSize(kMaxIncomingMessageBytes);
    socket->setMaxAllowedIncomingFrameSize(kMaxIncomingMessageBytes);
    if (path != QLatin1String("/api/v1/ws")) {
        const int code = kCloseUnauthorized;
        connect(socket, &QWebSocket::disconnected, socket, &QObject::deleteLater);
        if (socket->state() == QAbstractSocket::ConnectedState)
            socket->close(closeCodeFor(code), closeReason(code));
        else
            socket->deleteLater();
        return;
    }
    handleStateSocket(socket);
}

void WsHub::handleStateSocket(QWebSocket *socket)
{
    const QUrlQuery query(socket->requestUrl());
    const QString ticket = query.queryItemValue(QStringLiteral("ticket"), QUrl::FullyDecoded);

    WsTicketStore::Ticket info;
    const bool consumed = m_ticketStore && m_ticketStore->consume(ticket, &info);
    if (!consumed || info.kind != WsTicketStore::Kind::State) {
        const int code = kCloseUnauthorized;
        connect(socket, &QWebSocket::disconnected, socket, &QObject::deleteLater);
        if (socket->state() == QAbstractSocket::ConnectedState)
            socket->close(closeCodeFor(code), closeReason(code));
        else
            socket->deleteLater();
        return;
    }

    // Un ticket valide a été consommé : la limite de sessions s'applique
    // avant d'ouvrir la session.
    if (activeSessionCount() >= m_maxStateSessions) {
        const int code = kCloseTooMany;
        connect(socket, &QWebSocket::disconnected, socket, &QObject::deleteLater);
        if (socket->state() == QAbstractSocket::ConnectedState)
            socket->close(closeCodeFor(code), closeReason(code));
        else
            socket->deleteLater();
        return;
    }

    const TokenStore::DeviceToken *token =
        m_tokenStore ? m_tokenStore->findById(info.tokenId) : nullptr;
    const QDateTime current = now();
    if (!token || !token->enabled || token->isExpired(current) || token->role != info.role) {
        const int code = kCloseUnauthorized;
        connect(socket, &QWebSocket::disconnected, socket, &QObject::deleteLater);
        if (socket->state() == QAbstractSocket::ConnectedState)
            socket->close(closeCodeFor(code), closeReason(code));
        else
            socket->deleteLater();
        return;
    }

    auto *session = new Session;
    session->socket = socket;
    session->identity.tokenId = info.tokenId;
    session->identity.deviceName = info.deviceName;
    session->identity.deviceId = info.deviceId;
    session->identity.deviceType = info.deviceType;
    session->identity.role = info.role;
    session->lastPong = current;
    m_sessions.insert(socket, session);

    connect(socket, &QWebSocket::textMessageReceived, this,
            [this, socket](const QString &message) { handleClientMessage(socket, message); });
    connect(socket, &QWebSocket::binaryMessageReceived, this,
            [this, socket](const QByteArray &) {
                if (Session *active = sessionFor(socket))
                    invalidMessage(*active, QStringLiteral("Message binaire non accepté"));
            });
    connect(socket, &QWebSocket::disconnected, this,
            [this, socket]() { cleanupSession(socket); });
}

void WsHub::handleVoiceSocket(QWebSocket *socket)
{
    const QUrlQuery query(socket->requestUrl());
    const QString ticket = query.queryItemValue(QStringLiteral("ticket"), QUrl::FullyDecoded);

    const auto reject = [socket](int code) {
        connect(socket, &QWebSocket::disconnected, socket, &QObject::deleteLater);
        if (socket->state() == QAbstractSocket::ConnectedState)
            socket->close(closeCodeFor(code), closeReason(code));
        else
            socket->deleteLater();
    };

    WsTicketStore::Ticket info;
    const bool consumed = m_ticketStore && m_ticketStore->consume(ticket, &info);
    if (!consumed) {
        reject(kCloseUnauthorized);
        return;
    }
    if (info.kind != WsTicketStore::Kind::Voice) {
        // Ticket d'état présenté sur le WebSocket voix : rôle/type refusé.
        reject(kCloseForbidden);
        return;
    }

    const TokenStore::DeviceToken *token =
        m_tokenStore ? m_tokenStore->findById(info.tokenId) : nullptr;
    if (!token || !token->enabled || token->isExpired(now())
        || token->role != info.role) {
        reject(kCloseUnauthorized);
        return;
    }

    if (!m_voiceSessionManager || !m_voiceWsHandler) {
        reject(kCloseForbidden);
        return;
    }
    const QString owner = m_voiceSessionManager->sessionOwner(info.voiceSessionId);
    if (owner.isEmpty()) {
        // Session voix absente ou expirée.
        reject(kCloseUnauthorized);
        return;
    }
    if (owner != info.tokenId) {
        reject(kCloseForbidden);
        return;
    }

    ApiAuth::Identity identity;
    identity.tokenId = info.tokenId;
    identity.deviceName = info.deviceName;
    identity.deviceId = info.deviceId;
    identity.deviceType = info.deviceType;
    identity.role = info.role;
    m_voiceWsHandler->handleSocket(socket, identity, info.voiceSessionId);
}

WsHub::Session *WsHub::sessionFor(QWebSocket *socket) const
{
    const auto it = m_sessions.constFind(socket);
    return it == m_sessions.constEnd() ? nullptr : it.value();
}

void WsHub::cleanupSession(QWebSocket *socket)
{
    Session *session = m_sessions.take(socket);
    if (!session)
        return;
    session->closing = true;
    if (session->heartbeatTimer) {
        session->heartbeatTimer->stop();
        session->heartbeatTimer->deleteLater();
        session->heartbeatTimer = nullptr;
    }
    delete session;
    disconnect(socket, nullptr, this, nullptr);
    if (socket->state() != QAbstractSocket::UnconnectedState)
        socket->abort();
    socket->deleteLater();
}

void WsHub::closeSession(QWebSocket *socket, int code, const QString &reason)
{
    Session *session = sessionFor(socket);
    if (!session || session->closing)
        return;
    session->closing = true;
    if (session->heartbeatTimer)
        session->heartbeatTimer->stop();
    if (socket->state() == QAbstractSocket::ConnectedState)
        socket->close(closeCodeFor(code), reason);
    else
        cleanupSession(socket);
}

void WsHub::closeSessionsForToken(const QString &tokenId, int closeCode)
{
    if (tokenId.isEmpty())
        return;
    if (m_voiceWsHandler)
        m_voiceWsHandler->closeSessionsForToken(tokenId, closeCode);
    const QList<QWebSocket *> sockets = m_sessions.keys();
    for (QWebSocket *socket : sockets) {
        Session *session = sessionFor(socket);
        if (!session || session->closing)
            continue;
        if (session->identity.tokenId == tokenId)
            closeSession(socket, closeCode, closeReason(closeCode));
    }
}

void WsHub::closeAll()
{
    if (m_voiceWsHandler)
        m_voiceWsHandler->closeAll();
    const QList<QWebSocket *> sockets = m_sessions.keys();
    for (QWebSocket *socket : sockets) {
        Session *session = sessionFor(socket);
        if (session && session->socket) {
            session->closing = true;
            if (session->heartbeatTimer)
                session->heartbeatTimer->stop();
            if (socket->state() == QAbstractSocket::ConnectedState)
                socket->close(closeCodeFor(1001), closeReason(1001));
        }
    }
    for (QWebSocket *socket : sockets)
        cleanupSession(socket);
}

bool WsHub::validateToken(Session &session, bool closeIfInvalid)
{
    const TokenStore::DeviceToken *token =
        m_tokenStore ? m_tokenStore->findById(session.identity.tokenId) : nullptr;
    const bool valid = token && token->enabled && !token->isExpired(now())
        && token->role == session.identity.role;
    if (!valid && closeIfInvalid)
        closeSession(session.socket, kCloseUnauthorized, closeReason(kCloseUnauthorized));
    return valid;
}

void WsHub::handleClientMessage(QWebSocket *socket, const QString &message)
{
    Session *session = sessionFor(socket);
    if (!session || session->closing)
        return;

    if (!validateToken(*session, true))
        return;

    if (message.toUtf8().size() > kMaxIncomingMessageBytes) {
        invalidMessage(*session, QStringLiteral("Message trop grand (16 Ko maximum)"));
        return;
    }

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(message.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        invalidMessage(*session, QStringLiteral("Objet JSON invalide"));
        return;
    }
    const QJsonObject object = document.object();
    const QString type = object.value(QStringLiteral("type")).toString();

    if (type == QLatin1String("hello")) {
        handleHello(*session, object);
        return;
    }
    if (!session->helloDone) {
        sendError(*session, QStringLiteral("validation_failed"),
                  QStringLiteral("Message hello requis avant tout autre message"));
        return;
    }
    if (type == QLatin1String("subscribe")) {
        handleSubscribe(*session, object);
    } else if (type == QLatin1String("unsubscribe")) {
        handleUnsubscribe(*session, object);
    } else if (type == QLatin1String("ping")) {
        QJsonObject pong;
        pong.insert(QStringLiteral("type"), QStringLiteral("pong"));
        if (object.contains(QStringLiteral("id")))
            pong.insert(QStringLiteral("id"), object.value(QStringLiteral("id")));
        sendJson(*session, pong);
    } else if (type == QLatin1String("pong")) {
        session->lastPong = now();
    } else {
        invalidMessage(*session, QStringLiteral("Type de message inconnu"));
    }
}

void WsHub::handleHello(Session &session, const QJsonObject &message)
{
    QStringList topics;
    QString error;
    if (!TopicFilter::parseTopics(message.value(QStringLiteral("topics")), &topics, &error,
                                  true)) {
        invalidMessage(session, error);
        return;
    }

    bool hasSince = false;
    quint64 since = 0;
    if (!parseSince(message, &hasSince, &since, &error)) {
        invalidMessage(session, error);
        return;
    }

    QString mode;
    const QJsonValue modeValue = message.value(QStringLiteral("mode"));
    if (!modeValue.isUndefined() && !modeValue.isNull()
        && !normalizeMode(modeValue, &mode)) {
        invalidMessage(session,
                       QStringLiteral("mode invalide : chaîne de 32 caractères maximum"));
        return;
    }

    session.topics = topics;
    session.mode = mode;
    session.lastLayoutKey.clear();
    session.outbox.clear();
    session.helloDone = true;
    session.lastPong = now();

    if (!session.heartbeatTimer) {
        session.heartbeatTimer = new QTimer(this);
        session.heartbeatTimer->setInterval(m_heartbeatIntervalMs);
        QWebSocket *socket = session.socket;
        connect(session.heartbeatTimer, &QTimer::timeout, this, [this, socket]() {
            if (Session *active = sessionFor(socket))
                heartbeat(*active);
        });
        session.heartbeatTimer->start();
    }

    // Sans since : snapshot complet seulement (comportement T-14).
    if (!hasSince) {
        sendSnapshot(session);
        return;
    }

    // Avec since : reprise si le tampon contient encore tous les événements
    // manquants. Sinon, snapshot complet puis resync.required.
    if (!m_eventBus) {
        sendSnapshot(session);
        sendResyncRequired(session, 0);
        return;
    }

    const EventBus::ReplayResult replay = m_eventBus->replaySince(since);
    if (replay.complete) {
        for (const EventBus::Event &event : replay.events) {
            QString replayedMode;
            if (parseModeChange(event, &replayedMode))
                session.mode = replayedMode;
            if (!event.targetKey.isEmpty()
                && event.targetKey
                    != layoutTargetKey(session.identity.tokenId, session.mode))
                continue;
            if (!TopicFilter::matches(session.topics, event))
                continue;
            if (event.topic == QLatin1String("ui.layout")
                && event.type == QLatin1String("ui.layout")) {
                session.lastLayoutKey =
                    layoutKey(event.data.value(QStringLiteral("layout")).toObject());
            }
            enqueueEvent(session, eventToCompactJson(event));
        }
        return;
    }

    sendSnapshot(session);
    sendResyncRequired(session, m_eventBus->lastSeq());
}

void WsHub::handleSubscribe(Session &session, const QJsonObject &message)
{
    QStringList topics;
    QString error;
    if (!TopicFilter::parseTopics(message.value(QStringLiteral("topics")), &topics, &error,
                                  false)) {
        invalidMessage(session, error);
        return;
    }
    for (const QString &topic : topics) {
        if (!session.topics.contains(topic))
            session.topics.append(topic);
    }
    if (session.topics.size() > TopicFilter::kMaxTopics) {
        session.topics = session.topics.mid(0, TopicFilter::kMaxTopics);
        sendError(session, QStringLiteral("validation_failed"),
                  QStringLiteral("Trop de sujets (maximum %1)").arg(TopicFilter::kMaxTopics));
    }
}

void WsHub::handleUnsubscribe(Session &session, const QJsonObject &message)
{
    QStringList topics;
    QString error;
    if (!TopicFilter::parseTopics(message.value(QStringLiteral("topics")), &topics, &error,
                                  false)) {
        invalidMessage(session, error);
        return;
    }
    for (const QString &topic : topics)
        session.topics.removeAll(topic);
}

void WsHub::invalidMessage(Session &session, const QString &message)
{
    ++session.invalidMessages;
    if (session.invalidMessages > kMaxInvalidMessages) {
        closeSession(session.socket, kCloseTooMany, closeReason(kCloseTooMany));
        return;
    }
    sendError(session, QStringLiteral("validation_failed"), message);
}

void WsHub::onEventPublished(const EventBus::Event &event)
{
    if (m_sessions.isEmpty())
        return;
    if (!event.isValid())
        return;

    const QString text = eventToCompactJson(event);
    const bool layoutUpdated = event.topic == QLatin1String("ui.layout")
        && event.type == QLatin1String("ui.layouts.updated");
    QString changedMode;
    const bool modeChanged = parseModeChange(event, &changedMode);

    const QList<QWebSocket *> sockets = m_sessions.keys();
    for (QWebSocket *socket : sockets) {
        Session *session = sessionFor(socket);
        if (!session || session->closing || !session->helloDone)
            continue;
        if (!event.targetKey.isEmpty()
            && event.targetKey
                != layoutTargetKey(session->identity.tokenId, session->mode))
            continue;
        if (!validateToken(*session, true))
            continue;
        if (modeChanged)
            session->mode = changedMode;
        if (!TopicFilter::matches(session->topics, event))
            continue;
        if (event.topic == QLatin1String("ui.layout")
            && event.type == QLatin1String("ui.layout")) {
            session->lastLayoutKey =
                layoutKey(event.data.value(QStringLiteral("layout")).toObject());
        }
        enqueueEvent(*session, text);
    }

    if (layoutUpdated || modeChanged)
        pushResolvedLayouts();
}

void WsHub::pushResolvedLayouts()
{
    if (!m_eventBus || !m_layoutResolver)
        return;
    QHash<QString, QJsonObject> resolved;
    QSet<QString> changed;
    for (QWebSocket *socket : m_sessions.keys()) {
        Session *session = sessionFor(socket);
        if (!session || session->closing || !session->helloDone)
            continue;
        if (!session->topics.contains(QStringLiteral("ui.layout")))
            continue;
        const QString targetKey =
            layoutTargetKey(session->identity.tokenId, session->mode);
        if (!resolved.contains(targetKey)) {
            resolved.insert(targetKey,
                            m_layoutResolver(session->identity, session->mode));
        }
        const QJsonObject layout = resolved.value(targetKey);
        const QString key = layoutKey(layout);
        if (key.isEmpty())
            continue;
        if (session->lastLayoutKey != key)
            changed.insert(targetKey);
    }
    for (auto it = resolved.constBegin(); it != resolved.constEnd(); ++it) {
        if (!changed.contains(it.key()) || it.value().isEmpty())
            continue;
        QJsonObject data;
        data.insert(QStringLiteral("layout"), it.value());
        m_eventBus->publishTargeted(QStringLiteral("ui.layout"),
                                    QStringLiteral("ui.layout"), data, it.key());
    }
}

void WsHub::heartbeat(Session &session)
{
    if (session.closing || !session.socket)
        return;
    if (!validateToken(session, true))
        return;

    const QDateTime current = now();
    if (!session.lastPong.isValid())
        session.lastPong = current;
    if (session.lastPong.msecsTo(current) >= m_pongTimeoutMs) {
        closeSession(session.socket, kCloseHeartbeatTimeout, closeReason(kCloseHeartbeatTimeout));
        return;
    }

    QJsonObject ping;
    ping.insert(QStringLiteral("type"), QStringLiteral("ping"));
    ping.insert(QStringLiteral("ts"), current.toString(Qt::ISODate));
    sendJson(session, ping);
}

QJsonObject WsHub::buildSnapshotData(const QStringList &topics,
                                     const ApiAuth::Identity &identity,
                                     const QString &mode) const
{
    if (m_snapshotProvider)
        return m_snapshotProvider(topics, identity, mode);

    QJsonObject data;
    for (const QString &topic : topics) {
        if (topic == QLatin1String("house")) {
            data.insert(topic, QJsonObject{
                                   { QStringLiteral("devices"), QJsonArray() },
                                   { QStringLiteral("rooms"), QJsonArray() },
                                   { QStringLiteral("scenes"), QJsonArray() },
                               });
        } else if (topic == QLatin1String("status")) {
            data.insert(topic, QJsonObject{
                                   { QStringLiteral("ready"), false },
                                   { QStringLiteral("subsystems"), QJsonArray() },
                               });
        } else {
            data.insert(topic, QJsonObject());
        }
    }
    return data;
}

void WsHub::sendSnapshot(Session &session)
{
    QJsonObject snapshot;
    snapshot.insert(QStringLiteral("type"), QStringLiteral("snapshot"));
    snapshot.insert(QStringLiteral("seq"),
                    static_cast<qint64>(m_eventBus ? m_eventBus->lastSeq() : 0));
    snapshot.insert(QStringLiteral("ts"), now().toString(Qt::ISODate));
    QJsonArray topics;
    for (const QString &topic : session.topics)
        topics.append(topic);
    snapshot.insert(QStringLiteral("topics"), topics);
    const QJsonObject data =
        buildSnapshotData(session.topics, session.identity, session.mode);
    snapshot.insert(QStringLiteral("data"), data);
    if (session.topics.contains(QStringLiteral("ui.layout"))) {
        session.lastLayoutKey =
            layoutKey(data.value(QStringLiteral("ui.layout")).toObject());
    }
    sendJson(session, snapshot);
}

void WsHub::sendResyncRequired(Session &session, quint64 seq)
{
    QJsonObject event;
    event.insert(QStringLiteral("seq"), static_cast<qint64>(seq));
    event.insert(QStringLiteral("ts"), now().toString(Qt::ISODate));
    event.insert(QStringLiteral("topic"), QStringLiteral("tous"));
    event.insert(QStringLiteral("type"), QStringLiteral("resync.required"));
    QJsonObject data;
    data.insert(QStringLiteral("reason"), QStringLiteral("gap_too_old"));
    event.insert(QStringLiteral("data"), data);
    sendJson(session, event);
}

void WsHub::sendText(Session &session, const QString &text)
{
    if (!session.socket || session.closing)
        return;
    if (session.socket->state() != QAbstractSocket::ConnectedState)
        return;
    session.socket->sendTextMessage(text);
}

void WsHub::sendJson(Session &session, const QJsonObject &json)
{
    sendText(session, QString::fromUtf8(QJsonDocument(json).toJson(QJsonDocument::Compact)));
}

void WsHub::sendError(Session &session, const QString &code, const QString &message)
{
    QJsonObject data;
    data.insert(QStringLiteral("code"), code);
    data.insert(QStringLiteral("message"), message);
    QJsonObject error;
    error.insert(QStringLiteral("type"), QStringLiteral("error"));
    error.insert(QStringLiteral("data"), data);
    sendJson(session, error);
}

void WsHub::enqueueEvent(Session &session, const QString &text)
{
    if (session.closing)
        return;
    session.outbox.append(text);
    if (session.outbox.size() > m_maxPendingEvents) {
        session.outbox.clear();
        closeSession(session.socket, kCloseTooMany, closeReason(kCloseTooMany));
        return;
    }
    scheduleFlush(session.socket);
}

void WsHub::scheduleFlush(QWebSocket *socket)
{
    Session *session = sessionFor(socket);
    if (!session || session->flushScheduled)
        return;
    session->flushScheduled = true;
    QTimer::singleShot(0, this, [this, socket]() {
        Session *active = sessionFor(socket);
        if (!active)
            return;
        active->flushScheduled = false;
        flushOutbox(socket);
    });
}

void WsHub::flushOutbox(QWebSocket *socket)
{
    Session *session = sessionFor(socket);
    if (!session || session->closing || !session->socket)
        return;
    if (session->socket->state() != QAbstractSocket::ConnectedState)
        return;

    while (!session->outbox.isEmpty()) {
        if (session->socket->bytesToWrite() > m_maxOutboundBytes) {
            // Client lent : on garde le reste et on réessaie plus tard.
            // La file bornée (m_maxPendingEvents) déclenche 4429 si le
            // client ne consomme toujours pas.
            session->flushScheduled = true;
            QTimer::singleShot(25, this, [this, socket]() {
                Session *active = sessionFor(socket);
                if (!active)
                    return;
                active->flushScheduled = false;
                flushOutbox(socket);
            });
            return;
        }
        const QString text = session->outbox.takeFirst();
        session->socket->sendTextMessage(text);
    }
}
