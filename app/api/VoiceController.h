#pragma once

#include <QHttpServerResponse>
#include <QJsonObject>
#include <QString>

#include <optional>

class ApiRequestContext;
class AuditLog;
class HttpRouter;
class VoiceSessionManager;

// Routes des sessions micro (T-32, contrat API v1) :
//   POST   /api/v1/voice/sessions (pilotage, appareil panel)
//   GET    /api/v1/voice/sessions/{voiceSessionId} (pilotage, créateur)
//   DELETE /api/v1/voice/sessions/{voiceSessionId} (pilotage, créateur)
// Une session est réservée aux platines (deviceType "panel") et au rôle
// pilotage. Une seule session active par platine (409 conflict). Le jeton
// créateur est le seul à pouvoir lire ou arrêter la session. Le ticket voix
// et wsUrl ne sont jamais journalisés.
class VoiceController
{
public:
    explicit VoiceController(VoiceSessionManager *sessions = nullptr);

    void registerRoutes(HttpRouter &router);
    VoiceSessionManager *sessionManager() const;
    void setAuditLog(AuditLog *auditLog);

    QHttpServerResponse createSession(const ApiRequestContext &context);
    QHttpServerResponse getSession(const ApiRequestContext &context) const;
    QHttpServerResponse deleteSession(const ApiRequestContext &context);

private:
    bool requirePanel(const ApiRequestContext &context,
                      std::optional<QHttpServerResponse> *error) const;
    QHttpServerResponse validationError(const ApiRequestContext &context,
                                        const QJsonObject &details) const;
    void recordAudit(const ApiRequestContext &context,
                     const QString &action,
                     const QString &target,
                     const QHttpServerResponse &response) const;

    VoiceSessionManager *m_sessions = nullptr;
    AuditLog *m_auditLog = nullptr;
};
