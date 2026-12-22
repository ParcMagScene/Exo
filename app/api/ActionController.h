#pragma once

#include <QHttpServerResponse>

class ApiRequestContext;
class ActionRegistry;
class HttpRouter;

// Route de lecture du catalogue d'actions (T-19, contrat API v1) :
//   GET /api/v1/actions (lecture), filtres targetType et q.
// Répond toujours 200 avec {items: [...]} au schéma ActionDefinition.
class ActionController
{
public:
    explicit ActionController(ActionRegistry *registry = nullptr);

    void registerRoutes(HttpRouter &router);
    ActionRegistry *registry() const;

    QHttpServerResponse listActions(const ApiRequestContext &context) const;

private:
    ActionRegistry *m_registry = nullptr;
};
