#include "HealthController.h"

#include <QHttpServer>
#include <QHttpServerRequest>
#include <QJsonArray>
#include <QJsonObject>
#include <QUuid>

namespace {

QJsonArray subsystemsToJson(const QList<SubsystemHealth> &subsystems)
{
    QJsonArray array;
    for (const SubsystemHealth &subsystem : subsystems)
        array.append(subsystem.toJson());
    return array;
}

} // namespace

HealthController::HealthController(HealthAdapter *adapter,
                                   const ApiRuntimeInfo &runtime,
                                   Authorizer authorizer)
    : m_adapter(adapter)
    , m_runtime(runtime)
    , m_authorizer(std::move(authorizer))
{
}

void HealthController::registerRoutes(QHttpServer &server)
{
    server.route(QStringLiteral("/health/live"), QHttpServerRequest::Method::Get,
                 [this](const QHttpServerRequest &) { return live(); });
    server.route(QStringLiteral("/health/ready"), QHttpServerRequest::Method::Get,
                 [this](const QHttpServerRequest &) { return ready(); });
    server.route(QStringLiteral("/api/v1/info"), QHttpServerRequest::Method::Get,
                 [this](const QHttpServerRequest &request) { return info(request); });
    server.route(QStringLiteral("/api/v1/status"), QHttpServerRequest::Method::Get,
                 [this](const QHttpServerRequest &request) { return status(request); });
}

void HealthController::setAuthorizer(Authorizer authorizer)
{
    m_authorizer = std::move(authorizer);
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

QHttpServerResponse HealthController::info(const QHttpServerRequest &request) const
{
    QHttpServerResponse denial(QHttpServerResponse::StatusCode::Unauthorized);
    if (!checkAuthorized(request, QStringLiteral("lecture"), &denial))
        return denial;

    QJsonObject body;
    body.insert(QStringLiteral("coreVersion"), m_runtime.coreVersion);
    body.insert(QStringLiteral("apiVersion"), m_runtime.apiVersion);
    body.insert(QStringLiteral("hostName"), m_runtime.hostName);
    body.insert(QStringLiteral("mode"),
                m_adapter ? m_adapter->mode() : QStringLiteral("degraded"));
    body.insert(QStringLiteral("startedAt"), isoTime(m_runtime.startedAt));
    return QHttpServerResponse(body);
}

QHttpServerResponse HealthController::status(const QHttpServerRequest &request) const
{
    QHttpServerResponse denial(QHttpServerResponse::StatusCode::Unauthorized);
    if (!checkAuthorized(request, QStringLiteral("lecture"), &denial))
        return denial;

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

bool HealthController::checkAuthorized(const QHttpServerRequest &request,
                                       const QString &requiredRole,
                                       QHttpServerResponse *denial) const
{
    AuthOutcome outcome = AuthOutcome::Unauthorized;
    if (m_authorizer)
        outcome = m_authorizer(request, requiredRole);

    if (outcome == AuthOutcome::Allowed)
        return true;

    if (outcome == AuthOutcome::Forbidden) {
        *denial = errorResponse(QHttpServerResponse::StatusCode::Forbidden,
                                QStringLiteral("forbidden"),
                                QStringLiteral("Rôle insuffisant pour cette action"),
                                request);
    } else {
        *denial = errorResponse(QHttpServerResponse::StatusCode::Unauthorized,
                                QStringLiteral("unauthorized"),
                                QStringLiteral("Jeton absent, inconnu, expiré ou révoqué"),
                                request);
    }
    return false;
}

QHttpServerResponse HealthController::errorResponse(QHttpServerResponse::StatusCode status,
                                                    const QString &code,
                                                    const QString &message,
                                                    const QHttpServerRequest &request) const
{
    QJsonObject error;
    error.insert(QStringLiteral("code"), code);
    error.insert(QStringLiteral("message"), message);

    QJsonObject body;
    body.insert(QStringLiteral("error"), error);
    body.insert(QStringLiteral("requestId"), requestIdFor(request));
    return QHttpServerResponse(body, status);
}

QString HealthController::requestIdFor(const QHttpServerRequest &request)
{
    const QByteArray header = request.value("X-Request-Id").trimmed();
    if (!header.isEmpty())
        return QString::fromLatin1(header);
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces).left(16);
    return QStringLiteral("req_") + id;
}

QString HealthController::isoTime(const QDateTime &dateTime)
{
    return dateTime.toUTC().toString(Qt::ISODate);
}
