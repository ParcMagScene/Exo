#include "HealthController.h"

#include "HttpRouter.h"

#include <QJsonArray>
#include <QJsonObject>

namespace {

QJsonArray subsystemsToJson(const QList<SubsystemHealth> &subsystems)
{
    QJsonArray array;
    for (const SubsystemHealth &subsystem : subsystems)
        array.append(subsystem.toJson());
    return array;
}

} // namespace

HealthController::HealthController(HealthAdapter *adapter, const ApiRuntimeInfo &runtime)
    : m_adapter(adapter)
    , m_runtime(runtime)
{
}

void HealthController::registerRoutes(HttpRouter &router)
{
    router.route(QStringLiteral("/health/live"), QHttpServerRequest::Method::Get,
                 QStringLiteral("none"), [this](const ApiRequestContext &) { return live(); });
    router.route(QStringLiteral("/health/ready"), QHttpServerRequest::Method::Get,
                 QStringLiteral("none"), [this](const ApiRequestContext &) { return ready(); });
    router.route(QStringLiteral("/api/v1/info"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"), [this](const ApiRequestContext &) { return info(); });
    router.route(QStringLiteral("/api/v1/status"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"), [this](const ApiRequestContext &) { return status(); });
}

HealthAdapter *HealthController::adapter() const
{
    return m_adapter;
}

const ApiRuntimeInfo &HealthController::runtime() const
{
    return m_runtime;
}

QHttpServerResponse HealthController::live() const
{
    QJsonObject body;
    body.insert(QStringLiteral("status"), QStringLiteral("ok"));
    return QHttpServerResponse(body);
}

QHttpServerResponse HealthController::ready() const
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    QList<SubsystemHealth> subsystems;
    if (m_adapter)
        subsystems = m_adapter->subsystems(now);
    const bool ready = m_adapter && HealthAdapter::allOk(subsystems);

    QJsonObject body;
    body.insert(QStringLiteral("ready"), ready);
    body.insert(QStringLiteral("checkedAt"), isoTime(now));
    body.insert(QStringLiteral("subsystems"), subsystemsToJson(subsystems));
    return QHttpServerResponse(body);
}

QHttpServerResponse HealthController::info() const
{
    QJsonObject body;
    body.insert(QStringLiteral("coreVersion"), m_runtime.coreVersion);
    body.insert(QStringLiteral("apiVersion"), m_runtime.apiVersion);
    body.insert(QStringLiteral("hostName"), m_runtime.hostName);
    body.insert(QStringLiteral("mode"),
                m_adapter ? m_adapter->mode() : QStringLiteral("degraded"));
    body.insert(QStringLiteral("startedAt"), isoTime(m_runtime.startedAt));
    return QHttpServerResponse(body);
}

QHttpServerResponse HealthController::status() const
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    QList<SubsystemHealth> subsystems;
    if (m_adapter)
        subsystems = m_adapter->subsystems(now);
    const bool ready = m_adapter && HealthAdapter::allOk(subsystems);

    QJsonObject body;
    body.insert(QStringLiteral("ready"), ready);
    body.insert(QStringLiteral("coreVersion"), m_runtime.coreVersion);
    body.insert(QStringLiteral("apiVersion"), m_runtime.apiVersion);
    body.insert(QStringLiteral("generatedAt"), isoTime(now));
    body.insert(QStringLiteral("subsystems"), subsystemsToJson(subsystems));
    return QHttpServerResponse(body);
}

QString HealthController::isoTime(const QDateTime &dateTime)
{
    return dateTime.toUTC().toString(Qt::ISODate);
}
