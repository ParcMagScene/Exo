#include "ActionRegistry.h"

#include "HouseAdapter.h"

#include <QJsonValue>

namespace {

QJsonArray allRoles()
{
    return QJsonArray{ QStringLiteral("lecture"), QStringLiteral("pilotage"),
                       QStringLiteral("administration") };
}

QJsonObject makeParam(const QString &name,
                      const QString &label,
                      const QString &type,
                      bool required)
{
    QJsonObject param;
    param.insert(QStringLiteral("name"), name);
    param.insert(QStringLiteral("label"), label);
    param.insert(QStringLiteral("type"), type);
    param.insert(QStringLiteral("required"), required);
    return param;
}

QJsonObject makeIntegerParam(const QString &name,
                             const QString &label,
                             int minimum,
                             int maximum,
                             int step)
{
    QJsonObject param = makeParam(name, label, QStringLiteral("integer"), true);
    param.insert(QStringLiteral("minimum"), minimum);
    param.insert(QStringLiteral("maximum"), maximum);
    param.insert(QStringLiteral("step"), step);
    return param;
}

QJsonObject makeNumberParam(const QString &name,
                            const QString &label,
                            double minimum,
                            double maximum,
                            double step)
{
    QJsonObject param = makeParam(name, label, QStringLiteral("number"), true);
    param.insert(QStringLiteral("minimum"), minimum);
    param.insert(QStringLiteral("maximum"), maximum);
    param.insert(QStringLiteral("step"), step);
    return param;
}

QJsonObject makeDefinition(const QString &actionId,
                           const QString &targetType,
                           const QString &label,
                           const QString &description,
                           const QString &icon,
                           const QJsonArray &params,
                           const QString &riskLevel)
{
    QJsonObject definition;
    definition.insert(QStringLiteral("actionId"), actionId);
    definition.insert(QStringLiteral("targetType"), targetType);
    definition.insert(QStringLiteral("label"), label);
    if (!description.isEmpty())
        definition.insert(QStringLiteral("description"), description);
    if (!icon.isEmpty())
        definition.insert(QStringLiteral("icon"), icon);
    definition.insert(QStringLiteral("params"), params);
    definition.insert(QStringLiteral("riskLevel"), riskLevel);
    definition.insert(QStringLiteral("roles"), allRoles());
    return definition;
}

// Métadonnées des capacités connues des appareils. Une capacité inconnue
// garde son nom comme libellé : elle reste visible dans le catalogue.
struct DeviceCapabilityMeta {
    QString label;
    QString description;
    QString icon;
    QJsonArray params;
    QString riskLevel;
};

DeviceCapabilityMeta capabilityMeta(const QString &capability)
{
    if (capability == QLatin1String("on"))
        return { QStringLiteral("Allumer"), QStringLiteral("Allume l'appareil"),
                 QStringLiteral("power"), QJsonArray(), QStringLiteral("low") };
    if (capability == QLatin1String("off"))
        return { QStringLiteral("Éteindre"), QStringLiteral("Éteint l'appareil"),
                 QStringLiteral("power-off"), QJsonArray(), QStringLiteral("low") };
    if (capability == QLatin1String("toggle"))
        return { QStringLiteral("Basculer"), QStringLiteral("Inverse l'état de l'appareil"),
                 QStringLiteral("toggle-switch"), QJsonArray(), QStringLiteral("low") };
    if (capability == QLatin1String("setLevel"))
        return { QStringLiteral("Régler le niveau"),
                 QStringLiteral("Change le niveau d'une lumière"),
                 QStringLiteral("brightness"),
                 QJsonArray{ makeIntegerParam(QStringLiteral("level"),
                                              QStringLiteral("Niveau"), 0, 100, 1) },
                 QStringLiteral("low") };
    if (capability == QLatin1String("setColor"))
        return { QStringLiteral("Changer la couleur"),
                 QStringLiteral("Change la couleur d'une lumière"),
                 QStringLiteral("palette"),
                 QJsonArray{ makeParam(QStringLiteral("color"),
                                       QStringLiteral("Couleur"), QStringLiteral("string"),
                                       true) },
                 QStringLiteral("low") };
    if (capability == QLatin1String("setTemperature"))
        return { QStringLiteral("Régler la température"),
                 QStringLiteral("Change la température de consigne"),
                 QStringLiteral("thermometer"),
                 QJsonArray{ makeNumberParam(QStringLiteral("temperature"),
                                             QStringLiteral("Température"), 5.0, 35.0, 0.5) },
                 QStringLiteral("low") };
    if (capability == QLatin1String("setPosition"))
        return { QStringLiteral("Régler la position"),
                 QStringLiteral("Change la position d'un volet"),
                 QStringLiteral("blinds"),
                 QJsonArray{ makeIntegerParam(QStringLiteral("position"),
                                              QStringLiteral("Position"), 0, 100, 1) },
                 QStringLiteral("low") };
    if (capability == QLatin1String("setVolume"))
        return { QStringLiteral("Régler le volume"),
                 QStringLiteral("Change le volume d'un lecteur"),
                 QStringLiteral("volume-up"),
                 QJsonArray{ makeIntegerParam(QStringLiteral("volume"),
                                              QStringLiteral("Volume"), 0, 100, 1) },
                 QStringLiteral("low") };
    if (capability == QLatin1String("setSource"))
        return { QStringLiteral("Changer la source"),
                 QStringLiteral("Change la source d'un lecteur"),
                 QStringLiteral("input"),
                 QJsonArray{ makeParam(QStringLiteral("source"),
                                       QStringLiteral("Source"), QStringLiteral("string"),
                                       true) },
                 QStringLiteral("low") };
    if (capability == QLatin1String("setMute"))
        return { QStringLiteral("Couper le son"),
                 QStringLiteral("Active ou coupe le son"),
                 QStringLiteral("volume-mute"),
                 QJsonArray{ makeParam(QStringLiteral("mute"),
                                       QStringLiteral("Couper le son"),
                                       QStringLiteral("boolean"), true) },
                 QStringLiteral("low") };
    if (capability == QLatin1String("setMode"))
        return { QStringLiteral("Changer le mode"),
                 QStringLiteral("Change le mode de l'appareil"),
                 QStringLiteral("tune"),
                 QJsonArray{ makeParam(QStringLiteral("mode"),
                                       QStringLiteral("Mode"), QStringLiteral("string"),
                                       true) },
                 QStringLiteral("low") };
    if (capability == QLatin1String("open"))
        return { QStringLiteral("Ouvrir"), QStringLiteral("Ouvre l'appareil"),
                 QStringLiteral("arrow-up"), QJsonArray(), QStringLiteral("low") };
    if (capability == QLatin1String("close"))
        return { QStringLiteral("Fermer"), QStringLiteral("Ferme l'appareil"),
                 QStringLiteral("arrow-down"), QJsonArray(), QStringLiteral("low") };
    if (capability == QLatin1String("stop"))
        return { QStringLiteral("Arrêter"), QStringLiteral("Arrête l'appareil"),
                 QStringLiteral("stop"), QJsonArray(), QStringLiteral("low") };
    if (capability == QLatin1String("snapshot"))
        return { QStringLiteral("Prendre une capture"),
                 QStringLiteral("Prend une capture de l'appareil"),
                 QStringLiteral("camera"), QJsonArray(), QStringLiteral("low") };
    if (capability == QLatin1String("stream"))
        return { QStringLiteral("Ouvrir le flux"),
                 QStringLiteral("Ouvre le flux vidéo de l'appareil"),
                 QStringLiteral("video"), QJsonArray(), QStringLiteral("low") };
    if (capability == QLatin1String("read"))
        return { QStringLiteral("Lire l'état"),
                 QStringLiteral("Lit l'état de l'appareil"),
                 QStringLiteral("eye"), QJsonArray(), QStringLiteral("low") };
    return { capability, QStringLiteral("Action de l'appareil"),
             QStringLiteral("settings"), QJsonArray(), QStringLiteral("low") };
}

} // namespace

ActionRegistry::ActionRegistry(HouseAdapter *houseAdapter)
    : m_houseAdapter(houseAdapter)
{
    buildStaticDefinitions();
    refresh();
}

void ActionRegistry::setHouseAdapter(HouseAdapter *houseAdapter)
{
    m_houseAdapter = houseAdapter;
    refresh();
}

HouseAdapter *ActionRegistry::houseAdapter() const
{
    return m_houseAdapter;
}

void ActionRegistry::buildStaticDefinitions()
{
    m_static.clear();

    // Scènes : le risque et la confirmation sont propres à chaque scène
    // (champs riskLevel et requiresConfirmation de GET /scenes).
    m_static.insert(
        QStringLiteral("scene.run"),
        makeDefinition(QStringLiteral("scene.run"), QStringLiteral("scene"),
                       QStringLiteral("Lancer une scène"),
                       QStringLiteral("Lance une scène de la maison"),
                       QStringLiteral("play"),
                       QJsonArray{ makeParam(QStringLiteral("sceneId"),
                                             QStringLiteral("Scène"),
                                             QStringLiteral("string"), true) },
                       QStringLiteral("low")));

    // Groupes et macros : exécutés par leur contrôleur dédié (T-23, T-24).
    m_static.insert(
        QStringLiteral("group.run"),
        makeDefinition(QStringLiteral("group.run"), QStringLiteral("group"),
                       QStringLiteral("Exécuter un groupe"),
                       QStringLiteral("Exécute toutes les actions d'un groupe"),
                       QStringLiteral("play"),
                       QJsonArray{ makeParam(QStringLiteral("groupId"),
                                             QStringLiteral("Groupe"),
                                             QStringLiteral("string"), true) },
                       QStringLiteral("medium")));
    m_static.insert(
        QStringLiteral("macro.run"),
        makeDefinition(QStringLiteral("macro.run"), QStringLiteral("macro"),
                       QStringLiteral("Exécuter une macro"),
                       QStringLiteral("Exécute les étapes ordonnées d'une macro"),
                       QStringLiteral("play"),
                       QJsonArray{ makeParam(QStringLiteral("macroId"),
                                             QStringLiteral("Macro"),
                                             QStringLiteral("string"), true) },
                       QStringLiteral("medium")));

    // Caméras : capture unique et session de flux (T-29, T-30). Une caméra
    // privée exige le rôle administration au moment de la requête.
    m_static.insert(
        QStringLiteral("camera.snapshot"),
        makeDefinition(QStringLiteral("camera.snapshot"), QStringLiteral("camera"),
                       QStringLiteral("Prendre une capture"),
                       QStringLiteral("Capture une image JPEG d'une caméra"),
                       QStringLiteral("camera"),
                       QJsonArray{ makeParam(QStringLiteral("cameraId"),
                                             QStringLiteral("Caméra"),
                                             QStringLiteral("string"), true) },
                       QStringLiteral("low")));
    m_static.insert(
        QStringLiteral("camera.stream"),
        makeDefinition(QStringLiteral("camera.stream"), QStringLiteral("camera"),
                       QStringLiteral("Ouvrir le flux"),
                       QStringLiteral("Ouvre une session vidéo WebRTC"),
                       QStringLiteral("video"),
                       QJsonArray{ makeParam(QStringLiteral("cameraId"),
                                             QStringLiteral("Caméra"),
                                             QStringLiteral("string"), true) },
                       QStringLiteral("low")));

    // Plan 2D : seule voie de modification, avec expectedVersion (T-25).
    const QJsonArray floorParams{ makeParam(QStringLiteral("floor"), QStringLiteral("Étage"),
                                            QStringLiteral("string"), true),
                                  makeParam(QStringLiteral("expectedVersion"),
                                            QStringLiteral("Version attendue"),
                                            QStringLiteral("string"), true) };
    QJsonArray createParams = floorParams;
    createParams.append(makeParam(QStringLiteral("item"), QStringLiteral("Élément"),
                                  QStringLiteral("string"), true));
    m_static.insert(
        QStringLiteral("floorplan.createItem"),
        makeDefinition(QStringLiteral("floorplan.createItem"), QStringLiteral("floorplan"),
                       QStringLiteral("Créer un élément"),
                       QStringLiteral("Ajoute un élément au plan 2D"),
                       QStringLiteral("plus"), createParams, QStringLiteral("low")));
    QJsonArray updateParams = floorParams;
    updateParams.append(makeParam(QStringLiteral("itemId"), QStringLiteral("Élément"),
                                  QStringLiteral("string"), true));
    updateParams.append(makeParam(QStringLiteral("item"), QStringLiteral("Élément"),
                                  QStringLiteral("string"), true));
    m_static.insert(
        QStringLiteral("floorplan.updateItem"),
        makeDefinition(QStringLiteral("floorplan.updateItem"), QStringLiteral("floorplan"),
                       QStringLiteral("Modifier un élément"),
                       QStringLiteral("Modifie un élément du plan 2D"),
                       QStringLiteral("edit"), updateParams, QStringLiteral("low")));
    QJsonArray deleteParams = floorParams;
    deleteParams.append(makeParam(QStringLiteral("itemId"), QStringLiteral("Élément"),
                                  QStringLiteral("string"), true));
    m_static.insert(
        QStringLiteral("floorplan.deleteItem"),
        makeDefinition(QStringLiteral("floorplan.deleteItem"), QStringLiteral("floorplan"),
                       QStringLiteral("Supprimer un élément"),
                       QStringLiteral("Supprime un élément du plan 2D"),
                       QStringLiteral("trash"), deleteParams, QStringLiteral("medium")));
    QJsonArray sceneParams = floorParams;
    sceneParams.append(makeParam(QStringLiteral("sceneId"), QStringLiteral("Scène"),
                                 QStringLiteral("string"), true));
    m_static.insert(
        QStringLiteral("floorplan.applyScene"),
        makeDefinition(QStringLiteral("floorplan.applyScene"), QStringLiteral("floorplan"),
                       QStringLiteral("Appliquer une scène au plan"),
                       QStringLiteral("Applique une scène aux éléments du plan"),
                       QStringLiteral("play"), sceneParams, QStringLiteral("medium")));

    // Assistant en texte (T-26).
    m_static.insert(
        QStringLiteral("assistant.ask"),
        makeDefinition(QStringLiteral("assistant.ask"), QStringLiteral("assistant"),
                       QStringLiteral("Poser une question"),
                       QStringLiteral("Envoie une question texte à l'assistant"),
                       QStringLiteral("message"),
                       QJsonArray{ makeParam(QStringLiteral("text"),
                                             QStringLiteral("Question"),
                                             QStringLiteral("string"), true),
                                  makeParam(QStringLiteral("conversationId"),
                                            QStringLiteral("Conversation"),
                                            QStringLiteral("string"), false) },
                       QStringLiteral("low")));
}

QJsonObject ActionRegistry::deviceActionDefinition(const QString &capability)
{
    const QString trimmed = capability.trimmed();
    const DeviceCapabilityMeta meta = capabilityMeta(trimmed);
    QString label = meta.label;
    if (label.isEmpty())
        label = trimmed;
    QJsonObject definition = makeDefinition(
        QStringLiteral("device.") + trimmed, QStringLiteral("device"), label,
        meta.description, meta.icon, meta.params, meta.riskLevel);
    return definition;
}

bool ActionRegistry::refresh() const
{
    QMap<QString, QJsonObject> next;
    if (m_houseAdapter) {
        const QList<QJsonObject> devices = m_houseAdapter->devices();
        for (const QJsonObject &device : devices) {
            const QJsonArray capabilities = device.value(QStringLiteral("capabilities")).toArray();
            for (const QJsonValue &value : capabilities) {
                const QString capability = value.toString().trimmed();
                if (capability.isEmpty())
                    continue;
                const QString actionId = QStringLiteral("device.") + capability;
                if (next.contains(actionId))
                    continue;
                next.insert(actionId, deviceActionDefinition(capability));
            }
        }
    }
    const bool changed = next != m_device;
    m_device = next;
    return changed;
}

QList<QJsonObject> ActionRegistry::definitions(const QString &targetType,
                                                const QString &query) const
{
    refresh();

    const QString wantedType = targetType.trimmed();
    const QString needle = query.trimmed();

    QMap<QString, QJsonObject> all = m_static;
    for (auto it = m_device.constBegin(); it != m_device.constEnd(); ++it)
        all.insert(it.key(), it.value());

    QList<QJsonObject> result;
    for (auto it = all.constBegin(); it != all.constEnd(); ++it) {
        const QJsonObject &definition = it.value();
        if (!wantedType.isEmpty()
            && definition.value(QStringLiteral("targetType"))
                    .toString()
                    .compare(wantedType, Qt::CaseInsensitive)
                != 0) {
            continue;
        }
        if (!needle.isEmpty()) {
            const QString actionId = definition.value(QStringLiteral("actionId")).toString();
            const QString label = definition.value(QStringLiteral("label")).toString();
            const QString description =
                definition.value(QStringLiteral("description")).toString();
            const QString type = definition.value(QStringLiteral("targetType")).toString();
            if (!actionId.contains(needle, Qt::CaseInsensitive)
                && !label.contains(needle, Qt::CaseInsensitive)
                && !description.contains(needle, Qt::CaseInsensitive)
                && !type.contains(needle, Qt::CaseInsensitive)) {
                continue;
            }
        }
        result.append(definition);
    }
    return result;
}

QJsonObject ActionRegistry::definition(const QString &actionId) const
{
    refresh();
    const QString key = actionId.trimmed();
    if (m_static.contains(key))
        return m_static.value(key);
    return m_device.value(key);
}

QStringList ActionRegistry::actionIds() const
{
    refresh();
    QStringList ids = m_static.keys();
    ids.append(m_device.keys());
    ids.sort();
    return ids;
}

bool ActionRegistry::contains(const QString &actionId) const
{
    return !definition(actionId).isEmpty();
}

bool ActionRegistry::deviceSupports(const QString &deviceId,
                                    const QString &capability) const
{
    if (!m_houseAdapter)
        return false;
    const QJsonObject device = m_houseAdapter->device(deviceId.trimmed());
    if (device.isEmpty())
        return false;
    QString wanted = capability.trimmed();
    if (wanted.startsWith(QLatin1String("device.")))
        wanted = wanted.mid(7);
    const QJsonArray capabilities = device.value(QStringLiteral("capabilities")).toArray();
    for (const QJsonValue &value : capabilities) {
        if (value.toString().trimmed() == wanted)
            return true;
    }
    return false;
}
