#pragma once

#include "HealthAdapter.h"

#include <QDateTime>
#include <QHttpServerResponse>
#include <QString>

class HttpRouter;

// Identité et version du cœur EXO, renvoyées par GET /api/v1/info et
// GET /api/v1/status.
struct ApiRuntimeInfo {
    QString coreVersion;
    QString apiVersion = QStringLiteral("1.0.0");
    QString hostName;
    QDateTime startedAt;
};

// Contrôleur système de l'API v1 (T-06) :
//   GET /health/live, GET /health/ready (publics, rôle none),
//   GET /api/v1/info, GET /api/v1/status (rôle lecture).
// Le jeton, le rôle, l'identifiant de requête et le format d'erreur sont
// appliqués par HttpRouter (T-08).
class HealthController
{
public:
    static constexpr char kApiVersion[] = "1.0.0";

    HealthController(HealthAdapter *adapter, const ApiRuntimeInfo &runtime);

    void registerRoutes(HttpRouter &router);
    HealthAdapter *adapter() const;
    const ApiRuntimeInfo &runtime() const;

    QHttpServerResponse live() const;
    QHttpServerResponse ready() const;
    QHttpServerResponse info() const;
    QHttpServerResponse status() const;

private:
    static QString isoTime(const QDateTime &dateTime);

    HealthAdapter *m_adapter = nullptr;
    ApiRuntimeInfo m_runtime;
};
