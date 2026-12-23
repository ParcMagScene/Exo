#include "ApiModule.h"

#include "ActionController.h"
#include "ActionRegistry.h"
#include "AssistantController.h"
#include "AuditController.h"
#include "CommandController.h"
#include "CommandManager.h"
#include "AuditLog.h"
#include "CameraAdapter.h"
#include "CameraController.h"
#include "EventBus.h"
#include "FloorplanAdapter.h"
#include "FloorplanCommandController.h"
#include "FloorplanController.h"
#include "GroupController.h"
#include "GroupExecutor.h"
#include "GroupStore.h"
#include "MacroController.h"
#include "MacroExecutor.h"
#include "MacroStore.h"
#include "HealthAdapter.h"
#include "HealthController.h"
#include "HouseAdapter.h"
#include "HouseController.h"
#include "LayoutController.h"
#include "LayoutStore.h"
#include "MediaGatewayClient.h"
#include "NetworkAdapter.h"
#include "NetworkController.h"
#include "HttpRouter.h"
#include "PairingService.h"
#include "SpeechBridge.h"
#include "StreamSessionManager.h"
#include "TokenController.h"
#include "TokenStore.h"
#include "VoiceAudioStore.h"
#include "VoiceController.h"
#include "VoiceSessionManager.h"
#include "VoiceWsHandler.h"
#ifdef EXO_API_PRODUCTION_VOICE
#include "VoiceSpeechBackend.h"
#endif
#include "WsHub.h"
#include "WsTicketStore.h"

#include <QCoreApplication>
#include <QHostAddress>
#include <QHostInfo>
#include <QHttpServer>
#include <QJsonArray>
#include <QJsonObject>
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

void ApiModule::setHomeGraphUrl(const QUrl &url)
{
    m_homeGraphUrl = url;
    m_homeGraphEnabled = url.isValid() && !url.isEmpty();
}

QUrl ApiModule::homeGraphUrl() const
{
    return m_homeGraphUrl;
}

void ApiModule::setFloorplanPath(const QString &path)
{
    m_floorplanPath = path;
}

QString ApiModule::floorplanPath() const
{
    return m_floorplanPath;
}

void ApiModule::setNetworkUrl(const QUrl &url)
{
    m_networkUrl = url;
    m_networkEnabled = url.isValid() && !url.isEmpty();
}

QUrl ApiModule::networkUrl() const
{
    return m_networkUrl;
}

void ApiModule::setCameraServiceUrl(const QUrl &url)
{
    m_cameraServiceUrl = url;
    m_cameraEnabled = url.isValid() && !url.isEmpty();
}

QUrl ApiModule::cameraServiceUrl() const
{
    return m_cameraServiceUrl;
}

void ApiModule::setAssistantBackend(AssistantBackend *backend)
{
    m_assistantBackend = backend;
}

void ApiModule::setSpeechServiceUrls(const QUrl &sttUrl, const QUrl &ttsUrl)
{
    m_sttUrl = sttUrl;
    m_ttsUrl = ttsUrl;
}

void ApiModule::setSpeechLanguage(const QString &language)
{
    m_speechLanguage = language;
}

void ApiModule::setSpeechVoice(const QString &voice)
{
    m_speechVoice = voice;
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

    // Jetons d'appareil (T-07) et contrôle commun des requêtes (T-08).
    m_tokenStore = std::make_unique<TokenStore>(loadedConfig.tokensFile());
    QString tokensError;
    if (!m_tokenStore->load(&tokensError))
        qCWarning(lcApiModule) << "Chargement des jetons impossible :" << tokensError;

    m_router = std::make_unique<HttpRouter>(m_tokenStore.get());
    m_router->setBodyLimit(loadedConfig.maxBodyBytes());
    m_router->setPilotageLimit(loadedConfig.pilotageActionsPerMinutePerDevice());

    // Journal d'audit (T-10) : dossier de la configuration, rotation par défaut.
    m_auditLog = std::make_unique<AuditLog>(loadedConfig.auditDir());

    // Bus d'événements (T-13) et WebSocket d'état (T-14).
    m_eventBus = std::make_unique<EventBus>();
    m_wsTicketStore = std::make_unique<WsTicketStore>();

    // Maison (T-15) : lecture du service domotique existant.
    m_houseAdapter = std::make_unique<HouseAdapter>(m_eventBus.get());
    m_houseController = std::make_unique<HouseController>(m_houseAdapter.get());
    m_houseController->setAuditLog(m_auditLog.get());
    if (m_homeGraphEnabled)
        m_houseAdapter->setHomeGraphUrl(m_homeGraphUrl);
    m_houseController->registerRoutes(*m_router);

    // Plan 2D, carte réseau et caméras (T-16). Le plan est lu localement
    // depuis le module app/floorplan ; le réseau et les caméras viennent des
    // services existants, activés seulement si une URL est fournie.
    m_floorplanAdapter = std::make_unique<FloorplanAdapter>(m_eventBus.get());
    if (!m_floorplanPath.isEmpty())
        m_floorplanAdapter->setPlanPath(m_floorplanPath);
    m_floorplanAdapter->load();
    m_floorplanController = std::make_unique<FloorplanController>(m_floorplanAdapter.get());
    m_floorplanController->registerRoutes(*m_router);

    m_networkAdapter = std::make_unique<NetworkAdapter>(m_eventBus.get());
    m_networkController = std::make_unique<NetworkController>(m_networkAdapter.get());
    if (m_networkEnabled)
        m_networkAdapter->setServiceUrl(m_networkUrl);
    m_networkController->registerRoutes(*m_router);

    m_mediaGatewayClient = std::make_unique<MediaGatewayClient>(
        QUrl(QStringLiteral("http://127.0.0.1:%1").arg(loadedConfig.go2rtcApiPort())));
    m_streamSessionManager = std::make_unique<StreamSessionManager>(
        m_mediaGatewayClient.get());
    m_streamSessionManager->setPublicBaseUrl(QUrl(loadedConfig.publicUrl()));
    m_streamSessionManager->setTtlSeconds(loadedConfig.streamSessionTtlSeconds());
    connect(m_streamSessionManager.get(), &StreamSessionManager::sessionEnding,
            this, [this](const QString &cameraId, const QString &sessionId,
                         const QDateTime &expiresAt) {
                if (!m_eventBus || cameraId.isEmpty() || sessionId.isEmpty())
                    return;
                QJsonObject data;
                data.insert(QStringLiteral("sessionId"), sessionId);
                data.insert(QStringLiteral("expiresAt"),
                            expiresAt.toUTC().toString(Qt::ISODate));
                m_eventBus->publish(QStringLiteral("camera:") + cameraId,
                                    QStringLiteral("camera.session.ending"), data);
            });
    m_streamSessionManager->start();

    m_cameraAdapter = std::make_unique<CameraAdapter>(m_eventBus.get());
    m_cameraController = std::make_unique<CameraController>(m_cameraAdapter.get());
    m_cameraController->setStreamSessionManager(m_streamSessionManager.get());
    m_cameraController->setAuditLog(m_auditLog.get());
    if (m_cameraEnabled)
        m_cameraAdapter->setServiceUrl(m_cameraServiceUrl);
    m_cameraController->registerRoutes(*m_router);

    // Sessions micro (T-32) : une seule session active par platine,
    // ticket voix court et propriété par le jeton créateur.
    m_voiceSessionManager = std::make_unique<VoiceSessionManager>(
        m_wsTicketStore.get());
    m_voiceSessionManager->setPublicBaseUrl(QUrl(loadedConfig.publicUrl()));
    m_speechBridge = std::make_unique<SpeechBridge>();
    m_voiceAudioStore = std::make_unique<VoiceAudioStore>();
    m_voiceWsHandler = std::make_unique<VoiceWsHandler>();
    m_voiceWsHandler->setSessionManager(m_voiceSessionManager.get());
    m_voiceWsHandler->setSpeechBridge(m_speechBridge.get());
    m_voiceWsHandler->setAudioStore(m_voiceAudioStore.get());
    connect(m_voiceSessionManager.get(), &VoiceSessionManager::sessionStopped,
            m_voiceWsHandler.get(), &VoiceWsHandler::handleSessionStopped);
#ifdef EXO_API_PRODUCTION_VOICE
    // Voix en production : STT, assistant et TTS existants branchés sur
    // SpeechBridge.
    if (m_assistantBackend) {
        m_voiceSpeechBackend = std::make_unique<VoiceSpeechBackend>(
            m_assistantBackend, m_speechBridge.get(), this);
        if (m_sttUrl.isValid() && !m_sttUrl.isEmpty())
            m_voiceSpeechBackend->setSttUrl(m_sttUrl);
        if (m_ttsUrl.isValid() && !m_ttsUrl.isEmpty())
            m_voiceSpeechBackend->setTtsUrl(m_ttsUrl);
        if (!m_speechLanguage.trimmed().isEmpty())
            m_voiceSpeechBackend->setLanguage(m_speechLanguage);
        if (!m_speechVoice.trimmed().isEmpty())
            m_voiceSpeechBackend->setVoice(m_speechVoice);
        m_voiceSpeechBackend->start();
    }
#endif
    m_voiceController = std::make_unique<VoiceController>(
        m_voiceSessionManager.get());
    m_voiceController->setAudioStore(m_voiceAudioStore.get());
    m_voiceController->setAuditLog(m_auditLog.get());
    m_voiceController->registerRoutes(*m_router);

    // Catalogue des actions (T-19) : actions fixes des contrôleurs et actions
    // des appareils déduites de leurs capacités.
    m_actionRegistry = std::make_unique<ActionRegistry>(m_houseAdapter.get());
    m_actionController = std::make_unique<ActionController>(m_actionRegistry.get());
    m_actionController->registerRoutes(*m_router);

    // Commandes (T-20) : envoi aux appareils, lots, délais et événements.
    m_commandManager = std::make_unique<CommandManager>(m_eventBus.get(),
                                                         m_houseAdapter.get());
    if (m_homeGraphEnabled)
        m_commandManager->setHomeGraphUrl(m_homeGraphUrl);
    m_commandController = std::make_unique<CommandController>(m_commandManager.get());
    m_commandController->setAuditLog(m_auditLog.get());
    m_commandController->registerRoutes(*m_router);

    // Scènes (T-22) : lancement par run_scenario et idempotence commune.
    if (m_houseController) {
        m_houseController->setCommandManager(m_commandManager.get());
        m_houseController->setIdempotencyStore(m_commandController->idempotencyStore());
    }

    // Groupes (T-23) : stockage persistant config/api/groups.json et exécution
    // par le moteur de commandes avec résultat par élément.
    m_groupStore = std::make_unique<GroupStore>(loadedConfig.groupsFile());
    QString groupsError;
    if (!m_groupStore->load(&groupsError) && !groupsError.isEmpty())
        qCWarning(lcApiModule) << "Groupes non chargés :" << groupsError;
    m_groupExecutor = std::make_unique<GroupExecutor>(m_commandManager.get());
    m_groupController = std::make_unique<GroupController>(
        m_groupStore.get(), m_groupExecutor.get(), m_eventBus.get(),
        m_commandController->idempotencyStore());
    m_groupController->setAuditLog(m_auditLog.get());
    m_groupController->registerRoutes(*m_router);

    // Macros (T-24) : stockage persistant config/api/macros.json et exécution
    // séquentielle des étapes avec délais et arrêt sur échec.
    m_macroStore = std::make_unique<MacroStore>(loadedConfig.macrosFile());
    QString macrosError;
    if (!m_macroStore->load(&macrosError) && !macrosError.isEmpty())
        qCWarning(lcApiModule) << "Macros non chargées :" << macrosError;
    m_macroExecutor = std::make_unique<MacroExecutor>(m_commandManager.get());
    m_macroController = std::make_unique<MacroController>(
        m_macroStore.get(), m_macroExecutor.get(), m_eventBus.get(),
        m_commandController->idempotencyStore());
    m_macroController->setAuditLog(m_auditLog.get());
    m_macroController->registerRoutes(*m_router);

    // Écrans configurables (T-36) : stockage persistant config/api/layouts.json.
    m_layoutStore = std::make_unique<LayoutStore>(loadedConfig.layoutsFile());
    QString layoutsError;
    if (!m_layoutStore->load(&layoutsError) && !layoutsError.isEmpty())
        qCWarning(lcApiModule) << "Écrans non chargés :" << layoutsError;
    m_layoutController = std::make_unique<LayoutController>(
        m_layoutStore.get(), m_eventBus.get(),
        m_commandController->idempotencyStore());
    m_layoutController->setAuditLog(m_auditLog.get());
    m_layoutController->registerRoutes(*m_router);

    // Commandes du plan 2D (T-25) : création, modification, suppression
    // d'éléments et application de scène, avec contrôle de version.
    m_floorplanCommandController = std::make_unique<FloorplanCommandController>(
        m_floorplanAdapter.get(), m_houseAdapter.get(),
        m_commandController->idempotencyStore(), m_commandManager.get());
    m_floorplanCommandController->setAuditLog(m_auditLog.get());
    m_floorplanCommandController->registerRoutes(*m_router);

    // Assistant en texte (T-26) : passe par l'assistant existant
    // (AssistantManager en production).
    m_assistantController = std::make_unique<AssistantController>(
        m_eventBus.get(), m_commandManager.get(),
        m_commandController->idempotencyStore());
    m_assistantController->setAuditLog(m_auditLog.get());
    if (m_assistantBackend)
        m_assistantController->setAssistantBackend(m_assistantBackend);
    m_assistantController->registerRoutes(*m_router);

    // Appairage et routes des jetons (T-07, T-09).
    m_pairingService = std::make_unique<PairingService>(m_tokenStore.get());
    m_pairingService->setFailureLimit(loadedConfig.pairingFailuresPerFiveMinutes());
        m_tokenController = std::make_unique<TokenController>(m_tokenStore.get(), m_pairingService.get());
    m_tokenController->setAuditLog(m_auditLog.get());
    m_tokenController->registerRoutes(*m_router);

    // WebSocket d'état : tickets courts, sessions, battement de cœur.
    m_wsHub = std::make_unique<WsHub>(m_eventBus.get(), m_tokenStore.get(),
                                      m_wsTicketStore.get());
    m_wsHub->setVoiceSessionManager(m_voiceSessionManager.get());
    m_wsHub->setVoiceWsHandler(m_voiceWsHandler.get());
    m_wsHub->setLayoutResolver(
        [this](const ApiAuth::Identity &identity, const QString &mode) {
            return m_layoutController
                ? m_layoutController->resolveLayout(identity.deviceType, identity.role,
                                                    mode)
                : QJsonObject();
        });
    m_wsHub->setMaxStateSessions(loadedConfig.stateSessionsMax());
    m_wsHub->setTicketRateLimit(loadedConfig.wsTicketsPerMinutePerDevice());
    m_wsHub->registerRoutes(*m_router);
    m_tokenController->setTokenChangedCallback(
        [hub = m_wsHub.get()](const QString &tokenId) {
            hub->closeSessionsForToken(tokenId, WsHub::kCloseUnauthorized);
        });

    // Consultation du journal d'audit (T-10).
    m_auditController = std::make_unique<AuditController>(m_auditLog.get());
    m_auditController->registerRoutes(*m_router);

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
    m_healthController = std::make_unique<HealthController>(m_healthAdapter.get(), runtime);
    m_healthController->registerRoutes(*m_router);

    // Snapshot WebSocket : état maison (appareils, pièces, scènes) depuis le
    // cache de HouseAdapter. Aucune sonde réseau ici : le snapshot doit
    // rester immédiat et ne pas bloquer le battement de cœur.
    m_wsHub->setSnapshotProvider(
        [this](const QStringList &topics, const ApiAuth::Identity &identity,
               const QString &mode) {
            QJsonObject data;
            for (const QString &topic : topics) {
                if (topic == QLatin1String("house") && m_houseAdapter) {
                    data.insert(topic, m_houseAdapter->houseSnapshot());
                } else if (topic == QLatin1String("status")) {
                    QJsonObject status;
                    status.insert(QStringLiteral("ready"), false);
                    status.insert(QStringLiteral("subsystems"), QJsonArray());
                    data.insert(topic, status);
                } else if (topic.startsWith(QLatin1String("device:")) && m_houseAdapter) {
                    data.insert(topic, m_houseAdapter->device(topic.mid(7)));
                } else if (topic.startsWith(QLatin1String("floorplan:")) && m_floorplanAdapter) {
                    if (topic == QLatin1String("floorplan:") + m_floorplanAdapter->floorId())
                        data.insert(topic, m_floorplanAdapter->floorplanJson());
                    else
                        data.insert(topic, QJsonObject());
                } else if (topic == QLatin1String("network") && m_networkAdapter) {
                    data.insert(topic, m_networkAdapter->hasData()
                                           ? m_networkAdapter->mapJson()
                                           : QJsonObject());
                } else if (topic == QLatin1String("cameras") && m_cameraAdapter) {
                    data.insert(topic, m_cameraAdapter->camerasSnapshot());
                } else if (topic.startsWith(QLatin1String("camera:")) && m_cameraAdapter) {
                    data.insert(topic, m_cameraAdapter->camera(topic.mid(7)));
                } else if (topic == QLatin1String("ui.layout") && m_layoutController) {
                    data.insert(topic, m_layoutController->resolveLayout(
                                           identity.deviceType, identity.role, mode));
                } else if (topic == QLatin1String("groups") && m_groupStore) {
                    QJsonObject snapshot;
                    snapshot.insert(QStringLiteral("items"), m_groupStore->groupsJson());
                    data.insert(topic, snapshot);
                } else if (topic == QLatin1String("macros") && m_macroStore) {
                    QJsonObject snapshot;
                    snapshot.insert(QStringLiteral("items"), m_macroStore->macrosJson());
                    data.insert(topic, snapshot);
                } else if (topic.startsWith(QLatin1String("command:")) && m_commandManager) {
                    data.insert(topic,
                                m_commandManager->command(topic.mid(8), identity.tokenId));
                } else {
                    data.insert(topic, QJsonObject());
                }
            }
            return data;
        });

    m_router->attach(*m_server);
    m_wsHub->attach(*m_server);
    if (m_homeGraphEnabled && m_houseAdapter)
        m_houseAdapter->start();
    if (m_networkEnabled && m_networkAdapter)
        m_networkAdapter->start();
    if (m_cameraEnabled && m_cameraAdapter)
        m_cameraAdapter->start();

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
    // Fermer les WebSockets avant le serveur HTTP et les jetons.
    if (m_wsHub)
        m_wsHub->closeAll();
    if (m_voiceWsHandler)
        m_voiceWsHandler->closeAll();
#ifdef EXO_API_PRODUCTION_VOICE
    if (m_voiceSpeechBackend) {
        m_voiceSpeechBackend->stop();
        m_voiceSpeechBackend.reset();
    }
#endif
    m_wsHub.reset();
    m_voiceWsHandler.reset();
    m_voiceController.reset();
    m_voiceSessionManager.reset();
    m_voiceAudioStore.reset();
    m_speechBridge.reset();
    m_wsTicketStore.reset();
    if (m_houseAdapter)
        m_houseAdapter->stop();
    if (m_networkAdapter)
        m_networkAdapter->stop();
    if (m_cameraAdapter)
        m_cameraAdapter->stop();
    if (m_streamSessionManager)
        m_streamSessionManager->stop();
    m_houseController.reset();
    m_houseAdapter.reset();
    m_assistantController.reset();
    m_floorplanCommandController.reset();
    m_floorplanController.reset();
    m_floorplanAdapter.reset();
    m_networkController.reset();
    m_networkAdapter.reset();
    m_cameraController.reset();
    m_cameraAdapter.reset();
    m_streamSessionManager.reset();
    m_mediaGatewayClient.reset();
    m_actionController.reset();
    m_actionRegistry.reset();
    m_groupController.reset();
    m_groupExecutor.reset();
    m_groupStore.reset();
    m_macroController.reset();
    m_macroExecutor.reset();
    m_macroStore.reset();
    m_layoutController.reset();
    m_layoutStore.reset();
    m_commandController.reset();
    m_commandManager.reset();
    m_eventBus.reset();
    // Le destructeur de QHttpServer ferme le serveur et son QTcpServer enfant.
    m_server.reset();
    m_router.reset();
    m_auditController.reset();
    m_tokenController.reset();
    m_pairingService.reset();
    m_healthController.reset();
    m_healthAdapter.reset();
    m_tokenStore.reset();
    m_auditLog.reset();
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

HttpRouter *ApiModule::router() const
{
    return m_router.get();
}

TokenStore *ApiModule::tokenStore() const
{
    return m_tokenStore.get();
}

PairingService *ApiModule::pairingService() const
{
    return m_pairingService.get();
}

TokenController *ApiModule::tokenController() const
{
    return m_tokenController.get();
}

AuditLog *ApiModule::auditLog() const
{
    return m_auditLog.get();
}

AuditController *ApiModule::auditController() const
{
    return m_auditController.get();
}

EventBus *ApiModule::eventBus() const
{
    return m_eventBus.get();
}

WsTicketStore *ApiModule::wsTicketStore() const
{
    return m_wsTicketStore.get();
}

WsHub *ApiModule::wsHub() const
{
    return m_wsHub.get();
}

HouseAdapter *ApiModule::houseAdapter() const
{
    return m_houseAdapter.get();
}

HouseController *ApiModule::houseController() const
{
    return m_houseController.get();
}

FloorplanAdapter *ApiModule::floorplanAdapter() const
{
    return m_floorplanAdapter.get();
}

FloorplanController *ApiModule::floorplanController() const
{
    return m_floorplanController.get();
}

FloorplanCommandController *ApiModule::floorplanCommandController() const
{
    return m_floorplanCommandController.get();
}

NetworkAdapter *ApiModule::networkAdapter() const
{
    return m_networkAdapter.get();
}

NetworkController *ApiModule::networkController() const
{
    return m_networkController.get();
}

CameraAdapter *ApiModule::cameraAdapter() const
{
    return m_cameraAdapter.get();
}

CameraController *ApiModule::cameraController() const
{
    return m_cameraController.get();
}

StreamSessionManager *ApiModule::streamSessionManager() const
{
    return m_streamSessionManager.get();
}

VoiceSessionManager *ApiModule::voiceSessionManager() const
{
    return m_voiceSessionManager.get();
}

VoiceController *ApiModule::voiceController() const
{
    return m_voiceController.get();
}

SpeechBridge *ApiModule::speechBridge() const
{
    return m_speechBridge.get();
}

VoiceAudioStore *ApiModule::voiceAudioStore() const
{
    return m_voiceAudioStore.get();
}

VoiceWsHandler *ApiModule::voiceWsHandler() const
{
    return m_voiceWsHandler.get();
}

ActionRegistry *ApiModule::actionRegistry() const
{
    return m_actionRegistry.get();
}

ActionController *ApiModule::actionController() const
{
    return m_actionController.get();
}

CommandManager *ApiModule::commandManager() const
{
    return m_commandManager.get();
}

CommandController *ApiModule::commandController() const
{
    return m_commandController.get();
}

GroupStore *ApiModule::groupStore() const
{
    return m_groupStore.get();
}

GroupExecutor *ApiModule::groupExecutor() const
{
    return m_groupExecutor.get();
}

GroupController *ApiModule::groupController() const
{
    return m_groupController.get();
}

MacroStore *ApiModule::macroStore() const
{
    return m_macroStore.get();
}

MacroExecutor *ApiModule::macroExecutor() const
{
    return m_macroExecutor.get();
}

MacroController *ApiModule::macroController() const
{
    return m_macroController.get();
}

LayoutStore *ApiModule::layoutStore() const
{
    return m_layoutStore.get();
}

LayoutController *ApiModule::layoutController() const
{
    return m_layoutController.get();
}

AssistantController *ApiModule::assistantController() const
{
    return m_assistantController.get();
}
