#include "CommandManager.h"

#include "EventBus.h"
#include "HouseAdapter.h"
#include "SceneExecutor.h"

#include <QAbstractSocket>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QTimer>
#include <QUuid>
#include <QWebSocket>
#include <QWebSocketProtocol>

#include <cmath>

Q_LOGGING_CATEGORY(lcCommandManager, "exo.api.commands")

namespace {

QJsonObject errorObject(const QString &code,
                        const QString &message,
                        const QJsonObject &details = QJsonObject())
{
    QJsonObject error;
    error.insert(QStringLiteral("code"), code);
    error.insert(QStringLiteral("message"), message);
    if (!details.isEmpty())
        error.insert(QStringLiteral("details"), details);
    return error;
}

QJsonObject resultObject(const QString &target,
                         const QString &action,
                         const QString &status,
                         const QString &errorCode = QString(),
                         const QString &errorMessage = QString(),
                         const QJsonObject &details = QJsonObject())
{
    QJsonObject result;
    result.insert(QStringLiteral("target"), target);
    if (!action.isEmpty())
        result.insert(QStringLiteral("action"), action);
    result.insert(QStringLiteral("status"), status);
    if (!errorCode.isEmpty())
        result.insert(QStringLiteral("error"),
                      errorObject(errorCode, errorMessage, details));
    return result;
}

} // namespace

CommandManager::CommandManager(EventBus *eventBus,
                               HouseAdapter *houseAdapter,
                               QObject *parent)
    : QObject(parent)
    , m_eventBus(eventBus)
    , m_houseAdapter(houseAdapter)
    , m_sceneExecutor(new SceneExecutor(this))
{
    connect(m_sceneExecutor, &SceneExecutor::finished, this,
            &CommandManager::onSceneFinished);
}

CommandManager::~CommandManager()
{
    stop();
}

void CommandManager::setEventBus(EventBus *eventBus)
{
    m_eventBus = eventBus;
}

EventBus *CommandManager::eventBus() const
{
    return m_eventBus;
}

void CommandManager::setHouseAdapter(HouseAdapter *houseAdapter)
{
    m_houseAdapter = houseAdapter;
}

HouseAdapter *CommandManager::houseAdapter() const
{
    return m_houseAdapter;
}

void CommandManager::setHomeGraphUrl(const QUrl &url)
{
    m_homeGraphUrl = url;
    if (m_sceneExecutor)
        m_sceneExecutor->setHomeGraphUrl(url);
}

QUrl CommandManager::homeGraphUrl() const
{
    return m_homeGraphUrl;
}

void CommandManager::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime CommandManager::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

QString CommandManager::timestamp() const
{
    return now().toString(Qt::ISODate);
}

void CommandManager::stop()
{
    if (m_sceneExecutor)
        m_sceneExecutor->stop();
    const QStringList keys = m_executions.keys();
    for (const QString &key : keys) {
        const Execution execution = m_executions.take(key);
        cleanupExecution(execution);
    }
    m_commands.clear();
    m_busyByDevice.clear();
}

CommandManager::SubmitResult CommandManager::failure(int status,
                                                     const QString &code,
                                                     const QString &message,
                                                     const QJsonObject &details) const
{
    SubmitResult result;
    result.ok = false;
    result.httpStatus = status;
    result.errorCode = code;
    result.errorMessage = message;
    result.details = details;
    return result;
}

bool CommandManager::subsystemReady() const
{
    return m_houseAdapter && m_houseAdapter->hasData()
        && m_homeGraphUrl.isValid() && !m_homeGraphUrl.isEmpty();
}

bool CommandManager::validateRequestObject(const QJsonObject &body,
                                           Request *request,
                                           QJsonObject *details)
{
    if (!request || !details)
        return false;

    *details = QJsonObject();
    Request parsed;

    const QJsonValue deviceValue = body.value(QStringLiteral("deviceId"));
    if (!deviceValue.isString() || deviceValue.toString().trimmed().isEmpty()) {
        details->insert(QStringLiteral("deviceId"),
                        QStringLiteral("Identifiant d'appareil requis"));
    } else {
        parsed.deviceId = deviceValue.toString().trimmed();
    }

    const QJsonValue actionValue = body.value(QStringLiteral("action"));
    if (!actionValue.isString() || actionValue.toString().trimmed().isEmpty()) {
        details->insert(QStringLiteral("action"), QStringLiteral("Action requise"));
    } else {
        const QString action = actionValue.toString().trimmed();
        if (action.size() > 64)
            details->insert(QStringLiteral("action"),
                            QStringLiteral("Action trop longue (64 caractères maximum)"));
        else
            parsed.action = action;
    }

    const QJsonValue paramsValue = body.value(QStringLiteral("params"));
    if (!paramsValue.isUndefined() && !paramsValue.isNull()) {
        if (!paramsValue.isObject())
            details->insert(QStringLiteral("params"), QStringLiteral("Objet attendu"));
        else
            parsed.params = paramsValue.toObject();
    }

    const QJsonValue timeoutValue = body.value(QStringLiteral("timeoutMs"));
    if (!timeoutValue.isUndefined() && !timeoutValue.isNull()) {
        double raw = 0.0;
        bool valid = timeoutValue.isDouble();
        if (valid) {
            raw = timeoutValue.toDouble();
            valid = std::isfinite(raw) && std::floor(raw) == raw
                && raw >= kMinTimeoutMs && raw <= kMaxTimeoutMs;
        }
        if (!valid) {
            details->insert(QStringLiteral("timeoutMs"),
                            QStringLiteral("Entier entre %1 et %2 attendu")
                                .arg(kMinTimeoutMs)
                                .arg(kMaxTimeoutMs));
        } else {
            parsed.timeoutMs = static_cast<int>(raw);
        }
    }

    if (!details->isEmpty())
        return false;
    *request = parsed;
    return true;
}

bool CommandManager::validateParams(const QString &action,
                                    const QJsonObject &params,
                                    QJsonObject *details)
{
    if (!details)
        return false;
    *details = QJsonObject();

    auto checkInteger = [&details, &params](const QString &name,
                                            int minimum,
                                            int maximum) {
        const QJsonValue value = params.value(name);
        if (!value.isDouble()) {
            details->insert(name, QStringLiteral("Entier entre %1 et %2 attendu")
                                      .arg(minimum)
                                      .arg(maximum));
            return;
        }
        const double raw = value.toDouble();
        if (!std::isfinite(raw) || std::floor(raw) != raw) {
            details->insert(name, QStringLiteral("Entier entre %1 et %2 attendu")
                                      .arg(minimum)
                                      .arg(maximum));
            return;
        }
        if (raw < minimum || raw > maximum) {
            details->insert(name, QStringLiteral("Valeur hors plage %1-%2")
                                      .arg(minimum)
                                      .arg(maximum));
        }
    };

    if (action == QLatin1String("setLevel")) {
        checkInteger(QStringLiteral("level"), 0, 100);
    } else if (action == QLatin1String("setPosition")) {
        checkInteger(QStringLiteral("position"), 0, 100);
    } else if (action == QLatin1String("setVolume")) {
        checkInteger(QStringLiteral("volume"), 0, 100);
    } else if (action == QLatin1String("setTemperature")) {
        const QJsonValue value = params.value(QStringLiteral("temperature"));
        if (!value.isDouble()) {
            details->insert(QStringLiteral("temperature"),
                            QStringLiteral("Nombre entre 5 et 35 attendu"));
        } else {
            const double raw = value.toDouble();
            if (!std::isfinite(raw) || raw < 5.0 || raw > 35.0) {
                details->insert(QStringLiteral("temperature"),
                                QStringLiteral("Valeur hors plage 5-35"));
            }
        }
    } else if (action == QLatin1String("setColor")) {
        const QJsonValue value = params.value(QStringLiteral("color"));
        if (!value.isString() || value.toString().trimmed().isEmpty())
            details->insert(QStringLiteral("color"), QStringLiteral("Couleur requise"));
    } else if (action == QLatin1String("setSource")) {
        const QJsonValue value = params.value(QStringLiteral("source"));
        if (!value.isString() || value.toString().trimmed().isEmpty())
            details->insert(QStringLiteral("source"), QStringLiteral("Source requise"));
    } else if (action == QLatin1String("setMode")) {
        const QJsonValue value = params.value(QStringLiteral("mode"));
        if (!value.isString() || value.toString().trimmed().isEmpty())
            details->insert(QStringLiteral("mode"), QStringLiteral("Mode requis"));
    } else if (action == QLatin1String("setMute")) {
        const QJsonValue value = params.value(QStringLiteral("mute"));
        if (!value.isBool())
            details->insert(QStringLiteral("mute"), QStringLiteral("Booléen attendu"));
    }
    return details->isEmpty();
}

QString CommandManager::nextCommandId() const
{
    for (;;) {
        const QString candidate = QStringLiteral("cmd_")
            + QUuid::createUuid().toString(QUuid::Id128).left(16);
        if (!m_commands.contains(candidate))
            return candidate;
    }
}

bool CommandManager::isCapabilitySupported(const QString &deviceId,
                                           const QString &action) const
{
    if (!m_houseAdapter)
        return false;
    const QJsonObject device = m_houseAdapter->device(deviceId);
    if (device.isEmpty())
        return false;
    const QJsonArray capabilities = device.value(QStringLiteral("capabilities")).toArray();
    for (const QJsonValue &value : capabilities) {
        if (value.toString() == action)
            return true;
    }
    return false;
}

bool CommandManager::checkItem(const Request &request,
                               QString *errorCode,
                               QString *errorMessage,
                               int *httpStatus,
                               QJsonObject *details) const
{
    const QJsonObject device = m_houseAdapter ? m_houseAdapter->device(request.deviceId)
                                              : QJsonObject();
    if (device.isEmpty()) {
        *httpStatus = 404;
        *errorCode = QStringLiteral("not_found");
        *errorMessage = QStringLiteral("Appareil inconnu");
        return false;
    }
    if (!isCapabilitySupported(request.deviceId, request.action)) {
        *httpStatus = 422;
        *errorCode = QStringLiteral("capability_not_supported");
        *errorMessage = QStringLiteral("Action non supportée par cet appareil");
        return false;
    }
    QJsonObject paramDetails;
    if (!validateParams(request.action, request.params, &paramDetails)) {
        *httpStatus = 422;
        *errorCode = QStringLiteral("validation_failed");
        *errorMessage = QStringLiteral("Requête invalide");
        if (details)
            *details = paramDetails;
        return false;
    }
    if (!device.value(QStringLiteral("online")).toBool()) {
        *httpStatus = 503;
        *errorCode = QStringLiteral("device_offline");
        *errorMessage = QStringLiteral("Appareil hors ligne");
        return false;
    }
    if (isDeviceBusy(request.deviceId)) {
        *httpStatus = 409;
        *errorCode = QStringLiteral("device_busy");
        *errorMessage = QStringLiteral("Appareil occupé par une commande en cours");
        return false;
    }
    return true;
}

bool CommandManager::isDeviceBusy(const QString &deviceId) const
{
    return m_busyByDevice.contains(deviceId);
}

int CommandManager::commandCount() const
{
    return m_commands.size();
}

void CommandManager::clearBusy(const QString &deviceId, const QString &commandId)
{
    if (m_busyByDevice.value(deviceId) == commandId)
        m_busyByDevice.remove(deviceId);
}

void CommandManager::publishCommand(const QString &commandId)
{
    if (!m_eventBus)
        return;
    const auto it = m_commands.constFind(commandId);
    if (it == m_commands.constEnd())
        return;
    m_eventBus->publish(QStringLiteral("command:") + commandId,
                        QStringLiteral("command.updated"), it->json);
}

CommandManager::SubmitResult CommandManager::submit(const QJsonObject &requestBody,
                                                    const QString &tokenId)
{
    Request request;
    QJsonObject details;
    if (!validateRequestObject(requestBody, &request, &details))
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Requête invalide"), details);

    if (!subsystemReady())
        return failure(503, QStringLiteral("subsystem_unavailable"),
                       QStringLiteral("Service domotique indisponible"));

    QString errorCode;
    QString errorMessage;
    int httpStatus = 0;
    QJsonObject itemDetails;
    if (!checkItem(request, &errorCode, &errorMessage, &httpStatus, &itemDetails))
        return failure(httpStatus, errorCode, errorMessage, itemDetails);

    const QString commandId = nextCommandId();
    QJsonObject command;
    command.insert(QStringLiteral("commandId"), commandId);
    command.insert(QStringLiteral("status"), QStringLiteral("pending"));
    command.insert(QStringLiteral("target"),
                   QStringLiteral("device:") + request.deviceId);
    command.insert(QStringLiteral("action"), request.action);
    if (!request.params.isEmpty())
        command.insert(QStringLiteral("params"), request.params);
    command.insert(QStringLiteral("createdAt"), timestamp());

    CommandRecord record;
    record.json = command;
    record.tokenId = tokenId;
    record.single = request;
    m_commands.insert(commandId, record);
    m_busyByDevice.insert(request.deviceId, commandId);

    publishCommand(commandId);
    QTimer::singleShot(0, this, [this, commandId]() { startSingle(commandId); });

    SubmitResult result;
    result.ok = true;
    result.httpStatus = 202;
    result.command = command;
    return result;
}

CommandManager::SubmitResult CommandManager::submitBatch(const QJsonObject &requestBody,
                                                         const QString &tokenId)
{
    QJsonObject details;
    const QJsonValue itemsValue = requestBody.value(QStringLiteral("items"));
    if (!itemsValue.isArray()) {
        details.insert(QStringLiteral("items"),
                       QStringLiteral("Tableau de 1 à 50 commandes attendu"));
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Requête invalide"), details);
    }
    const QJsonArray rawItems = itemsValue.toArray();
    if (rawItems.size() < kMinBatchItems || rawItems.size() > kMaxBatchItems) {
        details.insert(QStringLiteral("items"),
                       QStringLiteral("1 à 50 commandes attendues"));
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Requête invalide"), details);
    }

    QString mode = QStringLiteral("parallel");
    const QJsonValue modeValue = requestBody.value(QStringLiteral("mode"));
    if (!modeValue.isUndefined() && !modeValue.isNull()) {
        const QString rawMode = modeValue.isString() ? modeValue.toString().trimmed()
                                                     : QString();
        if (rawMode != QLatin1String("parallel")
            && rawMode != QLatin1String("sequential")) {
            details.insert(QStringLiteral("mode"),
                           QStringLiteral("Mode invalide (parallel ou sequential)"));
        } else {
            mode = rawMode;
        }
    }

    QList<Request> items;
    for (int index = 0; index < rawItems.size(); ++index) {
        Request item;
        QJsonObject itemDetails;
        const QJsonValue value = rawItems.at(index);
        if (!value.isObject()) {
            details.insert(QStringLiteral("items[%1]").arg(index),
                           QStringLiteral("Objet attendu"));
            items.append(Request());
            continue;
        }
        if (!validateRequestObject(value.toObject(), &item, &itemDetails)) {
            for (auto it = itemDetails.constBegin(); it != itemDetails.constEnd(); ++it) {
                details.insert(QStringLiteral("items[%1].%2").arg(index).arg(it.key()),
                               it.value().toString());
            }
            items.append(Request());
            continue;
        }
        items.append(item);
    }
    if (!details.isEmpty())
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Requête invalide"), details);

    return submitItemsBatch(QStringLiteral("batch"), QStringLiteral("batch"), mode,
                            items, tokenId);
}

CommandManager::SubmitResult CommandManager::submitGroup(const QString &groupId,
                                                         const QJsonArray &items,
                                                         const QString &tokenId)
{
    const QString id = groupId.trimmed();
    if (id.isEmpty())
        return failure(404, QStringLiteral("not_found"),
                       QStringLiteral("Ressource inconnue"));

    QJsonObject details;
    if (items.size() < kMinBatchItems || items.size() > kMaxBatchItems) {
        details.insert(QStringLiteral("items"),
                       QStringLiteral("1 à 50 commandes attendues"));
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Requête invalide"), details);
    }

    QList<Request> parsedItems;
    for (int index = 0; index < items.size(); ++index) {
        const QJsonValue value = items.at(index);
        if (!value.isObject()) {
            details.insert(QStringLiteral("items[%1]").arg(index),
                           QStringLiteral("Objet attendu"));
            parsedItems.append(Request());
            continue;
        }
        Request item;
        QJsonObject itemDetails;
        if (!validateRequestObject(value.toObject(), &item, &itemDetails)) {
            for (auto it = itemDetails.constBegin(); it != itemDetails.constEnd(); ++it) {
                details.insert(QStringLiteral("items[%1].%2").arg(index).arg(it.key()),
                               it.value().toString());
            }
            parsedItems.append(Request());
            continue;
        }
        parsedItems.append(item);
    }
    if (!details.isEmpty()) {
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Requête invalide"), details);
    }

        return submitItemsBatch(QStringLiteral("group:") + id, QStringLiteral("run"),
                            QStringLiteral("parallel"), parsedItems, tokenId);
}

CommandManager::SubmitResult CommandManager::submitMacro(const QString &macroId,
                                                         const QJsonArray &steps,
                                                         bool stopOnError,
                                                         const QString &tokenId)
{
    const QString id = macroId.trimmed();
    if (id.isEmpty())
        return failure(404, QStringLiteral("not_found"),
                       QStringLiteral("Ressource inconnue"));

    QJsonObject details;
    if (steps.size() < kMinBatchItems || steps.size() > kMaxBatchItems) {
        details.insert(QStringLiteral("steps"),
                       QStringLiteral("1 à 50 étapes attendues"));
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Requête invalide"), details);
    }

    QList<MacroStep> parsedSteps;
    for (int index = 0; index < steps.size(); ++index) {
        const QJsonValue value = steps.at(index);
        const QString prefix = QStringLiteral("steps[%1]").arg(index);
        if (!value.isObject()) {
            details.insert(prefix, QStringLiteral("Objet attendu"));
            parsedSteps.append(MacroStep());
            continue;
        }
        const QJsonObject raw = value.toObject();
        MacroStep step;
        const QString deviceId = raw.value(QStringLiteral("deviceId")).toString().trimmed();
        const QString groupId = raw.value(QStringLiteral("groupId")).toString().trimmed();
        const QString sceneId = raw.value(QStringLiteral("sceneId")).toString().trimmed();
        if (!deviceId.isEmpty()) {
            QJsonObject stepDetails;
            if (!validateRequestObject(raw, &step.request, &stepDetails)) {
                for (auto it = stepDetails.constBegin(); it != stepDetails.constEnd(); ++it) {
                    details.insert(prefix + QStringLiteral(".") + it.key(),
                                   it.value().toString());
                }
            }
        } else if (!groupId.isEmpty()) {
            step.groupId = groupId;
            step.request.action = raw.value(QStringLiteral("action")).toString().trimmed();
        } else if (!sceneId.isEmpty()) {
            step.sceneId = sceneId;
            step.request.action = raw.value(QStringLiteral("action")).toString().trimmed();
        } else {
            details.insert(prefix + QStringLiteral(".deviceId"),
                           QStringLiteral("Identifiant d'appareil, de groupe ou de scène requis"));
        }

        const QJsonValue delayValue = raw.value(QStringLiteral("delayMs"));
        if (!delayValue.isUndefined() && !delayValue.isNull()) {
            const double rawDelay = delayValue.isDouble() ? delayValue.toDouble() : -1.0;
            const bool valid = delayValue.isDouble() && std::isfinite(rawDelay)
                && std::floor(rawDelay) == rawDelay && rawDelay >= 0.0
                && rawDelay <= 3600000.0;
            if (!valid) {
                details.insert(prefix + QStringLiteral(".delayMs"),
                               QStringLiteral("Entier entre 0 et 3600000 attendu"));
            } else {
                step.delayMs = static_cast<int>(rawDelay);
            }
        }
        const QJsonValue waitValue = raw.value(QStringLiteral("waitForCompletion"));
        if (!waitValue.isUndefined() && !waitValue.isNull()) {
            if (!waitValue.isBool()) {
                details.insert(prefix + QStringLiteral(".waitForCompletion"),
                               QStringLiteral("Booléen attendu"));
            } else {
                step.waitForCompletion = waitValue.toBool();
            }
        }
        parsedSteps.append(step);
    }
    if (!details.isEmpty()) {
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Requête invalide"), details);
    }

    if (!subsystemReady())
        return failure(503, QStringLiteral("subsystem_unavailable"),
                       QStringLiteral("Service domotique indisponible"));

    const QString commandId = nextCommandId();
    QJsonObject command;
    command.insert(QStringLiteral("commandId"), commandId);
    command.insert(QStringLiteral("status"), QStringLiteral("pending"));
    command.insert(QStringLiteral("target"), QStringLiteral("macro:") + id);
    command.insert(QStringLiteral("action"), QStringLiteral("run"));
    command.insert(QStringLiteral("createdAt"), timestamp());

    CommandRecord record;
    record.json = command;
    record.tokenId = tokenId;
    record.macro = true;
    record.macroId = id;
    record.macroSteps = parsedSteps;
    record.stopOnError = stopOnError;
    m_commands.insert(commandId, record);

    publishCommand(commandId);
    QTimer::singleShot(0, this, [this, commandId]() { startMacro(commandId); });

    SubmitResult result;
    result.ok = true;
    result.httpStatus = 202;
    result.command = command;
    return result;
}

CommandManager::SubmitResult CommandManager::submitItemsBatch(
const QString &target,
                                                              const QString &action,
                                                              const QString &mode,
                                                              const QList<Request> &items,
                                                              const QString &tokenId)
{
    if (!subsystemReady())
        return failure(503, QStringLiteral("subsystem_unavailable"),
                       QStringLiteral("Service domotique indisponible"));

    const QString commandId = nextCommandId();
    QJsonObject command;
    command.insert(QStringLiteral("commandId"), commandId);
    command.insert(QStringLiteral("status"), QStringLiteral("pending"));
    command.insert(QStringLiteral("target"), target);
    command.insert(QStringLiteral("action"), action);
    command.insert(QStringLiteral("createdAt"), timestamp());

    CommandRecord record;
    record.json = command;
    record.tokenId = tokenId;
    record.batch = true;
    record.mode = mode;
    record.items = items;
    record.results = QJsonArray();
    for (int index = 0; index < items.size(); ++index)
        record.results.append(QJsonObject());

    for (int index = 0; index < items.size(); ++index) {
        const Request &item = items.at(index);
        QString errorCode;
        QString errorMessage;
        int httpStatus = 0;
        QJsonObject itemDetails;
        if (!checkItem(item, &errorCode, &errorMessage, &httpStatus, &itemDetails)) {
            record.results.replace(
                index, resultObject(QStringLiteral("device:") + item.deviceId,
                                    item.action, QStringLiteral("failed"), errorCode,
                                    errorMessage, itemDetails));
            continue;
        }
        record.acceptedIndices.append(index);
        record.pending += 1;
        m_busyByDevice.insert(item.deviceId, commandId);
    }

    m_commands.insert(commandId, record);
    publishCommand(commandId);
    QTimer::singleShot(0, this, [this, commandId]() { startBatch(commandId); });

    SubmitResult result;
    result.ok = true;
    result.httpStatus = 202;
    result.command = command;
    return result;
}

CommandManager::SubmitResult CommandManager::submitScene(const QString &sceneId,
                                                         const QString &sceneName,
                                                         const QString &tokenId,
                                                         const QJsonObject &params,
                                                         int timeoutMs)
{
    const QString id = sceneId.trimmed();
    const QString name = sceneName.trimmed();
    if (id.isEmpty() || name.isEmpty())
        return failure(404, QStringLiteral("not_found"),
                       QStringLiteral("Ressource inconnue"));
    if (!subsystemReady())
        return failure(503, QStringLiteral("subsystem_unavailable"),
                       QStringLiteral("Service domotique indisponible"));

    const QString commandId = nextCommandId();
    QJsonObject command;
    command.insert(QStringLiteral("commandId"), commandId);
    command.insert(QStringLiteral("status"), QStringLiteral("pending"));
    command.insert(QStringLiteral("target"), QStringLiteral("scene:") + id);
    command.insert(QStringLiteral("action"), QStringLiteral("run"));
    if (!params.isEmpty())
        command.insert(QStringLiteral("params"), params);
    command.insert(QStringLiteral("createdAt"), timestamp());

    CommandRecord record;
    record.json = command;
    record.tokenId = tokenId;
    record.scene = true;
    record.sceneId = id;
    record.sceneName = name;
    record.sceneTimeoutMs = timeoutMs > 0 ? timeoutMs : kDefaultSceneTimeoutMs;
    m_commands.insert(commandId, record);

    publishCommand(commandId);
    QTimer::singleShot(0, this, [this, commandId]() { startScene(commandId); });

    SubmitResult result;
    result.ok = true;
    result.httpStatus = 202;
    result.command = command;
    return result;
}

CommandManager::SubmitResult CommandManager::submitFloorplan(
    const QString &floorId,
    const QString &action,
    const QJsonObject &result,
    const QString &tokenId)
{
    const QString floor = floorId.trimmed();
    if (floor.isEmpty() || action.trimmed().isEmpty())
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Requête invalide"));

    const QString commandId = nextCommandId();
    const QString now = timestamp();
    QJsonObject command;
    command.insert(QStringLiteral("commandId"), commandId);
    command.insert(QStringLiteral("status"), QStringLiteral("done"));
    command.insert(QStringLiteral("target"), QStringLiteral("floorplan:") + floor);
    command.insert(QStringLiteral("action"), action);
    command.insert(QStringLiteral("createdAt"), now);
    command.insert(QStringLiteral("startedAt"), now);
    command.insert(QStringLiteral("finishedAt"), now);
    if (!result.isEmpty())
        command.insert(QStringLiteral("result"), result);

    CommandRecord record;
    record.json = command;
    record.tokenId = tokenId;
    m_commands.insert(commandId, record);
    publishCommand(commandId);

    SubmitResult submitResult;
    submitResult.ok = true;
    submitResult.httpStatus = 202;
    submitResult.command = command;
    return submitResult;
}

CommandManager::SubmitResult CommandManager::submitAssistant(
    const QString &conversationId,
    const QString &tokenId)
{
    const QString conversation = conversationId.trimmed();
    if (conversation.isEmpty())
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Requête invalide"));

    const QString commandId = nextCommandId();
    QJsonObject command;
    command.insert(QStringLiteral("commandId"), commandId);
    command.insert(QStringLiteral("conversationId"), conversation);
    command.insert(QStringLiteral("status"), QStringLiteral("pending"));
    command.insert(QStringLiteral("target"), QStringLiteral("assistant:") + conversation);
    command.insert(QStringLiteral("action"), QStringLiteral("assistant.ask"));
    command.insert(QStringLiteral("createdAt"), timestamp());

    CommandRecord record;
    record.json = command;
    record.tokenId = tokenId;
    m_commands.insert(commandId, record);
    publishCommand(commandId);

    SubmitResult result;
    result.ok = true;
    result.httpStatus = 202;
    result.command = command;
    return result;
}

void CommandManager::completeAssistant(const QString &commandId,
                                       bool ok,
                                       const QJsonObject &result,
                                       const QString &errorCode,
                                       const QString &errorMessage)
{
    auto it = m_commands.find(commandId.trimmed());
    if (it == m_commands.end())
        return;
    QJsonObject &command = it->json;
    const QString now = timestamp();
    if (!command.contains(QStringLiteral("startedAt")))
        command.insert(QStringLiteral("startedAt"), now);
    command.insert(QStringLiteral("finishedAt"), now);
    if (ok) {
        command.insert(QStringLiteral("status"), QStringLiteral("done"));
        if (!result.isEmpty())
            command.insert(QStringLiteral("result"), result);
    } else {
        command.insert(QStringLiteral("status"), QStringLiteral("failed"));
        const QString code = errorCode.trimmed().isEmpty()
            ? QStringLiteral("internal_error")
            : errorCode.trimmed();
        const QString message = errorMessage.trimmed().isEmpty()
            ? QStringLiteral("Échec de l'assistant")
            : errorMessage.trimmed();
        command.insert(QStringLiteral("error"), errorObject(code, message));
    }
    publishCommand(it.key());
}

QJsonObject CommandManager::command(const QString &commandId,
                                    const QString &tokenId) const
{
    const QString key = commandId.trimmed();
    if (key.isEmpty())
        return QJsonObject();
    const auto it = m_commands.constFind(key);
    if (it == m_commands.constEnd())
        return QJsonObject();
    if (it->tokenId != tokenId)
        return QJsonObject();
    return it->json;
}

QString CommandManager::executionKey(const QString &commandId, int itemIndex)
{
    if (itemIndex < 0)
        return commandId;
    return commandId + QStringLiteral("#%1").arg(itemIndex);
}

void CommandManager::startSingle(const QString &commandId)
{
    auto it = m_commands.find(commandId);
    if (it == m_commands.constEnd())
        return;
    CommandRecord &record = it.value();
    if (record.json.value(QStringLiteral("status")).toString()
        != QLatin1String("pending")) {
        return;
    }
    record.json.insert(QStringLiteral("status"), QStringLiteral("running"));
    record.json.insert(QStringLiteral("startedAt"), timestamp());
    publishCommand(commandId);
    startExecution(commandId, commandId, record.single, -1);
}

void CommandManager::startBatch(const QString &commandId)
{
    auto it = m_commands.find(commandId);
    if (it == m_commands.constEnd())
        return;
    CommandRecord &record = it.value();
    if (record.json.value(QStringLiteral("status")).toString()
        != QLatin1String("pending")) {
        return;
    }
    record.json.insert(QStringLiteral("status"), QStringLiteral("running"));
    record.json.insert(QStringLiteral("startedAt"), timestamp());
    publishCommand(commandId);

    if (record.acceptedIndices.isEmpty()) {
        finalizeBatchIfDone(commandId);
        return;
    }
    if (record.mode == QLatin1String("sequential")) {
        launchNextBatchItem(commandId);
        return;
    }
    for (int index : record.acceptedIndices)
        startExecution(executionKey(commandId, index), commandId,
                       record.items.at(index), index);
}

void CommandManager::startScene(const QString &commandId)
{
    auto it = m_commands.find(commandId);
    if (it == m_commands.constEnd() || !it->scene)
        return;
    CommandRecord &record = it.value();
    if (record.json.value(QStringLiteral("status")).toString()
        != QLatin1String("pending")) {
        return;
    }
    record.json.insert(QStringLiteral("status"), QStringLiteral("running"));
    record.json.insert(QStringLiteral("startedAt"), timestamp());
    publishCommand(commandId);
    if (m_sceneExecutor)
        m_sceneExecutor->start(commandId, record.sceneName, record.sceneTimeoutMs);
}

void CommandManager::startMacro(const QString &commandId)
{
    auto it = m_commands.find(commandId);
    if (it == m_commands.constEnd() || !it->macro)
        return;
    CommandRecord &record = it.value();
    if (record.json.value(QStringLiteral("status")).toString()
        != QLatin1String("pending")) {
        return;
    }
    record.json.insert(QStringLiteral("status"), QStringLiteral("running"));
    record.json.insert(QStringLiteral("startedAt"), timestamp());
    publishCommand(commandId);
    if (record.macroSteps.isEmpty()) {
        finalizeMacroIfDone(commandId);
        return;
    }
    scheduleMacroStep(commandId, 0);
}

void CommandManager::scheduleMacroStep(const QString &commandId, int index)
{
    auto it = m_commands.find(commandId);
    if (it == m_commands.constEnd() || !it->macro || it->macroStopped)
        return;
    if (index >= it->macroSteps.size()) {
        finalizeMacroIfDone(commandId);
        return;
    }
    const int delayMs = it->macroSteps.at(index).delayMs;
    QTimer::singleShot(qMax(0, delayMs), this, [this, commandId, index]() {
        beginMacroStep(commandId, index);
    });
}

void CommandManager::beginMacroStep(const QString &commandId, int index)
{
    auto it = m_commands.find(commandId);
    if (it == m_commands.constEnd() || !it->macro || it->macroStopped)
        return;
    CommandRecord &record = it.value();
    if (index < 0 || index >= record.macroSteps.size()) {
        finalizeMacroIfDone(commandId);
        return;
    }
    const MacroStep step = record.macroSteps.at(index);
    const bool stopOnError = record.stopOnError;

    // Étape ciblant un groupe ou une scène : refusée en v1.
    if (step.request.deviceId.isEmpty() || step.request.action.isEmpty()
        || !step.groupId.isEmpty() || !step.sceneId.isEmpty()) {
        const QString target = !step.groupId.isEmpty()
            ? QStringLiteral("group:") + step.groupId
            : (!step.sceneId.isEmpty() ? QStringLiteral("scene:") + step.sceneId
                                       : QStringLiteral("device:") + step.request.deviceId);
        record.macroResults.insert(
            index, resultObject(target, step.request.action, QStringLiteral("failed"),
                                QStringLiteral("capability_not_supported"),
                                QStringLiteral("Étape non prise en charge")));
        if (stopOnError) {
            record.macroStopped = true;
            finalizeMacroIfDone(commandId);
        } else {
            scheduleMacroStep(commandId, index + 1);
        }
        return;
    }

    QString errorCode;
    QString errorMessage;
    int httpStatus = 0;
    QJsonObject itemDetails;
    if (!checkItem(step.request, &errorCode, &errorMessage, &httpStatus, &itemDetails)) {
        record.macroResults.insert(
            index, resultObject(QStringLiteral("device:") + step.request.deviceId,
                                step.request.action, QStringLiteral("failed"),
                                errorCode, errorMessage, itemDetails));
        if (stopOnError) {
            record.macroStopped = true;
            finalizeMacroIfDone(commandId);
        } else {
            scheduleMacroStep(commandId, index + 1);
        }
        return;
    }

    record.pending += 1;
    m_busyByDevice.insert(step.request.deviceId, commandId);
    startExecution(executionKey(commandId, index), commandId, step.request, index);
    if (!step.waitForCompletion)
        scheduleMacroStep(commandId, index + 1);
}

void CommandManager::finalizeMacroIfDone(const QString &commandId)
{
    auto it = m_commands.find(commandId);
    if (it == m_commands.constEnd() || !it->macro)
        return;
    CommandRecord &record = it.value();
    if (record.pending > 0)
        return;
    if (!record.macroStopped && record.macroResults.size() < record.macroSteps.size())
        return;
    const QString current = record.json.value(QStringLiteral("status")).toString();
    if (current == QLatin1String("done") || current == QLatin1String("failed")
        || current == QLatin1String("partial") || current == QLatin1String("timeout")) {
        return;
    }

    QJsonArray results;
    int doneCount = 0;
    int failedCount = 0;
    int timeoutCount = 0;
    for (int index = 0; index < record.macroSteps.size(); ++index) {
        if (!record.macroResults.contains(index))
            continue;
        const QJsonObject result = record.macroResults.value(index);
        results.append(result);
        const QString status = result.value(QStringLiteral("status")).toString();
        if (status == QLatin1String("done"))
            ++doneCount;
        else if (status == QLatin1String("timeout"))
            ++timeoutCount;
        else
            ++failedCount;
    }

    QString finalStatus;
    if (doneCount > 0 && failedCount == 0 && timeoutCount == 0)
        finalStatus = QStringLiteral("done");
    else if (doneCount > 0)
        finalStatus = QStringLiteral("partial");
    else if (timeoutCount > 0 && failedCount == 0)
        finalStatus = QStringLiteral("timeout");
    else
        finalStatus = QStringLiteral("failed");

    record.json.insert(QStringLiteral("status"), finalStatus);
    record.json.insert(QStringLiteral("finishedAt"), timestamp());
    record.json.insert(QStringLiteral("results"), results);
    publishCommand(commandId);
}

void CommandManager::onSceneFinished(const QString &requestId,
                                     bool ok,
                                     const QJsonObject &result,
                                     const QString &errorMessage,
                                     bool timedOut)
{
    auto it = m_commands.find(requestId);
    if (it == m_commands.constEnd() || !it->scene)
        return;
    CommandRecord &record = it.value();
    record.json.insert(QStringLiteral("finishedAt"), timestamp());
    if (ok) {
        record.json.insert(QStringLiteral("status"), QStringLiteral("done"));
        if (!result.isEmpty())
            record.json.insert(QStringLiteral("result"), result);
    } else {
        record.json.insert(QStringLiteral("status"),
                           timedOut ? QStringLiteral("timeout") : QStringLiteral("failed"));
        const QString message = errorMessage.trimmed().isEmpty()
            ? QStringLiteral("Échec de la scène")
            : errorMessage;
        record.json.insert(QStringLiteral("error"),
                           errorObject(timedOut ? QStringLiteral("command_timeout")
                                                : QStringLiteral("internal_error"),
                                       message));
    }
    publishCommand(requestId);
}

void CommandManager::launchNextBatchItem(const QString &commandId)
{
    auto it = m_commands.find(commandId);
    if (it == m_commands.constEnd())
        return;
    if (it->nextAccepted >= it->acceptedIndices.size())
        return;
    const int index = it->acceptedIndices.at(it->nextAccepted);
    it->nextAccepted += 1;
    const Request request = it->items.at(index);
    startExecution(executionKey(commandId, index), commandId, request, index);
}

void CommandManager::startExecution(const QString &execKey,
                                    const QString &commandId,
                                    const Request &request,
                                    int itemIndex)
{
    Execution execution;
    execution.commandId = commandId;
    execution.deviceId = request.deviceId;
    execution.action = request.action;
    execution.itemIndex = itemIndex;

    QWebSocket *socket = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this);
    QTimer *timer = new QTimer(this);
    timer->setSingleShot(true);
    execution.socket = socket;
    execution.timer = timer;
    m_executions.insert(execKey, execution);

    QJsonObject commandParams;
    commandParams.insert(QStringLiteral("id_exo"), request.deviceId);
    commandParams.insert(QStringLiteral("command"), request.action);
    if (!request.params.isEmpty())
        commandParams.insert(QStringLiteral("params"), request.params);
    QJsonObject message;
    message.insert(QStringLiteral("action"), QStringLiteral("apply_command"));
    message.insert(QStringLiteral("params"), commandParams);
    const QByteArray payload = QJsonDocument(message).toJson(QJsonDocument::Compact);

    connect(socket, &QWebSocket::connected, this,
            [this, execKey, socket, payload]() {
                if (!m_executions.contains(execKey))
                    return;
                if (socket->state() == QAbstractSocket::ConnectedState) {
                    socket->sendTextMessage(QString::fromUtf8(payload));
                }
            });
    connect(socket, &QWebSocket::textMessageReceived, this,
            [this, execKey](const QString &text) { onExecutionText(execKey, text); });
    connect(socket, &QWebSocket::errorOccurred, this,
            [this, execKey](QAbstractSocket::SocketError) { onExecutionError(execKey); });
    connect(socket, &QWebSocket::disconnected, this,
            [this, execKey]() { onExecutionError(execKey); });
    connect(timer, &QTimer::timeout, this,
            [this, execKey]() { onExecutionTimeout(execKey); });

    timer->start(request.timeoutMs);
    socket->open(m_homeGraphUrl);
}

void CommandManager::onExecutionText(const QString &execKey, const QString &text)
{
    if (!m_executions.contains(execKey))
        return;
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return;
    const QJsonObject response = document.object();
    if (!response.contains(QStringLiteral("ok")))
        return;
    if (response.value(QStringLiteral("ok")).toBool()) {
        QJsonObject result = response.value(QStringLiteral("state")).toObject();
        if (result.isEmpty()) {
            result = response.value(QStringLiteral("data"))
                         .toObject()
                         .value(QStringLiteral("state"))
                         .toObject();
        }
        finishExecutionSuccess(execKey, result);
        return;
    }
    QString message = response.value(QStringLiteral("error")).toString(QStringLiteral("Échec de la commande"));
    if (message.isEmpty())
        message = QStringLiteral("Échec de la commande");
    finishExecutionFailure(execKey, QStringLiteral("failed"),
                           QStringLiteral("internal_error"), message);
}

void CommandManager::onExecutionError(const QString &execKey)
{
    if (!m_executions.contains(execKey))
        return;
    finishExecutionFailure(execKey, QStringLiteral("failed"),
                           QStringLiteral("internal_error"),
                           QStringLiteral("Échec de la commande"));
}

void CommandManager::onExecutionTimeout(const QString &execKey)
{
    if (!m_executions.contains(execKey))
        return;
    finishExecutionFailure(execKey, QStringLiteral("timeout"),
                           QStringLiteral("command_timeout"),
                           QStringLiteral("L'appareil n'a pas répondu dans le délai"));
}

void CommandManager::cleanupExecution(const Execution &execution)
{
    if (execution.timer) {
        execution.timer->stop();
        execution.timer->disconnect();
        execution.timer->deleteLater();
    }
    if (execution.socket) {
        execution.socket->disconnect();
        execution.socket->abort();
        execution.socket->deleteLater();
    }
}

void CommandManager::finishExecutionSuccess(const QString &execKey,
                                            const QJsonObject &result)
{
    if (!m_executions.contains(execKey))
        return;
    const Execution execution = m_executions.take(execKey);
    cleanupExecution(execution);
    clearBusy(execution.deviceId, execution.commandId);

    auto it = m_commands.find(execution.commandId);
    if (it == m_commands.constEnd())
        return;
    CommandRecord &record = it.value();

    if (record.macro) {
        record.macroResults.insert(
            execution.itemIndex,
            resultObject(QStringLiteral("device:") + execution.deviceId,
                         execution.action, QStringLiteral("done")));
        record.pending -= 1;
        const bool wait = execution.itemIndex < 0
            || execution.itemIndex >= record.macroSteps.size()
            || record.macroSteps.at(execution.itemIndex).waitForCompletion;
        if (!record.macroStopped && wait)
            scheduleMacroStep(execution.commandId, execution.itemIndex + 1);
        finalizeMacroIfDone(execution.commandId);
        return;
    }

    if (execution.itemIndex < 0) {
        record.json.insert(QStringLiteral("status"), QStringLiteral("done"));
        record.json.insert(QStringLiteral("finishedAt"), timestamp());
        if (!result.isEmpty())
            record.json.insert(QStringLiteral("result"), result);
        publishCommand(execution.commandId);
        return;
    }

    record.results.replace(
        execution.itemIndex,
        resultObject(QStringLiteral("device:") + execution.deviceId,
                     execution.action, QStringLiteral("done")));
    record.pending -= 1;
    if (record.mode == QLatin1String("sequential") && record.pending > 0)
        launchNextBatchItem(execution.commandId);
    finalizeBatchIfDone(execution.commandId);
}

void CommandManager::finishExecutionFailure(const QString &execKey,
                                            const QString &status,
                                            const QString &code,
                                            const QString &message,
                                            const QJsonObject &details)
{
    if (!m_executions.contains(execKey))
        return;
    const Execution execution = m_executions.take(execKey);
    cleanupExecution(execution);
    clearBusy(execution.deviceId, execution.commandId);

    auto it = m_commands.find(execution.commandId);
    if (it == m_commands.constEnd())
        return;
    CommandRecord &record = it.value();

    if (record.macro) {
        record.macroResults.insert(
            execution.itemIndex,
            resultObject(QStringLiteral("device:") + execution.deviceId,
                         execution.action, status, code, message, details));
        record.pending -= 1;
        if (record.stopOnError)
            record.macroStopped = true;
        const bool wait = execution.itemIndex < 0
            || execution.itemIndex >= record.macroSteps.size()
            || record.macroSteps.at(execution.itemIndex).waitForCompletion;
        if (!record.macroStopped && wait)
            scheduleMacroStep(execution.commandId, execution.itemIndex + 1);
        finalizeMacroIfDone(execution.commandId);
        return;
    }

    if (execution.itemIndex < 0) {
        record.json.insert(QStringLiteral("status"), status);
        record.json.insert(QStringLiteral("finishedAt"), timestamp());
        record.json.insert(QStringLiteral("error"), errorObject(code, message, details));
        publishCommand(execution.commandId);
        return;
    }

    record.results.replace(
        execution.itemIndex,
        resultObject(QStringLiteral("device:") + execution.deviceId,
                     execution.action, status, code, message, details));
    record.pending -= 1;
    if (record.mode == QLatin1String("sequential") && record.pending > 0)
        launchNextBatchItem(execution.commandId);
    finalizeBatchIfDone(execution.commandId);
}

void CommandManager::finalizeBatchIfDone(const QString &commandId)
{
    auto it = m_commands.find(commandId);
    if (it == m_commands.constEnd())
        return;
    CommandRecord &record = it.value();
    if (!record.batch || record.pending > 0)
        return;
    const QString current = record.json.value(QStringLiteral("status")).toString();
    if (current == QLatin1String("done") || current == QLatin1String("failed")
        || current == QLatin1String("partial") || current == QLatin1String("timeout")) {
        return;
    }

    int doneCount = 0;
    int failedCount = 0;
    int timeoutCount = 0;
    for (const QJsonValue &value : record.results) {
        const QString status = value.toObject().value(QStringLiteral("status")).toString();
        if (status == QLatin1String("done"))
            ++doneCount;
        else if (status == QLatin1String("timeout"))
            ++timeoutCount;
        else
            ++failedCount;
    }

    QString finalStatus;
    if (doneCount > 0 && failedCount == 0 && timeoutCount == 0)
        finalStatus = QStringLiteral("done");
    else if (doneCount > 0)
        finalStatus = QStringLiteral("partial");
    else if (timeoutCount > 0 && failedCount == 0)
        finalStatus = QStringLiteral("timeout");
    else
        finalStatus = QStringLiteral("failed");

    record.json.insert(QStringLiteral("status"), finalStatus);
    record.json.insert(QStringLiteral("finishedAt"), timestamp());
    record.json.insert(QStringLiteral("results"), record.results);
    publishCommand(commandId);
}
