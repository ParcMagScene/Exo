#pragma once

#include <QHash>
#include <QHttpServerResponse>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>

struct ApiRequestContext;
class AuditLog;
class CommandManager;
class EventBus;
class HttpRouter;
class IdempotencyStore;

// Passerelle vers l'assistant existant (AssistantManager en production).
// Le backend envoie le texte à l'assistant et émet la réponse complète ou
// l'erreur. Les tests utilisent une passerelle simulée.
class AssistantBackend : public QObject
{
    Q_OBJECT

public:
    explicit AssistantBackend(QObject *parent = nullptr);

    // Envoie un texte à l'assistant. Retourne false si indisponible.
    std::function<bool(const QString &text)> send;

signals:
    void responseReceived(const QString &answer);
    void errorOccurred(const QString &message);
};

// Un test ciblé du backend voix n'a besoin que d'AssistantBackend.
#ifndef EXO_ASSISTANT_BACKEND_ONLY
// Routes de l'assistant en texte (T-26, contrat API v1) :
//   POST /api/v1/assistant/ask (pilotage, idempotence)
//
// L'API passe par l'assistant existant (AssistantManager) : réponse texte
// réelle, sans reconstruire l'intention. Une seule demande est envoyée à
// l'assistant à la fois ; les suivantes attendent leur tour.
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

    void setAssistantBackend(AssistantBackend *backend);
    void setImmediateTimeoutMs(int ms);
    void setRequestTimeoutMs(int ms);
    void setAuditLog(AuditLog *auditLog);

    void registerRoutes(HttpRouter &router);
    QHttpServerResponse ask(const ApiRequestContext &context);

signals:
    void requestFinished(const QString &requestKey);

private:
    struct Pending {
        QString conversationId;
        QString commandId; // non vide quand la réponse est différée (202)
        QString text;
        QString answer;
        bool finished = false;
        bool failed = false;
    };

    QHttpServerResponse executeIdempotent(const ApiRequestContext &context,
                                          const std::function<QHttpServerResponse()> &handler);
    void beginRequest(const QString &requestKey,
                      const QString &text,
                      const QString &conversationId);
    void scheduleDispatch();
    void dispatchNext();
    void onAssistantResponse(const QString &answer);
    void onAssistantError(const QString &message);
    void onRequestTimeout();
    void failRequest(QString requestKey,
                     const QString &code,
                     const QString &message);
    void finalizeDeferredSuccess(const QString &requestKey);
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
    AuditLog *m_auditLog = nullptr;
    AssistantBackend *m_backend = nullptr;
    int m_immediateTimeoutMs = kDefaultImmediateTimeoutMs;
    int m_requestTimeoutMs = kDefaultRequestTimeoutMs;
    QHash<QString, Pending> m_pending;
    QStringList m_pendingOrder;
    QString m_activeRequestKey;
    QTimer m_timeoutTimer;
};
#endif
