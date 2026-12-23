#include "HouseController.h"

#include "ApiErrors.h"
#include "AuditLog.h"
#include "CommandManager.h"
#include "HouseAdapter.h"
#include "HttpRouter.h"
#include "IdempotencyStore.h"

#include <QHttpServerRequest>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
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
    const QString raw = ApiQuery::value(query, name).trimmed();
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

    HttpRouter::Options sceneOptions;
    sceneOptions.pilotageRateLimit = true;
    router.route(QStringLiteral("/api/v1/scenes/{sceneId}/run"),
                 QHttpServerRequest::Method::Post, QStringLiteral("pilotage"),
                 [this](const ApiRequestContext &context) { return runScene(context); },
                 sceneOptions);
}

HouseAdapter *HouseController::adapter() const
{
    return m_adapter;
}

void HouseController::setCommandManager(CommandManager *manager)
{
    m_commandManager = manager;
}

CommandManager *HouseController::commandManager() const
{
    return m_commandManager;
}

void HouseController::setIdempotencyStore(IdempotencyStore *store)
{
    m_idempotency = store;
}

IdempotencyStore *HouseController::idempotencyStore() const
{
    return m_idempotency;
}

void HouseController::setAuditLog(AuditLog *auditLog)
{
    m_auditLog = auditLog;
}

AuditLog *HouseController::auditLog() const
{
    return m_auditLog;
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

    const QString typeFilter = ApiQuery::value(query, QStringLiteral("type")).trimmed();
    const QString roomFilter = ApiQuery::value(query, QStringLiteral("room")).trimmed();
    const QString stateFilter = ApiQuery::value(query, QStringLiteral("state")).trimmed();
    const QString search = ApiQuery::value(query, QStringLiteral("q")).trimmed();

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

QHttpServerResponse HouseController::runScene(const ApiRequestContext &context)
{
    const QString sceneId =
        context.pathParams.value(QStringLiteral("sceneId")).trimmed();
    const QString auditTarget = QStringLiteral("scene:") + sceneId;
    auto audit = [this, &context, &auditTarget](int status,
                                                const QString &errorCode = QString()) {
        if (m_auditLog) {
            m_auditLog->recordAction(context.identity.tokenId,
                                     context.identity.deviceName,
                                     context.identity.role, context.requestId,
                                     QStringLiteral("run"), auditTarget, status,
                                     errorCode);
        }
    };

    if (!m_adapter || !m_adapter->hasData()) {
        audit(503, QStringLiteral("subsystem_unavailable"));
        return unavailable(context);
    }
    if (!m_commandManager) {
        audit(503, QStringLiteral("subsystem_unavailable"));
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service domotique indisponible"),
                                   context.requestId);
    }

    if (sceneId.isEmpty()) {
        audit(404, QStringLiteral("not_found"));
        return ApiErrors::notFound(context.requestId);
    }
    QJsonObject scene;
    for (const QJsonObject &candidate : m_adapter->scenes()) {
        if (candidate.value(QStringLiteral("sceneId")).toString() == sceneId) {
            scene = candidate;
            break;
        }
    }
    if (scene.isEmpty()) {
        audit(404, QStringLiteral("not_found"));
        return ApiErrors::notFound(context.requestId);
    }

    // Confirmation obligatoire pour une scène à risque. Contrôlée avant
    // l'idempotence : un rejeu sans en-tête ne contourne pas X-Confirm.
    const bool risky = scene.value(QStringLiteral("requiresConfirmation")).toBool()
        || scene.value(QStringLiteral("riskLevel")).toString() == QLatin1String("high");
    if (risky && !context.confirmed) {
        audit(422, QStringLiteral("confirmation_required"));
        return ApiErrors::response(
            422, QStringLiteral("confirmation_required"),
            QStringLiteral("En-tête X-Confirm: true obligatoire pour cette scène"),
            context.requestId);
    }

    const bool hasKey = context.hasIdempotencyKey() && m_idempotency != nullptr;
    QByteArray fingerprint;
    if (hasKey) {
        const QByteArray canonical =
            context.body.trimmed().isEmpty() ? QByteArrayLiteral("{}") : context.body;
        fingerprint = IdempotencyStore::fingerprint(canonical);
        const IdempotencyStore::Lookup lookup = m_idempotency->lookup(
            context.identity.tokenId, context.idempotencyKey, fingerprint);
        if (lookup.outcome == IdempotencyStore::Outcome::Conflict) {
            audit(409, QStringLiteral("idempotency_conflict"));
            return ApiErrors::response(409, QStringLiteral("idempotency_conflict"),
                                       QStringLiteral("Même clé d'idempotence avec un autre corps"),
                                       context.requestId);
        }
        if (lookup.outcome == IdempotencyStore::Outcome::Hit) {
            return QHttpServerResponse(
                lookup.mimeType, lookup.body,
                static_cast<QHttpServerResponse::StatusCode>(lookup.httpStatus));
        }
    }

    auto finalize = [this, &context, hasKey, &fingerprint](QHttpServerResponse response) {
        if (hasKey) {
            QByteArray mimeType = response.mimeType();
            if (mimeType.isEmpty())
                mimeType = QByteArrayLiteral("application/json");
            m_idempotency->store(context.identity.tokenId, context.idempotencyKey,
                                 fingerprint, static_cast<int>(response.statusCode()),
                                 mimeType, response.data());
        }
        return response;
    };

    // Corps facultatif : absent ou objet JSON avec params facultatif objet.
    QJsonObject requestObject;
    if (!context.body.trimmed().isEmpty()) {
        QJsonParseError error;
        const QJsonDocument document = QJsonDocument::fromJson(context.body, &error);
        if (error.error != QJsonParseError::NoError || !document.isObject()) {
            audit(422, QStringLiteral("validation_failed"));
            QJsonObject details;
            details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
            return finalize(ApiErrors::validationFailed(context.requestId, details));
        }
        requestObject = document.object();
    }
    QJsonObject params;
    const QJsonValue paramsValue = requestObject.value(QStringLiteral("params"));
    if (!paramsValue.isUndefined() && !paramsValue.isNull()) {
        if (!paramsValue.isObject()) {
            audit(422, QStringLiteral("validation_failed"));
            QJsonObject details;
            details.insert(QStringLiteral("params"), QStringLiteral("Objet attendu"));
            return finalize(ApiErrors::validationFailed(context.requestId, details));
        }
        params = paramsValue.toObject();
    }

    const CommandManager::SubmitResult result = m_commandManager->submitScene(
        sceneId, scene.value(QStringLiteral("name")).toString(),
        context.identity.tokenId, params);
    if (!result.ok) {
        audit(result.httpStatus, result.errorCode);
        return finalize(ApiErrors::response(result.httpStatus, result.errorCode,
                                            result.errorMessage, context.requestId,
                                            result.details));
    }
    audit(202);
    return finalize(QHttpServerResponse(result.command,
                                        QHttpServerResponse::StatusCode::Accepted));
}
