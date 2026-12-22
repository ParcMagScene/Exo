#pragma once

#include <QHttpServerResponse>

#include <functional>

struct ApiRequestContext;
class AuditLog;
class EventBus;
class GroupExecutor;
class GroupStore;
class HttpRouter;
class IdempotencyStore;

// Routes des groupes d'appareils (T-23, contrat API v1) :
//   GET    /api/v1/groups                 (lecture)
//   POST   /api/v1/groups                 (administration, idempotence)
//   GET    /api/v1/groups/{groupId}       (lecture)
//   PATCH  /api/v1/groups/{groupId}       (administration)
//   DELETE /api/v1/groups/{groupId}       (administration)
//   POST   /api/v1/groups/{groupId}/run   (pilotage, X-Confirm si requis)
class GroupController
{
public:
    explicit GroupController(GroupStore *store = nullptr,
                             GroupExecutor *executor = nullptr,
                             EventBus *eventBus = nullptr,
                             IdempotencyStore *idempotency = nullptr);

    void registerRoutes(HttpRouter &router);
    GroupStore *store() const;
    GroupExecutor *executor() const;
    void setAuditLog(AuditLog *auditLog);
    AuditLog *auditLog() const;

    QHttpServerResponse listGroups(const ApiRequestContext &context) const;
    QHttpServerResponse createGroup(const ApiRequestContext &context);
    QHttpServerResponse getGroup(const ApiRequestContext &context) const;
    QHttpServerResponse updateGroup(const ApiRequestContext &context);
    QHttpServerResponse deleteGroup(const ApiRequestContext &context);
    QHttpServerResponse runGroup(const ApiRequestContext &context);

private:
    QHttpServerResponse executeIdempotent(const ApiRequestContext &context,
                                          const std::function<QHttpServerResponse()> &handler);
    void publishUpdated(const QJsonObject &group);

    GroupStore *m_store = nullptr;
    GroupExecutor *m_executor = nullptr;
    EventBus *m_eventBus = nullptr;
    IdempotencyStore *m_idempotency = nullptr;
    AuditLog *m_auditLog = nullptr;
};
