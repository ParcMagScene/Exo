#pragma once

#include <QHttpServerResponse>

class ApiRequestContext;
class AuditLog;
class CameraAdapter;
class HttpRouter;
class StreamSessionManager;

// Routes des caméras (T-16 et T-29, contrat API v1) :
//   GET    /api/v1/cameras (lecture)
//   POST   /api/v1/cameras/{cameraId}/snapshot (lecture, JPEG)
//   POST   /api/v1/cameras/{cameraId}/stream (lecture)
//   DELETE /api/v1/cameras/{cameraId}/stream/{sessionId} (lecture)
// La liste renvoie {items: [...]} au schéma Camera. Les sessions de flux
// sont courtes (60 s), limitées par caméra et par appareil, et journalisées
// sans adresse de flux ni identifiant de session.
class CameraController
{
public:
    explicit CameraController(CameraAdapter *adapter = nullptr);

    void registerRoutes(HttpRouter &router);
    CameraAdapter *adapter() const;

    void setStreamSessionManager(StreamSessionManager *manager);
    void setAuditLog(AuditLog *auditLog);

    QHttpServerResponse listCameras(const ApiRequestContext &context) const;
    QHttpServerResponse createSnapshot(const ApiRequestContext &context);
    QHttpServerResponse createStream(const ApiRequestContext &context);
    QHttpServerResponse deleteStream(const ApiRequestContext &context);

private:
    void recordStreamAudit(const ApiRequestContext &context,
                           const QString &action,
                           const QString &target,
                           const QHttpServerResponse &response) const;

    CameraAdapter *m_adapter = nullptr;
    StreamSessionManager *m_streamSessions = nullptr;
    AuditLog *m_auditLog = nullptr;
};
