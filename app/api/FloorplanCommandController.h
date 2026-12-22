#pragma once

#include <QHttpServerResponse>

#include <functional>
#include <memory>

struct ApiRequestContext;
class AuditLog;
class CommandManager;
class FloorPlanController;
class FloorplanAdapter;
class HouseAdapter;
class HttpRouter;
class IdempotencyStore;

// Commandes du plan 2D (T-25, contrat API v1) :
//   POST /api/v1/floorplan/commands (pilotage, idempotence)
//
// Seule voie de modification du plan. Chaque commande porte expectedVersion,
// comparée à Floorplan.version ; une mauvaise version donne 409
// version_conflict. Actions : createItem, updateItem, deleteItem, applyScene.
// Les modifications passent par FloorPlanController (actions annulables) et
// publient floorplan.updated, floorplan.item.changed ou floorplan.item.removed.
class FloorplanCommandController
{
public:
    explicit FloorplanCommandController(FloorplanAdapter *adapter = nullptr,
                                        HouseAdapter *houseAdapter = nullptr,
                                        IdempotencyStore *idempotency = nullptr,
                                        CommandManager *commandManager = nullptr);
    ~FloorplanCommandController();

    void registerRoutes(HttpRouter &router);
    void setAuditLog(AuditLog *auditLog);
    AuditLog *auditLog() const;
    FloorPlanController *floorPlanController() const;

    QHttpServerResponse createFloorplanCommand(const ApiRequestContext &context);

private:
    QHttpServerResponse executeIdempotent(const ApiRequestContext &context,
                                          const std::function<QHttpServerResponse()> &handler);

    FloorplanAdapter *m_adapter = nullptr;
    HouseAdapter *m_houseAdapter = nullptr;
    IdempotencyStore *m_idempotency = nullptr;
    CommandManager *m_commandManager = nullptr;
    AuditLog *m_auditLog = nullptr;
    std::unique_ptr<FloorPlanController> m_controller;
};
