#include "CameraController.h"

#include "ApiErrors.h"
#include "CameraAdapter.h"
#include "HttpRouter.h"

#include <QHttpServerRequest>
#include <QJsonArray>
#include <QJsonObject>

CameraController::CameraController(CameraAdapter *adapter)
    : m_adapter(adapter)
{
}

void CameraController::registerRoutes(HttpRouter &router)
{
    router.route(QStringLiteral("/api/v1/cameras"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return listCameras(context); });
}

CameraAdapter *CameraController::adapter() const
{
    return m_adapter;
}

QHttpServerResponse CameraController::listCameras(const ApiRequestContext &context) const
{
    Q_UNUSED(context);
    QJsonArray items;
    if (m_adapter) {
        for (const QJsonObject &camera : m_adapter->cameras())
            items.append(camera);
    }
    QJsonObject body;
    body.insert(QStringLiteral("items"), items);
    return QHttpServerResponse(body);
}
