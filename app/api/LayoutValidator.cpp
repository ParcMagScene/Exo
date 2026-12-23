#include "LayoutValidator.h"

#include <QJsonValue>
#include <QSet>

#include <cmath>

namespace {

void addError(QJsonObject *details, const QString &key, const QString &message)
{
    if (!details->contains(key))
        details->insert(key, message);
}

bool validateWidget(const QJsonValue &value,
                    const QString &path,
                    QSet<QString> *seenIds,
                    QJsonObject *details,
                    QJsonObject *out);

} // namespace

const QStringList &LayoutValidator::widgetTypes()
{
    static const QStringList types = {
        QStringLiteral("button_action"),
        QStringLiteral("switch"),
        QStringLiteral("slider"),
        QStringLiteral("select"),
        QStringLiteral("scene_button"),
        QStringLiteral("list_filter"),
        QStringLiteral("plan"),
        QStringLiteral("tile_group"),
        QStringLiteral("camera_tile"),
        QStringLiteral("push_to_talk"),
    };
    return types;
}

bool LayoutValidator::isKnownWidgetType(const QString &type)
{
    return widgetTypes().contains(type);
}

bool LayoutValidator::validateWidgets(const QJsonValue &value,
                                      QJsonArray *normalized,
                                      QJsonObject *details)
{
    if (!normalized || !details)
        return false;
    *normalized = QJsonArray();
    if (!value.isArray()) {
        addError(details, QStringLiteral("widgets"),
                 QStringLiteral("Tableau de widgets attendu"));
        return false;
    }
    const QJsonArray raw = value.toArray();
    if (raw.size() > kMaxWidgets) {
        addError(details, QStringLiteral("widgets"),
                 QStringLiteral("Texte trop long (%1 widgets maximum)").arg(kMaxWidgets));
        return false;
    }
    bool valid = true;
    QSet<QString> seenIds;
    for (int index = 0; index < raw.size(); ++index) {
        QJsonObject widget;
        const QString path = QStringLiteral("widgets[%1]").arg(index);
        if (!validateWidget(raw.at(index), path, &seenIds, details, &widget))
            valid = false;
        else
            normalized->append(widget);
    }
    return valid && details->isEmpty();
}

bool LayoutValidator::validateCreate(const QJsonObject &body,
                                     QJsonObject *normalized,
                                     QJsonObject *details)
{
    if (!normalized || !details)
        return false;
    *normalized = QJsonObject();
    *details = QJsonObject();
    bool valid = true;

    // name (obligatoire, 1 à 80 caractères)
    const QJsonValue nameValue = body.value(QStringLiteral("name"));
    if (!nameValue.isString() || nameValue.toString().trimmed().isEmpty()) {
        addError(details, QStringLiteral("name"), QStringLiteral("Champ obligatoire"));
        valid = false;
    } else if (nameValue.toString().trimmed().size() > kMaxNameLength) {
        addError(details, QStringLiteral("name"),
                 QStringLiteral("Texte trop long (%1 caractères maximum)").arg(kMaxNameLength));
        valid = false;
    } else {
        normalized->insert(QStringLiteral("name"), nameValue.toString().trimmed());
    }

    // description (facultative)
    if (body.contains(QStringLiteral("description"))) {
        const QJsonValue value = body.value(QStringLiteral("description"));
        if (value.isNull()) {
            normalized->insert(QStringLiteral("description"), QString());
        } else if (!value.isString()) {
            addError(details, QStringLiteral("description"), QStringLiteral("Chaîne attendue"));
            valid = false;
        } else if (value.toString().trimmed().size() > 1000) {
            addError(details, QStringLiteral("description"),
                     QStringLiteral("Texte trop long (1000 caractères maximum)"));
            valid = false;
        } else {
            normalized->insert(QStringLiteral("description"), value.toString().trimmed());
        }
    }

    // device (défaut any)
    if (!body.contains(QStringLiteral("device"))) {
        normalized->insert(QStringLiteral("device"), QStringLiteral("any"));
    } else {
        const QJsonValue value = body.value(QStringLiteral("device"));
        static const QStringList allowed = { QStringLiteral("mobile"), QStringLiteral("desktop"),
                                             QStringLiteral("panel"), QStringLiteral("any") };
        if (!value.isString() || !allowed.contains(value.toString().trimmed())) {
            addError(details, QStringLiteral("device"),
                     QStringLiteral("Valeur attendue : mobile, desktop, panel, any"));
            valid = false;
        } else {
            normalized->insert(QStringLiteral("device"), value.toString().trimmed());
        }
    }

    // role (facultatif)
    if (body.contains(QStringLiteral("role"))) {
        const QJsonValue value = body.value(QStringLiteral("role"));
        static const QStringList allowed = { QStringLiteral("lecture"), QStringLiteral("pilotage"),
                                             QStringLiteral("administration") };
        if (!value.isString() || !allowed.contains(value.toString().trimmed())) {
            addError(details, QStringLiteral("role"),
                     QStringLiteral("Valeur attendue : lecture, pilotage, administration"));
            valid = false;
        } else {
            normalized->insert(QStringLiteral("role"), value.toString().trimmed());
        }
    }

    // mode (facultatif)
    if (body.contains(QStringLiteral("mode"))) {
        const QJsonValue value = body.value(QStringLiteral("mode"));
        if (value.isNull()) {
            normalized->insert(QStringLiteral("mode"), QString());
        } else if (!value.isString()) {
            addError(details, QStringLiteral("mode"), QStringLiteral("Chaîne attendue"));
            valid = false;
        } else if (value.toString().trimmed().size() > 32) {
            addError(details, QStringLiteral("mode"),
                     QStringLiteral("Texte trop long (32 caractères maximum)"));
            valid = false;
        } else {
            normalized->insert(QStringLiteral("mode"), value.toString().trimmed());
        }
    }

    // widgets (obligatoire)
    QJsonArray widgets;
    if (!validateWidgets(body.value(QStringLiteral("widgets")), &widgets, details))
        valid = false;
    else
        normalized->insert(QStringLiteral("widgets"), widgets);

    // isDefault et locked (défaut false)
    const QStringList boolKeys = { QStringLiteral("isDefault"), QStringLiteral("locked") };
    for (const QString &key : boolKeys) {
        if (!body.contains(key)) {
            normalized->insert(key, false);
            continue;
        }
        const QJsonValue value = body.value(key);
        if (!value.isBool()) {
            addError(details, key, QStringLiteral("Booléen attendu"));
            valid = false;
        } else {
            normalized->insert(key, value.toBool());
        }
    }

    return valid && details->isEmpty();
}

bool LayoutValidator::validateUpdate(const QJsonObject &body,
                                     QJsonObject *normalized,
                                     QJsonObject *details)
{
    if (!normalized || !details)
        return false;
    *normalized = QJsonObject();
    *details = QJsonObject();
    bool valid = true;

    if (body.contains(QStringLiteral("name"))) {
        const QJsonValue value = body.value(QStringLiteral("name"));
        if (!value.isString() || value.toString().trimmed().isEmpty()) {
            addError(details, QStringLiteral("name"), QStringLiteral("Champ obligatoire"));
            valid = false;
        } else if (value.toString().trimmed().size() > kMaxNameLength) {
            addError(details, QStringLiteral("name"),
                     QStringLiteral("Texte trop long (%1 caractères maximum)").arg(kMaxNameLength));
            valid = false;
        } else {
            normalized->insert(QStringLiteral("name"), value.toString().trimmed());
        }
    }

    if (body.contains(QStringLiteral("description"))) {
        const QJsonValue value = body.value(QStringLiteral("description"));
        if (value.isNull()) {
            normalized->insert(QStringLiteral("description"), QString());
        } else if (!value.isString()) {
            addError(details, QStringLiteral("description"), QStringLiteral("Chaîne attendue"));
            valid = false;
        } else if (value.toString().trimmed().size() > 1000) {
            addError(details, QStringLiteral("description"),
                     QStringLiteral("Texte trop long (1000 caractères maximum)"));
            valid = false;
        } else {
            normalized->insert(QStringLiteral("description"), value.toString().trimmed());
        }
    }

    if (body.contains(QStringLiteral("device"))) {
        const QJsonValue value = body.value(QStringLiteral("device"));
        static const QStringList allowed = { QStringLiteral("mobile"), QStringLiteral("desktop"),
                                             QStringLiteral("panel"), QStringLiteral("any") };
        if (!value.isString() || !allowed.contains(value.toString().trimmed())) {
            addError(details, QStringLiteral("device"),
                     QStringLiteral("Valeur attendue : mobile, desktop, panel, any"));
            valid = false;
        } else {
            normalized->insert(QStringLiteral("device"), value.toString().trimmed());
        }
    }

    if (body.contains(QStringLiteral("role"))) {
        const QJsonValue value = body.value(QStringLiteral("role"));
        static const QStringList allowed = { QStringLiteral("lecture"), QStringLiteral("pilotage"),
                                             QStringLiteral("administration") };
        if (!value.isString() || !allowed.contains(value.toString().trimmed())) {
            addError(details, QStringLiteral("role"),
                     QStringLiteral("Valeur attendue : lecture, pilotage, administration"));
            valid = false;
        } else {
            normalized->insert(QStringLiteral("role"), value.toString().trimmed());
        }
    }

    if (body.contains(QStringLiteral("mode"))) {
        const QJsonValue value = body.value(QStringLiteral("mode"));
        if (value.isNull()) {
            normalized->insert(QStringLiteral("mode"), QString());
        } else if (!value.isString()) {
            addError(details, QStringLiteral("mode"), QStringLiteral("Chaîne attendue"));
            valid = false;
        } else if (value.toString().trimmed().size() > 32) {
            addError(details, QStringLiteral("mode"),
                     QStringLiteral("Texte trop long (32 caractères maximum)"));
            valid = false;
        } else {
            normalized->insert(QStringLiteral("mode"), value.toString().trimmed());
        }
    }

    if (body.contains(QStringLiteral("widgets"))) {
        QJsonArray widgets;
        if (!validateWidgets(body.value(QStringLiteral("widgets")), &widgets, details))
            valid = false;
        else
            normalized->insert(QStringLiteral("widgets"), widgets);
    }

    const QStringList boolKeys = { QStringLiteral("isDefault"), QStringLiteral("locked") };
    for (const QString &key : boolKeys) {
        if (!body.contains(key))
            continue;
        const QJsonValue value = body.value(key);
        if (!value.isBool()) {
            addError(details, key, QStringLiteral("Booléen attendu"));
            valid = false;
        } else {
            normalized->insert(key, value.toBool());
        }
    }

    return valid && details->isEmpty();
}

namespace {

bool validateWidget(const QJsonValue &value,
                    const QString &path,
                    QSet<QString> *seenIds,
                    QJsonObject *details,
                    QJsonObject *out)
{
    *out = QJsonObject();
    if (!value.isObject()) {
        addError(details, path, QStringLiteral("Objet attendu"));
        return false;
    }
    const QJsonObject source = value.toObject();
    bool valid = true;

    auto fieldError = [&](const QString &field, const QString &message) {
        addError(details, path + QLatin1Char('.') + field, message);
        valid = false;
    };
    auto requiredString = [&](const QString &key, int maxLength,
                              const QString &missingMessage, QString *dest) {
        const QJsonValue item = source.value(key);
        if (!item.isString() || item.toString().trimmed().isEmpty()) {
            fieldError(key, missingMessage);
            return false;
        }
        const QString text = item.toString().trimmed();
        if (maxLength > 0 && text.size() > maxLength) {
            fieldError(key, QStringLiteral("Texte trop long (%1 caractères maximum)").arg(maxLength));
            return false;
        }
        *dest = text;
        return true;
    };
    auto optionalString = [&](const QString &key, int maxLength) {
        const QJsonValue item = source.value(key);
        if (item.isUndefined() || item.isNull())
            return;
        if (!item.isString()) {
            fieldError(key, QStringLiteral("Chaîne attendue"));
            return;
        }
        const QString text = item.toString().trimmed();
        if (maxLength > 0 && text.size() > maxLength) {
            fieldError(key, QStringLiteral("Texte trop long (%1 caractères maximum)").arg(maxLength));
            return;
        }
        if (!text.isEmpty())
            out->insert(key, text);
    };
    auto optionalBool = [&](const QString &key, bool defaultValue) {
        const QJsonValue item = source.value(key);
        if (item.isUndefined() || item.isNull()) {
            out->insert(key, defaultValue);
            return;
        }
        if (!item.isBool()) {
            fieldError(key, QStringLiteral("Booléen attendu"));
            return;
        }
        out->insert(key, item.toBool());
    };
    auto optionalEnum = [&](const QString &key, const QStringList &allowed,
                            const QString &defaultValue) {
        const QJsonValue item = source.value(key);
        if (item.isUndefined() || item.isNull()) {
            out->insert(key, defaultValue);
            return;
        }
        if (!item.isString() || !allowed.contains(item.toString().trimmed())) {
            fieldError(key, QStringLiteral("Valeur attendue : %1")
                                .arg(allowed.join(QStringLiteral(", "))));
            return;
        }
        out->insert(key, item.toString().trimmed());
    };
    auto optionalNumber = [&](const QString &key, double defaultValue) {
        const QJsonValue item = source.value(key);
        if (item.isUndefined() || item.isNull()) {
            out->insert(key, defaultValue);
            return;
        }
        if (!item.isDouble()) {
            fieldError(key, QStringLiteral("Nombre attendu"));
            return;
        }
        out->insert(key, item.toDouble());
    };

    // id (obligatoire, unique dans l'écran)
    QString id;
    if (requiredString(QStringLiteral("id"), 64, QStringLiteral("Identifiant requis"), &id)) {
        if (seenIds->contains(id)) {
            fieldError(QStringLiteral("id"), QStringLiteral("Identifiant de widget en double"));
        } else {
            seenIds->insert(id);
            out->insert(QStringLiteral("id"), id);
        }
    }

    // type (obligatoire et connu)
    QString type;
    if (!requiredString(QStringLiteral("type"), 64, QStringLiteral("Type requis"), &type))
        return false;
    if (!LayoutValidator::isKnownWidgetType(type)) {
        fieldError(QStringLiteral("type"), QStringLiteral("Type de widget inconnu"));
        return false;
    }
    out->insert(QStringLiteral("type"), type);

    if (type == QLatin1String("button_action")) {
        QString label;
        if (requiredString(QStringLiteral("label"), 80, QStringLiteral("Libellé requis"), &label))
            out->insert(QStringLiteral("label"), label);
        optionalString(QStringLiteral("icon"), 64);
        optionalString(QStringLiteral("color"), 32);
        optionalBool(QStringLiteral("requiresConfirmation"), false);
        optionalEnum(QStringLiteral("size"),
                     { QStringLiteral("small"), QStringLiteral("normal"), QStringLiteral("large") },
                     QStringLiteral("normal"));

        const QJsonValue targetValue = source.value(QStringLiteral("target"));
        if (!targetValue.isObject()) {
            fieldError(QStringLiteral("target"), QStringLiteral("Objet {kind, id} attendu"));
        } else {
            const QJsonObject target = targetValue.toObject();
            QJsonObject normalizedTarget;
            static const QStringList kinds = { QStringLiteral("device"), QStringLiteral("group"),
                                               QStringLiteral("scene"), QStringLiteral("macro"),
                                               QStringLiteral("action") };
            const QJsonValue kindValue = target.value(QStringLiteral("kind"));
            if (!kindValue.isString() || !kinds.contains(kindValue.toString().trimmed())) {
                fieldError(QStringLiteral("target.kind"),
                           QStringLiteral("Valeur attendue : device, group, scene, macro, action"));
            } else {
                normalizedTarget.insert(QStringLiteral("kind"), kindValue.toString().trimmed());
            }
            const QJsonValue idValue = target.value(QStringLiteral("id"));
            if (!idValue.isString() || idValue.toString().trimmed().isEmpty()) {
                fieldError(QStringLiteral("target.id"), QStringLiteral("Identifiant requis"));
            } else {
                normalizedTarget.insert(QStringLiteral("id"), idValue.toString().trimmed());
            }
            const QJsonValue actionValue = target.value(QStringLiteral("action"));
            if (!actionValue.isUndefined() && !actionValue.isNull()) {
                if (!actionValue.isString()) {
                    fieldError(QStringLiteral("target.action"), QStringLiteral("Chaîne attendue"));
                } else if (!actionValue.toString().trimmed().isEmpty()) {
                    normalizedTarget.insert(QStringLiteral("action"),
                                            actionValue.toString().trimmed());
                }
            }
            const QJsonValue paramsValue = target.value(QStringLiteral("params"));
            if (!paramsValue.isUndefined() && !paramsValue.isNull()) {
                if (!paramsValue.isObject()) {
                    fieldError(QStringLiteral("target.params"), QStringLiteral("Objet attendu"));
                } else {
                    normalizedTarget.insert(QStringLiteral("params"), paramsValue.toObject());
                }
            }
            out->insert(QStringLiteral("target"), normalizedTarget);
        }
    } else if (type == QLatin1String("switch")) {
        QString deviceId;
        if (requiredString(QStringLiteral("deviceId"), 128, QStringLiteral("Appareil requis"),
                           &deviceId))
            out->insert(QStringLiteral("deviceId"), deviceId);
        QString label;
        if (requiredString(QStringLiteral("label"), 80, QStringLiteral("Libellé requis"), &label))
            out->insert(QStringLiteral("label"), label);
        optionalString(QStringLiteral("icon"), 64);
    } else if (type == QLatin1String("slider")) {
        QString deviceId;
        if (requiredString(QStringLiteral("deviceId"), 128, QStringLiteral("Appareil requis"),
                           &deviceId))
            out->insert(QStringLiteral("deviceId"), deviceId);
        QString label;
        if (requiredString(QStringLiteral("label"), 80, QStringLiteral("Libellé requis"), &label))
            out->insert(QStringLiteral("label"), label);
        optionalString(QStringLiteral("action"), 64);
        if (!out->contains(QStringLiteral("action")))
            out->insert(QStringLiteral("action"), QStringLiteral("setLevel"));
        optionalNumber(QStringLiteral("minimum"), 0.0);
        optionalNumber(QStringLiteral("maximum"), 100.0);
        optionalNumber(QStringLiteral("step"), 1.0);
    } else if (type == QLatin1String("select")) {
        QString deviceId;
        if (requiredString(QStringLiteral("deviceId"), 128, QStringLiteral("Appareil requis"),
                           &deviceId))
            out->insert(QStringLiteral("deviceId"), deviceId);
        QString label;
        if (requiredString(QStringLiteral("label"), 80, QStringLiteral("Libellé requis"), &label))
            out->insert(QStringLiteral("label"), label);
        QString action;
        if (requiredString(QStringLiteral("action"), 64, QStringLiteral("Action requise"), &action))
            out->insert(QStringLiteral("action"), action);
        const QJsonValue optionsValue = source.value(QStringLiteral("options"));
        if (!optionsValue.isArray() || optionsValue.toArray().isEmpty()) {
            fieldError(QStringLiteral("options"),
                       QStringLiteral("Tableau d'options non vide attendu"));
        } else {
            QJsonArray options;
            const QJsonArray rawOptions = optionsValue.toArray();
            for (int index = 0; index < rawOptions.size(); ++index) {
                const QJsonValue optionValue = rawOptions.at(index);
                if (!optionValue.isObject()) {
                    fieldError(QStringLiteral("options[%1]").arg(index),
                               QStringLiteral("Objet attendu"));
                    continue;
                }
                const QJsonObject option = optionValue.toObject();
                const QJsonValue valueField = option.value(QStringLiteral("value"));
                const QJsonValue labelField = option.value(QStringLiteral("label"));
                if (!valueField.isString() || valueField.toString().trimmed().isEmpty()
                    || !labelField.isString() || labelField.toString().trimmed().isEmpty()) {
                    fieldError(QStringLiteral("options[%1]").arg(index),
                               QStringLiteral("Objet {value, label} attendu"));
                    continue;
                }
                options.append(QJsonObject{
                    { QStringLiteral("value"), valueField.toString().trimmed() },
                    { QStringLiteral("label"), labelField.toString().trimmed() } });
            }
            out->insert(QStringLiteral("options"), options);
        }
    } else if (type == QLatin1String("scene_button")) {
        QString sceneId;
        if (requiredString(QStringLiteral("sceneId"), 128, QStringLiteral("Scène requise"),
                           &sceneId))
            out->insert(QStringLiteral("sceneId"), sceneId);
        QString label;
        if (requiredString(QStringLiteral("label"), 80, QStringLiteral("Libellé requis"), &label))
            out->insert(QStringLiteral("label"), label);
        optionalString(QStringLiteral("icon"), 64);
        optionalEnum(QStringLiteral("size"),
                     { QStringLiteral("small"), QStringLiteral("normal"), QStringLiteral("large") },
                     QStringLiteral("normal"));
    } else if (type == QLatin1String("list_filter")) {
        const QJsonValue sourceValue = source.value(QStringLiteral("source"));
        static const QStringList sources = {
            QStringLiteral("devices"), QStringLiteral("actions"), QStringLiteral("scenes"),
            QStringLiteral("groups"), QStringLiteral("macros"), QStringLiteral("cameras")
        };
        if (!sourceValue.isString() || !sources.contains(sourceValue.toString().trimmed())) {
            fieldError(QStringLiteral("source"),
                       QStringLiteral("Valeur attendue : devices, actions, scenes, groups, macros, cameras"));
        } else {
            out->insert(QStringLiteral("source"), sourceValue.toString().trimmed());
        }
        optionalString(QStringLiteral("title"), 80);
        const QJsonValue filtersValue = source.value(QStringLiteral("filters"));
        if (!filtersValue.isUndefined() && !filtersValue.isNull()) {
            if (!filtersValue.isObject()) {
                fieldError(QStringLiteral("filters"), QStringLiteral("Objet attendu"));
            } else {
                const QJsonObject rawFilters = filtersValue.toObject();
                QJsonObject filters;
                const QStringList filterKeys = { QStringLiteral("type"), QStringLiteral("roomId"),
                                                 QStringLiteral("state"), QStringLiteral("q") };
                for (const QString &key : filterKeys) {
                    const QJsonValue item = rawFilters.value(key);
                    if (item.isUndefined() || item.isNull())
                        continue;
                    if (!item.isString()) {
                        fieldError(QStringLiteral("filters.") + key, QStringLiteral("Chaîne attendue"));
                        continue;
                    }
                    if (!item.toString().trimmed().isEmpty())
                        filters.insert(key, item.toString().trimmed());
                }
                out->insert(QStringLiteral("filters"), filters);
            }
        }
        optionalBool(QStringLiteral("allowFilterChange"), true);
        optionalEnum(QStringLiteral("sort"),
                     { QStringLiteral("name"), QStringLiteral("room"), QStringLiteral("recent") },
                     QStringLiteral("name"));
    } else if (type == QLatin1String("plan")) {
        QString floor;
        if (requiredString(QStringLiteral("floor"), 64, QStringLiteral("Étage requis"), &floor))
            out->insert(QStringLiteral("floor"), floor);
        optionalString(QStringLiteral("title"), 80);
        optionalEnum(QStringLiteral("onDeviceClick"),
                     { QStringLiteral("popup"), QStringLiteral("layout") },
                     QStringLiteral("popup"));
        optionalString(QStringLiteral("targetLayoutId"), 80);
    } else if (type == QLatin1String("tile_group")) {
        optionalString(QStringLiteral("title"), 80);
        optionalNumber(QStringLiteral("columns"), 2.0);
        const QJsonValue columnsValue = out->value(QStringLiteral("columns"));
        if (columnsValue.isDouble()) {
            const double columns = columnsValue.toDouble();
            if (columns < 1.0 || columns > 6.0 || std::floor(columns) != columns)
                fieldError(QStringLiteral("columns"), QStringLiteral("Entier de 1 à 6 attendu"));
        }
        const QJsonValue itemsValue = source.value(QStringLiteral("items"));
        if (!itemsValue.isArray() || itemsValue.toArray().isEmpty()
            || itemsValue.toArray().size() > LayoutValidator::kMaxWidgets) {
            fieldError(QStringLiteral("items"),
                       QStringLiteral("Tableau de 1 à 50 éléments attendu"));
        } else {
            QJsonArray rawItems = itemsValue.toArray();
            QJsonArray items;
            for (int index = 0; index < rawItems.size(); ++index) {
                QJsonObject item;
                const QString itemPath = QStringLiteral("%1.items[%2]").arg(path).arg(index);
                if (!validateWidget(rawItems.at(index), itemPath, seenIds, details, &item)) {
                    valid = false;
                    continue;
                }
                if (item.value(QStringLiteral("type")).toString()
                    != QLatin1String("button_action")) {
                    addError(details, itemPath + QStringLiteral(".type"),
                             QStringLiteral("Type button_action attendu"));
                    valid = false;
                    continue;
                }
                items.append(item);
            }
            out->insert(QStringLiteral("items"), items);
        }
    } else if (type == QLatin1String("camera_tile")) {
        QString cameraId;
        if (requiredString(QStringLiteral("cameraId"), 128, QStringLiteral("Caméra requise"),
                           &cameraId))
            out->insert(QStringLiteral("cameraId"), cameraId);
        optionalString(QStringLiteral("title"), 80);
        optionalEnum(QStringLiteral("mode"),
                     { QStringLiteral("stream"), QStringLiteral("snapshot") },
                     QStringLiteral("stream"));
    } else if (type == QLatin1String("push_to_talk")) {
        optionalString(QStringLiteral("label"), 80);
        if (!out->contains(QStringLiteral("label")))
            out->insert(QStringLiteral("label"), QStringLiteral("Parler"));
    }

    return valid;
}

} // namespace
