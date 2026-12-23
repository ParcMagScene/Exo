#include "LayoutController.h"

#include "ApiErrors.h"
#include "AuditLog.h"
#include "EventBus.h"
#include "HttpRouter.h"
#include "IdempotencyStore.h"
#include "LayoutStore.h"

#include <QHttpServerRequest>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QUrlQuery>

namespace {

bool parseJsonObject(const QByteArray &body, QJsonObject *object)
{
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(body, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return false;
    *object = document.object();
    return true;
}

QHttpServerResponse replayedResponse(const IdempotencyStore::Lookup &lookup)
{
    const auto status = static_cast<QHttpServerResponse::StatusCode>(lookup.httpStatus);
    if (lookup.body.isEmpty() && lookup.mimeType.isEmpty())
        return QHttpServerResponse(status);
    return QHttpServerResponse(lookup.mimeType, lookup.body, status);
}

QString responseStringField(const QHttpServerResponse &response, const QString &key)
{
    const QJsonDocument document = QJsonDocument::fromJson(response.data());
    if (!document.isObject())
        return QString();
    return document.object().value(key).toString();
}

QHttpServerResponse storeUnavailable(const ApiRequestContext &context)
{
    return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                               QStringLiteral("Service des écrans indisponible"),
                               context.requestId);
}

const QStringList &deviceValues()
{
    static const QStringList values = { QStringLiteral("mobile"), QStringLiteral("desktop"),
                                         QStringLiteral("panel"), QStringLiteral("any") };
    return values;
}

QString layoutField(const QJsonObject &layout, const QString &key)
{
    return layout.value(key).toString().trimmed();
}

bool layoutMatchesDevice(const QJsonObject &layout, const QString &device)
{
    const QString value = layoutField(layout, QStringLiteral("device"));
    return value.isEmpty() || value == QLatin1String("any") || value == device;
}

bool layoutMatchesRole(const QJsonObject &layout, const QString &role)
{
    const QString value = layoutField(layout, QStringLiteral("role"));
    return value.isEmpty() || value == role;
}

} // namespace

LayoutController::LayoutController(LayoutStore *store,
                                   EventBus *eventBus,
                                   IdempotencyStore *idempotency)
    : m_store(store)
    , m_eventBus(eventBus)
    , m_idempotency(idempotency)
{
}

LayoutStore *LayoutController::store() const
{
    return m_store;
}

void LayoutController::setAuditLog(AuditLog *auditLog)
{
    m_auditLog = auditLog;
}

AuditLog *LayoutController::auditLog() const
{
    return m_auditLog;
}

QJsonObject LayoutController::resolveLayout(const QString &device,
                                            const QString &role,
                                            const QString &mode) const
{
    if (!m_store)
        return QJsonObject();
    QJsonObject best;
    QJsonObject generic;
    int bestScore = 0;
    for (const QJsonObject &layout : m_store->layouts()) {
        if (layout.value(QStringLiteral("isDefault")).toBool())
            continue;
        if (!layoutMatchesDevice(layout, device) || !layoutMatchesRole(layout, role))
            continue;
        const QString layoutDevice = layoutField(layout, QStringLiteral("device"));
        const bool deviceSpecific =
            !layoutDevice.isEmpty() && layoutDevice != QLatin1String("any");
        const bool roleSpecific = !layoutField(layout, QStringLiteral("role")).isEmpty();
        const QString layoutMode = layoutField(layout, QStringLiteral("mode"));
        const bool modeSpecific = !layoutMode.isEmpty();
        if (modeSpecific && (mode.isEmpty() || layoutMode != mode))
            continue;
        // Poids binaire : appareil 4, rôle 2, mode 1. L'écran par défaut
        // est un repli, pas un candidat de ce classement.
        const int score =
            (deviceSpecific ? 4 : 0) + (roleSpecific ? 2 : 0) + (modeSpecific ? 1 : 0);
        if (score == 0) {
            if (generic.isEmpty())
                generic = layout;
        } else if (score > bestScore) {
            best = layout;
            bestScore = score;
        }
    }
    if (!best.isEmpty())
        return best;
    const QJsonObject fallback = m_store->defaultLayout();
    return fallback.isEmpty() ? generic : fallback;
}

bool LayoutController::isLayoutAllowed(const QJsonObject &layout,
                                       const QString &role,
                                       const QString &device)
{
    return !layout.isEmpty() && layoutMatchesRole(layout, role)
        && layoutMatchesDevice(layout, device);
}

void LayoutController::registerRoutes(HttpRouter &router)
{
    router.route(QStringLiteral("/api/v1/ui/layout"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return getEffectiveLayout(context); });
    router.route(QStringLiteral("/api/v1/ui/layouts"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return listLayouts(context); });
    router.route(QStringLiteral("/api/v1/ui/layouts"), QHttpServerRequest::Method::Post,
                 QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return createLayout(context); });
    router.route(QStringLiteral("/api/v1/ui/layouts/{layoutId}"),
                 QHttpServerRequest::Method::Get, QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return getLayout(context); });
    router.route(QStringLiteral("/api/v1/ui/layouts/{layoutId}"),
                 QHttpServerRequest::Method::Patch, QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return updateLayout(context); });
    router.route(QStringLiteral("/api/v1/ui/layouts/{layoutId}"),
                 QHttpServerRequest::Method::Delete, QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return deleteLayout(context); });
    router.route(QStringLiteral("/api/v1/ui/layouts/{layoutId}/duplicate"),
                 QHttpServerRequest::Method::Post, QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return duplicateLayout(context); });
}

void LayoutController::publishUpdated(const QJsonObject &layout, bool deleted)
{
    if (!m_eventBus)
        return;
    QJsonObject data;
    data.insert(QStringLiteral("layoutId"), layout.value(QStringLiteral("layoutId")).toString());
    data.insert(QStringLiteral("revision"), layout.value(QStringLiteral("revision")).toInt());
    data.insert(QStringLiteral("deleted"), deleted);
    m_eventBus->publish(QStringLiteral("ui.layout"), QStringLiteral("ui.layouts.updated"), data);
}

QHttpServerResponse LayoutController::executeIdempotent(
    const ApiRequestContext &context,
    const std::function<QHttpServerResponse()> &handler)
{
    const bool hasKey = context.hasIdempotencyKey() && m_idempotency != nullptr;
    QByteArray fingerprint;
    if (hasKey) {
        fingerprint = IdempotencyStore::fingerprint(context.body);
        const IdempotencyStore::Lookup lookup = m_idempotency->lookup(
            context.identity.tokenId, context.idempotencyKey, fingerprint);
        if (lookup.outcome == IdempotencyStore::Outcome::Conflict) {
            return ApiErrors::response(409, QStringLiteral("idempotency_conflict"),
                                       QStringLiteral("Même clé d'idempotence avec un autre corps"),
                                       context.requestId);
        }
        if (lookup.outcome == IdempotencyStore::Outcome::Hit)
            return replayedResponse(lookup);
    }

    QHttpServerResponse response = handler();
    if (hasKey) {
        m_idempotency->store(context.identity.tokenId, context.idempotencyKey, fingerprint,
                             static_cast<int>(response.statusCode()), response.mimeType(),
                             response.data());
    }
    return response;
}

QHttpServerResponse LayoutController::getEffectiveLayout(const ApiRequestContext &context) const
{
    if (!m_store)
        return storeUnavailable(context);
    const QUrlQuery query = context.request ? context.request->query() : QUrlQuery();
    const QString layoutId = ApiQuery::value(query, QStringLiteral("layoutId")).trimmed();
    if (!layoutId.isEmpty()) {
        const QJsonObject layout = m_store->layout(layoutId);
        if (layout.isEmpty()
            || !isLayoutAllowed(layout, context.identity.role,
                                context.identity.deviceType))
            return ApiErrors::notFound(context.requestId);
        return QHttpServerResponse(layout);
    }
    const QString deviceParam = ApiQuery::value(query, QStringLiteral("device")).trimmed();
    if (!deviceParam.isEmpty() && !deviceValues().contains(deviceParam)) {
        QJsonObject details;
        details.insert(QStringLiteral("device"),
                       QStringLiteral("Valeur attendue : mobile, desktop, panel, any"));
        return ApiErrors::validationFailed(context.requestId, details);
    }
    const QString device =
        deviceParam.isEmpty() ? context.identity.deviceType : deviceParam;
    const QString mode = ApiQuery::value(query, QStringLiteral("mode")).trimmed();
    const QJsonObject layout = resolveLayout(device, context.identity.role, mode);
    if (layout.isEmpty())
        return ApiErrors::notFound(context.requestId);
    return QHttpServerResponse(layout);
}

QHttpServerResponse LayoutController::listLayouts(const ApiRequestContext &context) const
{
    if (!m_store)
        return storeUnavailable(context);
    QJsonObject body;
    body.insert(QStringLiteral("items"), m_store->layoutsJson());
    return QHttpServerResponse(body);
}

QHttpServerResponse LayoutController::getLayout(const ApiRequestContext &context) const
{
    if (!m_store)
        return storeUnavailable(context);
    const QString layoutId =
        context.pathParams.value(QStringLiteral("layoutId")).trimmed();
    if (layoutId.isEmpty())
        return ApiErrors::notFound(context.requestId);
    const QJsonObject layout = m_store->layout(layoutId);
    if (layout.isEmpty())
        return ApiErrors::notFound(context.requestId);
    return QHttpServerResponse(layout);
}

QHttpServerResponse LayoutController::createLayout(const ApiRequestContext &context)
{
    if (!m_store)
        return storeUnavailable(context);
    QHttpServerResponse response = executeIdempotent(context, [this, &context]() {
        QJsonObject body;
        if (!parseJsonObject(context.body, &body)) {
            QJsonObject details;
            details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
            return ApiErrors::validationFailed(context.requestId, details);
        }
        const LayoutStore::Result result = m_store->create(body);
        if (!result.ok) {
            if (!result.details.isEmpty())
                return ApiErrors::validationFailed(context.requestId, result.details);
            return ApiErrors::response(500, QStringLiteral("internal_error"),
                                       QStringLiteral("Erreur interne"), context.requestId);
        }
        publishUpdated(result.layout, false);
        return QHttpServerResponse(result.layout,
                                   QHttpServerResponse::StatusCode::Created);
    });
    if (m_auditLog) {
        const QString layoutId = responseStringField(response, QStringLiteral("layoutId"));
        const QString target = layoutId.isEmpty() ? QStringLiteral("layout")
                                                  : QStringLiteral("layout:") + layoutId;
        m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                 context.identity.role, context.requestId,
                                 QStringLiteral("layout.create"), target,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
    }
    return response;
}

QHttpServerResponse LayoutController::updateLayout(const ApiRequestContext &context)
{
    if (!m_store)
        return storeUnavailable(context);
    const QString layoutId =
        context.pathParams.value(QStringLiteral("layoutId")).trimmed();
    QHttpServerResponse response = [&]() -> QHttpServerResponse {
        if (layoutId.isEmpty())
            return ApiErrors::notFound(context.requestId);
        QJsonObject body;
        if (!parseJsonObject(context.body, &body)) {
            QJsonObject details;
            details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
            return ApiErrors::validationFailed(context.requestId, details);
        }
        const LayoutStore::Result result = m_store->update(layoutId, body);
        if (result.ok) {
            publishUpdated(result.layout, false);
            return QHttpServerResponse(result.layout);
        }
        if (result.notFound)
            return ApiErrors::notFound(context.requestId);
        if (result.versionConflict) {
            return ApiErrors::response(409, QStringLiteral("version_conflict"),
                                       QStringLiteral("Révision de l'écran périmée"),
                                       context.requestId);
        }
        if (!result.details.isEmpty())
            return ApiErrors::validationFailed(context.requestId, result.details);
        return ApiErrors::response(500, QStringLiteral("internal_error"),
                                   QStringLiteral("Erreur interne"), context.requestId);
    }();
    if (m_auditLog) {
        const QString target = layoutId.isEmpty() ? QStringLiteral("layout")
                                                  : QStringLiteral("layout:") + layoutId;
        m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                 context.identity.role, context.requestId,
                                 QStringLiteral("layout.update"), target,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
    }
    return response;
}

QHttpServerResponse LayoutController::deleteLayout(const ApiRequestContext &context)
{
    if (!m_store)
        return storeUnavailable(context);
    const QString layoutId =
        context.pathParams.value(QStringLiteral("layoutId")).trimmed();
    QHttpServerResponse response = [&]() -> QHttpServerResponse {
        if (layoutId.isEmpty())
            return ApiErrors::notFound(context.requestId);
        const LayoutStore::Result result = m_store->remove(layoutId);
        if (result.ok) {
            publishUpdated(result.layout, true);
            return QHttpServerResponse(QHttpServerResponse::StatusCode::NoContent);
        }
        if (result.notFound)
            return ApiErrors::notFound(context.requestId);
        if (result.conflict) {
            return ApiErrors::response(
                409, QStringLiteral("conflict"),
                QStringLiteral("L'écran par défaut ne peut pas être supprimé"),
                context.requestId);
        }
        return ApiErrors::response(500, QStringLiteral("internal_error"),
                                   QStringLiteral("Erreur interne"), context.requestId);
    }();
    if (m_auditLog) {
        const QString target = layoutId.isEmpty() ? QStringLiteral("layout")
                                                  : QStringLiteral("layout:") + layoutId;
        m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                 context.identity.role, context.requestId,
                                 QStringLiteral("layout.delete"), target,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
    }
    return response;
}

QHttpServerResponse LayoutController::duplicateLayout(const ApiRequestContext &context)
{
    if (!m_store)
        return storeUnavailable(context);
    const QString layoutId =
        context.pathParams.value(QStringLiteral("layoutId")).trimmed();
    QHttpServerResponse response = [&]() -> QHttpServerResponse {
        if (layoutId.isEmpty())
            return ApiErrors::notFound(context.requestId);
        return executeIdempotent(context, [this, &context, &layoutId]() {
            QJsonObject body;
            if (!parseJsonObject(context.body, &body)) {
                QJsonObject details;
                details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
                return ApiErrors::validationFailed(context.requestId, details);
            }
            const LayoutStore::Result result = m_store->duplicate(layoutId, body);
            if (!result.ok) {
                if (result.notFound)
                    return ApiErrors::notFound(context.requestId);
                if (!result.details.isEmpty())
                    return ApiErrors::validationFailed(context.requestId, result.details);
                return ApiErrors::response(500, QStringLiteral("internal_error"),
                                           QStringLiteral("Erreur interne"), context.requestId);
            }
            publishUpdated(result.layout, false);
            return QHttpServerResponse(result.layout,
                                       QHttpServerResponse::StatusCode::Created);
        });
    }();
    if (m_auditLog) {
        const QString newId = responseStringField(response, QStringLiteral("layoutId"));
        const QString id = newId.isEmpty() ? layoutId : newId;
        const QString target = id.isEmpty() ? QStringLiteral("layout")
                                            : QStringLiteral("layout:") + id;
        m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                 context.identity.role, context.requestId,
                                 QStringLiteral("layout.duplicate"), target,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
    }
    return response;
}
