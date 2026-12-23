#pragma once

#include <QHash>
#include <QHttpServerResponse>
#include <QJsonObject>
#include <QObject>
#include <QQueue>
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
    explicit AssistantBackend(QObject *parent = nullptr)
        : QObject(parent)
    {
        connect(this, &AssistantBackend::responseReceived, this,
                &AssistantBackend::deliverResponse);
        connect(this, &AssistantBackend::errorOccurred, this,
                &AssistantBackend::deliverError);
    }

    // Envoie un texte à l'assistant. Retourne false si indisponible.
    // Le backend n'appelle send qu'une fois à la fois.
    std::function<bool(const QString &text)> send;

    // Variante qui indique si l'assistant peut faire parler VoicePipeline
    // en local. Prioritaire sur send quand elle est définie.
    std::function<bool(const QString &text, bool localVoice)> sendWithOptions;

    bool isAvailable() const { return send || sendWithOptions; }

    // Soumet une demande. Les demandes de l'API texte et de la voix sont
    // sérialisées ici et chaque réponse porte l'identifiant de sa demande.
    bool request(const QString &requestId, const QString &text,
                 bool localVoice = true)
    {
        if (requestId.isEmpty() || !isAvailable())
            return false;
        if (m_busy && m_active.requestId == requestId)
            return false;
        for (qsizetype index = 0; index < m_queue.size(); ++index) {
            if (m_queue.at(index).requestId == requestId)
                return false;
        }
        m_queue.enqueue(PendingRequest{ requestId, text, localVoice });
        scheduleDispatch();
        return true;
    }

    // Retire une demande encore en file. Une demande déjà envoyée attend
    // sa réponse ou son erreur.
    bool cancel(const QString &requestId)
    {
        for (qsizetype index = 0; index < m_queue.size(); ++index) {
            if (m_queue.at(index).requestId == requestId) {
                m_queue.removeAt(index);
                return true;
            }
        }
        return false;
    }

signals:
    // Signaux bruts du transport (AssistantManager ou faux serveur).
    void responseReceived(const QString &answer);
    void errorOccurred(const QString &message);

    // Signaux routés vers le demandeur de la demande.
    void requestAnswered(const QString &requestId, const QString &answer);
    void requestFailed(const QString &requestId, const QString &code,
                       const QString &message);

private:
    struct PendingRequest {
        QString requestId;
        QString text;
        bool localVoice = true;
    };

    void scheduleDispatch()
    {
        if (m_dispatchScheduled)
            return;
        m_dispatchScheduled = true;
        QTimer::singleShot(0, this, [this]() {
            m_dispatchScheduled = false;
            dispatchNext();
        });
    }

    void dispatchNext()
    {
        if (m_busy || m_queue.isEmpty())
            return;
        m_active = m_queue.dequeue();
        m_busy = true;
        const QString requestId = m_active.requestId;
        const bool accepted = sendWithOptions
            ? sendWithOptions(m_active.text, m_active.localVoice)
            : (send ? send(m_active.text) : false);
        // Une réponse ou une erreur peut arriver pendant send().
        if (!m_busy || m_active.requestId != requestId)
            return;
        if (!accepted) {
            m_active = PendingRequest{};
            m_busy = false;
            emit requestFailed(requestId, QStringLiteral("subsystem_unavailable"),
                               QStringLiteral("Assistant indisponible"));
            scheduleDispatch();
        }
    }

    void deliverResponse(const QString &answer)
    {
        if (!m_busy)
            return;
        const PendingRequest done = m_active;
        m_active = PendingRequest{};
        m_busy = false;
        emit requestAnswered(done.requestId, answer);
        scheduleDispatch();
    }

    void deliverError(const QString &message)
    {
        if (!m_busy)
            return;
        const PendingRequest failed = m_active;
        m_active = PendingRequest{};
        m_busy = false;
        emit requestFailed(failed.requestId, QStringLiteral("internal_error"),
                           message);
        scheduleDispatch();
    }

    QQueue<PendingRequest> m_queue;
    PendingRequest m_active;
    bool m_busy = false;
    bool m_dispatchScheduled = false;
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
    void onAssistantResponse(const QString &requestId, const QString &answer);
    void onAssistantError(const QString &requestId, const QString &code,
                          const QString &message);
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
