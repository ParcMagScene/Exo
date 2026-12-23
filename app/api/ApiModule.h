#pragma once

#include "ApiConfig.h"

#include <QDateTime>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QtGlobal>

#include <memory>

class QHttpServer;
class ActionController;
class ActionRegistry;
class AssistantBackend;
class AssistantController;
class AuditController;
class CommandController;
class CommandManager;
class GroupController;
class GroupExecutor;
class GroupStore;
class MacroController;
class MacroExecutor;
class MacroStore;
class EventBus;
class WsHub;
class WsTicketStore;
class AuditLog;
class HealthAdapter;
class HealthController;
class HouseAdapter;
class HouseController;
class LayoutController;
class LayoutStore;
class FloorplanAdapter;
class FloorplanCommandController;
class FloorplanController;
class NetworkAdapter;
class NetworkController;
class CameraAdapter;
class CameraController;
class HttpRouter;
class MediaGatewayClient;
class StreamSessionManager;
class VoiceSessionManager;
class VoiceController;
class SpeechBridge;
class VoiceSpeechBackend;
class VoiceAudioStore;
class VoiceWsHandler;
class PairingService;
class ServiceRegistry;
class TokenController;
class TokenStore;

// Module API v1 (T-04 à T-10) : serveur HTTP dans le processus EXO.
// Il charge config/api/api.json au démarrage, écoute sur 127.0.0.1:port,
// expose les routes via HttpRouter (jeton, rôle, erreurs, limites), tient
// le journal d'audit avec rotation et s'arrête proprement.
class ApiModule : public QObject
{
    Q_OBJECT

public:
    explicit ApiModule(QObject *parent = nullptr);
    ~ApiModule() override;

    // Source des états de services pour l'adaptateur de santé.
    // À appeler avant start() (le cœur passe serviceSupervisor.registry()).
    void setServiceRegistry(ServiceRegistry *registry);

    // Service domotique existant lu par HouseAdapter (T-15).
    // À appeler avant start() pour activer la lecture des pièces, appareils
    // et scènes. Sans appel, l'adaptateur reste inactif (routes en 503).
    void setHomeGraphUrl(const QUrl &url);
    QUrl homeGraphUrl() const;

    // Plan 2D (T-16) : fichier du module app/floorplan. À appeler avant
    // start(). Sans appel, EXO_FLOORPLAN_FILE ou config/floorplan.json.
    void setFloorplanPath(const QString &path);
    QString floorplanPath() const;

    // Service réseau existant lu par NetworkAdapter (T-16, CM-18).
    // À appeler avant start() pour activer la carte réseau. Sans appel,
    // l'adaptateur reste inactif (route en 503).
    void setNetworkUrl(const QUrl &url);
    QUrl networkUrl() const;

    // Service caméra existant lu par CameraAdapter (T-16).
    // À appeler avant start() pour activer la liste des caméras. Sans appel,
    // l'adaptateur reste inactif (liste vide).
    void setCameraServiceUrl(const QUrl &url);
    QUrl cameraServiceUrl() const;

    // Assistant existant lu par AssistantController (T-26).
    // À appeler avant start() pour activer les questions texte. Sans appel,
    // les routes assistant répondent 503 subsystem_unavailable.
    // Le module ne prend pas possession du pointeur.
    void setAssistantBackend(AssistantBackend *backend);

    // Voix en production (T-33) : URL des services STT et TTS existants,
    // langue et voix. À appeler avant start(). Sans appel, les valeurs par
    // défaut du backend sont utilisées.
    void setSpeechServiceUrls(const QUrl &sttUrl, const QUrl &ttsUrl);
    void setSpeechLanguage(const QString &language);
    void setSpeechVoice(const QString &voice);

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
    HttpRouter *router() const;
    TokenStore *tokenStore() const;
    PairingService *pairingService() const;
    TokenController *tokenController() const;
    AuditLog *auditLog() const;
    AuditController *auditController() const;
    EventBus *eventBus() const;
    WsTicketStore *wsTicketStore() const;
    WsHub *wsHub() const;
    HouseAdapter *houseAdapter() const;
    HouseController *houseController() const;
    FloorplanAdapter *floorplanAdapter() const;
    FloorplanController *floorplanController() const;
    FloorplanCommandController *floorplanCommandController() const;
    NetworkAdapter *networkAdapter() const;
    NetworkController *networkController() const;
    CameraAdapter *cameraAdapter() const;
    CameraController *cameraController() const;
    StreamSessionManager *streamSessionManager() const;
    VoiceSessionManager *voiceSessionManager() const;
    VoiceController *voiceController() const;
    SpeechBridge *speechBridge() const;
    VoiceAudioStore *voiceAudioStore() const;
    VoiceWsHandler *voiceWsHandler() const;
    ActionRegistry *actionRegistry() const;
    ActionController *actionController() const;
    CommandManager *commandManager() const;
    CommandController *commandController() const;
    GroupStore *groupStore() const;
    GroupExecutor *groupExecutor() const;
    GroupController *groupController() const;
    MacroStore *macroStore() const;
    MacroExecutor *macroExecutor() const;
    MacroController *macroController() const;
    LayoutStore *layoutStore() const;
    LayoutController *layoutController() const;
    AssistantController *assistantController() const;

signals:
    void started(quint16 port);
    void stopped();

private:
    std::unique_ptr<QHttpServer> m_server;
    std::unique_ptr<HealthAdapter> m_healthAdapter;
    std::unique_ptr<HealthController> m_healthController;
    std::unique_ptr<HttpRouter> m_router;
    std::unique_ptr<TokenStore> m_tokenStore;
    std::unique_ptr<PairingService> m_pairingService;
    std::unique_ptr<TokenController> m_tokenController;
    std::unique_ptr<AuditLog> m_auditLog;
    std::unique_ptr<AuditController> m_auditController;
    std::unique_ptr<EventBus> m_eventBus;
    std::unique_ptr<WsTicketStore> m_wsTicketStore;
    std::unique_ptr<WsHub> m_wsHub;
    std::unique_ptr<HouseAdapter> m_houseAdapter;
    std::unique_ptr<HouseController> m_houseController;
    std::unique_ptr<FloorplanAdapter> m_floorplanAdapter;
    std::unique_ptr<FloorplanController> m_floorplanController;
    std::unique_ptr<FloorplanCommandController> m_floorplanCommandController;
    std::unique_ptr<NetworkAdapter> m_networkAdapter;
    std::unique_ptr<NetworkController> m_networkController;
    std::unique_ptr<CameraAdapter> m_cameraAdapter;
    std::unique_ptr<CameraController> m_cameraController;
    std::unique_ptr<MediaGatewayClient> m_mediaGatewayClient;
    std::unique_ptr<StreamSessionManager> m_streamSessionManager;
    std::unique_ptr<VoiceSessionManager> m_voiceSessionManager;
    std::unique_ptr<VoiceController> m_voiceController;
    std::unique_ptr<SpeechBridge> m_speechBridge;
#ifdef EXO_API_PRODUCTION_VOICE
    std::unique_ptr<VoiceSpeechBackend> m_voiceSpeechBackend;
#endif
    std::unique_ptr<VoiceAudioStore> m_voiceAudioStore;
    std::unique_ptr<VoiceWsHandler> m_voiceWsHandler;
    std::unique_ptr<ActionRegistry> m_actionRegistry;
    std::unique_ptr<ActionController> m_actionController;
    std::unique_ptr<CommandManager> m_commandManager;
    std::unique_ptr<CommandController> m_commandController;
    std::unique_ptr<GroupStore> m_groupStore;
    std::unique_ptr<GroupExecutor> m_groupExecutor;
    std::unique_ptr<GroupController> m_groupController;
    std::unique_ptr<MacroStore> m_macroStore;
    std::unique_ptr<MacroExecutor> m_macroExecutor;
    std::unique_ptr<MacroController> m_macroController;
    std::unique_ptr<LayoutStore> m_layoutStore;
    std::unique_ptr<LayoutController> m_layoutController;
    std::unique_ptr<AssistantController> m_assistantController;
    ApiConfig m_config;
    QString m_configPath;
    ServiceRegistry *m_serviceRegistry = nullptr;
    QUrl m_homeGraphUrl;
    bool m_homeGraphEnabled = false;
    QString m_floorplanPath;
    QUrl m_networkUrl;
    bool m_networkEnabled = false;
    QUrl m_cameraServiceUrl;
    bool m_cameraEnabled = false;
    AssistantBackend *m_assistantBackend = nullptr;
    QUrl m_sttUrl;
    QUrl m_ttsUrl;
    QString m_speechLanguage;
    QString m_speechVoice;
    QDateTime m_startedAt;
    bool m_running = false;
    quint16 m_port = 0;
    QString m_lastError;
};
