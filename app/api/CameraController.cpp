#include "CameraController.h"

#include "ApiErrors.h"
#include "AuditLog.h"
#include "CameraAdapter.h"
#include "HttpRouter.h"
#include "StreamSessionManager.h"

#include <QHttpServerRequest>
#include <QJsonArray>
#include <QJsonObject>

namespace {

QString cameraTarget(const QString &cameraId)
{
    return cameraId.isEmpty() ? QStringLiteral("camera")
                              : QStringLiteral("camera:") + cameraId;
}

} // namespace

CameraController::CameraController(CameraAdapter *adapter)
    : m_adapter(adapter)
{
}

void CameraController::registerRoutes(HttpRouter &router)
{
    router.route(QStringLiteral("/api/v1/cameras"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return listCameras(context); });
    router.route(QStringLiteral("/api/v1/cameras/{cameraId}/snapshot"),
                 QHttpServerRequest::Method::Post, QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return createSnapshot(context); });
    router.route(QStringLiteral("/api/v1/cameras/{cameraId}/stream"),
                 QHttpServerRequest::Method::Post, QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return createStream(context); });
    router.route(QStringLiteral("/api/v1/cameras/{cameraId}/stream/{sessionId}"),
                 QHttpServerRequest::Method::Delete, QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return deleteStream(context); });
}

CameraAdapter *CameraController::adapter() const
{
    return m_adapter;
}

void CameraController::setStreamSessionManager(StreamSessionManager *manager)
{
    m_streamSessions = manager;
}

void CameraController::setAuditLog(AuditLog *auditLog)
{
    m_auditLog = auditLog;
}

void CameraController::recordStreamAudit(const ApiRequestContext &context,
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

QHttpServerResponse CameraController::listCameras(const ApiRequestContext &context) const
{
    Q_UNUSED(context);
    QJsonArray items;
    if (m_adapter) {
        for (const QJsonObject &camera : m_adapter->cameras())
            items.append(camera);
    }
    QJsonObject body;
    body.insert(QStringLiteral("items"), items);
    return QHttpServerResponse(body);
}

QHttpServerResponse CameraController::createSnapshot(const ApiRequestContext &context)
{
    const QString cameraId = context.pathParams.value(QStringLiteral("cameraId")).trimmed();
    if (cameraId.isEmpty() || !m_adapter)
        return ApiErrors::notFound(context.requestId);
    const QJsonObject camera = m_adapter->camera(cameraId);
    if (camera.isEmpty())
        return ApiErrors::notFound(context.requestId);

    // Caméra privée : rôle administration exigé, même avec lecture ou pilotage.
    if (camera.value(QStringLiteral("private")).toBool()
        && context.identity.role != QLatin1String("administration")) {
        return ApiErrors::response(
            403, QStringLiteral("camera_private"),
            QStringLiteral("Caméra privée : rôle administration exigé"),
            context.requestId);
    }
    if (!camera.value(QStringLiteral("online")).toBool())
        return ApiErrors::response(503, QStringLiteral("device_offline"),
                                   QStringLiteral("Appareil hors ligne"),
                                   context.requestId);

    QByteArray jpeg;
    if (!m_adapter->captureSnapshot(cameraId, &jpeg))
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Capture indisponible"),
                                   context.requestId);
    return QHttpServerResponse(QByteArrayLiteral("image/jpeg"), jpeg);
}

QHttpServerResponse CameraController::createStream(const ApiRequestContext &context)
{
    const QString cameraId = context.pathParams.value(QStringLiteral("cameraId")).trimmed();
    const QString target = cameraTarget(cameraId);
    const auto finish = [this, &context, &target](QHttpServerResponse response) {
        recordStreamAudit(context, QStringLiteral("camera.stream.open"), target, response);
        return response;
    };

    if (cameraId.isEmpty() || !m_adapter)
        return finish(ApiErrors::notFound(context.requestId));
    const QJsonObject camera = m_adapter->camera(cameraId);
    if (camera.isEmpty())
        return finish(ApiErrors::notFound(context.requestId));

    // Caméra privée : rôle administration exigé, même avec lecture ou pilotage.
    if (camera.value(QStringLiteral("private")).toBool()
        && context.identity.role != QLatin1String("administration")) {
        return finish(ApiErrors::response(
            403, QStringLiteral("camera_private"),
            QStringLiteral("Caméra privée : rôle administration exigé"),
            context.requestId));
    }
    if (!camera.value(QStringLiteral("online")).toBool()
        || !camera.value(QStringLiteral("streamAvailable")).toBool()) {
        return finish(ApiErrors::response(
            503, QStringLiteral("device_offline"), QStringLiteral("Appareil hors ligne"),
            context.requestId));
    }
    if (!m_streamSessions) {
        return finish(ApiErrors::response(
            503, QStringLiteral("subsystem_unavailable"),
            QStringLiteral("Service des sessions de flux indisponible"),
            context.requestId));
    }

    const StreamSessionManager::SourceResolver resolver =
        [this](const QString &id, QString *sourceUrl, QString *error) {
            return m_adapter && m_adapter->resolveStreamUrl(id, sourceUrl, error);
        };
    const StreamSessionManager::CreateResult result =
        m_streamSessions->create(cameraId, context.identity, resolver);
    switch (result.outcome) {
    case StreamSessionManager::Outcome::Created:
        return finish(QHttpServerResponse(result.session,
                                          QHttpServerResponse::StatusCode::Created));
    case StreamSessionManager::Outcome::LimitReached:
        return finish(ApiErrors::response(
            429, QStringLiteral("stream_limit_reached"), result.message, context.requestId,
            QJsonObject(), result.retryAfterSeconds));
    case StreamSessionManager::Outcome::Unavailable:
    default:
        return finish(ApiErrors::response(
            503, QStringLiteral("subsystem_unavailable"), result.message,
            context.requestId));
    }
}

QHttpServerResponse CameraController::deleteStream(const ApiRequestContext &context)
{
    const QString cameraId = context.pathParams.value(QStringLiteral("cameraId")).trimmed();
    const QString sessionId = context.pathParams.value(QStringLiteral("sessionId")).trimmed();
    const QString target = cameraTarget(cameraId);
    const auto finish = [this, &context, &target](QHttpServerResponse response) {
        recordStreamAudit(context, QStringLiteral("camera.stream.close"), target, response);
        return response;
    };

    if (!m_streamSessions || cameraId.isEmpty() || sessionId.isEmpty())
        return finish(ApiErrors::notFound(context.requestId));
    if (!m_streamSessions->close(cameraId, sessionId, context.identity.tokenId))
        return finish(ApiErrors::notFound(context.requestId));
    return finish(QHttpServerResponse(QHttpServerResponse::StatusCode::NoContent));
}
