#include "AssistantController.h"

#include "ApiErrors.h"
#include "AuditLog.h"
#include "CommandManager.h"
#include "EventBus.h"
#include "HttpRouter.h"
#include "IdempotencyStore.h"

#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QMetaObject>
#include <QTimer>
#include <QUuid>

namespace {

bool parseJsonObject(const QByteArray &body, QJsonObject *object)
{
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(body, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return false;
    *object = document.object();
    return true;
}

QHttpServerResponse replayedResponse(const IdempotencyStore::Lookup &lookup)
{
    const auto status = static_cast<QHttpServerResponse::StatusCode>(lookup.httpStatus);
    if (lookup.body.isEmpty() && lookup.mimeType.isEmpty())
        return QHttpServerResponse(status);
    return QHttpServerResponse(lookup.mimeType, lookup.body, status);
}

QString generateConversationId()
{
    const QString hex =
        QUuid::createUuid().toString(QUuid::WithoutBraces).remove('-');
    return QStringLiteral("conv_") + hex.left(16).toUpper();
}

QJsonObject answerFromText(const QString &conversationId, const QString &text)
{
    QJsonObject answer;
    answer.insert(QStringLiteral("conversationId"), conversationId);
    answer.insert(QStringLiteral("answer"), text);
    answer.insert(QStringLiteral("actions"), QJsonArray());
    return answer;
}

} // namespace

AssistantController::AssistantController(EventBus *eventBus,
                                         CommandManager *commandManager,
                                         IdempotencyStore *idempotency,
                                         QObject *parent)
    : QObject(parent)
    , m_eventBus(eventBus)
    , m_commandManager(commandManager)
    , m_idempotency(idempotency)
{
    m_timeoutTimer.setSingleShot(true);
    connect(&m_timeoutTimer, &QTimer::timeout, this,
            &AssistantController::onRequestTimeout);
}

void AssistantController::setAssistantBackend(AssistantBackend *backend)
{
    if (m_backend)
        QObject::disconnect(m_backend, nullptr, this, nullptr);
    m_backend = backend;
    if (m_backend) {
        connect(m_backend, &AssistantBackend::requestAnswered, this,
                &AssistantController::onAssistantResponse);
        connect(m_backend, &AssistantBackend::requestFailed, this,
                &AssistantController::onAssistantError);
    }
}

void AssistantController::setImmediateTimeoutMs(int ms)
{
    if (ms >= kMinimumImmediateTimeoutMs)
        m_immediateTimeoutMs = ms;
}

void AssistantController::setRequestTimeoutMs(int ms)
{
    if (ms < kMinRequestTimeoutMs)
        return;
    m_requestTimeoutMs = qMin(ms, kMaxRequestTimeoutMs);
}

void AssistantController::setAuditLog(AuditLog *auditLog)
{
    m_auditLog = auditLog;
}

void AssistantController::registerRoutes(HttpRouter &router)
{
    HttpRouter::Options options;
    options.pilotageRateLimit = true;
    router.route(QStringLiteral("/api/v1/assistant/ask"),
                 QHttpServerRequest::Method::Post, QStringLiteral("pilotage"),
                 [this](const ApiRequestContext &context) { return ask(context); },
                 options);
}

QHttpServerResponse AssistantController::ask(const ApiRequestContext &context)
{
    const auto unavailable = [&context]() {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Assistant indisponible"),
                                   context.requestId);
    };
    auto audit = [this, &context](QHttpServerResponse response) {
        if (!m_auditLog)
            return response;
        const QJsonDocument document = QJsonDocument::fromJson(response.data());
        QString conversationId;
        if (document.isObject()) {
            conversationId = document.object()
                                 .value(QStringLiteral("conversationId"))
                                 .toString()
                                 .trimmed();
        }
        const QString target = conversationId.isEmpty()
            ? QStringLiteral("assistant")
            : QStringLiteral("assistant:") + conversationId;
        m_auditLog->recordAction(context.identity.tokenId,
                                 context.identity.deviceName,
                                 context.identity.role, context.requestId,
                                 QStringLiteral("assistant.ask"), target,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
        return response;
    };
    if (!m_backend || !m_backend->isAvailable() || !m_commandManager)
        return audit(unavailable());

    return audit(executeIdempotent(context, [this, &context, &unavailable]() {
        QJsonObject body;
        if (!parseJsonObject(context.body, &body)) {
            QJsonObject details;
            details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
            return ApiErrors::validationFailed(context.requestId, details);
        }

        QJsonObject details;
        const QJsonValue textValue = body.value(QStringLiteral("text"));
        if (!textValue.isString())
            details.insert(QStringLiteral("text"), QStringLiteral("Texte obligatoire"));
        else {
            const QString text = textValue.toString();
            if (text.trimmed().isEmpty())
                details.insert(QStringLiteral("text"), QStringLiteral("Texte obligatoire"));
            else if (text.size() > kMaxTextLength)
                details.insert(QStringLiteral("text"),
                               QStringLiteral("Texte trop long (2000 caractères maximum)"));
        }

        QString conversationId;
        const QJsonValue conversationValue = body.value(QStringLiteral("conversationId"));
        if (!conversationValue.isUndefined() && !conversationValue.isNull()) {
            if (!conversationValue.isString()) {
                details.insert(QStringLiteral("conversationId"),
                               QStringLiteral("Chaîne attendue"));
            } else {
                conversationId = conversationValue.toString().trimmed();
                if (conversationId.size() > kMaxConversationIdLength) {
                    details.insert(QStringLiteral("conversationId"),
                                   QStringLiteral("Texte trop long (128 caractères maximum)"));
                }
            }
        }
        if (!details.isEmpty())
            return ApiErrors::validationFailed(context.requestId, details);

        if (conversationId.isEmpty())
            conversationId = generateConversationId();

        const QString requestKey =
            QUuid::createUuid().toString(QUuid::WithoutBraces);
        beginRequest(requestKey, body.value(QStringLiteral("text")).toString(),
                     conversationId);

        QEventLoop loop;
        QTimer waitTimer;
        waitTimer.setSingleShot(true);
        QObject::connect(&waitTimer, &QTimer::timeout, &loop, &QEventLoop::quit);
        const QMetaObject::Connection finishedConnection =
            QObject::connect(this, &AssistantController::requestFinished, &loop,
                             [&loop, &requestKey](const QString &key) {
                                 if (key == requestKey)
                                     loop.quit();
                             });

        const auto pendingBeforeWait = m_pending.constFind(requestKey);
        if (pendingBeforeWait != m_pending.constEnd() && !pendingBeforeWait->finished) {
            waitTimer.start(m_immediateTimeoutMs);
            loop.exec();
            waitTimer.stop();
        }
        QObject::disconnect(finishedConnection);

        auto it = m_pending.find(requestKey);
        if (it == m_pending.end())
            return unavailable();

        if (it->finished) {
            const bool failed = it->failed;
            const QString answer = it->answer;
            cleanup(requestKey);
            if (failed)
                return unavailable();
            return QHttpServerResponse(answerFromText(conversationId, answer));
        }

        // Réponse différée : créer la commande 202 et laisser l'assistant
        // répondre jusqu'à la réponse, l'erreur ou le délai maximal.
        const CommandManager::SubmitResult submitted =
            m_commandManager->submitAssistant(conversationId, context.identity.tokenId);
        if (!submitted.ok) {
            cleanup(requestKey);
            return ApiErrors::response(submitted.httpStatus, submitted.errorCode,
                                       submitted.errorMessage, context.requestId,
                                       submitted.details);
        }
        it = m_pending.find(requestKey);
        if (it == m_pending.end())
            return unavailable();
        it->commandId = submitted.command.value(QStringLiteral("commandId")).toString();
        QJsonObject started;
        started.insert(QStringLiteral("commandId"), it->commandId);
        publish(conversationId, QStringLiteral("assistant.started"), started);
        return QHttpServerResponse(submitted.command,
                                   QHttpServerResponse::StatusCode::Accepted);
    }));
}

QHttpServerResponse AssistantController::executeIdempotent(
    const ApiRequestContext &context,
    const std::function<QHttpServerResponse()> &handler)
{
    const bool hasKey = context.hasIdempotencyKey() && m_idempotency != nullptr;
    QByteArray fingerprint;
    if (hasKey) {
        fingerprint = IdempotencyStore::fingerprint(context.body);
        const IdempotencyStore::Lookup lookup = m_idempotency->lookup(
            context.identity.tokenId, context.idempotencyKey, fingerprint);
        if (lookup.outcome == IdempotencyStore::Outcome::Conflict) {
            return ApiErrors::response(409, QStringLiteral("idempotency_conflict"),
                                       QStringLiteral("Même clé d'idempotence avec un autre corps"),
                                       context.requestId);
        }
        if (lookup.outcome == IdempotencyStore::Outcome::Hit)
            return replayedResponse(lookup);
    }

    QHttpServerResponse response = handler();
    if (hasKey) {
        QByteArray mimeType = response.mimeType();
        if (mimeType.isEmpty())
            mimeType = QByteArrayLiteral("application/json");
        m_idempotency->store(context.identity.tokenId, context.idempotencyKey, fingerprint,
                             static_cast<int>(response.statusCode()), mimeType,
                             response.data());
    }
    return response;
}

void AssistantController::beginRequest(const QString &requestKey,
                                       const QString &text,
                                       const QString &conversationId)
{
    Pending pending;
    pending.conversationId = conversationId;
    pending.text = text;
    m_pending.insert(requestKey, pending);
    m_pendingOrder.append(requestKey);
    dispatchNext();
}

void AssistantController::scheduleDispatch()
{
    QTimer::singleShot(0, this, &AssistantController::dispatchNext);
}

void AssistantController::dispatchNext()
{
    if (!m_activeRequestKey.isEmpty())
        return;

    for (const QString &key : m_pendingOrder) {
        auto it = m_pending.find(key);
        if (it == m_pending.end() || it->finished)
            continue;

        m_activeRequestKey = key;
        m_timeoutTimer.start(m_requestTimeoutMs);
        if (!m_backend || !m_backend->request(key, it->text)) {
            failRequest(key, QStringLiteral("subsystem_unavailable"),
                        QStringLiteral("Assistant indisponible"));
        }
        return;
    }
}

void AssistantController::onAssistantResponse(const QString &requestId,
                                              const QString &answer)
{
    if (requestId != m_activeRequestKey)
        return;
    const QString requestKey = m_activeRequestKey;
    m_activeRequestKey.clear();
    m_timeoutTimer.stop();

    auto it = m_pending.find(requestKey);
    if (it == m_pending.end() || it->finished) {
        scheduleDispatch();
        return;
    }

    it->finished = true;
    it->answer = answer;
    if (!it->commandId.isEmpty())
        finalizeDeferredSuccess(requestKey);
    else
        emit requestFinished(requestKey);
    scheduleDispatch();
}

void AssistantController::onAssistantError(const QString &requestId,
                                           const QString &code,
                                           const QString &message)
{
    if (requestId != m_activeRequestKey)
        return;
    const QString requestKey = m_activeRequestKey;
    m_activeRequestKey.clear();
    m_timeoutTimer.stop();

    auto it = m_pending.find(requestKey);
    if (it == m_pending.end() || it->finished) {
        scheduleDispatch();
        return;
    }

    it->finished = true;
    it->failed = true;
    if (!it->commandId.isEmpty())
        finalizeDeferredError(requestKey, code, message);
    else
        emit requestFinished(requestKey);
    scheduleDispatch();
}

void AssistantController::onRequestTimeout()
{
    if (m_activeRequestKey.isEmpty())
        return;
    failRequest(m_activeRequestKey, QStringLiteral("subsystem_unavailable"),
                QStringLiteral("Délai dépassé pour l'assistant"));
}

void AssistantController::failRequest(QString requestKey,
                                      const QString &code,
                                      const QString &message)
{
    auto it = m_pending.find(requestKey);
    if (it == m_pending.end() || it->finished)
        return;

    m_activeRequestKey.clear();
    m_timeoutTimer.stop();
    it->finished = true;
    it->failed = true;

    if (!it->commandId.isEmpty())
        finalizeDeferredError(requestKey, code, message);
    else
        emit requestFinished(requestKey);
    scheduleDispatch();
}

void AssistantController::finalizeDeferredSuccess(const QString &requestKey)
{
    const auto it = m_pending.constFind(requestKey);
    if (it == m_pending.constEnd())
        return;
    const QString conversationId = it->conversationId;
    const QString commandId = it->commandId;
    const QString answer = it->answer;
    cleanup(requestKey);

    const QJsonObject payload = answerFromText(conversationId, answer);
    m_commandManager->completeAssistant(commandId, true, payload);
    publish(conversationId, QStringLiteral("assistant.final"), payload);
}

void AssistantController::finalizeDeferredError(const QString &requestKey,
                                                const QString &code,
                                                const QString &message)
{
    const auto it = m_pending.constFind(requestKey);
    if (it == m_pending.constEnd())
        return;
    const QString conversationId = it->conversationId;
    const QString commandId = it->commandId;
    cleanup(requestKey);

    QJsonObject error;
    error.insert(QStringLiteral("code"), code);
    error.insert(QStringLiteral("message"), message);
    m_commandManager->completeAssistant(commandId, false, QJsonObject(),
                                        code, message);
    publish(conversationId, QStringLiteral("assistant.error"), error);
}

void AssistantController::cleanup(const QString &requestKey)
{
    if (!m_pending.contains(requestKey))
        return;
    if (m_backend)
        m_backend->cancel(requestKey);
    if (m_activeRequestKey == requestKey) {
        m_activeRequestKey.clear();
        m_timeoutTimer.stop();
    }
    m_pending.remove(requestKey);
    m_pendingOrder.removeAll(requestKey);
}

void AssistantController::publish(const QString &conversationId,
                                  const QString &type,
                                  const QJsonObject &data)
{
    if (!m_eventBus)
        return;
    m_eventBus->publish(QStringLiteral("assistant:") + conversationId, type, data);
}
