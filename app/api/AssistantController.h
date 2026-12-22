#pragma once

#include <QHash>
#include <QHttpServerResponse>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QUrl>

#include <functional>

struct ApiRequestContext;
class CommandManager;
class EventBus;
class HttpRouter;
class IdempotencyStore;
class QTimer;
class QWebSocket;

// Routes de l'assistant en texte (T-26, contrat API v1) :
//   POST /api/v1/assistant/ask (pilotage, idempotence)
//
// L'adaptateur utilise l'orchestrateur existant (ws://127.0.0.1:8765,
// message agent_process -> agent_result) sans modifier son protocole.
// Une connexion WebSocket courte est ouverte pour chaque question.
// - Réponse reçue avant immediateTimeoutMs : 200 AssistantAnswer.
// - Réponse plus tardive : 202 Command avec conversationId, événement
//   assistant.started, puis assistant.final ou assistant.error.
// La commande 202 est enregistrée dans CommandManager (statut pending, puis
// done ou failed) et publiée sur command:<id> et commands.
class AssistantController : public QObject
{
    Q_OBJECT

public:
    static constexpr int kDefaultImmediateTimeoutMs = 250;
    static constexpr int kMinimumImmediateTimeoutMs = 10;
    static constexpr int kDefaultRequestTimeoutMs = 30000;
    static constexpr int kMinRequestTimeoutMs = 100;
    static constexpr int kMaxRequestTimeoutMs = 120000;
    static constexpr int kMaxTextLength = 2000;
    static constexpr int kMaxConversationIdLength = 128;

    explicit AssistantController(EventBus *eventBus = nullptr,
                                 CommandManager *commandManager = nullptr,
                                 IdempotencyStore *idempotency = nullptr,
                                 QObject *parent = nullptr);
    ~AssistantController() override;

    void setOrchestratorUrl(const QUrl &url);
    QUrl orchestratorUrl() const;
    void setImmediateTimeoutMs(int ms);
    int immediateTimeoutMs() const;
    void setRequestTimeoutMs(int ms);
    int requestTimeoutMs() const;

    void registerRoutes(HttpRouter &router);
    QHttpServerResponse ask(const ApiRequestContext &context);

signals:
    void requestFinished(const QString &requestKey);

private:
    struct Pending {
        QString conversationId;
        QString commandId;
        QWebSocket *socket = nullptr;
        QTimer *timer = nullptr;
        bool deferred = false;
        bool finished = false;
        bool failed = false;
        QJsonObject result;
        QString failureMessage;
    };

    QHttpServerResponse executeIdempotent(const ApiRequestContext &context,
                                          const std::function<QHttpServerResponse()> &handler);
    void beginRequest(const QString &requestKey,
                      const QString &text,
                      const QString &conversationId);
    void onSocketConnected(const QString &requestKey, const QString &text);
    void onSocketMessage(const QString &requestKey, const QString &message);
    void onSocketError(const QString &requestKey);
    void onSocketDisconnected(const QString &requestKey);
    void onRequestTimeout(const QString &requestKey);
    void failRequest(const QString &requestKey, const QString &message);
    void finalizeDeferredSuccess(const QString &requestKey, const QJsonObject &result);
    void finalizeDeferredError(const QString &requestKey,
                               const QString &code,
                               const QString &message);
    void cleanup(const QString &requestKey);
    void publish(const QString &conversationId,
                 const QString &type,
                 const QJsonObject &data);

    EventBus *m_eventBus = nullptr;
    CommandManager *m_commandManager = nullptr;
    IdempotencyStore *m_idempotency = nullptr;
    QUrl m_orchestratorUrl;
    int m_immediateTimeoutMs = kDefaultImmediateTimeoutMs;
    int m_requestTimeoutMs = kDefaultRequestTimeoutMs;
    QHash<QString, Pending> m_pending;
};
