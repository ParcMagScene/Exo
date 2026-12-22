#pragma once

#include <QHttpServerResponse>

struct ApiRequestContext;
class CommandManager;
class HttpRouter;

// Routes des commandes (T-20, contrat API v1) :
//   POST /api/v1/commands                (pilotage) : envoyer une commande
//   GET  /api/v1/commands/{commandId}    (lecture)  : lire une commande
//   POST /api/v1/commands/batch          (pilotage) : envoyer un lot
class CommandController
{
public:
    explicit CommandController(CommandManager *manager = nullptr);

    void registerRoutes(HttpRouter &router);
    CommandManager *manager() const;

    QHttpServerResponse createCommand(const ApiRequestContext &context) const;
    QHttpServerResponse getCommand(const ApiRequestContext &context) const;
    QHttpServerResponse createBatch(const ApiRequestContext &context) const;

private:
    CommandManager *m_manager = nullptr;
};
