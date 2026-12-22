#include "FloorplanCommandController.h"

#include "ApiErrors.h"
#include "AuditLog.h"
#include "CommandManager.h"
#include "FloorplanAdapter.h"
#include "HouseAdapter.h"
#include "HttpRouter.h"
#include "IdempotencyStore.h"
#include "floorplan/FloorPlanController.h"
#include "floorplan/FloorPlanModel.h"

#include <QDateTime>
#include <QHttpServerRequest>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLoggingCategory>
#include <QUuid>
#include <QVariantList>
#include <QVariantMap>

#include <cmath>

Q_LOGGING_CATEGORY(lcFloorplanCommands, "exo.api.floorplan.commands")

namespace {

bool parseJsonObject(const QByteArray &body, QJsonObject *object)
{
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(body, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return false;
    *object = document.object();
    return true;
}

QHttpServerResponse replayedResponse(const IdempotencyStore::Lookup &lookup)
{
    const auto status = static_cast<QHttpServerResponse::StatusCode>(lookup.httpStatus);
    if (lookup.body.isEmpty() && lookup.mimeType.isEmpty())
        return QHttpServerResponse(status);
    return QHttpServerResponse(lookup.mimeType, lookup.body, status);
}

bool isKnownCommand(const QString &command)
{
    return command == QLatin1String("createItem")
        || command == QLatin1String("updateItem")
        || command == QLatin1String("deleteItem")
        || command == QLatin1String("applyScene");
}

bool isKnownItemType(const QString &type)
{
    return type == QLatin1String("furniture") || type == QLatin1String("door")
        || type == QLatin1String("window") || type == QLatin1String("device");
}

QString stringValue(const QJsonObject &body, const QString &key)
{
    const QJsonValue value = body.value(key);
    return value.isString() ? value.toString().trimmed() : QString();
}

// Lit un champ texte obligatoire ; en cas d'erreur, ajoute le détail et
// retourne une chaîne vide.
QString requireString(const QJsonObject &body, const QString &key, QJsonObject *details)
{
    const QJsonValue value = body.value(key);
    if (value.isUndefined() || value.isNull()) {
        details->insert(key, QStringLiteral("Champ obligatoire"));
        return QString();
    }
    const QString text = value.isString() ? value.toString().trimmed() : QString();
    if (text.isEmpty()) {
        details->insert(key, QStringLiteral("Chaîne attendue"));
        return QString();
    }
    return text;
}

// Valide et fusionne un FloorplanItem. En mise à jour, les champs absents
// gardent la valeur existante. Retourne l'objet normalisé au schéma API.
bool validateItem(const QJsonValue &value,
                  const QJsonObject &existingApi,
                  bool creating,
                  QJsonObject *normalized,
                  QJsonObject *details)
{
    if (!value.isObject()) {
        details->insert(QStringLiteral("item"), QStringLiteral("Objet attendu"));
        return false;
    }
    const QJsonObject raw = value.toObject();
    if (!creating && raw.isEmpty()) {
        details->insert(QStringLiteral("item"), QStringLiteral("Objet vide"));
        return false;
    }
    QJsonObject item = existingApi;

    const auto requireKey = [&](const QString &key, bool required) {
        const QJsonValue field = raw.value(key);
        if (field.isUndefined() || field.isNull()) {
            if (required)
                details->insert(QStringLiteral("item.") + key,
                                QStringLiteral("Champ obligatoire"));
            return false;
        }
        return true;
    };

    // type
    if (requireKey(QStringLiteral("type"), creating)) {
        const QJsonValue field = raw.value(QStringLiteral("type"));
        if (!field.isString()) {
            details->insert(QStringLiteral("item.type"), QStringLiteral("Chaîne attendue"));
        } else {
            const QString type = field.toString().trimmed().toLower();
            if (!isKnownItemType(type)) {
                details->insert(QStringLiteral("item.type"),
                                QStringLiteral("Type attendu : furniture, door, window ou device"));
            } else {
                item.insert(QStringLiteral("type"), type);
            }
        }
    }

    // name
    if (requireKey(QStringLiteral("name"), creating)) {
        const QJsonValue field = raw.value(QStringLiteral("name"));
        if (!field.isString()) {
            details->insert(QStringLiteral("item.name"), QStringLiteral("Chaîne attendue"));
        } else {
            const QString name = field.toString().trimmed();
            if (name.isEmpty()) {
                details->insert(QStringLiteral("item.name"), QStringLiteral("Champ obligatoire"));
            } else if (name.size() > 120) {
                details->insert(QStringLiteral("item.name"),
                                QStringLiteral("Texte trop long (120 caractères maximum)"));
            } else {
                item.insert(QStringLiteral("name"), name);
            }
        }
    }

    // Champs numériques.
    for (const QString &key : { QStringLiteral("x"), QStringLiteral("y"),
                                QStringLiteral("width"), QStringLiteral("height"),
                                QStringLiteral("rotation") }) {
        if (!requireKey(key, creating))
            continue;
        const QJsonValue field = raw.value(key);
        if (!field.isDouble() || !std::isfinite(field.toDouble())) {
            details->insert(QStringLiteral("item.") + key, QStringLiteral("Nombre attendu"));
            continue;
        }
        const double number = field.toDouble();
        if ((key == QLatin1String("width") || key == QLatin1String("height"))
            && (number <= 0.0 || number > 10000.0)) {
            details->insert(QStringLiteral("item.") + key,
                            QStringLiteral("Nombre strictement positif attendu"));
            continue;
        }
        if (key == QLatin1String("rotation") && (number < 0.0 || number > 360.0)) {
            details->insert(QStringLiteral("item.rotation"),
                            QStringLiteral("Valeur hors plage 0-360"));
            continue;
        }
        item.insert(key, number);
    }

    // Champs texte facultatifs : roomId, deviceId, icon.
    for (const QString &key : { QStringLiteral("roomId"), QStringLiteral("deviceId"),
                                QStringLiteral("icon") }) {
        const QJsonValue field = raw.value(key);
        if (field.isUndefined() || field.isNull())
            continue;
        if (!field.isString()) {
            details->insert(QStringLiteral("item.") + key, QStringLiteral("Chaîne attendue"));
            continue;
        }
        const QString text = field.toString().trimmed();
        if (text.size() > 128) {
            details->insert(QStringLiteral("item.") + key,
                            QStringLiteral("Texte trop long (128 caractères maximum)"));
            continue;
        }
        if (text.isEmpty())
            item.remove(key);
        else
            item.insert(key, text);
    }

    if (!details->isEmpty())
        return false;
    *normalized = item;
    return true;
}

QVariantMap toModelData(const QJsonObject &item,
                        const QString &itemId,
                        const QVariantMap &existing)
{
    QVariantMap data;
    data.insert(QStringLiteral("id"), itemId);
    data.insert(QStringLiteral("type"), item.value(QStringLiteral("type")).toString());
    data.insert(QStringLiteral("x"), item.value(QStringLiteral("x")).toDouble());
    data.insert(QStringLiteral("y"), item.value(QStringLiteral("y")).toDouble());
    data.insert(QStringLiteral("width"), item.value(QStringLiteral("width")).toDouble());
    data.insert(QStringLiteral("height"), item.value(QStringLiteral("height")).toDouble());
    data.insert(QStringLiteral("rotation"), item.value(QStringLiteral("rotation")).toDouble());

    QVariantMap properties = existing.value(QStringLiteral("properties")).toMap();
    properties.insert(QStringLiteral("name"), item.value(QStringLiteral("name")).toString());
    const QString roomId = item.value(QStringLiteral("roomId")).toString();
    if (roomId.isEmpty()) {
        properties.remove(QStringLiteral("roomId"));
        properties.remove(QStringLiteral("room_id"));
    } else {
        properties.insert(QStringLiteral("roomId"), roomId);
        properties.remove(QStringLiteral("room_id"));
    }
    const QString icon = item.value(QStringLiteral("icon")).toString();
    if (icon.isEmpty())
        properties.remove(QStringLiteral("icon"));
    else
        properties.insert(QStringLiteral("icon"), icon);
    properties.remove(QStringLiteral("deviceId"));
    properties.remove(QStringLiteral("device_id"));

    data.insert(QStringLiteral("properties"), properties);
    data.insert(QStringLiteral("linkedDeviceId"),
                item.value(QStringLiteral("deviceId")).toString());
    return data;
}

QString uniqueItemId(const FloorPlanModel *model, const QString &requested)
{
    if (!requested.isEmpty() && model->getItemData(requested).isEmpty())
        return requested;
    QString candidate;
    do {
        candidate = QStringLiteral("item-")
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
    } while (!model->getItemData(candidate).isEmpty());
    return candidate;
}

QJsonObject findScene(const HouseAdapter *houseAdapter, const QString &sceneId)
{
    if (!houseAdapter)
        return QJsonObject();
    for (const QJsonObject &scene : houseAdapter->scenes()) {
        if (scene.value(QStringLiteral("sceneId")).toString() == sceneId)
            return scene;
    }
    return QJsonObject();
}

bool isRiskyScene(const QJsonObject &scene)
{
    return scene.value(QStringLiteral("requiresConfirmation")).toBool()
        || scene.value(QStringLiteral("riskLevel")).toString() == QLatin1String("high");
}

} // namespace

FloorplanCommandController::FloorplanCommandController(FloorplanAdapter *adapter,
                                                       HouseAdapter *houseAdapter,
                                                       IdempotencyStore *idempotency,
                                                       CommandManager *commandManager)
    : m_adapter(adapter)
    , m_houseAdapter(houseAdapter)
    , m_idempotency(idempotency)
    , m_commandManager(commandManager)
{
    if (m_adapter && m_adapter->model()) {
        m_controller = std::make_unique<FloorPlanController>();
        m_controller->setModel(m_adapter->model());
    }
}

FloorplanCommandController::~FloorplanCommandController() = default;

FloorPlanController *FloorplanCommandController::floorPlanController() const
{
    return m_controller.get();
}

void FloorplanCommandController::setAuditLog(AuditLog *auditLog)
{
    m_auditLog = auditLog;
}

AuditLog *FloorplanCommandController::auditLog() const
{
    return m_auditLog;
}

void FloorplanCommandController::registerRoutes(HttpRouter &router)
{
    HttpRouter::Options options;
    options.pilotageRateLimit = true;
    router.route(QStringLiteral("/api/v1/floorplan/commands"),
                 QHttpServerRequest::Method::Post, QStringLiteral("pilotage"),
                 [this](const ApiRequestContext &context) {
                     return createFloorplanCommand(context);
                 },
                 options);
}

QHttpServerResponse FloorplanCommandController::executeIdempotent(
    const ApiRequestContext &context,
    const std::function<QHttpServerResponse()> &handler)
{
    const bool hasKey = context.hasIdempotencyKey() && m_idempotency != nullptr;
    QByteArray fingerprint;
    if (hasKey) {
        fingerprint = IdempotencyStore::fingerprint(context.body);
        const IdempotencyStore::Lookup lookup = m_idempotency->lookup(
            context.identity.tokenId, context.idempotencyKey, fingerprint);
        if (lookup.outcome == IdempotencyStore::Outcome::Conflict) {
            return ApiErrors::response(409, QStringLiteral("idempotency_conflict"),
                                       QStringLiteral("Même clé d'idempotence avec un autre corps"),
                                       context.requestId);
        }
        if (lookup.outcome == IdempotencyStore::Outcome::Hit)
            return replayedResponse(lookup);
    }

    QHttpServerResponse response = handler();
    if (hasKey) {
        QByteArray mimeType = response.mimeType();
        if (mimeType.isEmpty())
            mimeType = QByteArrayLiteral("application/json");
        m_idempotency->store(context.identity.tokenId, context.idempotencyKey, fingerprint,
                             static_cast<int>(response.statusCode()), mimeType,
                             response.data());
    }
    return response;
}

QHttpServerResponse FloorplanCommandController::createFloorplanCommand(
    const ApiRequestContext &context)
{
    if (!m_adapter || !m_adapter->model() || !m_adapter->isLoaded() || !m_controller) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Plan 2D indisponible"),
                                   context.requestId);
    }
    if (!m_commandManager) {
        return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                   QStringLiteral("Service des commandes indisponible"),
                                   context.requestId);
    }

    QJsonObject body;
    if (!parseJsonObject(context.body, &body)) {
        QJsonObject details;
        details.insert(QStringLiteral("body"), QStringLiteral("Objet JSON attendu"));
        return ApiErrors::validationFailed(context.requestId, details);
    }

    QJsonObject details;
    const QString command = requireString(body, QStringLiteral("command"), &details);
    const QString floor = requireString(body, QStringLiteral("floor"), &details);
    const QString expectedVersion =
        requireString(body, QStringLiteral("expectedVersion"), &details);
    if (!command.isEmpty() && !isKnownCommand(command)) {
        details.insert(QStringLiteral("command"),
                       QStringLiteral("Valeur inconnue (createItem, updateItem, deleteItem ou applyScene attendue)"));
    }
    QString sceneId;
    if (command == QLatin1String("applyScene"))
        sceneId = requireString(body, QStringLiteral("sceneId"), &details);
    if (!details.isEmpty())
        return ApiErrors::validationFailed(context.requestId, details);

    // Un étage inconnu n'existe pas dans le plan courant.
    if (floor != m_adapter->floorId())
        return ApiErrors::notFound(context.requestId);

    // Scène : existence et confirmation contrôlées avant l'idempotence.
    QJsonObject scene;
    if (command == QLatin1String("applyScene")) {
        if (!m_houseAdapter || !m_houseAdapter->hasData()) {
            return ApiErrors::response(503, QStringLiteral("subsystem_unavailable"),
                                       QStringLiteral("Service domotique indisponible"),
                                       context.requestId);
        }
        scene = findScene(m_houseAdapter, sceneId);
        if (scene.isEmpty())
            return ApiErrors::notFound(context.requestId);
        if (isRiskyScene(scene) && !context.confirmed) {
            return ApiErrors::response(
                422, QStringLiteral("confirmation_required"),
                QStringLiteral("En-tête X-Confirm: true obligatoire pour cette scène"),
                context.requestId);
        }
    }

    QHttpServerResponse response = executeIdempotent(context, [this, &context, &body, command, floor,
                                       expectedVersion, scene, sceneId]() {
        FloorPlanModel *model = m_adapter->model();
        QJsonObject details;

        // Champs propres à la commande.
        QString itemId = stringValue(body, QStringLiteral("itemId"));
        QString requestedId;
        QJsonObject normalizedItem;
        QVariantMap existing;

        if (command == QLatin1String("createItem")) {
            if (!validateItem(body.value(QStringLiteral("item")), QJsonObject(), true,
                              &normalizedItem, &details)) {
                return ApiErrors::validationFailed(context.requestId, details);
            }
            const QJsonObject rawItem = body.value(QStringLiteral("item")).toObject();
            requestedId = stringValue(rawItem, QStringLiteral("id"));
            if (requestedId.size() > 128) {
                details.insert(QStringLiteral("item.id"),
                               QStringLiteral("Texte trop long (128 caractères maximum)"));
                return ApiErrors::validationFailed(context.requestId, details);
            }
            if (!requestedId.isEmpty() && !model->getItemData(requestedId).isEmpty()) {
                details.insert(QStringLiteral("item.id"),
                               QStringLiteral("Identifiant déjà utilisé"));
                return ApiErrors::validationFailed(context.requestId, details);
            }
        } else if (command == QLatin1String("updateItem")) {
            if (itemId.isEmpty()) {
                details.insert(QStringLiteral("itemId"), QStringLiteral("Champ obligatoire"));
                return ApiErrors::validationFailed(context.requestId, details);
            }
            existing = model->getItemData(itemId);
            if (existing.isEmpty())
                return ApiErrors::notFound(context.requestId);
            const QJsonObject rawItem = body.value(QStringLiteral("item")).toObject();
            const QString rawId = rawItem.value(QStringLiteral("id")).toString().trimmed();
            if (!rawItem.value(QStringLiteral("id")).isUndefined() && !rawId.isEmpty()
                && rawId != itemId) {
                details.insert(QStringLiteral("item.id"),
                               QStringLiteral("Identifiant différent de itemId"));
                return ApiErrors::validationFailed(context.requestId, details);
            }
            if (!validateItem(body.value(QStringLiteral("item")),
                              FloorplanAdapter::itemToApi(existing), false,
                              &normalizedItem, &details)) {
                return ApiErrors::validationFailed(context.requestId, details);
            }
        } else if (command == QLatin1String("deleteItem")) {
            if (itemId.isEmpty()) {
                details.insert(QStringLiteral("itemId"), QStringLiteral("Champ obligatoire"));
                return ApiErrors::validationFailed(context.requestId, details);
            }
            if (model->getItemData(itemId).isEmpty())
                return ApiErrors::notFound(context.requestId);
        }

        // Contrôle de version : toute version fausse donne 409 version_conflict.
        if (expectedVersion != m_adapter->version()) {
            return ApiErrors::response(409, QStringLiteral("version_conflict"),
                                       QStringLiteral("Version du plan périmée"),
                                       context.requestId);
        }

        QJsonObject commandResult;
        if (command == QLatin1String("createItem")) {
            const QString newId = uniqueItemId(model, requestedId);
            normalizedItem.insert(QStringLiteral("id"), newId);
            m_controller->createItemWithUndo(
                normalizedItem.value(QStringLiteral("type")).toString(),
                toModelData(normalizedItem, newId, QVariantMap()));
            commandResult.insert(QStringLiteral("itemId"), newId);
            commandResult.insert(QStringLiteral("item"),
                                 FloorplanAdapter::itemToApi(model->getItemData(newId)));
        } else if (command == QLatin1String("updateItem")) {
            m_controller->updateItemWithUndo(
                itemId, toModelData(normalizedItem, itemId, existing));
            commandResult.insert(QStringLiteral("itemId"), itemId);
            commandResult.insert(QStringLiteral("item"),
                                 FloorplanAdapter::itemToApi(model->getItemData(itemId)));
        } else if (command == QLatin1String("deleteItem")) {
            m_controller->deleteItemWithUndo(itemId);
            commandResult.insert(QStringLiteral("itemId"), itemId);
        } else if (command == QLatin1String("applyScene")) {
            // Applique la scène aux éléments liés à un appareil du plan,
            // en une seule action annulable et avec une seule paire
            // d'événements floorplan.updated + floorplan.item.changed.
            QVariantList updates;
            QJsonArray itemIds;
            const QString appliedAt = m_adapter->now().toString(Qt::ISODate);
            for (const QString &id : model->getItemIds()) {
                const QVariantMap data = model->getItemData(id);
                const QString type = data.value(QStringLiteral("type")).toString().toLower();
                if (type == QLatin1String("room") || type == QLatin1String("wall"))
                    continue;
                QVariantMap properties = data.value(QStringLiteral("properties")).toMap();
                QString deviceId = data.value(QStringLiteral("linkedDeviceId")).toString().trimmed();
                if (deviceId.isEmpty()) {
                    deviceId = properties.value(QStringLiteral("deviceId")).toString().trimmed();
                }
                if (deviceId.isEmpty())
                    continue;
                properties.insert(QStringLiteral("sceneId"), sceneId);
                properties.insert(QStringLiteral("sceneName"),
                                  scene.value(QStringLiteral("name")).toString());
                properties.insert(QStringLiteral("sceneAppliedAt"), appliedAt);
                QVariantMap entryData;
                entryData.insert(QStringLiteral("properties"), properties);
                QVariantMap entry;
                entry.insert(QStringLiteral("id"), id);
                entry.insert(QStringLiteral("data"), entryData);
                updates.append(entry);
                itemIds.append(id);
            }
            if (!updates.isEmpty()) {
                m_adapter->beginBatch();
                m_controller->updateItemsWithUndo(updates);
                m_adapter->endBatch(itemIds.first().toString());
            }
            commandResult.insert(QStringLiteral("sceneId"), sceneId);
            commandResult.insert(QStringLiteral("updatedItems"),
                                 static_cast<int>(updates.size()));
            commandResult.insert(QStringLiteral("itemIds"), itemIds);
        }

        // Chaque commande réussie est enregistrée sur disque pour survivre
        // à un redémarrage.
        if (!m_adapter->save()) {
            qCWarning(lcFloorplanCommands) << "Échec de l'enregistrement du plan";
            return ApiErrors::response(500, QStringLiteral("internal_error"),
                                       QStringLiteral("Plan 2D non enregistré"),
                                       context.requestId);
        }

        const CommandManager::SubmitResult result = m_commandManager->submitFloorplan(
            floor, command, commandResult, context.identity.tokenId);
        if (!result.ok) {
            return ApiErrors::response(result.httpStatus, result.errorCode,
                                       result.errorMessage, context.requestId,
                                       result.details);
        }
        return QHttpServerResponse(result.command,
                                   QHttpServerResponse::StatusCode::Accepted);
    });
    if (m_auditLog) {
        const QString auditAction = command.isEmpty() ? QStringLiteral("floorplan.command")
                                                       : command;
        m_auditLog->recordAction(context.identity.tokenId, context.identity.deviceName,
                                 context.identity.role, context.requestId,
                                 auditAction, QStringLiteral("floorplan:") + floor,
                                 static_cast<int>(response.statusCode()),
                                 AuditLog::errorCodeFromResponseBody(response.data()));
    }
    return response;
}
