#include "MacroController.h"

#include "ApiErrors.h"
#include "AuditLog.h"
#include "EventBus.h"
#include "HttpRouter.h"
#include "IdempotencyStore.h"
#include "MacroExecutor.h"
#include "MacroStore.h"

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

MacroController::MacroController(MacroStore *store,
                                 MacroExecutor *executor,
                                 EventBus *eventBus,
                                 IdempotencyStore *idempotency)
    : m_store(store)
    , m_executor(executor)
    , m_eventBus(eventBus)
    , m_idempotency(idempotency)
{
}

MacroStore *MacroController::store() const
{
    return m_store;
}

MacroExecutor *MacroController::executor() const
{
    return m_executor;
}

void MacroController::setAuditLog(AuditLog *auditLog)
{
    m_auditLog = auditLog;
}

AuditLog *MacroController::auditLog() const
{
    return m_auditLog;
}

void MacroController::registerRoutes(HttpRouter &router)
{
    router.route(QStringLiteral("/api/v1/macros"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return listMacros(context); });
    router.route(QStringLiteral("/api/v1/macros"), QHttpServerRequest::Method::Post,
                 QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return createMacro(context); });
    router.route(QStringLiteral("/api/v1/macros/{macroId}"),
                 QHttpServerRequest::Method::Get, QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return getMacro(context); });
    router.route(QStringLiteral("/api/v1/macros/{macroId}"),
                 QHttpServerRequest::Method::Patch, QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return updateMacro(context); });
    router.route(QStringLiteral("/api/v1/macros/{macroId}"),
                 QHttpServerRequest::Method::Delete, QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return deleteMacro(context); });

    HttpRouter::Options runOptions;
    runOptions.pilotageRateLimit = true;
    router.route(QStringLiteral("/api/v1/macros/{macroId}/run"),
                 QHttpServerRequest::Method::Post, QStringLiteral("pilotage"),
                 [this](const ApiRequestContext &context) { return runMacro(context); },
                 runOptions);
}

void MacroController::publishUpdated(const QJsonObject &macro)
{
    if (m_eventBus)
        m_eventBus->publish(QStringLiteral("macros"), QStringLiteral("macros.updated"), macro);
}

QHttpServerResponse MacroController::executeIdempotent(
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

QHttpServerResponse MacroController::listMacros(const ApiRequestContext &context) const
{
    if (!m_store) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des macros indisponible"),
                                   context.requestId);
    }
    QJsonObject body;
    body.insert(QStringLiteral("items"), m_store->macrosJson());
    return QHttpServerResponse(body);
}

QHttpServerResponse MacroController::getMacro(const ApiRequestContext &context) const
{
    if (!m_store) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des macros indisponible"),
                                   context.requestId);
    }
    const QString macroId =
        context.pathParams.value(QStringLiteral("macroId")).trimmed();
    if (macroId.isEmpty())
        return ApiErrors::notFound(context.requestId);
    const QJsonObject macro = m_store->macro(macroId);
    if (macro.isEmpty())
        return ApiErrors::notFound(context.requestId);
    return QHttpServerResponse(macro);
}

QHttpServerResponse MacroController::createMacro(const ApiRequestContext &context)
{
    if (!m_store) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des macros indisponible"),
                                   context.requestId);
    }
    QHttpServerResponse response = executeIdempotent(context, [this, &context]() {
        QJsonObject body;
        if (!parseJsonObject(context.body, &body)) {
            QJsonObject details;
            details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
            return ApiErrors::validationFailed(context.requestId, details);
        }
        const MacroStore::Result result = m_store->create(body);
        if (!result.ok) {
            if (!result.details.isEmpty())
                return ApiErrors::validationFailed(context.requestId, result.details);
            return ApiErrors::response(500, QStringLiteral("internal_error"),
                                       QStringLiteral("Erreur interne"), context.requestId);
        }
        publishUpdated(result.macro);
        return QHttpServerResponse(result.macro,
                                   QHttpServerResponse::StatusCode::Created);
    });
    if (m_auditLog) {
        const QString macroId = responseStringField(response, QStringLiteral("macroId"));
        const QString target = macroId.isEmpty() ? QStringLiteral("macro")
                                                 : QStringLiteral("macro:") + macroId;
        m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                 context.identity.role, context.requestId,
                                 QStringLiteral("macro.create"), target,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
    }
    return response;
}

QHttpServerResponse MacroController::updateMacro(const ApiRequestContext &context)
{
    if (!m_store) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des macros indisponible"),
                                   context.requestId);
    }
    QHttpServerResponse response = executeIdempotent(context, [this, &context]() {
        const QString macroId =
            context.pathParams.value(QStringLiteral("macroId")).trimmed();
        if (macroId.isEmpty())
            return ApiErrors::notFound(context.requestId);
        QJsonObject body;
        if (!parseJsonObject(context.body, &body)) {
            QJsonObject details;
            details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
            return ApiErrors::validationFailed(context.requestId, details);
        }
        const MacroStore::Result result = m_store->update(macroId, body);
        if (!result.ok) {
            if (result.notFound)
                return ApiErrors::notFound(context.requestId);
            if (!result.details.isEmpty())
                return ApiErrors::validationFailed(context.requestId, result.details);
            return ApiErrors::response(500, QStringLiteral("internal_error"),
                                       QStringLiteral("Erreur interne"), context.requestId);
        }
        publishUpdated(result.macro);
        return QHttpServerResponse(result.macro);
    });
    if (m_auditLog) {
        const QString macroId =
            context.pathParams.value(QStringLiteral("macroId")).trimmed();
        const QString target = QStringLiteral("macro:") + macroId;
        m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                 context.identity.role, context.requestId,
                                 QStringLiteral("macro.update"), target,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
    }
    return response;
}

QHttpServerResponse MacroController::deleteMacro(const ApiRequestContext &context)
{
    if (!m_store) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des macros indisponible"),
                                   context.requestId);
    }
    QHttpServerResponse response = executeIdempotent(context, [this, &context]() {
        const QString macroId =
            context.pathParams.value(QStringLiteral("macroId")).trimmed();
        if (macroId.isEmpty())
            return ApiErrors::notFound(context.requestId);
        const MacroStore::Result result = m_store->remove(macroId);
        if (!result.ok) {
            if (result.notFound)
                return ApiErrors::notFound(context.requestId);
            return ApiErrors::response(500, QStringLiteral("internal_error"),
                                       QStringLiteral("Erreur interne"), context.requestId);
        }
        publishUpdated(result.macro);
        return QHttpServerResponse(QHttpServerResponse::StatusCode::NoContent);
    });
    if (m_auditLog) {
        const QString macroId =
            context.pathParams.value(QStringLiteral("macroId")).trimmed();
        const QString target = QStringLiteral("macro:") + macroId;
        m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                 context.identity.role, context.requestId,
                                 QStringLiteral("macro.delete"), target,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
    }
    return response;
}

QHttpServerResponse MacroController::runMacro(const ApiRequestContext &context)
{
    if (!m_store) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des macros indisponible"),
                                   context.requestId);
    }
    const QString macroId =
        context.pathParams.value(QStringLiteral("macroId")).trimmed();
    if (macroId.isEmpty())
        return ApiErrors::notFound(context.requestId);
    const QJsonObject macro = m_store->macro(macroId);
    if (macro.isEmpty())
        return ApiErrors::notFound(context.requestId);

    // Confirmation obligatoire pour une macro à risque. Contrôlée avant
    // l'idempotence : un rejeu sans en-tête ne contourne pas X-Confirm.
    if (macro.value(QStringLiteral("requiresConfirmation")).toBool() && !context.confirmed) {
        if (m_auditLog) {
            m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                     context.identity.role, context.requestId,
                                     QStringLiteral("run"),
                                     QStringLiteral("macro:") + macroId, 422,
                                     QStringLiteral("confirmation_required"));
        }
        return ApiErrors::response(
            422, QStringLiteral("confirmation_required"),
            QStringLiteral("En-tête X-Confirm: true obligatoire pour cette macro"),
            context.requestId);
    }

    QHttpServerResponse response = executeIdempotent(context, [this, &context, &macro]() {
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
            m_executor->run(macro, context.identity.tokenId);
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
                                 QStringLiteral("macro:") + macroId,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
    }
    return response;
}
