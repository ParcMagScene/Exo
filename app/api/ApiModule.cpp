#include "ApiModule.h"

#include "HealthAdapter.h"

#include <QCoreApplication>
#include <QHostAddress>
#include <QHostInfo>
#include <QHttpServer>
#include <QLoggingCategory>
#include <QTcpServer>

#include <memory>

Q_LOGGING_CATEGORY(lcApiModule, "exo.api.module")

ApiModule::ApiModule(QObject *parent)
    : QObject(parent)
    , m_startedAt(QDateTime::currentDateTimeUtc())
{
}

ApiModule::~ApiModule()
{
    stop();
}

void ApiModule::setServiceRegistry(ServiceRegistry *registry)
{
    m_serviceRegistry = registry;
}

void ApiModule::setAuthorizer(HealthController::Authorizer authorizer)
{
    m_authorizer = std::move(authorizer);
}

bool ApiModule::start(const QString &configPath)
{
    if (m_running) {
        if (m_configPath == configPath)
            return true;
        qCWarning(lcApiModule) << "Module API déjà démarré avec la configuration" << m_configPath;
        return false;
    }

    // Relecture du fichier à chaque démarrage : le port et les limites
    // viennent de la configuration, rien n'est codé en dur.
    ApiConfig loadedConfig;
    QString configError;
    if (!loadedConfig.load(configPath, &configError)) {
        m_lastError = configError;
        m_config = ApiConfig();
        m_configPath.clear();
        qCWarning(lcApiModule) << m_lastError;
        return false;
    }
    const quint16 port = loadedConfig.port();

    // Qt 6.9 : QHttpServer ne fait que la couche HTTP. L'écoute se fait
    // avec un QTcpServer, qui est ensuite lié au serveur HTTP.
    auto tcpServer = std::make_unique<QTcpServer>();
    if (!tcpServer->listen(QHostAddress::LocalHost, port)) {
        m_lastError = QStringLiteral("Écoute impossible sur 127.0.0.1:%1: %2")
                          .arg(port)
                          .arg(tcpServer->errorString());
        qCWarning(lcApiModule) << m_lastError;
        return false;
    }

    auto server = std::make_unique<QHttpServer>();
    if (!server->bind(tcpServer.get())) {
        m_lastError = QStringLiteral("Liaison HTTP impossible sur 127.0.0.1:%1: %2")
                          .arg(port)
                          .arg(tcpServer->errorString());
        qCWarning(lcApiModule) << m_lastError;
        tcpServer->close();
        return false;
    }

    // bind() reparente le QTcpServer à QHttpServer : il appartient au serveur.
    m_port = tcpServer->serverPort();
    tcpServer.release();
    m_server = std::move(server);

    // Routes système (T-06) : santé publique, info et état protégés.
    ApiRuntimeInfo runtime;
    runtime.coreVersion = QCoreApplication::applicationVersion();
    if (runtime.coreVersion.isEmpty())
        runtime.coreVersion = QStringLiteral("30.3.0");
    runtime.apiVersion = QString::fromLatin1(HealthController::kApiVersion);
    runtime.hostName = QHostInfo::localHostName();
    if (runtime.hostName.isEmpty())
        runtime.hostName = QStringLiteral("HAL9000");
    runtime.startedAt = m_startedAt;

    m_healthAdapter = std::make_unique<HealthAdapter>(m_serviceRegistry);
    m_healthController = std::make_unique<HealthController>(m_healthAdapter.get(), runtime, m_authorizer);
    m_healthController->registerRoutes(*m_server);

    m_config = loadedConfig;
    m_configPath = configPath;
    m_running = true;
    m_lastError.clear();

    qCInfo(lcApiModule) << "Module API démarré sur 127.0.0.1 port" << m_port
                        << "config" << m_configPath;
    emit started(m_port);
    return true;
}

void ApiModule::stop()
{
    if (!m_running && !m_server)
        return;

    const quint16 previousPort = m_port;
    // Le destructeur de QHttpServer ferme le serveur et son QTcpServer enfant.
    m_server.reset();
    m_healthController.reset();
    m_healthAdapter.reset();
    m_running = false;
    m_port = 0;

    qCInfo(lcApiModule) << "Module API arrêté (port" << previousPort << ")";
    emit stopped();
}

bool ApiModule::isRunning() const
{
    return m_running;
}

quint16 ApiModule::port() const
{
    return m_port;
}

QString ApiModule::lastError() const
{
    return m_lastError;
}

QString ApiModule::configPath() const
{
    return m_configPath;
}

const ApiConfig &ApiModule::config() const
{
    return m_config;
}

HealthAdapter *ApiModule::healthAdapter() const
{
    return m_healthAdapter.get();
}

HealthController *ApiModule::healthController() const
{
    return m_healthController.get();
}
