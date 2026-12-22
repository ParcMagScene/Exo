#include "FloorplanController.h"

#include "ApiErrors.h"
#include "FloorplanAdapter.h"
#include "HttpRouter.h"

#include <QHttpServerRequest>

FloorplanController::FloorplanController(FloorplanAdapter *adapter)
    : m_adapter(adapter)
{
}

void FloorplanController::registerRoutes(HttpRouter &router)
{
    router.route(QStringLiteral("/api/v1/floorplan/{floor}"),
                 QHttpServerRequest::Method::Get, QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return getFloorplan(context); });
}

FloorplanAdapter *FloorplanController::adapter() const
{
    return m_adapter;
}

QHttpServerResponse FloorplanController::getFloorplan(const ApiRequestContext &context) const
{
    if (!m_adapter) {
        return ApiErrors::response(500, QStringLiteral("internal_error"),
                                   QStringLiteral("Plan 2D indisponible"),
                                   context.requestId);
    }
    const QString floor = context.pathParams.value(QStringLiteral("floor")).trimmed();
    if (floor.isEmpty() || floor != m_adapter->floorId())
        return ApiErrors::notFound(context.requestId);
    return QHttpServerResponse(m_adapter->floorplanJson());
}
