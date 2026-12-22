#pragma once

#include <QHttpServerResponse>

class ApiRequestContext;
class AuditLog;
class CommandManager;
class HouseAdapter;
class HttpRouter;
class IdempotencyStore;

// Routes de la maison (T-15, T-22, contrat API v1) :
//   GET  /api/v1/rooms              (lecture)
//   GET  /api/v1/devices            (lecture, filtres et pagination)
//   GET  /api/v1/devices/{deviceId} (lecture)
//   GET  /api/v1/scenes             (lecture)
//   POST /api/v1/scenes/{sceneId}/run (pilotage, X-Confirm pour scène à risque)
// Les données viennent de HouseAdapter (service domotique existant lu en
// lecture seule). Si le service n'a pas encore fourni l'état, les routes
// répondent 503 subsystem_unavailable.
class HouseController
{
public:
    explicit HouseController(HouseAdapter *adapter = nullptr);

    void registerRoutes(HttpRouter &router);
    HouseAdapter *adapter() const;
    void setCommandManager(CommandManager *manager);
    CommandManager *commandManager() const;
    void setIdempotencyStore(IdempotencyStore *store);
    IdempotencyStore *idempotencyStore() const;
    void setAuditLog(AuditLog *auditLog);
    AuditLog *auditLog() const;

    QHttpServerResponse listRooms(const ApiRequestContext &context) const;
    QHttpServerResponse listDevices(const ApiRequestContext &context) const;
    QHttpServerResponse getDevice(const ApiRequestContext &context) const;
    QHttpServerResponse listScenes(const ApiRequestContext &context) const;
    QHttpServerResponse runScene(const ApiRequestContext &context);

private:
    QHttpServerResponse unavailable(const ApiRequestContext &context) const;

    HouseAdapter *m_adapter = nullptr;
    CommandManager *m_commandManager = nullptr;
    IdempotencyStore *m_idempotency = nullptr;
    AuditLog *m_auditLog = nullptr;
};
