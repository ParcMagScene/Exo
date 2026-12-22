#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QUrl>

#include <functional>

class EventBus;
class HouseAdapter;
class SceneExecutor;
class QTimer;
class QWebSocket;

// Gestionnaire de commandes de l'API v1 (T-20).
//
// - Envoie une commande à un appareil du cache HouseAdapter via l'action
//   apply_command du service domotique existant.
// - Contrôle l'appareil (404 not_found), la capacité (422
//   capability_not_supported), les valeurs (422 validation_failed),
//   l'état hors ligne (503 device_offline) et l'occupation (409
//   device_busy).
// - Suit le cycle pending -> running -> done / failed / timeout et publie
//   command.updated sur le sujet command:<id> (routé aussi vers commands).
// - Gère les lots de 1 à 50 commandes en mode parallel ou sequential avec
//   un résultat par élément et le statut partial si une partie échoue.
// - Un délai dépassé donne le statut timeout avec l'erreur command_timeout.
class CommandManager : public QObject
{
    Q_OBJECT

public:
    static constexpr int kDefaultTimeoutMs = 5000;
    static constexpr int kMinTimeoutMs = 100;
    static constexpr int kMaxTimeoutMs = 60000;
    static constexpr int kDefaultSceneTimeoutMs = 30000;
    static constexpr int kMinBatchItems = 1;
    static constexpr int kMaxBatchItems = 50;

    struct Request {
        QString deviceId;
        QString action;
        QJsonObject params;
        int timeoutMs = kDefaultTimeoutMs;
    };

    struct SubmitResult {
        bool ok = false;
        int httpStatus = 0;
        QString errorCode;
        QString errorMessage;
        QJsonObject details;
        QJsonObject command;
    };

    struct MacroStep {
        Request request;
        QString groupId;
        QString sceneId;
        int delayMs = 0;
        bool waitForCompletion = true;
    };

    explicit CommandManager(EventBus *eventBus = nullptr,
                            HouseAdapter *houseAdapter = nullptr,
                            QObject *parent = nullptr);
    ~CommandManager() override;

    void setEventBus(EventBus *eventBus);
    EventBus *eventBus() const;
    void setHouseAdapter(HouseAdapter *houseAdapter);
    HouseAdapter *houseAdapter() const;
    void setHomeGraphUrl(const QUrl &url);
    QUrl homeGraphUrl() const;
    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;

    // Annule les commandes en cours et vide les caches.
    void stop();

    // Valide le corps et crée la commande. La réponse contient la commande
    // pending ; l'exécution démarre juste après (boucle d'événements).
    SubmitResult submit(const QJsonObject &requestBody, const QString &tokenId);
    SubmitResult submitBatch(const QJsonObject &requestBody, const QString &tokenId);
    // Lance un groupe existant (T-23) : commande target group:<groupId>,
    // action run, un résultat par élément (statut global partial si échec).
    SubmitResult submitGroup(const QString &groupId,
                             const QJsonArray &items,
                             const QString &tokenId);
    // Lance une macro existante (T-24) : commande target macro:<macroId>,
    // action run, étapes séquentielles avec délais et arrêt sur échec.
    SubmitResult submitMacro(const QString &macroId,
                             const QJsonArray &steps,
                             bool stopOnError,
                             const QString &tokenId);
    // Lance une scène existante (T-22) : commande target scene:<sceneId>,
    // action run, exécution par run_scenario du service domotique.
    SubmitResult submitScene(const QString &sceneId,
                             const QString &sceneName,
                             const QString &tokenId,
                             const QJsonObject &params = QJsonObject(),
                             int timeoutMs = kDefaultSceneTimeoutMs);
    // Enregistre une commande du plan 2D (T-25) : target floorplan:<floor>,
    // action = commande, résultat immédiat (statut done).
    SubmitResult submitFloorplan(const QString &floorId,
                                 const QString &action,
                                 const QJsonObject &result,
                                 const QString &tokenId);
    // Enregistre une question d'assistant (T-26) : target
    // assistant:<conversationId>, action assistant.ask, statut pending.
    SubmitResult submitAssistant(const QString &conversationId,
                                 const QString &tokenId);
    // Termine une commande d'assistant (done ou failed) et republie
    // command.updated.
    void completeAssistant(const QString &commandId,
                           bool ok,
                           const QJsonObject &result = QJsonObject(),
                           const QString &errorCode = QString(),
                           const QString &errorMessage = QString());

    // Commande visible seulement par le jeton qui l'a créée.
    QJsonObject command(const QString &commandId, const QString &tokenId) const;
    bool isDeviceBusy(const QString &deviceId) const;
    int commandCount() const;

    // Validation d'un CommandRequest et des paramètres d'une action.
    static bool validateRequestObject(const QJsonObject &body,
                                      Request *request,
                                      QJsonObject *details);
    static bool validateParams(const QString &action,
                               const QJsonObject &params,
                               QJsonObject *details);

private:
    struct CommandRecord {
        QJsonObject json;
        QString tokenId;
        Request single;
        bool batch = false;
        bool scene = false;
        bool macro = false;
        QString macroId;
        QList<MacroStep> macroSteps;
        bool stopOnError = true;
        bool macroStopped = false;
        QHash<int, QJsonObject> macroResults;
        QString sceneId;
        QString sceneName;
        int sceneTimeoutMs = kDefaultSceneTimeoutMs;
        QString mode = QStringLiteral("parallel");
        QList<Request> items;
        QList<int> acceptedIndices;
        QJsonArray results;
        int nextAccepted = 0;
        int pending = 0;
    };

    struct Execution {
        QString commandId;
        QString deviceId;
        QString action;
        int itemIndex = -1; // -1 : commande simple
        QWebSocket *socket = nullptr;
        QTimer *timer = nullptr;
    };

    SubmitResult submitItemsBatch(const QString &target,
                                  const QString &action,
                                  const QString &mode,
                                  const QList<Request> &items,
                                  const QString &tokenId);
    SubmitResult failure(int status,
                         const QString &code,
                         const QString &message,
                         const QJsonObject &details = QJsonObject()) const;
    bool subsystemReady() const;
    bool checkItem(const Request &request,
                   QString *errorCode,
                   QString *errorMessage,
                   int *httpStatus,
                   QJsonObject *details) const;
    bool isCapabilitySupported(const QString &deviceId, const QString &action) const;
    QString nextCommandId() const;
    QString timestamp() const;
    void publishCommand(const QString &commandId);

    void startSingle(const QString &commandId);
    void startBatch(const QString &commandId);
    void startScene(const QString &commandId);
    void startMacro(const QString &commandId);
    void scheduleMacroStep(const QString &commandId, int index);
    void beginMacroStep(const QString &commandId, int index);
    void finalizeMacroIfDone(const QString &commandId);
    void onSceneFinished(const QString &requestId,
                         bool ok,
                         const QJsonObject &result,
                         const QString &errorMessage,
                         bool timedOut);
    void launchNextBatchItem(const QString &commandId);
    void startExecution(const QString &execKey,
                        const QString &commandId,
                        const Request &request,
                        int itemIndex);
    void onExecutionText(const QString &execKey, const QString &text);
    void onExecutionError(const QString &execKey);
    void onExecutionTimeout(const QString &execKey);
    void finishExecutionSuccess(const QString &execKey, const QJsonObject &result);
    void finishExecutionFailure(const QString &execKey,
                                const QString &status,
                                const QString &code,
                                const QString &message,
                                const QJsonObject &details = QJsonObject());
    void cleanupExecution(const Execution &execution);
    void clearBusy(const QString &deviceId, const QString &commandId);
    void finalizeBatchIfDone(const QString &commandId);
    static QString executionKey(const QString &commandId, int itemIndex);

    EventBus *m_eventBus = nullptr;
    HouseAdapter *m_houseAdapter = nullptr;
    SceneExecutor *m_sceneExecutor = nullptr;
    QUrl m_homeGraphUrl;
    std::function<QDateTime()> m_clock;

    QHash<QString, CommandRecord> m_commands;
    QHash<QString, QString> m_busyByDevice;
    QHash<QString, Execution> m_executions;
};
