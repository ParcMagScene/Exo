#include "CommandController.h"

#include "ApiErrors.h"
#include "AuditLog.h"
#include "CommandManager.h"
#include "HttpRouter.h"

#include <QHttpServerRequest>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

#include <utility>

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

QHttpServerResponse submitResponse(const CommandManager::SubmitResult &result,
                                   const QString &requestId)
{
    if (!result.ok) {
        return ApiErrors::response(result.httpStatus, result.errorCode,
                                   result.errorMessage, requestId, result.details);
    }
    return QHttpServerResponse(result.command, QHttpServerResponse::StatusCode::Accepted);
}

} // namespace

CommandController::CommandController(CommandManager *manager)
    : m_manager(manager)
{
}

CommandManager *CommandController::manager() const
{
    return m_manager;
}

void CommandController::setAuditLog(AuditLog *auditLog)
{
    m_auditLog = auditLog;
}

AuditLog *CommandController::auditLog() const
{
    return m_auditLog;
}

IdempotencyStore *CommandController::idempotencyStore()
{
    return &m_idempotency;
}

const IdempotencyStore *CommandController::idempotencyStore() const
{
    return &m_idempotency;
}

void CommandController::registerRoutes(HttpRouter &router)
{
    HttpRouter::Options pilotageOptions;
    pilotageOptions.pilotageRateLimit = true;

    router.route(QStringLiteral("/api/v1/commands"), QHttpServerRequest::Method::Post,
                 QStringLiteral("pilotage"),
                 [this](const ApiRequestContext &context) { return createCommand(context); },
                 pilotageOptions);
    router.route(QStringLiteral("/api/v1/commands/{commandId}"),
                 QHttpServerRequest::Method::Get, QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return getCommand(context); });
    router.route(QStringLiteral("/api/v1/commands/batch"),
                 QHttpServerRequest::Method::Post, QStringLiteral("pilotage"),
                 [this](const ApiRequestContext &context) { return createBatch(context); },
                 pilotageOptions);
}

QHttpServerResponse CommandController::submitAction(const ApiRequestContext &context,
                                                    bool batch)
{
    auto audit = [this, &context](const QString &action,
                                  const QString &target,
                                  int status,
                                  const QString &errorCode = QString()) {
        if (m_auditLog) {
            m_auditLog->recordAction(context.identity.tokenId,
                                     context.identity.deviceName,
                                     context.identity.role, context.requestId,
                                     action, target, status, errorCode);
        }
    };
    const QString fallbackAction =
        batch ? QStringLiteral("command.batch") : QStringLiteral("command.submit");

    if (!m_manager) {
        audit(fallbackAction, QStringLiteral("command"), 503,
              QStringLiteral("subsystem_unavailable"));
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service domotique indisponible"),
                                   context.requestId);
    }

    // L'idempotence est contrôlée avant toute exécution et avant le contrôle
    // d'occupation. La clé est propre au jeton : un autre jeton avec la même
    // clé texte repasse donc par le contrôle d'occupation normal.
    const bool hasKey = context.hasIdempotencyKey();
    QByteArray fingerprint;
    if (hasKey) {
        fingerprint = IdempotencyStore::fingerprint(context.body);
        const IdempotencyStore::Lookup lookup = m_idempotency.lookup(
            context.identity.tokenId, context.idempotencyKey, fingerprint);
        if (lookup.outcome == IdempotencyStore::Outcome::Conflict) {
            audit(fallbackAction, QStringLiteral("command"), 409,
                  QStringLiteral("idempotency_conflict"));
            return ApiErrors::response(409, QStringLiteral("idempotency_conflict"),
                                       QStringLiteral("Même clé d'idempotence avec un autre corps"),
                                       context.requestId);
        }
        if (lookup.outcome == IdempotencyStore::Outcome::Hit) {
            return QHttpServerResponse(
                lookup.mimeType, lookup.body,
                static_cast<QHttpServerResponse::StatusCode>(lookup.httpStatus));
        }
    }

    // La réponse exacte (statut et corps brut d'origine) est conservée pour
    // le rejeu, qu'elle soit un succès ou une erreur.
    auto finalize = [this, &context, hasKey, &fingerprint](QHttpServerResponse response) {
        if (hasKey) {
            QByteArray mimeType = response.mimeType();
            if (mimeType.isEmpty())
                mimeType = QByteArrayLiteral("application/json");
            m_idempotency.store(context.identity.tokenId, context.idempotencyKey, fingerprint,
                                static_cast<int>(response.statusCode()), mimeType,
                                response.data());
        }
        return response;
    };

    QJsonObject body;
    if (!parseJsonObject(context.body, &body)) {
        audit(fallbackAction, QStringLiteral("command"), 422,
              QStringLiteral("validation_failed"));
        QJsonObject details;
        details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
        return finalize(ApiErrors::validationFailed(context.requestId, details));
    }

    const CommandManager::SubmitResult result =
        batch ? m_manager->submitBatch(body, context.identity.tokenId)
              : m_manager->submit(body, context.identity.tokenId);
    QHttpServerResponse response = submitResponse(result, context.requestId);
    const int status = static_cast<int>(response.statusCode());

    if (batch && result.ok) {
        // Une entrée par couple cible/action du lot.
        const QJsonArray items = body.value(QStringLiteral("items")).toArray();
        for (const QJsonValue &value : items) {
            const QJsonObject item = value.toObject();
            const QString deviceId =
                item.value(QStringLiteral("deviceId")).toString().trimmed();
            QString action = item.value(QStringLiteral("action")).toString().trimmed();
            if (action.isEmpty())
                action = QStringLiteral("command.batch");
            const QString target = deviceId.isEmpty()
                ? QStringLiteral("command")
                : QStringLiteral("device:") + deviceId;
            audit(action, target, status);
        }
    } else if (result.ok) {
        QString action = result.command.value(QStringLiteral("action")).toString();
        QString target = result.command.value(QStringLiteral("target")).toString();
        const QString deviceId =
            body.value(QStringLiteral("deviceId")).toString().trimmed();
        if (action.isEmpty())
            action = body.value(QStringLiteral("action")).toString().trimmed();
        if (action.isEmpty())
            action = fallbackAction;
        if (target.isEmpty()) {
            target = deviceId.isEmpty()
                ? QStringLiteral("command")
                : QStringLiteral("device:") + deviceId;
        }
        audit(action, target, status);
    } else {
        const QString deviceId =
            body.value(QStringLiteral("deviceId")).toString().trimmed();
        QString action = body.value(QStringLiteral("action")).toString().trimmed();
        if (action.isEmpty())
            action = fallbackAction;
        const QString target = batch
            ? QStringLiteral("batch")
            : (deviceId.isEmpty() ? QStringLiteral("command")
                                  : QStringLiteral("device:") + deviceId);
        audit(action, target, status, result.errorCode);
    }
    return finalize(std::move(response));
}

QHttpServerResponse CommandController::createCommand(const ApiRequestContext &context)
{
    return submitAction(context, false);
}

QHttpServerResponse CommandController::getCommand(const ApiRequestContext &context) const
{
    if (!m_manager) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service domotique indisponible"),
                                   context.requestId);
    }
    const QString commandId =
        context.pathParams.value(QStringLiteral("commandId")).trimmed();
    if (commandId.isEmpty())
        return ApiErrors::notFound(context.requestId);
    const QJsonObject command = m_manager->command(commandId, context.identity.tokenId);
    if (command.isEmpty())
        return ApiErrors::notFound(context.requestId);
    return QHttpServerResponse(command);
}

QHttpServerResponse CommandController::createBatch(const ApiRequestContext &context)
{
    return submitAction(context, true);
}
