#pragma once

#include "HealthAdapter.h"

#include <QDateTime>
#include <QHttpServerResponse>
#include <QString>

#include <functional>

class QHttpServer;
class QHttpServerRequest;

// Identité et version du cœur EXO, renvoyées par GET /api/v1/info et
// GET /api/v1/status.
struct ApiRuntimeInfo {
    QString coreVersion;
    QString apiVersion = QStringLiteral("1.0.0");
    QString hostName;
    QDateTime startedAt;
};

// Contrôleur système de l'API v1 (T-06) :
//   GET /health/live, GET /health/ready, GET /api/v1/info, GET /api/v1/status.
//
// Le contrôle des jetons n'existe pas encore (T-07/T-08). Le contrôleur
// appelle un Authorizer injecté. Sans Authorizer, les routes protégées
// répondent 401 : aucun jeton n'est accepté par défaut.
class HealthController
{
public:
    enum class AuthOutcome {
        Allowed,
        Unauthorized,
        Forbidden,
    };

    // Reçoit la requête et le rôle exigé ("lecture", ...).
    using Authorizer = std::function<AuthOutcome(const QHttpServerRequest &, const QString &requiredRole)>;

    static constexpr char kApiVersion[] = "1.0.0";

    HealthController(HealthAdapter *adapter,
                     const ApiRuntimeInfo &runtime,
                     Authorizer authorizer = {});

    void registerRoutes(QHttpServer &server);
    void setAuthorizer(Authorizer authorizer);
    HealthAdapter *adapter() const;
    const ApiRuntimeInfo &runtime() const;

    QHttpServerResponse live() const;
    QHttpServerResponse ready() const;
    QHttpServerResponse info(const QHttpServerRequest &request) const;
    QHttpServerResponse status(const QHttpServerRequest &request) const;

private:
    bool checkAuthorized(const QHttpServerRequest &request,
                         const QString &requiredRole,
                         QHttpServerResponse *denial) const;
    QHttpServerResponse errorResponse(QHttpServerResponse::StatusCode status,
                                      const QString &code,
                                      const QString &message,
                                      const QHttpServerRequest &request) const;

    static QString requestIdFor(const QHttpServerRequest &request);
    static QString isoTime(const QDateTime &dateTime);

    HealthAdapter *m_adapter = nullptr;
    ApiRuntimeInfo m_runtime;
    Authorizer m_authorizer;
};
