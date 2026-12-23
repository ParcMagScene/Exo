#include "VoiceController.h"

#include "ApiErrors.h"
#include "AuditLog.h"
#include "HttpRouter.h"
#include "VoiceAudioStore.h"
#include "VoiceSessionManager.h"

#include <QHttpServerRequest>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>

namespace {

constexpr int kMaxDeviceNameLength = 80;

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
    HttpRouter::Options createOptions;
    createOptions.pilotageRateLimit = true;
    router.route(QStringLiteral("/api/v1/voice/sessions"),
                 QHttpServerRequest::Method::Post, QStringLiteral("pilotage"),
                 [this](const ApiRequestContext &context) {
                     return createSession(context);
                 },
                 createOptions);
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
    router.route(QStringLiteral("/api/v1/voice/audio/{audioId}"),
                 QHttpServerRequest::Method::Get, QStringLiteral("pilotage"),
                 [this](const ApiRequestContext &context) {
                     return getAudio(context);
                 });
}

VoiceSessionManager *VoiceController::sessionManager() const
{
    return m_sessions;
}

void VoiceController::setAudioStore(VoiceAudioStore *audioStore)
{
    m_audioStore = audioStore;
}

VoiceAudioStore *VoiceController::audioStore() const
{
    return m_audioStore;
}

void VoiceController::setAuditLog(AuditLog *auditLog)
{
    m_auditLog = auditLog;
}

QHttpServerResponse VoiceController::panelRequired(
    const ApiRequestContext &context) const
{
    return ApiErrors::response(
        403, QStringLiteral("panel_required"),
        QStringLiteral("Session micro réservée aux appareils de type panel"),
        context.requestId);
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

    if (context.identity.deviceType != QLatin1String("panel"))
        return finish(QStringLiteral("voice"), panelRequired(context));

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(context.body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        QJsonObject details;
        details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
        return finish(QStringLiteral("voice"),
                      ApiErrors::validationFailed(context.requestId, details));
    }

    const QJsonObject body = document.object();
    QJsonObject details;
    const QJsonValue deviceNameValue = body.value(QStringLiteral("deviceName"));
    if (!body.contains(QStringLiteral("deviceName"))) {
        details.insert(QStringLiteral("deviceName"), QStringLiteral("Champ obligatoire"));
    } else if (!deviceNameValue.isString()) {
        details.insert(QStringLiteral("deviceName"), QStringLiteral("Chaîne attendue"));
    } else {
        const QString deviceName = deviceNameValue.toString().trimmed();
        if (deviceName.isEmpty() || deviceName.size() > kMaxDeviceNameLength) {
            details.insert(QStringLiteral("deviceName"),
                           QStringLiteral("Nom d'appareil invalide (1 à 80 caractères)"));
        }
    }

    if (body.contains(QStringLiteral("language"))
        && !body.value(QStringLiteral("language")).isString()) {
        details.insert(QStringLiteral("language"), QStringLiteral("Chaîne attendue"));
    }

    if (body.contains(QStringLiteral("mode"))) {
        const QJsonValue modeValue = body.value(QStringLiteral("mode"));
        if (!modeValue.isString()
            || modeValue.toString() != QLatin1String("push_to_talk")) {
            details.insert(QStringLiteral("mode"),
                           QStringLiteral("Mode invalide (push_to_talk attendu)"));
        }
    }

    if (!details.isEmpty()) {
        return finish(QStringLiteral("voice"),
                      ApiErrors::validationFailed(context.requestId, details));
    }

    if (!m_sessions) {
        return finish(QStringLiteral("voice"),
                      ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                          QStringLiteral("Service des sessions micro indisponible"),
                                          context.requestId));
    }

    const VoiceSessionManager::CreateResult result =
        m_sessions->create(context.identity);
    switch (result.outcome) {
    case VoiceSessionManager::Outcome::Created:
        return finish(voiceTarget(result.voiceSessionId),
                      QHttpServerResponse(result.session,
                                          QHttpServerResponse::StatusCode::Created));
    case VoiceSessionManager::Outcome::Conflict:
        return finish(QStringLiteral("voice"),
                      ApiErrors::response(409, QStringLiteral("conflict"),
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
    if (context.identity.deviceType != QLatin1String("panel"))
        return panelRequired(context);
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

    if (context.identity.deviceType != QLatin1String("panel"))
        return finish(panelRequired(context));

    if (voiceSessionId.isEmpty() || !m_sessions)
        return finish(ApiErrors::notFound(context.requestId));
    if (!m_sessions->close(voiceSessionId, context.identity.tokenId,
                           QStringLiteral("cancelled"))) {
        return finish(ApiErrors::notFound(context.requestId));
    }
    return finish(QHttpServerResponse(QHttpServerResponse::StatusCode::NoContent));
}

QHttpServerResponse VoiceController::getAudio(const ApiRequestContext &context) const
{
    const QString audioId =
        context.pathParams.value(QStringLiteral("audioId")).trimmed();
    if (audioId.isEmpty() || !m_audioStore)
        return ApiErrors::notFound(context.requestId);

    QByteArray bytes;
    if (!m_audioStore->get(audioId, context.identity.tokenId, &bytes))
        return ApiErrors::notFound(context.requestId);
    return QHttpServerResponse(QByteArrayLiteral("audio/wav"), bytes);
}
