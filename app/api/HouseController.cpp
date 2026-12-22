#include "HouseController.h"

#include "ApiErrors.h"
#include "HouseAdapter.h"
#include "HttpRouter.h"

#include <QHttpServerRequest>
#include <QJsonArray>
#include <QJsonObject>
#include <QUrlQuery>

namespace {

bool parseBoundedInt(const QUrlQuery &query,
                     const QString &name,
                     int defaultValue,
                     int minimum,
                     int maximum,
                     int *result,
                     QString *error)
{
    if (!query.hasQueryItem(name)) {
        *result = defaultValue;
        return true;
    }
    const QString raw = query.queryItemValue(name).trimmed();
    bool ok = false;
    const int value = raw.toInt(&ok);
    if (!ok || value < minimum || value > maximum) {
        *error = QStringLiteral("Entier entre %1 et %2 attendu").arg(minimum).arg(maximum);
        return false;
    }
    *result = value;
    return true;
}

bool matchesState(const QJsonObject &device, const QString &filter)
{
    const QJsonObject state = device.value(QStringLiteral("state")).toObject();
    const QString wanted = filter.trimmed().toLower();
    if (wanted == QLatin1String("on"))
        return state.value(QStringLiteral("on")).toBool()
            || state.value(QStringLiteral("playing")).toBool();
    if (wanted == QLatin1String("off")) {
        return state.contains(QStringLiteral("on"))
            && !state.value(QStringLiteral("on")).toBool();
    }
    if (state.contains(wanted)) {
        const QJsonValue value = state.value(wanted);
        if (value.isBool())
            return value.toBool();
        return value.toVariant().toString().compare(filter, Qt::CaseInsensitive) == 0;
    }
    return state.value(QStringLiteral("mode")).toString().compare(filter, Qt::CaseInsensitive) == 0;
}

} // namespace

HouseController::HouseController(HouseAdapter *adapter)
    : m_adapter(adapter)
{
}

void HouseController::registerRoutes(HttpRouter &router)
{
    router.route(QStringLiteral("/api/v1/rooms"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return listRooms(context); });
    router.route(QStringLiteral("/api/v1/devices"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return listDevices(context); });
    router.route(QStringLiteral("/api/v1/devices/{deviceId}"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return getDevice(context); });
    router.route(QStringLiteral("/api/v1/scenes"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return listScenes(context); });
}

HouseAdapter *HouseController::adapter() const
{
    return m_adapter;
}

QHttpServerResponse HouseController::unavailable(const ApiRequestContext &context) const
{
    return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                               QStringLiteral("Service domotique indisponible"),
                               context.requestId);
}

QHttpServerResponse HouseController::listRooms(const ApiRequestContext &context) const
{
    if (!m_adapter || !m_adapter->hasData())
        return unavailable(context);
    QJsonArray items;
    for (const QJsonObject &room : m_adapter->rooms())
        items.append(room);
    QJsonObject body;
    body.insert(QStringLiteral("items"), items);
    return QHttpServerResponse(body);
}

QHttpServerResponse HouseController::listDevices(const ApiRequestContext &context) const
{
    if (!m_adapter || !m_adapter->hasData())
        return unavailable(context);

    const QUrlQuery query = context.request ? context.request->query() : QUrlQuery();
    QString error;
    int page = 1;
    int limit = 50;
    QJsonObject details;
    if (!parseBoundedInt(query, QStringLiteral("page"), 1, 1, 1000000, &page, &error))
        details.insert(QStringLiteral("page"), error);
    if (!parseBoundedInt(query, QStringLiteral("limit"), 50, 1, 200, &limit, &error))
        details.insert(QStringLiteral("limit"), error);
    if (!details.isEmpty())
        return ApiErrors::validationFailed(context.requestId, details);

    const QString typeFilter = query.queryItemValue(QStringLiteral("type")).trimmed();
    const QString roomFilter = query.queryItemValue(QStringLiteral("room")).trimmed();
    const QString stateFilter = query.queryItemValue(QStringLiteral("state")).trimmed();
    const QString search = query.queryItemValue(QStringLiteral("q")).trimmed();

    QList<QJsonObject> filtered;
    for (const QJsonObject &device : m_adapter->devices()) {
        if (!typeFilter.isEmpty()
            && device.value(QStringLiteral("type")).toString() != typeFilter) {
            continue;
        }
        if (!roomFilter.isEmpty()
            && device.value(QStringLiteral("roomId")).toString() != roomFilter) {
            continue;
        }
        if (!stateFilter.isEmpty() && !matchesState(device, stateFilter))
            continue;
        if (!search.isEmpty()) {
            const QString name = device.value(QStringLiteral("name")).toString();
            const QString deviceId = device.value(QStringLiteral("deviceId")).toString();
            if (!name.contains(search, Qt::CaseInsensitive)
                && !deviceId.contains(search, Qt::CaseInsensitive)) {
                continue;
            }
        }
        filtered.append(device);
    }

    const int total = filtered.size();
    const int offset = (page - 1) * limit;
    QJsonArray items;
    for (int index = offset; index < total && index < offset + limit; ++index)
        items.append(filtered.at(index));

    QJsonObject body;
    body.insert(QStringLiteral("items"), items);
    body.insert(QStringLiteral("page"), page);
    body.insert(QStringLiteral("limit"), limit);
    body.insert(QStringLiteral("total"), total);
    if (total > page * limit)
        body.insert(QStringLiteral("nextPage"), page + 1);
    return QHttpServerResponse(body);
}

QHttpServerResponse HouseController::getDevice(const ApiRequestContext &context) const
{
    if (!m_adapter || !m_adapter->hasData())
        return unavailable(context);
    const QString deviceId = context.pathParams.value(QStringLiteral("deviceId")).trimmed();
    if (deviceId.isEmpty())
        return ApiErrors::notFound(context.requestId);
    const QJsonObject device = m_adapter->device(deviceId);
    if (device.isEmpty())
        return ApiErrors::notFound(context.requestId);
    return QHttpServerResponse(device);
}

QHttpServerResponse HouseController::listScenes(const ApiRequestContext &context) const
{
    if (!m_adapter || !m_adapter->hasData())
        return unavailable(context);
    QJsonArray items;
    for (const QJsonObject &scene : m_adapter->scenes())
        items.append(scene);
    QJsonObject body;
    body.insert(QStringLiteral("items"), items);
    return QHttpServerResponse(body);
}
