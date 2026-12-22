#pragma once

#include <QHttpServerResponse>

class ApiRequestContext;
class CameraAdapter;
class HttpRouter;

// Route de lecture des caméras (T-16, contrat API v1) :
//   GET /api/v1/cameras (lecture)
// Renvoie {items: [...]} au schéma Camera. Sans données du service caméra,
// renvoie une liste vide (le contrat ne prévoit pas 503 pour cette route).
class CameraController
{
public:
    explicit CameraController(CameraAdapter *adapter = nullptr);

    void registerRoutes(HttpRouter &router);
    CameraAdapter *adapter() const;

    QHttpServerResponse listCameras(const ApiRequestContext &context) const;

private:
    CameraAdapter *m_adapter = nullptr;
};
