#include "NetworkController.h"

#include "ApiErrors.h"
#include "HttpRouter.h"
#include "NetworkAdapter.h"

#include <QHttpServerRequest>

NetworkController::NetworkController(NetworkAdapter *adapter)
    : m_adapter(adapter)
{
}

void NetworkController::registerRoutes(HttpRouter &router)
{
    router.route(QStringLiteral("/api/v1/network/map"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return getNetworkMap(context); });
}

NetworkAdapter *NetworkController::adapter() const
{
    return m_adapter;
}

QHttpServerResponse NetworkController::getNetworkMap(const ApiRequestContext &context) const
{
    if (!m_adapter || !m_adapter->hasData()) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service réseau indisponible"),
                                   context.requestId);
    }
    return QHttpServerResponse(m_adapter->mapJson());
}
