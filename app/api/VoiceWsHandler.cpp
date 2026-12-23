#include "VoiceWsHandler.h"

#include "SpeechBridge.h"
#include "VoiceAudioStore.h"
#include "VoiceSessionManager.h"

#include <QAbstractSocket>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QTimer>
#include <QWebSocket>
#include <QWebSocketProtocol>

#include <utility>

namespace {

// Durée de vie de la session micro et du ticket voix (T-32).
QString closeReasonFor(int code)
{
    switch (code) {
    case 4401:
        return QStringLiteral("Jeton ou ticket invalide, expiré, révoqué ou changé de rôle");
    case 4403:
        return QStringLiteral("Rôle insuffisant ou session d'un autre appareil");
    case 4429:
        return QStringLiteral("Trop de sessions ou de messages");
    default:
        return QStringLiteral("Arrêt du service");
    }
}

QJsonObject errorData(const QString &code, const QString &message)
{
    QJsonObject data;
    data.insert(QStringLiteral("code"), code);
    data.insert(QStringLiteral("message"), message);
    return data;
}

} // namespace

VoiceWsHandler::VoiceWsHandler(QObject *parent)
    : QObject(parent)
{
}

VoiceWsHandler::~VoiceWsHandler()
{
    closeAll();
}

void VoiceWsHandler::setSessionManager(VoiceSessionManager *manager)
{
    m_sessions = manager;
}

VoiceSessionManager *VoiceWsHandler::sessionManager() const
{
    return m_sessions;
}

void VoiceWsHandler::setSpeechBridge(SpeechBridge *bridge)
{
    if (m_bridge == bridge)
        return;
    if (m_bridge)
        disconnect(m_bridge, nullptr, this, nullptr);
    m_bridge = bridge;
    if (!m_bridge)
        return;

    connect(m_bridge, &SpeechBridge::partial, this,
            [this](const QString &voiceSessionId, const QString &text) {
                if (text.isEmpty())
                    return;
                for (Connection *conn : connectionsForSession(voiceSessionId)) {
                    if (conn->closing || conn->state != QLatin1String("listening"))
                        continue;
                    QJsonObject data;
                    data.insert(QStringLiteral("text"), text);
                    sendEvent(conn->socket, QStringLiteral("voice.partial"), data);
                }
            });
    connect(m_bridge, &SpeechBridge::finalText, this,
            [this](const QString &voiceSessionId, const QString &text) {
                for (Connection *conn : connectionsForSession(voiceSessionId)) {
                    if (conn->closing || conn->state != QLatin1String("processing"))
                        continue;
                    handleFinalText(*conn, text);
                }
            });
    connect(m_bridge, &SpeechBridge::replyReceived, this,
            [this](const QString &voiceSessionId, const QString &text,
                   const QString &conversationId) {
                for (Connection *conn : connectionsForSession(voiceSessionId)) {
                    if (conn->closing || conn->state != QLatin1String("speaking"))
                        continue;
                    handleReply(*conn, text, conversationId);
                }
            });
    connect(m_bridge, &SpeechBridge::audioReady, this,
            [this](const QString &voiceSessionId, const QByteArray &audioBytes) {
                for (Connection *conn : connectionsForSession(voiceSessionId)) {
                    if (conn->closing || conn->state != QLatin1String("speaking"))
                        continue;
                    handleAudio(*conn, audioBytes);
                }
            });
    connect(m_bridge, &SpeechBridge::errorOccurred, this,
            [this](const QString &voiceSessionId, const QString &code,
                   const QString &message) {
                for (Connection *conn : connectionsForSession(voiceSessionId)) {
                    if (conn->closing)
                        continue;
                    handleBackendError(*conn, code, message);
                }
            });
}

SpeechBridge *VoiceWsHandler::speechBridge() const
{
    return m_bridge;
}

void VoiceWsHandler::setAudioStore(VoiceAudioStore *store)
{
    m_audioStore = store;
}

VoiceAudioStore *VoiceWsHandler::audioStore() const
{
    return m_audioStore;
}

void VoiceWsHandler::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime VoiceWsHandler::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

void VoiceWsHandler::setMaxUtteranceMs(int ms)
{
    if (ms < 1)
        return;
    m_maxUtteranceMs = ms;
    for (Connection *conn : m_connections) {
        if (conn && conn->maxTimer)
            conn->maxTimer->setInterval(ms);
    }
}

int VoiceWsHandler::maxUtteranceMs() const
{
    return m_maxUtteranceMs;
}

void VoiceWsHandler::handleSocket(QWebSocket *socket,
                                  const ApiAuth::Identity &identity,
                                  const QString &voiceSessionId)
{
    if (!socket)
        return;

    socket->setParent(this);

    auto *conn = new Connection;
    conn->socket = socket;
    conn->identity = identity;
    conn->voiceSessionId = voiceSessionId;
    conn->maxTimer = new QTimer(this);
    conn->maxTimer->setSingleShot(true);
    conn->maxTimer->setInterval(m_maxUtteranceMs);
    m_connections.insert(socket, conn);

    connect(conn->maxTimer, &QTimer::timeout, this,
            [this, socket]() { onMaxTimer(socket); });
    connect(socket, &QWebSocket::textMessageReceived, this,
            [this, socket](const QString &message) {
                handleTextMessage(socket, message);
            });
    connect(socket, &QWebSocket::binaryMessageReceived, this,
            [this, socket](const QByteArray &frame) {
                handleBinaryMessage(socket, frame);
            });
    connect(socket, &QWebSocket::disconnected, this,
            [this, socket]() { cleanupConnection(socket); });
}

void VoiceWsHandler::handleSessionStopped(const QString &voiceSessionId,
                                          const QString &tokenId,
                                          const QString &reason)
{
    Q_UNUSED(tokenId);
    Q_UNUSED(reason);
    for (Connection *conn : connectionsForSession(voiceSessionId)) {
        if (conn->closing)
            continue;
        const bool active = conn->state == QLatin1String("listening")
            || conn->state == QLatin1String("processing")
            || conn->state == QLatin1String("speaking");
        stopMaxTimer(conn);
        if (active && m_bridge)
            m_bridge->cancelListening(voiceSessionId);
        conn->frameCount = 0;
        if (active) {
            setState(*conn, QStringLiteral("idle"));
            QJsonObject data;
            data.insert(QStringLiteral("reason"), QStringLiteral("cancelled"));
            sendEvent(conn->socket, QStringLiteral("voice.ended"), data);
        } else {
            conn->state = QStringLiteral("idle");
        }
    }
}

void VoiceWsHandler::closeSessionsForToken(const QString &tokenId, int closeCode)
{
    if (tokenId.isEmpty())
        return;
    const QList<QWebSocket *> sockets = m_connections.keys();
    for (QWebSocket *socket : sockets) {
        Connection *conn = connectionFor(socket);
        if (!conn || conn->closing || conn->identity.tokenId != tokenId)
            continue;
        conn->closing = true;
        stopMaxTimer(conn);
        if ((conn->state == QLatin1String("listening")
             || conn->state == QLatin1String("processing"))
            && m_bridge) {
            m_bridge->cancelListening(conn->voiceSessionId);
        }
        conn->state = QStringLiteral("idle");
        if (socket->state() == QAbstractSocket::ConnectedState) {
            socket->close(static_cast<QWebSocketProtocol::CloseCode>(closeCode),
                          closeReasonFor(closeCode));
        } else {
            cleanupConnection(socket);
        }
    }
}

void VoiceWsHandler::closeAll()
{
    if (m_connections.isEmpty())
        return;
    const QList<QWebSocket *> sockets = m_connections.keys();
    for (QWebSocket *socket : sockets) {
        Connection *conn = connectionFor(socket);
        if (!conn)
            continue;
        conn->closing = true;
        stopMaxTimer(conn);
        if ((conn->state == QLatin1String("listening")
             || conn->state == QLatin1String("processing"))
            && m_bridge) {
            m_bridge->cancelListening(conn->voiceSessionId);
        }
        conn->state = QStringLiteral("idle");
        if (socket->state() == QAbstractSocket::ConnectedState)
            socket->close(static_cast<QWebSocketProtocol::CloseCode>(1001),
                          closeReasonFor(1001));
    }
    for (QWebSocket *socket : sockets)
        cleanupConnection(socket);
}

int VoiceWsHandler::activeConnectionCount() const
{
    int count = 0;
    for (Connection *conn : m_connections) {
        if (conn && !conn->closing)
            ++count;
    }
    return count;
}

VoiceWsHandler::Connection *VoiceWsHandler::connectionFor(QWebSocket *socket) const
{
    const auto it = m_connections.constFind(socket);
    return it == m_connections.constEnd() ? nullptr : it.value();
}

QList<VoiceWsHandler::Connection *> VoiceWsHandler::connectionsForSession(
    const QString &voiceSessionId) const
{
    QList<Connection *> result;
    for (Connection *conn : m_connections) {
        if (conn && conn->voiceSessionId == voiceSessionId)
            result.append(conn);
    }
    return result;
}

void VoiceWsHandler::handleTextMessage(QWebSocket *socket, const QString &message)
{
    Connection *conn = connectionFor(socket);
    if (!conn || conn->closing)
        return;

    QJsonParseError parseError;
    const QJsonDocument document =
        QJsonDocument::fromJson(message.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        sendEvent(socket, QStringLiteral("voice.error"),
                  errorData(QStringLiteral("validation_failed"),
                            QStringLiteral("Objet JSON invalide")));
        return;
    }

    const QJsonObject object = document.object();
    const QString type = object.value(QStringLiteral("type")).toString();
    if (type == QLatin1String("ping")) {
        QJsonObject data;
        if (object.contains(QStringLiteral("id")))
            data.insert(QStringLiteral("id"), object.value(QStringLiteral("id")));
        sendEvent(socket, QStringLiteral("pong"), data);
        return;
    }
    if (type == QLatin1String("voice.start")) {
        handleVoiceStart(*conn);
        return;
    }
    if (type == QLatin1String("voice.stop")) {
        handleVoiceStop(*conn);
        return;
    }
    if (type == QLatin1String("voice.cancel")) {
        handleVoiceCancel(*conn);
        return;
    }
    sendEvent(socket, QStringLiteral("voice.error"),
              errorData(QStringLiteral("validation_failed"),
                        QStringLiteral("Type de message inconnu")));
}

void VoiceWsHandler::handleBinaryMessage(QWebSocket *socket, const QByteArray &frame)
{
    Connection *conn = connectionFor(socket);
    if (!conn || conn->closing)
        return;

    if (frame.size() > kMaxBinaryFrameBytes) {
        sendEvent(socket, QStringLiteral("voice.error"),
                  errorData(QStringLiteral("validation_failed"),
                            QStringLiteral("Trame binaire trop grande (64 Ko maximum)")));
        return;
    }
    if (conn->state != QLatin1String("listening")) {
        sendEvent(socket, QStringLiteral("voice.error"),
                  errorData(QStringLiteral("validation_failed"),
                            QStringLiteral("Aucune trame acceptée avant voice.start")));
        return;
    }
    if (!m_bridge || !m_bridge->pushAudio(conn->voiceSessionId, frame)) {
        handleBackendError(*conn, QStringLiteral("subsystem_unavailable"),
                           QStringLiteral("Service de reconnaissance vocale indisponible"));
        return;
    }
    ++conn->frameCount;
}

void VoiceWsHandler::handleVoiceStart(Connection &conn)
{
    if (conn.closing)
        return;
    if (!m_sessions
        || m_sessions->sessionOwner(conn.voiceSessionId) != conn.identity.tokenId) {
        sendEvent(conn.socket, QStringLiteral("voice.error"),
                  errorData(QStringLiteral("validation_failed"),
                            QStringLiteral("Session micro expirée ou fermée")));
        return;
    }
    if (conn.state != QLatin1String("idle")) {
        sendEvent(conn.socket, QStringLiteral("voice.error"),
                  errorData(QStringLiteral("validation_failed"),
                            QStringLiteral("Capture micro déjà active")));
        return;
    }
    if (!m_bridge || !m_bridge->backend().startListening
        || !m_bridge->startListening(conn.voiceSessionId)) {
        sendEvent(conn.socket, QStringLiteral("voice.error"),
                  errorData(QStringLiteral("subsystem_unavailable"),
                            QStringLiteral("Service de reconnaissance vocale indisponible")));
        finishUtterance(conn, QStringLiteral("error"));
        return;
    }

    conn.frameCount = 0;
    setState(conn, QStringLiteral("listening"));
    conn.maxTimer->setInterval(m_maxUtteranceMs);
    conn.maxTimer->start();

    QJsonObject data;
    data.insert(QStringLiteral("voiceSessionId"), conn.voiceSessionId);
    data.insert(QStringLiteral("ts"), now().toString(Qt::ISODate));
    sendEvent(conn.socket, QStringLiteral("voice.started"), data);
}

void VoiceWsHandler::handleVoiceStop(Connection &conn)
{
    if (conn.closing)
        return;
    if (conn.state != QLatin1String("listening")) {
        sendEvent(conn.socket, QStringLiteral("voice.error"),
                  errorData(QStringLiteral("validation_failed"),
                            QStringLiteral("Aucune capture active")));
        return;
    }
    stopMaxTimer(&conn);

    if (conn.frameCount == 0) {
        if (m_bridge)
            m_bridge->cancelListening(conn.voiceSessionId);
        finishUtterance(conn, QStringLiteral("no_speech"));
        return;
    }

    setState(conn, QStringLiteral("processing"));
    if (!m_bridge || !m_bridge->backend().stopListening
        || !m_bridge->stopListening(conn.voiceSessionId)) {
        handleBackendError(conn, QStringLiteral("subsystem_unavailable"),
                           QStringLiteral("Service de reconnaissance vocale indisponible"));
        return;
    }
}

void VoiceWsHandler::handleVoiceCancel(Connection &conn)
{
    if (conn.closing)
        return;
    stopMaxTimer(&conn);
    if ((conn.state == QLatin1String("listening")
         || conn.state == QLatin1String("processing"))
        && m_bridge) {
        m_bridge->cancelListening(conn.voiceSessionId);
    }
    finishUtterance(conn, QStringLiteral("cancelled"));
}

void VoiceWsHandler::handleFinalText(Connection &conn, const QString &text)
{
    if (text.trimmed().isEmpty()) {
        finishUtterance(conn, QStringLiteral("no_speech"));
        return;
    }
    setState(conn, QStringLiteral("speaking"));
    QJsonObject data;
    data.insert(QStringLiteral("text"), text);
    sendEvent(conn.socket, QStringLiteral("voice.final"), data);

    if (!m_bridge || !m_bridge->backend().askAssistant
        || !m_bridge->askAssistant(conn.voiceSessionId, text)) {
        handleBackendError(conn, QStringLiteral("subsystem_unavailable"),
                           QStringLiteral("Service assistant indisponible"));
    }
}

void VoiceWsHandler::handleReply(Connection &conn,
                                 const QString &text,
                                 const QString &conversationId)
{
    QJsonObject data;
    data.insert(QStringLiteral("text"), text);
    data.insert(QStringLiteral("conversationId"), conversationId);
    sendEvent(conn.socket, QStringLiteral("voice.reply"), data);

    if (text.trimmed().isEmpty()) {
        finishUtterance(conn, QStringLiteral("released"));
        return;
    }
    if (!m_bridge || !m_bridge->backend().synthesize
        || !m_bridge->synthesize(conn.voiceSessionId, text)) {
        handleBackendError(conn, QStringLiteral("subsystem_unavailable"),
                           QStringLiteral("Service de synthèse vocale indisponible"));
    }
}

void VoiceWsHandler::handleAudio(Connection &conn, const QByteArray &audioBytes)
{
    if (!m_audioStore) {
        handleBackendError(conn, QStringLiteral("internal_error"),
                           QStringLiteral("Stockage de la réponse vocale indisponible"));
        return;
    }
    const VoiceAudioStore::StoredAudio stored =
        m_audioStore->store(conn.identity.tokenId, audioBytes);
    if (!stored.ok) {
        handleBackendError(conn, QStringLiteral("internal_error"),
                           QStringLiteral("Stockage de la réponse vocale impossible"));
        return;
    }

    QJsonObject data;
    data.insert(QStringLiteral("audioId"), stored.audioId);
    data.insert(QStringLiteral("url"),
                QStringLiteral("/api/v1/voice/audio/") + stored.audioId);
    data.insert(QStringLiteral("expiresAt"),
                stored.expiresAt.toUTC().toString(Qt::ISODate));
    sendEvent(conn.socket, QStringLiteral("voice.audio"), data);
    finishUtterance(conn, QStringLiteral("released"));
}

void VoiceWsHandler::handleBackendError(Connection &conn,
                                        const QString &code,
                                        const QString &message)
{
    if (conn.closing)
        return;
    stopMaxTimer(&conn);
    if ((conn.state == QLatin1String("listening")
         || conn.state == QLatin1String("processing"))
        && m_bridge) {
        m_bridge->cancelListening(conn.voiceSessionId);
    }
    sendEvent(conn.socket, QStringLiteral("voice.error"), errorData(code, message));
    finishUtterance(conn, QStringLiteral("error"));
}

void VoiceWsHandler::onMaxTimer(QWebSocket *socket)
{
    Connection *conn = connectionFor(socket);
    if (!conn || conn->closing || conn->state != QLatin1String("listening"))
        return;
    if (m_bridge)
        m_bridge->cancelListening(conn->voiceSessionId);
    finishUtterance(*conn, QStringLiteral("max_duration"));
}

void VoiceWsHandler::finishUtterance(Connection &conn, const QString &reason)
{
    stopMaxTimer(&conn);
    conn.frameCount = 0;
    setState(conn, QStringLiteral("idle"));
    QJsonObject data;
    data.insert(QStringLiteral("reason"), reason);
    sendEvent(conn.socket, QStringLiteral("voice.ended"), data);
}

void VoiceWsHandler::stopMaxTimer(Connection *conn)
{
    if (conn && conn->maxTimer)
        conn->maxTimer->stop();
}

void VoiceWsHandler::setState(Connection &conn, const QString &state)
{
    conn.state = state;
    if (m_sessions)
        m_sessions->setState(conn.voiceSessionId, conn.identity.tokenId, state);
}

void VoiceWsHandler::cleanupConnection(QWebSocket *socket)
{
    Connection *conn = m_connections.take(socket);
    if (!conn)
        return;
    conn->closing = true;
    if (conn->maxTimer) {
        conn->maxTimer->stop();
        conn->maxTimer->deleteLater();
        conn->maxTimer = nullptr;
    }
    if ((conn->state == QLatin1String("listening")
         || conn->state == QLatin1String("processing"))
        && m_bridge) {
        m_bridge->cancelListening(conn->voiceSessionId);
    }
    delete conn;
    disconnect(socket, nullptr, this, nullptr);
    if (socket->state() != QAbstractSocket::UnconnectedState)
        socket->abort();
    socket->deleteLater();
}

void VoiceWsHandler::sendEvent(QWebSocket *socket,
                               const QString &type,
                               const QJsonObject &data)
{
    if (!socket || socket->state() != QAbstractSocket::ConnectedState)
        return;
    QJsonObject envelope;
    envelope.insert(QStringLiteral("ts"), now().toString(Qt::ISODate));
    envelope.insert(QStringLiteral("type"), type);
    envelope.insert(QStringLiteral("data"), data);
    socket->sendTextMessage(
        QString::fromUtf8(QJsonDocument(envelope).toJson(QJsonDocument::Compact)));
}
