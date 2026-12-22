#pragma once

#include <QHttpServerResponse>

class ApiRequestContext;
class HttpRouter;
class NetworkAdapter;

// Route de lecture de la carte réseau (T-16, CM-18) :
//   GET /api/v1/network/map (lecture)
// Répond 503 subsystem_unavailable tant que le service réseau n'a pas fourni
// de carte.
class NetworkController
{
public:
    explicit NetworkController(NetworkAdapter *adapter = nullptr);

    void registerRoutes(HttpRouter &router);
    NetworkAdapter *adapter() const;

    QHttpServerResponse getNetworkMap(const ApiRequestContext &context) const;

private:
    NetworkAdapter *m_adapter = nullptr;
};
