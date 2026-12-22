#pragma once

#include <QHttpServerResponse>

#include <functional>

struct ApiRequestContext;
class AuditLog;
class EventBus;
class HttpRouter;
class IdempotencyStore;
class MacroExecutor;
class MacroStore;

// Routes des macros (T-24, contrat API v1) :
//   GET    /api/v1/macros                 (lecture)
//   POST   /api/v1/macros                 (administration, idempotence)
//   GET    /api/v1/macros/{macroId}       (lecture)
//   PATCH  /api/v1/macros/{macroId}       (administration)
//   DELETE /api/v1/macros/{macroId}       (administration)
//   POST   /api/v1/macros/{macroId}/run   (pilotage, X-Confirm si requis)
class MacroController
{
public:
    explicit MacroController(MacroStore *store = nullptr,
                             MacroExecutor *executor = nullptr,
                             EventBus *eventBus = nullptr,
                             IdempotencyStore *idempotency = nullptr);

    void registerRoutes(HttpRouter &router);
    MacroStore *store() const;
    MacroExecutor *executor() const;
    void setAuditLog(AuditLog *auditLog);
    AuditLog *auditLog() const;

    QHttpServerResponse listMacros(const ApiRequestContext &context) const;
    QHttpServerResponse createMacro(const ApiRequestContext &context);
    QHttpServerResponse getMacro(const ApiRequestContext &context) const;
    QHttpServerResponse updateMacro(const ApiRequestContext &context);
    QHttpServerResponse deleteMacro(const ApiRequestContext &context);
    QHttpServerResponse runMacro(const ApiRequestContext &context);

private:
    QHttpServerResponse executeIdempotent(const ApiRequestContext &context,
                                          const std::function<QHttpServerResponse()> &handler);
    void publishUpdated(const QJsonObject &macro);

    MacroStore *m_store = nullptr;
    MacroExecutor *m_executor = nullptr;
    EventBus *m_eventBus = nullptr;
    IdempotencyStore *m_idempotency = nullptr;
    AuditLog *m_auditLog = nullptr;
};
