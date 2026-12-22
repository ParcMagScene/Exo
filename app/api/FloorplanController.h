#pragma once

#include <QHttpServerResponse>

class ApiRequestContext;
class FloorplanAdapter;
class HttpRouter;

// Route de lecture du plan 2D (T-16, contrat API v1) :
//   GET /api/v1/floorplan/{floor} (lecture)
// Le plan vient du module existant app/floorplan lu par FloorplanAdapter.
// Un étage inconnu répond 404 not_found.
class FloorplanController
{
public:
    explicit FloorplanController(FloorplanAdapter *adapter = nullptr);

    void registerRoutes(HttpRouter &router);
    FloorplanAdapter *adapter() const;

    QHttpServerResponse getFloorplan(const ApiRequestContext &context) const;

private:
    FloorplanAdapter *m_adapter = nullptr;
};
