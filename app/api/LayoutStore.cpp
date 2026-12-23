#include "LayoutStore.h"

#include "JsonFileStore.h"
#include "LayoutValidator.h"

#include <QFileInfo>
#include <QJsonValue>

#include <cmath>

namespace {

int indexOfLayout(const QList<QJsonObject> &layouts, const QString &layoutId)
{
    const QString id = layoutId.trimmed();
    if (id.isEmpty())
        return -1;
    for (int index = 0; index < layouts.size(); ++index) {
        if (layouts.at(index).value(QStringLiteral("layoutId")).toString() == id)
            return index;
    }
    return -1;
}

} // namespace

LayoutStore::LayoutStore(const QString &filePath)
    : m_filePath(filePath)
{
}

void LayoutStore::setFilePath(const QString &filePath)
{
    m_filePath = filePath;
}

QString LayoutStore::filePath() const
{
    return m_filePath;
}

void LayoutStore::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime LayoutStore::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

QString LayoutStore::timestamp() const
{
    return now().toString(Qt::ISODate);
}

QString LayoutStore::slugify(const QString &text)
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
        slug = QStringLiteral("ecran");
    return slug;
}

bool LayoutStore::load(QString *error)
{
    if (error)
        error->clear();
    m_layouts.clear();
    if (m_filePath.trimmed().isEmpty() || !QFileInfo::exists(m_filePath))
        return true;

    QJsonObject root;
    if (!JsonFileStore::readObject(m_filePath, &root, error))
        return false;
    const QJsonArray array = root.value(QStringLiteral("layouts")).toArray();
    for (const QJsonValue &value : array) {
        const QJsonObject layout = value.toObject();
        const QString layoutId =
            layout.value(QStringLiteral("layoutId")).toString().trimmed();
        if (layoutId.isEmpty())
            continue;
        m_layouts.append(layout);
    }
    return true;
}

QList<QJsonObject> LayoutStore::layouts() const
{
    return m_layouts;
}

QJsonObject LayoutStore::layout(const QString &layoutId) const
{
    const int index = indexOfLayout(m_layouts, layoutId);
    return index < 0 ? QJsonObject() : m_layouts.at(index);
}

QJsonObject LayoutStore::defaultLayout() const
{
    for (const QJsonObject &layout : m_layouts) {
        if (layout.value(QStringLiteral("isDefault")).toBool())
            return layout;
    }
    return QJsonObject();
}

QJsonArray LayoutStore::layoutsJson() const
{
    QJsonArray array;
    for (const QJsonObject &layout : m_layouts)
        array.append(layout);
    return array;
}

QString LayoutStore::nextLayoutId(const QString &name) const
{
    const QString base = QStringLiteral("layout_") + slugify(name);
    QString candidate = base;
    int suffix = 2;
    for (;;) {
        if (indexOfLayout(m_layouts, candidate) < 0)
            return candidate;
        candidate = QStringLiteral("%1_%2").arg(base).arg(suffix);
        ++suffix;
    }
}

bool LayoutStore::saveLayouts(const QList<QJsonObject> &layouts, QString *error) const
{
    if (m_filePath.trimmed().isEmpty())
        return true;
    QJsonArray array;
    for (const QJsonObject &layout : layouts)
        array.append(layout);
    QJsonObject root;
    root.insert(QStringLiteral("layouts"), array);
    return JsonFileStore::writeObject(m_filePath, root, error);
}

bool LayoutStore::commit(const QList<QJsonObject> &candidate, Result *result)
{
    QString error;
    if (!saveLayouts(candidate, &error)) {
        result->ok = false;
        result->errorMessage = error;
        return false;
    }
    m_layouts = candidate;
    return true;
}

LayoutStore::Result LayoutStore::create(const QJsonObject &body)
{
    Result result;
    QJsonObject normalized;
    if (!LayoutValidator::validateCreate(body, &normalized, &result.details))
        return result;

    const QString nowText = timestamp();
    QJsonObject layout = normalized;
    layout.insert(QStringLiteral("layoutId"),
                  nextLayoutId(normalized.value(QStringLiteral("name")).toString()));
    layout.insert(QStringLiteral("revision"), 1);
    layout.insert(QStringLiteral("createdAt"), nowText);
    layout.insert(QStringLiteral("updatedAt"), nowText);

    QList<QJsonObject> candidate = m_layouts;
    if (layout.value(QStringLiteral("isDefault")).toBool()) {
        for (int index = 0; index < candidate.size(); ++index) {
            QJsonObject other = candidate.at(index);
            other.insert(QStringLiteral("isDefault"), false);
            candidate.replace(index, other);
        }
    }
    candidate.append(layout);
    if (!commit(candidate, &result))
        return result;
    result.ok = true;
    result.layout = layout;
    return result;
}

LayoutStore::Result LayoutStore::update(const QString &layoutId, const QJsonObject &body)
{
    Result result;
    const int index = indexOfLayout(m_layouts, layoutId);
    if (index < 0) {
        result.notFound = true;
        return result;
    }
    const QJsonObject existing = m_layouts.at(index);

    // La révision est obligatoire et doit correspondre à la révision actuelle.
    const QJsonValue revisionValue = body.value(QStringLiteral("revision"));
    if (!revisionValue.isDouble()
        || std::floor(revisionValue.toDouble()) != revisionValue.toDouble()
        || revisionValue.toDouble() < 1.0) {
        result.details.insert(QStringLiteral("revision"),
                              QStringLiteral("Entier supérieur ou égal à 1 attendu"));
        return result;
    }
    const int currentRevision = existing.value(QStringLiteral("revision")).toInt();
    if (static_cast<int>(revisionValue.toDouble()) != currentRevision) {
        result.versionConflict = true;
        return result;
    }

    QJsonObject normalized;
    if (!LayoutValidator::validateUpdate(body, &normalized, &result.details))
        return result;

    QJsonObject layout = existing;
    for (auto it = normalized.constBegin(); it != normalized.constEnd(); ++it)
        layout.insert(it.key(), it.value());
    const QString id = existing.value(QStringLiteral("layoutId")).toString();
    layout.insert(QStringLiteral("layoutId"), id);
    layout.insert(QStringLiteral("revision"), currentRevision + 1);
    layout.insert(QStringLiteral("createdAt"),
                  existing.value(QStringLiteral("createdAt")).toString());
    layout.insert(QStringLiteral("updatedAt"), timestamp());

    QList<QJsonObject> candidate = m_layouts;
    if (layout.value(QStringLiteral("isDefault")).toBool()) {
        for (int otherIndex = 0; otherIndex < candidate.size(); ++otherIndex) {
            if (otherIndex == index)
                continue;
            QJsonObject other = candidate.at(otherIndex);
            other.insert(QStringLiteral("isDefault"), false);
            candidate.replace(otherIndex, other);
        }
    }
    candidate.replace(index, layout);
    if (!commit(candidate, &result))
        return result;
    result.ok = true;
    result.layout = layout;
    return result;
}

LayoutStore::Result LayoutStore::remove(const QString &layoutId)
{
    Result result;
    const int index = indexOfLayout(m_layouts, layoutId);
    if (index < 0) {
        result.notFound = true;
        return result;
    }
    const QJsonObject removed = m_layouts.at(index);
    if (removed.value(QStringLiteral("isDefault")).toBool()) {
        result.conflict = true;
        return result;
    }

    QList<QJsonObject> candidate = m_layouts;
    candidate.removeAt(index);
    if (!commit(candidate, &result))
        return result;
    result.ok = true;
    result.layout = removed;
    return result;
}

LayoutStore::Result LayoutStore::duplicate(const QString &layoutId, const QJsonObject &body)
{
    Result result;
    const int index = indexOfLayout(m_layouts, layoutId);
    if (index < 0) {
        result.notFound = true;
        return result;
    }

    const QJsonValue nameValue = body.value(QStringLiteral("name"));
    if (!nameValue.isString() || nameValue.toString().trimmed().isEmpty()) {
        result.details.insert(QStringLiteral("name"), QStringLiteral("Champ obligatoire"));
        return result;
    }
    const QString name = nameValue.toString().trimmed();
    if (name.size() > LayoutValidator::kMaxNameLength) {
        result.details.insert(
            QStringLiteral("name"),
            QStringLiteral("Texte trop long (%1 caractères maximum)")
                .arg(LayoutValidator::kMaxNameLength));
        return result;
    }

    const QJsonObject source = m_layouts.at(index);
    const QString nowText = timestamp();
    QJsonObject copy;
    copy.insert(QStringLiteral("layoutId"), nextLayoutId(name));
    copy.insert(QStringLiteral("name"), name);
    for (const QString &key : { QStringLiteral("description"), QStringLiteral("device"),
                                QStringLiteral("role"), QStringLiteral("mode") }) {
        if (source.contains(key))
            copy.insert(key, source.value(key));
    }
    if (!copy.contains(QStringLiteral("device")))
        copy.insert(QStringLiteral("device"), QStringLiteral("any"));
    copy.insert(QStringLiteral("revision"), 1);
    copy.insert(QStringLiteral("widgets"), source.value(QStringLiteral("widgets")).toArray());
    copy.insert(QStringLiteral("isDefault"), false);
    copy.insert(QStringLiteral("locked"), false);
    copy.insert(QStringLiteral("createdAt"), nowText);
    copy.insert(QStringLiteral("updatedAt"), nowText);

    QList<QJsonObject> candidate = m_layouts;
    candidate.append(copy);
    if (!commit(candidate, &result))
        return result;
    result.ok = true;
    result.layout = copy;
    return result;
}
