#pragma once

#include "ApiConfig.h"
#include "HealthController.h"

#include <QDateTime>
#include <QObject>
#include <QString>
#include <QtGlobal>

#include <memory>

class QHttpServer;
class HealthAdapter;
class ServiceRegistry;

// Module API v1 (T-04 à T-06) : serveur HTTP dans le processus EXO.
// Il charge config/api/api.json au démarrage, écoute sur 127.0.0.1:port,
// expose les routes système (/health/*, /api/v1/info, /api/v1/status)
// et s'arrête proprement.
class ApiModule : public QObject
{
    Q_OBJECT

public:
    explicit ApiModule(QObject *parent = nullptr);
    ~ApiModule() override;

    // Source des états de services pour l'adaptateur de santé.
    // À appeler avant start() (le cœur passe serviceSupervisor.registry()).
    void setServiceRegistry(ServiceRegistry *registry);
    // Contrôle des jetons et des rôles. Sans Authorizer, les routes
    // protégées répondent 401 (en attendant T-07/T-08).
    void setAuthorizer(HealthController::Authorizer authorizer);

    // Charge la configuration depuis configPath, puis écoute sur
    // 127.0.0.1:<api.port>. Sans effet si déjà démarré avec ce chemin.
    bool start(const QString &configPath = ApiConfig::defaultPath());
    // Ferme le serveur HTTP et son écouteur TCP. Sans effet si arrêté.
    void stop();

    bool isRunning() const;
    quint16 port() const;
    QString lastError() const;
    QString configPath() const;
    const ApiConfig &config() const;
    HealthAdapter *healthAdapter() const;
    HealthController *healthController() const;

signals:
    void started(quint16 port);
    void stopped();

private:
    std::unique_ptr<QHttpServer> m_server;
    std::unique_ptr<HealthAdapter> m_healthAdapter;
    std::unique_ptr<HealthController> m_healthController;
    ApiConfig m_config;
    QString m_configPath;
    ServiceRegistry *m_serviceRegistry = nullptr;
    HealthController::Authorizer m_authorizer;
    QDateTime m_startedAt;
    bool m_running = false;
    quint16 m_port = 0;
    QString m_lastError;
};
