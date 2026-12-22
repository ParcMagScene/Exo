#pragma once

#include "IdempotencyStore.h"

#include <QHttpServerResponse>

struct ApiRequestContext;
class AuditLog;
class CommandManager;
class HttpRouter;

// Routes des commandes (T-20, T-21, contrat API v1) :
//   POST /api/v1/commands                (pilotage) : envoyer une commande
//   GET  /api/v1/commands/{commandId}    (lecture)  : lire une commande
//   POST /api/v1/commands/batch          (pilotage) : envoyer un lot
//
// Les deux routes POST appliquent l'idempotence : même clé et même corps
// renvoient la même réponse ; même clé et autre corps donnent 409
// idempotency_conflict. Une clé appartient au jeton qui l'a envoyée.
class CommandController
{
public:
    explicit CommandController(CommandManager *manager = nullptr);

    void registerRoutes(HttpRouter &router);
    CommandManager *manager() const;
    void setAuditLog(AuditLog *auditLog);
    AuditLog *auditLog() const;
    IdempotencyStore *idempotencyStore();
    const IdempotencyStore *idempotencyStore() const;

    QHttpServerResponse createCommand(const ApiRequestContext &context);
    QHttpServerResponse getCommand(const ApiRequestContext &context) const;
    QHttpServerResponse createBatch(const ApiRequestContext &context);

private:
    QHttpServerResponse submitAction(const ApiRequestContext &context, bool batch);

    CommandManager *m_manager = nullptr;
    AuditLog *m_auditLog = nullptr;
    IdempotencyStore m_idempotency;
};
