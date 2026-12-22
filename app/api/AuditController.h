#pragma once

#include <QHttpServerResponse>

class ApiRequestContext;
class AuditLog;
class HttpRouter;

// Route de consultation du journal d'audit (T-10, contrat API v1) :
//   GET /api/v1/audit (administration)
// Filtres : from, to, tokenId, target, result ; pagination page, limit.
// Aucun secret n'est renvoyé.
class AuditController
{
public:
    explicit AuditController(const AuditLog *auditLog = nullptr);

    void registerRoutes(HttpRouter &router);
    const AuditLog *auditLog() const;

private:
    QHttpServerResponse listAudit(const ApiRequestContext &context) const;

    const AuditLog *m_auditLog = nullptr;
};
