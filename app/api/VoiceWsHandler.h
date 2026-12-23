#pragma once

#include "ApiAuth.h"

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>

class QTimer;
class QWebSocket;
class SpeechBridge;
class VoiceAudioStore;
class VoiceSessionManager;

// WebSocket voix de l'API v1 (T-33, contrat api-v1-websocket.md §5).
//
// - Reçoit un socket déjà authentifié par WsHub (ticket voix consommé,
//   jeton valide, session micro active et propriétaire).
// - Messages texte client : voice.start, voice.stop, voice.cancel, ping.
// - Messages binaires : paquets Opus bruts (20 ms, 48 kHz, mono), 64 Ko
//   maximum, acceptés seulement entre voice.start et voice.stop.
// - Événements serveur en enveloppe {ts, type, data} : pong, voice.started,
//   voice.partial, voice.final, voice.reply, voice.audio, voice.ended,
//   voice.error.
// - Coupure automatique à 30 s (voice.ended max_duration), silence ou final
//   vide (no_speech), annulation (cancelled), erreur (error).
// - La réponse TTS est stockée dans VoiceAudioStore (60 s au plus) et servie
//   par GET /api/v1/voice/audio/{audioId}.
class VoiceWsHandler : public QObject
{
    Q_OBJECT

public:
    static constexpr int kDefaultMaxUtteranceMs = 30000;
    static constexpr int kMaxBinaryFrameBytes = 64 * 1024;

    explicit VoiceWsHandler(QObject *parent = nullptr);
    ~VoiceWsHandler() override;

    void setSessionManager(VoiceSessionManager *manager);
    VoiceSessionManager *sessionManager() const;
    void setSpeechBridge(SpeechBridge *bridge);
    SpeechBridge *speechBridge() const;
    void setAudioStore(VoiceAudioStore *store);
    VoiceAudioStore *audioStore() const;

    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;
    void setMaxUtteranceMs(int ms);
    int maxUtteranceMs() const;

    // Prend possession du socket déjà authentifié par WsHub.
    void handleSocket(QWebSocket *socket,
                      const ApiAuth::Identity &identity,
                      const QString &voiceSessionId);

    // Arrêt d'une session micro (DELETE ou fermeture) : annule la capture.
    void handleSessionStopped(const QString &voiceSessionId,
                              const QString &tokenId,
                              const QString &reason);
    // Ferme les connexions voix d'un jeton (révocation, rôle changé...).
    void closeSessionsForToken(const QString &tokenId, int closeCode = 4401);
    void closeAll();
    int activeConnectionCount() const;

private:
    struct Connection {
        QWebSocket *socket = nullptr;
        ApiAuth::Identity identity;
        QString voiceSessionId;
        QString state = QStringLiteral("idle");
        int frameCount = 0;
        QTimer *maxTimer = nullptr;
        bool closing = false;
    };

    Connection *connectionFor(QWebSocket *socket) const;
    QList<Connection *> connectionsForSession(const QString &voiceSessionId) const;
    void handleTextMessage(QWebSocket *socket, const QString &message);
    void handleBinaryMessage(QWebSocket *socket, const QByteArray &frame);
    void handleVoiceStart(Connection &conn);
    void handleVoiceStop(Connection &conn);
    void handleVoiceCancel(Connection &conn);
    void handleFinalText(Connection &conn, const QString &text);
    void handleReply(Connection &conn,
                     const QString &text,
                     const QString &conversationId);
    void handleAudio(Connection &conn, const QByteArray &audioBytes);
    void handleBackendError(Connection &conn,
                            const QString &code,
                            const QString &message);
    void onMaxTimer(QWebSocket *socket);
    void finishUtterance(Connection &conn, const QString &reason);
    void stopMaxTimer(Connection *conn);
    void setState(Connection &conn, const QString &state);
    void cleanupConnection(QWebSocket *socket);
    void sendEvent(QWebSocket *socket, const QString &type, const QJsonObject &data);

    VoiceSessionManager *m_sessions = nullptr;
    SpeechBridge *m_bridge = nullptr;
    VoiceAudioStore *m_audioStore = nullptr;
    QHash<QWebSocket *, Connection *> m_connections;
    std::function<QDateTime()> m_clock;
    int m_maxUtteranceMs = kDefaultMaxUtteranceMs;
};
