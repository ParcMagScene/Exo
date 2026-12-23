#pragma once

#include <QHttpServerResponse>
#include <QString>

class ApiRequestContext;
class AuditLog;
class HttpRouter;
class VoiceAudioStore;
class VoiceSessionManager;

// Routes des sessions micro (T-32, contrat API v1) :
//   POST   /api/v1/voice/sessions (pilotage, appareil panel)
//   GET    /api/v1/voice/sessions/{voiceSessionId} (pilotage, créateur)
//   DELETE /api/v1/voice/sessions/{voiceSessionId} (pilotage, créateur)
//   GET    /api/v1/voice/audio/{audioId} (pilotage, jeton propriétaire)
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
    void setAudioStore(VoiceAudioStore *audioStore);
    VoiceAudioStore *audioStore() const;
    void setAuditLog(AuditLog *auditLog);

    QHttpServerResponse createSession(const ApiRequestContext &context);
    QHttpServerResponse getSession(const ApiRequestContext &context) const;
    QHttpServerResponse deleteSession(const ApiRequestContext &context);
    QHttpServerResponse getAudio(const ApiRequestContext &context) const;

private:
    QHttpServerResponse panelRequired(const ApiRequestContext &context) const;
    void recordAudit(const ApiRequestContext &context,
                     const QString &action,
                     const QString &target,
                     const QHttpServerResponse &response) const;

    VoiceSessionManager *m_sessions = nullptr;
    VoiceAudioStore *m_audioStore = nullptr;
    AuditLog *m_auditLog = nullptr;
};
