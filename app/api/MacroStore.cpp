#include "MacroStore.h"

#include "JsonFileStore.h"

#include <QFileInfo>
#include <QJsonValue>
#include <QStringList>

#include <cmath>

namespace {

constexpr int kMinSteps = 1;
constexpr int kMaxSteps = 50;
constexpr int kMaxActionLength = 64;
constexpr double kMinDelayMs = 0.0;
constexpr double kMaxDelayMs = 3600000.0;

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

bool readBoolField(const QJsonObject &body,
                   const QString &key,
                   bool defaultValue,
                   bool *out,
                   QJsonObject *details)
{
    const QJsonValue value = body.value(key);
    if (value.isUndefined() || value.isNull()) {
        *out = defaultValue;
        return true;
    }
    if (!value.isBool()) {
        details->insert(key, QStringLiteral("Booléen attendu"));
        return false;
    }
    *out = value.toBool();
    return true;
}

void validateStep(int index,
                  const QJsonValue &value,
                  QJsonObject *details,
                  QJsonArray *steps)
{
    const QString prefix = QStringLiteral("steps[%1]").arg(index);
    if (!value.isObject()) {
        details->insert(prefix, QStringLiteral("Objet attendu"));
        return;
    }
    const QJsonObject raw = value.toObject();
    QJsonObject step;

    QString deviceId;
    const QJsonValue deviceValue = raw.value(QStringLiteral("deviceId"));
    if (!deviceValue.isUndefined() && !deviceValue.isNull()) {
        if (deviceValue.isString() && !deviceValue.toString().trimmed().isEmpty())
            deviceId = deviceValue.toString().trimmed();
        else
            details->insert(prefix + QStringLiteral(".deviceId"),
                            QStringLiteral("Identifiant d'appareil requis"));
    }

    QString groupId;
    const QJsonValue groupValue = raw.value(QStringLiteral("groupId"));
    if (!groupValue.isUndefined() && !groupValue.isNull()) {
        if (groupValue.isString() && !groupValue.toString().trimmed().isEmpty())
            groupId = groupValue.toString().trimmed();
        else
            details->insert(prefix + QStringLiteral(".groupId"),
                            QStringLiteral("Identifiant de groupe requis"));
    }

    QString sceneId;
    const QJsonValue sceneValue = raw.value(QStringLiteral("sceneId"));
    if (!sceneValue.isUndefined() && !sceneValue.isNull()) {
        if (sceneValue.isString() && !sceneValue.toString().trimmed().isEmpty())
            sceneId = sceneValue.toString().trimmed();
        else
            details->insert(prefix + QStringLiteral(".sceneId"),
                            QStringLiteral("Identifiant de scène requis"));
    }

    const int targetCount = (deviceId.isEmpty() ? 0 : 1) + (groupId.isEmpty() ? 0 : 1)
        + (sceneId.isEmpty() ? 0 : 1);
    if (targetCount == 0) {
        details->insert(prefix + QStringLiteral(".deviceId"),
                        QStringLiteral("Identifiant d'appareil, de groupe ou de scène requis"));
    } else if (targetCount > 1) {
        details->insert(prefix,
                        QStringLiteral("Une seule cible attendue (deviceId, groupId ou sceneId)"));
    }

    if (!deviceId.isEmpty())
        step.insert(QStringLiteral("deviceId"), deviceId);
    if (!groupId.isEmpty())
        step.insert(QStringLiteral("groupId"), groupId);
    if (!sceneId.isEmpty())
        step.insert(QStringLiteral("sceneId"), sceneId);

    // L'action est obligatoire pour une étape d'appareil, facultative sinon.
    const QJsonValue actionValue = raw.value(QStringLiteral("action"));
    if (!deviceId.isEmpty()) {
        if (!actionValue.isString() || actionValue.toString().trimmed().isEmpty()) {
            details->insert(prefix + QStringLiteral(".action"), QStringLiteral("Action requise"));
        } else if (actionValue.toString().trimmed().size() > kMaxActionLength) {
            details->insert(prefix + QStringLiteral(".action"),
                            QStringLiteral("Action trop longue (64 caractères maximum)"));
        } else {
            step.insert(QStringLiteral("action"), actionValue.toString().trimmed());
        }
    } else if (actionValue.isString() && !actionValue.toString().trimmed().isEmpty()) {
        const QString action = actionValue.toString().trimmed();
        if (action.size() > kMaxActionLength) {
            details->insert(prefix + QStringLiteral(".action"),
                            QStringLiteral("Action trop longue (64 caractères maximum)"));
        } else {
            step.insert(QStringLiteral("action"), action);
        }
    }

    const QJsonValue paramsValue = raw.value(QStringLiteral("params"));
    if (!paramsValue.isUndefined() && !paramsValue.isNull()) {
        if (!paramsValue.isObject()) {
            details->insert(prefix + QStringLiteral(".params"), QStringLiteral("Objet attendu"));
        } else if (!paramsValue.toObject().isEmpty()) {
            step.insert(QStringLiteral("params"), paramsValue.toObject());
        }
    }

    int delayMs = 0;
    const QJsonValue delayValue = raw.value(QStringLiteral("delayMs"));
    if (!delayValue.isUndefined() && !delayValue.isNull()) {
        const double rawDelay = delayValue.isDouble() ? delayValue.toDouble() : -1.0;
        const bool valid = delayValue.isDouble() && std::isfinite(rawDelay)
            && std::floor(rawDelay) == rawDelay && rawDelay >= kMinDelayMs
            && rawDelay <= kMaxDelayMs;
        if (!valid) {
            details->insert(prefix + QStringLiteral(".delayMs"),
                            QStringLiteral("Entier entre 0 et 3600000 attendu"));
        } else {
            delayMs = static_cast<int>(rawDelay);
        }
    }
    step.insert(QStringLiteral("delayMs"), delayMs);

    bool waitForCompletion = true;
    const QJsonValue waitValue = raw.value(QStringLiteral("waitForCompletion"));
    if (!waitValue.isUndefined() && !waitValue.isNull()) {
        if (!waitValue.isBool()) {
            details->insert(prefix + QStringLiteral(".waitForCompletion"),
                            QStringLiteral("Booléen attendu"));
        } else {
            waitForCompletion = waitValue.toBool();
        }
    }
    step.insert(QStringLiteral("waitForCompletion"), waitForCompletion);

    steps->append(step);
}

} // namespace

MacroStore::MacroStore(const QString &filePath)
    : m_filePath(filePath)
{
}

void MacroStore::setFilePath(const QString &filePath)
{
    m_filePath = filePath;
}

QString MacroStore::filePath() const
{
    return m_filePath;
}

void MacroStore::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime MacroStore::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

QString MacroStore::timestamp() const
{
    return now().toString(Qt::ISODate);
}

QString MacroStore::slugify(const QString &text)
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
        slug = QStringLiteral("macro");
    return slug;
}

bool MacroStore::load(QString *error)
{
    if (error)
        error->clear();
    m_macros.clear();
    if (m_filePath.trimmed().isEmpty() || !QFileInfo::exists(m_filePath))
        return true;

    QJsonObject root;
    if (!JsonFileStore::readObject(m_filePath, &root, error))
        return false;
    const QJsonArray array = root.value(QStringLiteral("macros")).toArray();
    for (const QJsonValue &value : array) {
        const QJsonObject macro = value.toObject();
        const QString macroId = macro.value(QStringLiteral("macroId")).toString().trimmed();
        if (macroId.isEmpty())
            continue;
        m_macros.append(macro);
    }
    return true;
}

QList<QJsonObject> MacroStore::macros() const
{
    return m_macros;
}

QJsonObject MacroStore::macro(const QString &macroId) const
{
    const QString id = macroId.trimmed();
    if (id.isEmpty())
        return QJsonObject();
    for (const QJsonObject &macro : m_macros) {
        if (macro.value(QStringLiteral("macroId")).toString() == id)
            return macro;
    }
    return QJsonObject();
}

QJsonArray MacroStore::macrosJson() const
{
    QJsonArray array;
    for (const QJsonObject &macro : m_macros)
        array.append(macro);
    return array;
}

bool MacroStore::validateRequest(const QJsonObject &body,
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
    if (!readBoolField(body, QStringLiteral("requiresConfirmation"), false,
                       &requiresConfirmation, details)) {
        // Erreur déjà ajoutée dans details.
    }
    out.insert(QStringLiteral("requiresConfirmation"), requiresConfirmation);

    bool stopOnError = true;
    if (!readBoolField(body, QStringLiteral("stopOnError"), true, &stopOnError, details)) {
        // Erreur déjà ajoutée dans details.
    }
    out.insert(QStringLiteral("stopOnError"), stopOnError);

    const QJsonValue stepsValue = body.value(QStringLiteral("steps"));
    if (!stepsValue.isArray()) {
        details->insert(QStringLiteral("steps"),
                        QStringLiteral("Tableau de 1 à 50 étapes attendu"));
    } else {
        const QJsonArray rawSteps = stepsValue.toArray();
        if (rawSteps.size() < kMinSteps || rawSteps.size() > kMaxSteps) {
            details->insert(QStringLiteral("steps"),
                            QStringLiteral("Tableau de 1 à 50 étapes attendu"));
        } else {
            QJsonArray steps;
            for (int index = 0; index < rawSteps.size(); ++index)
                validateStep(index, rawSteps.at(index), details, &steps);
            out.insert(QStringLiteral("steps"), steps);
        }
    }

    if (!details->isEmpty())
        return false;
    *normalized = out;
    return true;
}

QString MacroStore::nextMacroId(const QString &name) const
{
    const QString base = QStringLiteral("mac_") + slugify(name);
    QString candidate = base;
    int suffix = 2;
    for (;;) {
        bool exists = false;
        for (const QJsonObject &macro : m_macros) {
            if (macro.value(QStringLiteral("macroId")).toString() == candidate) {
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

bool MacroStore::saveMacros(const QList<QJsonObject> &macros, QString *error) const
{
    if (m_filePath.trimmed().isEmpty())
        return true;
    QJsonArray array;
    for (const QJsonObject &macro : macros)
        array.append(macro);
    QJsonObject root;
    root.insert(QStringLiteral("macros"), array);
    return JsonFileStore::writeObject(m_filePath, root, error);
}

bool MacroStore::commit(const QList<QJsonObject> &candidate, Result *result)
{
    QString error;
    if (!saveMacros(candidate, &error)) {
        result->ok = false;
        result->errorMessage = error;
        return false;
    }
    m_macros = candidate;
    return true;
}

MacroStore::Result MacroStore::create(const QJsonObject &body)
{
    Result result;
    QJsonObject normalized;
    if (!validateRequest(body, &normalized, &result.details))
        return result;

    const QString nowText = timestamp();
    QJsonObject macro = normalized;
    macro.insert(QStringLiteral("macroId"),
                 nextMacroId(normalized.value(QStringLiteral("name")).toString()));
    macro.insert(QStringLiteral("createdAt"), nowText);
    macro.insert(QStringLiteral("updatedAt"), nowText);

    QList<QJsonObject> candidate = m_macros;
    candidate.append(macro);
    if (!commit(candidate, &result))
        return result;
    result.ok = true;
    result.macro = macro;
    return result;
}

MacroStore::Result MacroStore::update(const QString &macroId, const QJsonObject &body)
{
    Result result;
    const QString id = macroId.trimmed();
    int index = -1;
    for (int i = 0; i < m_macros.size(); ++i) {
        if (m_macros.at(i).value(QStringLiteral("macroId")).toString() == id) {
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

    const QJsonObject existing = m_macros.at(index);
    QJsonObject macro = normalized;
    macro.insert(QStringLiteral("macroId"), id);
    macro.insert(QStringLiteral("createdAt"),
                 existing.value(QStringLiteral("createdAt")).toString());
    macro.insert(QStringLiteral("updatedAt"), timestamp());

    QList<QJsonObject> candidate = m_macros;
    candidate.replace(index, macro);
    if (!commit(candidate, &result))
        return result;
    result.ok = true;
    result.macro = macro;
    return result;
}

MacroStore::Result MacroStore::remove(const QString &macroId)
{
    Result result;
    const QString id = macroId.trimmed();
    int index = -1;
    for (int i = 0; i < m_macros.size(); ++i) {
        if (m_macros.at(i).value(QStringLiteral("macroId")).toString() == id) {
            index = i;
            break;
        }
    }
    if (index < 0) {
        result.notFound = true;
        return result;
    }

    const QJsonObject removed = m_macros.at(index);
    QList<QJsonObject> candidate = m_macros;
    candidate.removeAt(index);
    if (!commit(candidate, &result))
        return result;
    result.ok = true;
    result.macro = removed;
    return result;
}
