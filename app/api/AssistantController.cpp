#include "AssistantController.h"

#include "ApiErrors.h"
#include "CommandManager.h"
#include "EventBus.h"
#include "HttpRouter.h"
#include "IdempotencyStore.h"

#include <QAbstractSocket>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QMetaObject>
#include <QStringList>
#include <QTimer>
#include <QUuid>
#include <QWebSocket>
#include <QWebSocketProtocol>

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

QString nonEmptyString(const QJsonObject &object, const QString &key)
{
    const QJsonValue value = object.value(key);
    if (!value.isString())
        return QString();
    const QString text = value.toString();
    return text.trimmed().isEmpty() ? QString() : text;
}

QString firstString(const QJsonObject &object, const QStringList &keys)
{
    for (const QString &key : keys) {
        const QString value = nonEmptyString(object, key);
        if (!value.isEmpty())
            return value;
    }
    return QString();
}

QString generateConversationId()
{
    const QString hex =
        QUuid::createUuid().toString(QUuid::WithoutBraces).remove('-');
    return QStringLiteral("conv_") + hex.left(16).toUpper();
}

QJsonValue intentValueFromResult(const QJsonObject &result)
{
    const QJsonValue intent = result.value(QStringLiteral("intent"));
    if (intent.isObject()
        || (intent.isString() && !intent.toString().trimmed().isEmpty())) {
        return intent;
    }
    const QJsonObject stages = result.value(QStringLiteral("stages")).toObject();
    return stages.value(QStringLiteral("intent"));
}

QString intentNameFromValue(const QJsonValue &value)
{
    if (value.isString())
        return value.toString().trimmed();
    if (!value.isObject())
        return QString();
    const QJsonObject object = value.toObject();
    const QString intent = nonEmptyString(object, QStringLiteral("intent"));
    if (!intent.isEmpty())
        return intent;
    return firstString(object, { QStringLiteral("intent_type"),
                                 QStringLiteral("name") });
}

QString actionLabel(const QString &action)
{
    if (action == QLatin1String("on"))
        return QStringLiteral("allumer");
    if (action == QLatin1String("off"))
        return QStringLiteral("éteindre");
    return action;
}

QString formatIntentAnswer(const QJsonObject &result)
{
    const QJsonValue intentValue = intentValueFromResult(result);
    const QString intentName = intentNameFromValue(intentValue);
    const QJsonObject intentObject = intentValue.toObject();
    const QJsonObject entities =
        intentObject.value(QStringLiteral("entities")).toObject();

    if (intentName == QLatin1String("greeting"))
        return QStringLiteral("Bonjour !");
    if (intentName == QLatin1String("goodbye"))
        return QStringLiteral("À bientôt !");
    if (intentName == QLatin1String("home_control")) {
        const QString action =
            actionLabel(nonEmptyString(entities, QStringLiteral("action")));
        const QString device = nonEmptyString(entities, QStringLiteral("device"));
        const QString room = nonEmptyString(entities, QStringLiteral("room"));
        QStringList parts;
        if (!action.isEmpty())
            parts.append(action);
        if (!device.isEmpty())
            parts.append(device);
        if (parts.isEmpty() && room.isEmpty())
            return QStringLiteral("Commande maison comprise.");
        QString text = QStringLiteral("J'ai compris : ") + parts.join(QLatin1Char(' '));
        if (!room.isEmpty()) {
            if (!parts.isEmpty())
                text += QLatin1Char(' ');
            text += QStringLiteral("(%1)").arg(room);
        }
        return text + QLatin1Char('.');
    }
    if (!intentName.isEmpty() && intentName != QLatin1String("unknown"))
        return QStringLiteral("Demande comprise (intention : %1).").arg(intentName);

    const QJsonArray goals = intentObject.value(QStringLiteral("goals")).toArray();
    for (const QJsonValue &goal : goals) {
        const QString text =
            nonEmptyString(goal.toObject(), QStringLiteral("text"));
        if (!text.isEmpty())
            return QStringLiteral("Demande comprise : %1.").arg(text);
    }
    const QString input = nonEmptyString(result, QStringLiteral("input"));
    if (!input.isEmpty())
        return QStringLiteral("Demande reçue : « %1 ».").arg(input);
    return QStringLiteral("Aucune réponse textuelle de l'orchestrateur.");
}

QString answerTextFromResult(const QJsonObject &result)
{
    const QStringList keys{ QStringLiteral("answer"), QStringLiteral("response"),
                            QStringLiteral("reply"), QStringLiteral("text"),
                            QStringLiteral("message") };

    QString text = firstString(result, keys);
    if (!text.isEmpty())
        return text;

    const QJsonObject stages = result.value(QStringLiteral("stages")).toObject();
    text = firstString(stages, keys);
    if (!text.isEmpty())
        return text;

    const QJsonObject execution = stages.value(QStringLiteral("execution")).toObject();
    text = firstString(execution, keys);
    if (!text.isEmpty())
        return text;

    return formatIntentAnswer(result);
}

QString intentFromResult(const QJsonObject &result)
{
    const QString intent = intentNameFromValue(intentValueFromResult(result));
    if (!intent.isEmpty())
        return intent;
    return nonEmptyString(result, QStringLiteral("intent_type"));
}

QJsonObject answerFromResult(const QString &conversationId, const QJsonObject &result)
{
    QJsonObject answer;
    answer.insert(QStringLiteral("conversationId"), conversationId);
    answer.insert(QStringLiteral("answer"), answerTextFromResult(result));
    const QString intent = intentFromResult(result);
    if (!intent.isEmpty())
        answer.insert(QStringLiteral("intent"), intent);

    const QJsonValue actionsValue = result.value(QStringLiteral("actions"));
    answer.insert(QStringLiteral("actions"),
                  actionsValue.isArray() ? actionsValue.toArray() : QJsonArray());
    return answer;
}

bool isErrorResult(const QJsonObject &result)
{
    const QJsonValue success = result.value(QStringLiteral("success"));
    if (success.isBool() && !success.toBool())
        return true;
    const QJsonValue error = result.value(QStringLiteral("error"));
    if (error.isString())
        return !error.toString().trimmed().isEmpty();
    return error.isObject() && !error.toObject().isEmpty();
}

QString errorMessageFromResult(const QJsonObject &result)
{
    const QJsonValue error = result.value(QStringLiteral("error"));
    if (error.isString() && !error.toString().trimmed().isEmpty())
        return error.toString().trimmed();
    if (error.isObject()) {
        const QString message =
            nonEmptyString(error.toObject(), QStringLiteral("message"));
        if (!message.isEmpty())
            return message;
    }
    return QStringLiteral("Échec de l'assistant");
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
}

AssistantController::~AssistantController()
{
    for (auto it = m_pending.begin(); it != m_pending.end(); ++it) {
        if (it->timer)
            it->timer->stop();
        if (it->socket) {
            QObject::disconnect(it->socket, nullptr, this, nullptr);
            it->socket->abort();
        }
    }
    m_pending.clear();
}

void AssistantController::setOrchestratorUrl(const QUrl &url)
{
    m_orchestratorUrl = url;
}

QUrl AssistantController::orchestratorUrl() const
{
    return m_orchestratorUrl;
}

void AssistantController::setImmediateTimeoutMs(int ms)
{
    if (ms < kMinimumImmediateTimeoutMs)
        return;
    m_immediateTimeoutMs = ms;
}

int AssistantController::immediateTimeoutMs() const
{
    return m_immediateTimeoutMs;
}

void AssistantController::setRequestTimeoutMs(int ms)
{
    if (ms < kMinRequestTimeoutMs)
        return;
    if (ms > kMaxRequestTimeoutMs)
        ms = kMaxRequestTimeoutMs;
    m_requestTimeoutMs = ms;
}

int AssistantController::requestTimeoutMs() const
{
    return m_requestTimeoutMs;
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
    if (!m_orchestratorUrl.isValid() || !m_commandManager)
        return unavailable();

    return executeIdempotent(context, [this, &context, &unavailable]() {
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
            const QJsonObject result = it->result;
            cleanup(requestKey);
            if (failed)
                return unavailable();
            return QHttpServerResponse(answerFromResult(conversationId, result));
        }

        // Réponse différée : créer la commande 202 et laisser la socket
        // continuer jusqu'à agent_result, l'erreur ou le délai maximal.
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
        it->deferred = true;
        it->commandId = submitted.command.value(QStringLiteral("commandId")).toString();
        QJsonObject started;
        started.insert(QStringLiteral("commandId"), it->commandId);
        publish(conversationId, QStringLiteral("assistant.started"), started);
        return QHttpServerResponse(submitted.command,
                                   QHttpServerResponse::StatusCode::Accepted);
    });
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
    auto *socket = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this);
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);

    Pending pending;
    pending.conversationId = conversationId;
    pending.socket = socket;
    pending.timer = timer;
    m_pending.insert(requestKey, pending);

    connect(socket, &QWebSocket::connected, this,
            [this, requestKey, text]() { onSocketConnected(requestKey, text); });
    connect(socket, &QWebSocket::textMessageReceived, this,
            [this, requestKey](const QString &message) {
                onSocketMessage(requestKey, message);
            });
    connect(socket, &QWebSocket::errorOccurred, this,
            [this, requestKey](QAbstractSocket::SocketError) {
                onSocketError(requestKey);
            });
    connect(socket, &QWebSocket::disconnected, this,
            [this, requestKey]() { onSocketDisconnected(requestKey); });
    connect(timer, &QTimer::timeout, this,
            [this, requestKey]() { onRequestTimeout(requestKey); });

    timer->start(m_requestTimeoutMs);
    socket->open(m_orchestratorUrl);
}

void AssistantController::onSocketConnected(const QString &requestKey, const QString &text)
{
    const auto it = m_pending.find(requestKey);
    if (it == m_pending.end() || it->finished)
        return;

    // Message du protocole existant de l'orchestrateur (invariant).
    QJsonObject message;
    message.insert(QStringLiteral("type"), QStringLiteral("agent_process"));
    message.insert(QStringLiteral("text"), text);
    it->socket->sendTextMessage(
        QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact)));
}

void AssistantController::onSocketMessage(const QString &requestKey, const QString &message)
{
    auto it = m_pending.find(requestKey);
    if (it == m_pending.end() || it->finished)
        return;

    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(message.toUtf8(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return;
    const QJsonObject object = document.object();
    if (object.value(QStringLiteral("type")).toString()
        != QLatin1String("agent_result")) {
        return;
    }

    it->finished = true;
    it->result = object;
    if (it->timer)
        it->timer->stop();
    if (isErrorResult(object)) {
        it->failed = true;
        it->failureMessage = errorMessageFromResult(object);
    }

    if (!it->deferred) {
        emit requestFinished(requestKey);
        return;
    }
    if (it->failed) {
        finalizeDeferredError(requestKey, QStringLiteral("internal_error"),
                              it->failureMessage);
    } else {
        finalizeDeferredSuccess(requestKey, object);
    }
}

void AssistantController::onSocketError(const QString &requestKey)
{
    failRequest(requestKey, QStringLiteral("Assistant indisponible"));
}

void AssistantController::onSocketDisconnected(const QString &requestKey)
{
    failRequest(requestKey, QStringLiteral("Assistant indisponible"));
}

void AssistantController::onRequestTimeout(const QString &requestKey)
{
    failRequest(requestKey, QStringLiteral("Délai dépassé pour l'assistant"));
}

void AssistantController::failRequest(const QString &requestKey, const QString &message)
{
    auto it = m_pending.find(requestKey);
    if (it == m_pending.end() || it->finished)
        return;

    it->finished = true;
    it->failed = true;
    it->failureMessage = message;
    if (it->timer)
        it->timer->stop();

    if (!it->deferred) {
        emit requestFinished(requestKey);
        return;
    }
    finalizeDeferredError(requestKey, QStringLiteral("subsystem_unavailable"), message);
}

void AssistantController::finalizeDeferredSuccess(const QString &requestKey,
                                                  const QJsonObject &result)
{
    const auto it = m_pending.constFind(requestKey);
    if (it == m_pending.constEnd())
        return;
    const QString conversationId = it->conversationId;
    const QString commandId = it->commandId;
    cleanup(requestKey);

    const QJsonObject answer = answerFromResult(conversationId, result);
    if (m_commandManager)
        m_commandManager->completeAssistant(commandId, true, answer);
    publish(conversationId, QStringLiteral("assistant.final"), answer);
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
    const QString errorCodeText = code;
    const QString errorMessageText = message;
    cleanup(requestKey);

    QJsonObject error;
    error.insert(QStringLiteral("code"), errorCodeText);
    error.insert(QStringLiteral("message"), errorMessageText);
    if (m_commandManager)
        m_commandManager->completeAssistant(commandId, false, QJsonObject(),
                                            errorCodeText, errorMessageText);
    publish(conversationId, QStringLiteral("assistant.error"), error);
}

void AssistantController::cleanup(const QString &requestKey)
{
    auto it = m_pending.find(requestKey);
    if (it == m_pending.end())
        return;
    const Pending pending = *it;
    m_pending.erase(it);

    if (pending.timer) {
        pending.timer->stop();
        pending.timer->deleteLater();
    }
    if (pending.socket) {
        QObject::disconnect(pending.socket, nullptr, this, nullptr);
        pending.socket->abort();
        pending.socket->deleteLater();
    }
}

void AssistantController::publish(const QString &conversationId,
                                  const QString &type,
                                  const QJsonObject &data)
{
    if (!m_eventBus)
        return;
    m_eventBus->publish(QStringLiteral("assistant:") + conversationId, type, data);
}
