#include "CommandController.h"

#include "ApiErrors.h"
#include "CommandManager.h"
#include "HttpRouter.h"

#include <QHttpServerRequest>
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

QHttpServerResponse CommandController::createCommand(const ApiRequestContext &context) const
{
    if (!m_manager) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service domotique indisponible"),
                                   context.requestId);
    }
    QJsonObject body;
    if (!parseJsonObject(context.body, &body)) {
        QJsonObject details;
        details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
        return ApiErrors::validationFailed(context.requestId, details);
    }
    return submitResponse(m_manager->submit(body, context.identity.tokenId),
                          context.requestId);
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

QHttpServerResponse CommandController::createBatch(const ApiRequestContext &context) const
{
    if (!m_manager) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service domotique indisponible"),
                                   context.requestId);
    }
    QJsonObject body;
    if (!parseJsonObject(context.body, &body)) {
        QJsonObject details;
        details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
        return ApiErrors::validationFailed(context.requestId, details);
    }
    return submitResponse(m_manager->submitBatch(body, context.identity.tokenId),
                          context.requestId);
}
