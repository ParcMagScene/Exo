#include "VoiceController.h"

#include "ApiErrors.h"
#include "AuditLog.h"
#include "HttpRouter.h"
#include "VoiceSessionManager.h"

#include <QHttpServerRequest>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>

namespace {

constexpr int kMaxDeviceNameLength = 80;
constexpr int kMaxLanguageLength = 64;

QString voiceTarget(const QString &voiceSessionId)
{
    return voiceSessionId.isEmpty() ? QStringLiteral("voice")
                                   : QStringLiteral("voice:") + voiceSessionId;
}

} // namespace

VoiceController::VoiceController(VoiceSessionManager *sessions)
    : m_sessions(sessions)
{
}

void VoiceController::registerRoutes(HttpRouter &router)
{
    router.route(QStringLiteral("/api/v1/voice/sessions"),
                 QHttpServerRequest::Method::Post, QStringLiteral("pilotage"),
                 [this](const ApiRequestContext &context) {
                     return createSession(context);
                 });
    router.route(QStringLiteral("/api/v1/voice/sessions/{voiceSessionId}"),
                 QHttpServerRequest::Method::Get, QStringLiteral("pilotage"),
                 [this](const ApiRequestContext &context) {
                     return getSession(context);
                 });
    router.route(QStringLiteral("/api/v1/voice/sessions/{voiceSessionId}"),
                 QHttpServerRequest::Method::Delete, QStringLiteral("pilotage"),
                 [this](const ApiRequestContext &context) {
                     return deleteSession(context);
                 });
}

VoiceSessionManager *VoiceController::sessionManager() const
{
    return m_sessions;
}

void VoiceController::setAuditLog(AuditLog *auditLog)
{
    m_auditLog = auditLog;
}

bool VoiceController::requirePanel(
    const ApiRequestContext &context,
    std::optional<QHttpServerResponse> *error) const
{
    if (context.identity.deviceType == QLatin1String("panel"))
        return true;
    if (error) {
        *error = ApiErrors::response(
            403, QStringLiteral("panel_required"),
            QStringLiteral("Session micro réservée aux appareils de type panel"),
            context.requestId);
    }
    return false;
}

QHttpServerResponse VoiceController::validationError(const ApiRequestContext &context,
                                                     const QJsonObject &details) const
{
    return ApiErrors::validationFailed(context.requestId, details);
}

void VoiceController::recordAudit(const ApiRequestContext &context,
                                  const QString &action,
                                  const QString &target,
                                  const QHttpServerResponse &response) const
{
    if (!m_auditLog)
        return;
    m_auditLog->recordAction(context.identity.tokenId,
                             context.identity.deviceName,
                             context.identity.role,
                             context.requestId,
                             action,
                             target,
                             static_cast<int>(response.statusCode()),
                             AuditLog::errorCodeFromResponseBody(response.data()));
}

QHttpServerResponse VoiceController::createSession(const ApiRequestContext &context)
{
    const auto finish = [this, &context](const QString &target,
                                         QHttpServerResponse response) {
        recordAudit(context, QStringLiteral("voice.session.open"), target, response);
        return response;
    };

    std::optional<QHttpServerResponse> panelError;
    if (!requirePanel(context, &panelError))
        return finish(QStringLiteral("voice"), std::move(*panelError));

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(context.body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        QJsonObject details;
        details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
        return finish(QStringLiteral("voice"), validationError(context, details));
    }

    const QJsonObject body = document.object();
    QJsonObject details;
    QString deviceName;
    const QJsonValue deviceNameValue = body.value(QStringLiteral("deviceName"));
    if (!body.contains(QStringLiteral("deviceName"))) {
        details.insert(QStringLiteral("deviceName"), QStringLiteral("Champ obligatoire"));
    } else if (!deviceNameValue.isString()) {
        details.insert(QStringLiteral("deviceName"), QStringLiteral("Chaîne attendue"));
    } else {
        deviceName = deviceNameValue.toString().trimmed();
        if (deviceName.isEmpty() || deviceName.size() > kMaxDeviceNameLength) {
            details.insert(QStringLiteral("deviceName"),
                           QStringLiteral("Nom d'appareil invalide (1 à 80 caractères)"));
        }
    }

    QString language = QStringLiteral("fr-FR");
    if (body.contains(QStringLiteral("language"))) {
        const QJsonValue value = body.value(QStringLiteral("language"));
        if (!value.isString()) {
            details.insert(QStringLiteral("language"), QStringLiteral("Chaîne attendue"));
        } else {
            language = value.toString().trimmed();
            if (language.isEmpty() || language.size() > kMaxLanguageLength) {
                details.insert(QStringLiteral("language"),
                               QStringLiteral("Langue invalide"));
            }
        }
    }

    QString mode = QStringLiteral("push_to_talk");
    if (body.contains(QStringLiteral("mode"))) {
        const QJsonValue value = body.value(QStringLiteral("mode"));
        if (!value.isString() || value.toString() != QLatin1String("push_to_talk")) {
            details.insert(QStringLiteral("mode"),
                           QStringLiteral("Mode invalide (push_to_talk attendu)"));
        }
    }

    if (!details.isEmpty())
        return finish(QStringLiteral("voice"), validationError(context, details));

    if (!m_sessions) {
        return finish(QStringLiteral("voice"),
                      ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                          QStringLiteral("Service des sessions micro indisponible"),
                                          context.requestId));
    }

    const VoiceSessionManager::CreateResult result =
        m_sessions->create(context.identity, deviceName, language, mode);
    const QString target = voiceTarget(result.voiceSessionId);
    switch (result.outcome) {
    case VoiceSessionManager::Outcome::Created:
        return finish(target,
                      QHttpServerResponse(result.session,
                                          QHttpServerResponse::StatusCode::Created));
    case VoiceSessionManager::Outcome::Conflict:
        return finish(QStringLiteral("voice"),
                      ApiErrors::response(409, QStringLiteral("conflict"),
                                          result.message, context.requestId));
    case VoiceSessionManager::Outcome::PanelRequired:
        return finish(QStringLiteral("voice"),
                      ApiErrors::response(403, QStringLiteral("panel_required"),
                                          result.message, context.requestId));
    case VoiceSessionManager::Outcome::Unavailable:
    default:
        return finish(QStringLiteral("voice"),
                      ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                          result.message, context.requestId));
    }
}

QHttpServerResponse VoiceController::getSession(const ApiRequestContext &context) const
{
    const QString voiceSessionId =
        context.pathParams.value(QStringLiteral("voiceSessionId")).trimmed();
    if (voiceSessionId.isEmpty())
        return ApiErrors::notFound(context.requestId);

    std::optional<QHttpServerResponse> panelError;
    if (!requirePanel(context, &panelError))
        return std::move(*panelError);

    if (!m_sessions) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des sessions micro indisponible"),
                                   context.requestId);
    }

    bool found = false;
    const QJsonObject session =
        m_sessions->sessionJson(voiceSessionId, context.identity.tokenId, &found);
    if (!found)
        return ApiErrors::notFound(context.requestId);
    return QHttpServerResponse(session);
}

QHttpServerResponse VoiceController::deleteSession(const ApiRequestContext &context)
{
    const QString voiceSessionId =
        context.pathParams.value(QStringLiteral("voiceSessionId")).trimmed();
    const QString target = voiceTarget(voiceSessionId);
    const auto finish = [this, &context, &target](QHttpServerResponse response) {
        recordAudit(context, QStringLiteral("voice.session.close"), target, response);
        return response;
    };

    std::optional<QHttpServerResponse> panelError;
    if (!requirePanel(context, &panelError))
        return finish(std::move(*panelError));

    if (voiceSessionId.isEmpty() || !m_sessions)
        return finish(ApiErrors::notFound(context.requestId));
    if (!m_sessions->close(voiceSessionId, context.identity.tokenId,
                           QStringLiteral("cancelled"))) {
        return finish(ApiErrors::notFound(context.requestId));
    }
    return finish(QHttpServerResponse(QHttpServerResponse::StatusCode::NoContent));
}
