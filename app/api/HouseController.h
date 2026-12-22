#pragma once

#include <QHttpServerResponse>

class ApiRequestContext;
class HouseAdapter;
class HttpRouter;

// Routes de lecture de la maison (T-15, contrat API v1) :
//   GET /api/v1/rooms              (lecture)
//   GET /api/v1/devices            (lecture, filtres et pagination)
//   GET /api/v1/devices/{deviceId} (lecture)
//   GET /api/v1/scenes             (lecture)
// Les données viennent de HouseAdapter (service domotique existant lu en
// lecture seule). Si le service n'a pas encore fourni l'état, les routes
// répondent 503 subsystem_unavailable.
class HouseController
{
public:
    explicit HouseController(HouseAdapter *adapter = nullptr);

    void registerRoutes(HttpRouter &router);
    HouseAdapter *adapter() const;

    QHttpServerResponse listRooms(const ApiRequestContext &context) const;
    QHttpServerResponse listDevices(const ApiRequestContext &context) const;
    QHttpServerResponse getDevice(const ApiRequestContext &context) const;
    QHttpServerResponse listScenes(const ApiRequestContext &context) const;

private:
    QHttpServerResponse unavailable(const ApiRequestContext &context) const;

    HouseAdapter *m_adapter = nullptr;
};
