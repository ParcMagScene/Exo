#include "GroupStore.h"

#include "JsonFileStore.h"

#include <QFileInfo>
#include <QJsonValue>
#include <QStringList>

namespace {

bool readStringField(const QJsonObject &body,
                     const QString &key,
                     bool required,
                     int maxLength,
                     QString *out,
                     QJsonObject *details)
{
    const QJsonValue value = body.value(key);
    if (value.isUndefined() || value.isNull()) {
        if (required)
            details->insert(key, QStringLiteral("Champ obligatoire"));
        return !required;
    }
    if (!value.isString()) {
        details->insert(key, QStringLiteral("Chaîne attendue"));
        return false;
    }
    const QString text = value.toString().trimmed();
    if (required && text.isEmpty()) {
        details->insert(key, QStringLiteral("Champ obligatoire"));
        return false;
    }
    if (maxLength > 0 && text.size() > maxLength) {
        details->insert(key, QStringLiteral("Texte trop long (%1 caractères maximum)")
                                  .arg(maxLength));
        return false;
    }
    *out = text;
    return true;
}

} // namespace

GroupStore::GroupStore(const QString &filePath)
    : m_filePath(filePath)
{
}

void GroupStore::setFilePath(const QString &filePath)
{
    m_filePath = filePath;
}

QString GroupStore::filePath() const
{
    return m_filePath;
}

void GroupStore::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime GroupStore::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

QString GroupStore::timestamp() const
{
    return now().toString(Qt::ISODate);
}

QString GroupStore::slugify(const QString &text)
{
    const QString decomposed = text.normalized(QString::NormalizationForm_D);
    QString slug;
    bool lastSeparator = true;
    for (const QChar character : decomposed) {
        if (character.unicode() >= 128)
            continue;
        if (character.isLetterOrNumber()) {
            slug.append(character.toLower());
            lastSeparator = false;
        } else if (!lastSeparator) {
            slug.append(QLatin1Char('_'));
            lastSeparator = true;
        }
    }
    while (slug.endsWith(QLatin1Char('_')))
        slug.chop(1);
    if (slug.isEmpty())
        slug = QStringLiteral("groupe");
    return slug;
}

bool GroupStore::load(QString *error)
{
    if (error)
        error->clear();
    m_groups.clear();
    if (m_filePath.trimmed().isEmpty() || !QFileInfo::exists(m_filePath))
        return true;

    QJsonObject root;
    if (!JsonFileStore::readObject(m_filePath, &root, error))
        return false;
    const QJsonArray array = root.value(QStringLiteral("groups")).toArray();
    for (const QJsonValue &value : array) {
        const QJsonObject group = value.toObject();
        const QString groupId = group.value(QStringLiteral("groupId")).toString().trimmed();
        if (groupId.isEmpty())
            continue;
        m_groups.append(group);
    }
    return true;
}

QList<QJsonObject> GroupStore::groups() const
{
    return m_groups;
}

QJsonObject GroupStore::group(const QString &groupId) const
{
    const QString id = groupId.trimmed();
    if (id.isEmpty())
        return QJsonObject();
    for (const QJsonObject &group : m_groups) {
        if (group.value(QStringLiteral("groupId")).toString() == id)
            return group;
    }
    return QJsonObject();
}

QJsonArray GroupStore::groupsJson() const
{
    QJsonArray array;
    for (const QJsonObject &group : m_groups)
        array.append(group);
    return array;
}

bool GroupStore::validateRequest(const QJsonObject &body,
                                 QJsonObject *normalized,
                                 QJsonObject *details)
{
    if (!normalized || !details)
        return false;
    *normalized = QJsonObject();
    *details = QJsonObject();

    QJsonObject out;
    QString name;
    if (!readStringField(body, QStringLiteral("name"), true, 80, &name, details)) {
        // Erreur déjà ajoutée dans details.
    }
    if (!name.isEmpty())
        out.insert(QStringLiteral("name"), name);

    QString description;
    if (readStringField(body, QStringLiteral("description"), false, 0, &description, details)
        && !description.isEmpty()) {
        out.insert(QStringLiteral("description"), description);
    }
    QString icon;
    if (readStringField(body, QStringLiteral("icon"), false, 0, &icon, details)
        && !icon.isEmpty()) {
        out.insert(QStringLiteral("icon"), icon);
    }

    bool requiresConfirmation = false;
    const QJsonValue requiresValue = body.value(QStringLiteral("requiresConfirmation"));
    if (!requiresValue.isUndefined() && !requiresValue.isNull()) {
        if (!requiresValue.isBool()) {
            details->insert(QStringLiteral("requiresConfirmation"),
                            QStringLiteral("Booléen attendu"));
        } else {
            requiresConfirmation = requiresValue.toBool();
        }
    }
    out.insert(QStringLiteral("requiresConfirmation"), requiresConfirmation);

    const QJsonValue itemsValue = body.value(QStringLiteral("items"));
    if (!itemsValue.isArray()) {
        details->insert(QStringLiteral("items"),
                        QStringLiteral("Tableau de 1 à 50 éléments attendu"));
    } else {
        const QJsonArray rawItems = itemsValue.toArray();
        if (rawItems.size() < 1 || rawItems.size() > 50) {
            details->insert(QStringLiteral("items"),
                            QStringLiteral("Tableau de 1 à 50 éléments attendu"));
        } else {
            QJsonArray items;
            for (int index = 0; index < rawItems.size(); ++index) {
                const QJsonValue value = rawItems.at(index);
                if (!value.isObject()) {
                    details->insert(QStringLiteral("items[%1]").arg(index),
                                    QStringLiteral("Objet attendu"));
                    continue;
                }
                const QJsonObject rawItem = value.toObject();
                QJsonObject item;
                const QJsonValue deviceValue = rawItem.value(QStringLiteral("deviceId"));
                if (!deviceValue.isString() || deviceValue.toString().trimmed().isEmpty()) {
                    details->insert(QStringLiteral("items[%1].deviceId").arg(index),
                                    QStringLiteral("Identifiant d'appareil requis"));
                } else {
                    item.insert(QStringLiteral("deviceId"), deviceValue.toString().trimmed());
                }
                const QJsonValue actionValue = rawItem.value(QStringLiteral("action"));
                if (!actionValue.isString() || actionValue.toString().trimmed().isEmpty()) {
                    details->insert(QStringLiteral("items[%1].action").arg(index),
                                    QStringLiteral("Action requise"));
                } else if (actionValue.toString().trimmed().size() > 64) {
                    details->insert(QStringLiteral("items[%1].action").arg(index),
                                    QStringLiteral("Action trop longue (64 caractères maximum)"));
                } else {
                    item.insert(QStringLiteral("action"), actionValue.toString().trimmed());
                }
                const QJsonValue paramsValue = rawItem.value(QStringLiteral("params"));
                if (!paramsValue.isUndefined() && !paramsValue.isNull()) {
                    if (!paramsValue.isObject()) {
                        details->insert(QStringLiteral("items[%1].params").arg(index),
                                        QStringLiteral("Objet attendu"));
                    } else if (!paramsValue.toObject().isEmpty()) {
                        item.insert(QStringLiteral("params"), paramsValue.toObject());
                    }
                }
                if (!item.isEmpty())
                    items.append(item);
            }
            out.insert(QStringLiteral("items"), items);
        }
    }

    if (!details->isEmpty())
        return false;
    *normalized = out;
    return true;
}

QString GroupStore::nextGroupId(const QString &name) const
{
    const QString base = QStringLiteral("grp_") + slugify(name);
    QString candidate = base;
    int suffix = 2;
    for (;;) {
        bool exists = false;
        for (const QJsonObject &group : m_groups) {
            if (group.value(QStringLiteral("groupId")).toString() == candidate) {
                exists = true;
                break;
            }
        }
        if (!exists)
            return candidate;
        candidate = QStringLiteral("%1_%2").arg(base).arg(suffix);
        ++suffix;
    }
}

bool GroupStore::saveGroups(const QList<QJsonObject> &groups, QString *error) const
{
    if (m_filePath.trimmed().isEmpty())
        return true;
    QJsonArray array;
    for (const QJsonObject &group : groups)
        array.append(group);
    QJsonObject root;
    root.insert(QStringLiteral("groups"), array);
    return JsonFileStore::writeObject(m_filePath, root, error);
}

bool GroupStore::commit(const QList<QJsonObject> &candidate, Result *result)
{
    QString error;
    if (!saveGroups(candidate, &error)) {
        result->ok = false;
        result->errorMessage = error;
        return false;
    }
    m_groups = candidate;
    return true;
}

GroupStore::Result GroupStore::create(const QJsonObject &body)
{
    Result result;
    QJsonObject normalized;
    if (!validateRequest(body, &normalized, &result.details))
        return result;

    const QString nowText = timestamp();
    QJsonObject group = normalized;
    group.insert(QStringLiteral("groupId"),
                 nextGroupId(normalized.value(QStringLiteral("name")).toString()));
    group.insert(QStringLiteral("createdAt"), nowText);
    group.insert(QStringLiteral("updatedAt"), nowText);

    QList<QJsonObject> candidate = m_groups;
    candidate.append(group);
    if (!commit(candidate, &result))
        return result;
    result.ok = true;
    result.group = group;
    return result;
}

GroupStore::Result GroupStore::update(const QString &groupId, const QJsonObject &body)
{
    Result result;
    const QString id = groupId.trimmed();
    int index = -1;
    for (int i = 0; i < m_groups.size(); ++i) {
        if (m_groups.at(i).value(QStringLiteral("groupId")).toString() == id) {
            index = i;
            break;
        }
    }
    if (index < 0) {
        result.notFound = true;
        return result;
    }

    QJsonObject normalized;
    if (!validateRequest(body, &normalized, &result.details))
        return result;

    const QJsonObject existing = m_groups.at(index);
    QJsonObject group = normalized;
    group.insert(QStringLiteral("groupId"), id);
    group.insert(QStringLiteral("createdAt"),
                 existing.value(QStringLiteral("createdAt")).toString());
    group.insert(QStringLiteral("updatedAt"), timestamp());

    QList<QJsonObject> candidate = m_groups;
    candidate.replace(index, group);
    if (!commit(candidate, &result))
        return result;
    result.ok = true;
    result.group = group;
    return result;
}

GroupStore::Result GroupStore::remove(const QString &groupId)
{
    Result result;
    const QString id = groupId.trimmed();
    int index = -1;
    for (int i = 0; i < m_groups.size(); ++i) {
        if (m_groups.at(i).value(QStringLiteral("groupId")).toString() == id) {
            index = i;
            break;
        }
    }
    if (index < 0) {
        result.notFound = true;
        return result;
    }

    const QJsonObject removed = m_groups.at(index);
    QList<QJsonObject> candidate = m_groups;
    candidate.removeAt(index);
    if (!commit(candidate, &result))
        return result;
    result.ok = true;
    result.group = removed;
    return result;
}
