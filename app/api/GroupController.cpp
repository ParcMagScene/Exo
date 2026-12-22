#include "GroupController.h"

#include "ApiErrors.h"
#include "AuditLog.h"
#include "EventBus.h"
#include "GroupExecutor.h"
#include "GroupStore.h"
#include "HttpRouter.h"
#include "IdempotencyStore.h"

#include <QHttpServerRequest>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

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

QString responseStringField(const QHttpServerResponse &response, const QString &key)
{
    const QJsonDocument document = QJsonDocument::fromJson(response.data());
    if (!document.isObject())
        return QString();
    return document.object().value(key).toString();
}

} // namespace

GroupController::GroupController(GroupStore *store,
                                 GroupExecutor *executor,
                                 EventBus *eventBus,
                                 IdempotencyStore *idempotency)
    : m_store(store)
    , m_executor(executor)
    , m_eventBus(eventBus)
    , m_idempotency(idempotency)
{
}

GroupStore *GroupController::store() const
{
    return m_store;
}

GroupExecutor *GroupController::executor() const
{
    return m_executor;
}

void GroupController::setAuditLog(AuditLog *auditLog)
{
    m_auditLog = auditLog;
}

AuditLog *GroupController::auditLog() const
{
    return m_auditLog;
}

void GroupController::registerRoutes(HttpRouter &router)
{
    router.route(QStringLiteral("/api/v1/groups"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return listGroups(context); });
    router.route(QStringLiteral("/api/v1/groups"), QHttpServerRequest::Method::Post,
                 QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return createGroup(context); });
    router.route(QStringLiteral("/api/v1/groups/{groupId}"),
                 QHttpServerRequest::Method::Get, QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return getGroup(context); });
    router.route(QStringLiteral("/api/v1/groups/{groupId}"),
                 QHttpServerRequest::Method::Patch, QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return updateGroup(context); });
    router.route(QStringLiteral("/api/v1/groups/{groupId}"),
                 QHttpServerRequest::Method::Delete, QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return deleteGroup(context); });

    HttpRouter::Options runOptions;
    runOptions.pilotageRateLimit = true;
    router.route(QStringLiteral("/api/v1/groups/{groupId}/run"),
                 QHttpServerRequest::Method::Post, QStringLiteral("pilotage"),
                 [this](const ApiRequestContext &context) { return runGroup(context); },
                 runOptions);
}

void GroupController::publishUpdated(const QJsonObject &group)
{
    if (m_eventBus)
        m_eventBus->publish(QStringLiteral("groups"), QStringLiteral("groups.updated"), group);
}

QHttpServerResponse GroupController::executeIdempotent(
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
        m_idempotency->store(context.identity.tokenId, context.idempotencyKey, fingerprint,
                             static_cast<int>(response.statusCode()), response.mimeType(),
                             response.data());
    }
    return response;
}

QHttpServerResponse GroupController::listGroups(const ApiRequestContext &context) const
{
    if (!m_store) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des groupes indisponible"),
                                   context.requestId);
    }
    QJsonObject body;
    body.insert(QStringLiteral("items"), m_store->groupsJson());
    return QHttpServerResponse(body);
}

QHttpServerResponse GroupController::getGroup(const ApiRequestContext &context) const
{
    if (!m_store) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des groupes indisponible"),
                                   context.requestId);
    }
    const QString groupId =
        context.pathParams.value(QStringLiteral("groupId")).trimmed();
    if (groupId.isEmpty())
        return ApiErrors::notFound(context.requestId);
    const QJsonObject group = m_store->group(groupId);
    if (group.isEmpty())
        return ApiErrors::notFound(context.requestId);
    return QHttpServerResponse(group);
}

QHttpServerResponse GroupController::createGroup(const ApiRequestContext &context)
{
    if (!m_store) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des groupes indisponible"),
                                   context.requestId);
    }
    QHttpServerResponse response = executeIdempotent(context, [this, &context]() {
        QJsonObject body;
        if (!parseJsonObject(context.body, &body)) {
            QJsonObject details;
            details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
            return ApiErrors::validationFailed(context.requestId, details);
        }
        const GroupStore::Result result = m_store->create(body);
        if (!result.ok) {
            if (!result.details.isEmpty())
                return ApiErrors::validationFailed(context.requestId, result.details);
            return ApiErrors::response(500, QStringLiteral("internal_error"),
                                       QStringLiteral("Erreur interne"), context.requestId);
        }
        publishUpdated(result.group);
        return QHttpServerResponse(result.group,
                                   QHttpServerResponse::StatusCode::Created);
    });
    if (m_auditLog) {
        const QString groupId = responseStringField(response, QStringLiteral("groupId"));
        const QString target = groupId.isEmpty() ? QStringLiteral("group")
                                                 : QStringLiteral("group:") + groupId;
        m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                 context.identity.role, context.requestId,
                                 QStringLiteral("group.create"), target,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
    }
    return response;
}

QHttpServerResponse GroupController::updateGroup(const ApiRequestContext &context)
{
    if (!m_store) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des groupes indisponible"),
                                   context.requestId);
    }
    QHttpServerResponse response = executeIdempotent(context, [this, &context]() {
        const QString groupId =
            context.pathParams.value(QStringLiteral("groupId")).trimmed();
        if (groupId.isEmpty())
            return ApiErrors::notFound(context.requestId);
        QJsonObject body;
        if (!parseJsonObject(context.body, &body)) {
            QJsonObject details;
            details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
            return ApiErrors::validationFailed(context.requestId, details);
        }
        const GroupStore::Result result = m_store->update(groupId, body);
        if (!result.ok) {
            if (result.notFound)
                return ApiErrors::notFound(context.requestId);
            if (!result.details.isEmpty())
                return ApiErrors::validationFailed(context.requestId, result.details);
            return ApiErrors::response(500, QStringLiteral("internal_error"),
                                       QStringLiteral("Erreur interne"), context.requestId);
        }
        publishUpdated(result.group);
        return QHttpServerResponse(result.group);
    });
    if (m_auditLog) {
        const QString groupId =
            context.pathParams.value(QStringLiteral("groupId")).trimmed();
        const QString target = QStringLiteral("group:") + groupId;
        m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                 context.identity.role, context.requestId,
                                 QStringLiteral("group.update"), target,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
    }
    return response;
}

QHttpServerResponse GroupController::deleteGroup(const ApiRequestContext &context)
{
    if (!m_store) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des groupes indisponible"),
                                   context.requestId);
    }
    QHttpServerResponse response = executeIdempotent(context, [this, &context]() {
        const QString groupId =
            context.pathParams.value(QStringLiteral("groupId")).trimmed();
        if (groupId.isEmpty())
            return ApiErrors::notFound(context.requestId);
        const GroupStore::Result result = m_store->remove(groupId);
        if (!result.ok) {
            if (result.notFound)
                return ApiErrors::notFound(context.requestId);
            return ApiErrors::response(500, QStringLiteral("internal_error"),
                                       QStringLiteral("Erreur interne"), context.requestId);
        }
        publishUpdated(result.group);
        return QHttpServerResponse(QHttpServerResponse::StatusCode::NoContent);
    });
    if (m_auditLog) {
        const QString groupId =
            context.pathParams.value(QStringLiteral("groupId")).trimmed();
        const QString target = QStringLiteral("group:") + groupId;
        m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                 context.identity.role, context.requestId,
                                 QStringLiteral("group.delete"), target,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
    }
    return response;
}

QHttpServerResponse GroupController::runGroup(const ApiRequestContext &context)
{
    if (!m_store) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des groupes indisponible"),
                                   context.requestId);
    }
    const QString groupId =
        context.pathParams.value(QStringLiteral("groupId")).trimmed();
    if (groupId.isEmpty())
        return ApiErrors::notFound(context.requestId);
    const QJsonObject group = m_store->group(groupId);
    if (group.isEmpty())
        return ApiErrors::notFound(context.requestId);

    // Confirmation obligatoire pour un groupe à risque. Contrôlée avant
    // l'idempotence : un rejeu sans en-tête ne contourne pas X-Confirm.
    if (group.value(QStringLiteral("requiresConfirmation")).toBool() && !context.confirmed) {
        if (m_auditLog) {
            m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                     context.identity.role, context.requestId,
                                     QStringLiteral("run"),
                                     QStringLiteral("group:") + groupId, 422,
                                     QStringLiteral("confirmation_required"));
        }
        return ApiErrors::response(
            422, QStringLiteral("confirmation_required"),
            QStringLiteral("En-tête X-Confirm: true obligatoire pour ce groupe"),
            context.requestId);
    }

    QHttpServerResponse response = executeIdempotent(context, [this, &context, &group]() {
        if (!m_executor) {
            return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                       QStringLiteral("Service domotique indisponible"),
                                       context.requestId);
        }

        // Corps facultatif : objet JSON avec params facultatif objet.
        QJsonObject requestObject;
        if (!context.body.trimmed().isEmpty()) {
            QJsonParseError error;
            const QJsonDocument document = QJsonDocument::fromJson(context.body, &error);
            if (error.error != QJsonParseError::NoError || !document.isObject()) {
                QJsonObject details;
                details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
                return ApiErrors::validationFailed(context.requestId, details);
            }
            requestObject = document.object();
        }
        const QJsonValue paramsValue = requestObject.value(QStringLiteral("params"));
        if (!paramsValue.isUndefined() && !paramsValue.isNull() && !paramsValue.isObject()) {
            QJsonObject details;
            details.insert(QStringLiteral("params"), QStringLiteral("Objet attendu"));
            return ApiErrors::validationFailed(context.requestId, details);
        }

        const CommandManager::SubmitResult result =
            m_executor->run(group, context.identity.tokenId);
        if (!result.ok) {
            return ApiErrors::response(result.httpStatus, result.errorCode,
                                       result.errorMessage, context.requestId,
                                       result.details);
        }
        return QHttpServerResponse(result.command,
                                   QHttpServerResponse::StatusCode::Accepted);
    });
    if (m_auditLog) {
        m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                 context.identity.role, context.requestId,
                                 QStringLiteral("run"),
                                 QStringLiteral("group:") + groupId,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
    }
    return response;
}
