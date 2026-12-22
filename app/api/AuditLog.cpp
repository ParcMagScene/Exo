#include "AuditLog.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLoggingCategory>
#include <QRandomGenerator>
#include <QRegularExpression>

#include <algorithm>

Q_LOGGING_CATEGORY(lcApiAudit, "exo.api.audit")

namespace {

void setAuditError(QString *error, const QString &message)
{
    if (error)
        *error = message;
}

QString isoTime(const QDateTime &value)
{
    return value.toUTC().toString(Qt::ISODate);
}

bool isValidRole(const QString &role)
{
    return role == QLatin1String("lecture") || role == QLatin1String("pilotage")
        || role == QLatin1String("administration");
}

QString sanitizeText(const QString &value, int maxLength)
{
    QString text = value;
    text = text.replace(QRegularExpression(QStringLiteral("exo_[A-Za-z0-9_-]{8,}")),
                        QStringLiteral("[masqué]"));
    text = text.replace(QRegularExpression(QStringLiteral("wst_[A-Za-z0-9_-]{8,}")),
                        QStringLiteral("[masqué]"));
    text = text.replace(QRegularExpression(QStringLiteral("(?i)bearer\\s+\\S+")),
                        QStringLiteral("[masqué]"));
    text = text.replace(
        QRegularExpression(QStringLiteral(
            "(?i)(?:password|passwd|pwd|mot de passe|secret)\\s*[:=]\\s*\\S+")),
        QStringLiteral("[masqué]"));
    for (int i = 0; i < text.size(); ++i) {
        const ushort code = text.at(i).unicode();
        if (code < 0x20 || code == 0x7f)
            text[i] = QLatin1Char(' ');
    }
    if (maxLength > 0 && text.size() > maxLength)
        text = text.left(maxLength);
    return text;
}

QString generateAuditId()
{
    const quint64 value = QRandomGenerator::system()->generate64();
    return QStringLiteral("aud_%1").arg(value, 16, 16, QLatin1Char('0'));
}

bool matchesFilter(const AuditLog::Entry &entry, const AuditLog::Filter &filter)
{
    if (filter.from.isValid()) {
        if (!entry.ts.isValid() || entry.ts.toUTC() < filter.from.toUTC())
            return false;
    }
    if (filter.to.isValid()) {
        if (!entry.ts.isValid() || entry.ts.toUTC() > filter.to.toUTC())
            return false;
    }
    if (!filter.tokenId.isEmpty() && entry.tokenId != filter.tokenId)
        return false;
    if (!filter.target.isEmpty() && entry.target != filter.target)
        return false;
    if (!filter.result.isEmpty() && entry.result != filter.result)
        return false;
    return true;
}

} // namespace

QJsonObject AuditLog::Entry::toJson() const
{
    return AuditLog::entryToJson(*this);
}

AuditLog::AuditLog(const QString &directoryPath)
    : m_directory(directoryPath)
{
}

void AuditLog::setDirectory(const QString &directoryPath)
{
    m_directory = directoryPath;
}

QString AuditLog::directory() const
{
    return m_directory;
}

void AuditLog::setRotation(qint64 maxFileBytes, int maxFiles)
{
    if (maxFileBytes > 0)
        m_maxFileBytes = maxFileBytes;
    if (maxFiles >= 1)
        m_maxFiles = maxFiles;
}

qint64 AuditLog::maxFileBytes() const
{
    return m_maxFileBytes;
}

int AuditLog::maxFiles() const
{
    return m_maxFiles;
}

void AuditLog::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime AuditLog::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

QString AuditLog::fileNameFor(int index)
{
    if (index <= 0)
        return QStringLiteral("audit.jsonl");
    return QStringLiteral("audit.%1.jsonl").arg(index);
}

QString AuditLog::currentFilePath() const
{
    if (m_directory.trimmed().isEmpty())
        return QString();
    return QDir(m_directory).filePath(fileNameFor(0));
}

bool AuditLog::rotate(QString *error)
{
    if (m_directory.trimmed().isEmpty()) {
        setAuditError(error, QStringLiteral("Dossier d'audit vide"));
        return false;
    }
    const QDir dir(m_directory);

    if (m_maxFiles <= 1) {
        const QString current = currentFilePath();
        if (QFile::exists(current) && !QFile::remove(current)) {
            setAuditError(error, QStringLiteral("Rotation du journal d'audit impossible"));
            return false;
        }
        return true;
    }

    QFile::remove(dir.filePath(fileNameFor(m_maxFiles - 1)));
    for (int index = m_maxFiles - 2; index >= 1; --index) {
        const QString source = dir.filePath(fileNameFor(index));
        if (!QFile::exists(source))
            continue;
        const QString destination = dir.filePath(fileNameFor(index + 1));
        QFile::remove(destination);
        if (!QFile::rename(source, destination)) {
            setAuditError(error, QStringLiteral("Rotation du journal d'audit impossible"));
            return false;
        }
    }

    const QString current = currentFilePath();
    if (QFile::exists(current)) {
        const QString first = dir.filePath(fileNameFor(1));
        QFile::remove(first);
        if (!QFile::rename(current, first)) {
            setAuditError(error, QStringLiteral("Rotation du journal d'audit impossible"));
            return false;
        }
    }
    return true;
}

bool AuditLog::record(const Entry &entry, QString *error)
{
    if (error)
        error->clear();
    if (m_directory.trimmed().isEmpty()) {
        setAuditError(error, QStringLiteral("Dossier d'audit vide"));
        return false;
    }

    Entry normalized = entry;
    if (!normalized.ts.isValid())
        normalized.ts = now();
    normalized.ts = normalized.ts.toUTC();
    if (normalized.auditId.trimmed().isEmpty())
        normalized.auditId = generateAuditId();
    else
        normalized.auditId = sanitizeText(normalized.auditId.trimmed(), 64);

    normalized.tokenId = sanitizeText(normalized.tokenId, 64);
    if (normalized.tokenId.isEmpty())
        normalized.tokenId = QStringLiteral("anonyme");
    normalized.deviceName = sanitizeText(normalized.deviceName, 80);
    normalized.role = isValidRole(normalized.role) ? normalized.role
                                                   : QStringLiteral("lecture");
    normalized.action = sanitizeText(normalized.action, 80);
    if (normalized.action.isEmpty())
        normalized.action = QStringLiteral("inconnue");
    normalized.target = sanitizeText(normalized.target, 200);
    normalized.result = normalized.result == QLatin1String("ok") ? QStringLiteral("ok")
                                                                 : QStringLiteral("failed");
    normalized.requestId = sanitizeText(normalized.requestId, 64);
    normalized.errorCode = sanitizeText(normalized.errorCode, 64);

    const QByteArray line =
        QJsonDocument(normalized.toJson()).toJson(QJsonDocument::Compact) + '\n';

    if (!QDir().mkpath(m_directory)) {
        const QString message = QStringLiteral("Création du dossier d'audit impossible");
        setAuditError(error, message);
        qCWarning(lcApiAudit) << message;
        return false;
    }

    const QString current = currentFilePath();
    const QFileInfo info(current);
    if (info.exists() && info.size() > 0 && info.size() + line.size() > m_maxFileBytes) {
        if (!rotate(error))
            return false;
    }

    QFile file(current);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        setAuditError(error, QStringLiteral("Ouverture du journal d'audit impossible"));
        return false;
    }
    const qint64 written = file.write(line);
    if (written != line.size() || !file.flush()) {
        file.close();
        setAuditError(error, QStringLiteral("Écriture du journal d'audit impossible"));
        return false;
    }
    file.close();
    return true;
}

bool AuditLog::record(const QString &tokenId,
                      const QString &deviceName,
                      const QString &role,
                      const QString &action,
                      const QString &target,
                      const QString &result,
                      const QString &requestId,
                      const QString &errorCode,
                      QString *error)
{
    Entry entry;
    entry.ts = now();
    entry.tokenId = tokenId;
    entry.deviceName = deviceName;
    entry.role = role;
    entry.action = action;
    entry.target = target;
    entry.result = result;
    entry.requestId = requestId;
    entry.errorCode = errorCode;
    return record(entry, error);
}

bool AuditLog::recordAction(const QString &tokenId,
                            const QString &deviceName,
                            const QString &role,
                            const QString &requestId,
                            const QString &action,
                            const QString &target,
                            int httpStatus,
                            const QString &errorCode,
                            QString *error)
{
    Entry entry;
    entry.ts = now();
    entry.tokenId = tokenId;
    entry.deviceName = deviceName;
    entry.role = role;
    entry.action = action;
    entry.target = target;
    entry.result = (httpStatus >= 200 && httpStatus < 300)
        ? QStringLiteral("ok")
        : QStringLiteral("failed");
    entry.requestId = requestId;
    entry.errorCode = errorCode;
    return record(entry, error);
}

QString AuditLog::errorCodeFromResponseBody(const QByteArray &responseBody)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(responseBody, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return QString();
    return document.object()
        .value(QStringLiteral("error"))
        .toObject()
        .value(QStringLiteral("code"))
        .toString();
}

AuditLog::QueryResult AuditLog::query(const Filter &filter, int page, int limit) const
{
    QueryResult result;
    result.page = page < 1 ? 1 : page;
    result.limit = limit < 1 ? 50 : limit;
    if (m_directory.trimmed().isEmpty())
        return result;

    QList<Entry> entries;
    const QDir dir(m_directory);
    const int files = qMax(1, m_maxFiles);
    for (int index = files - 1; index >= 0; --index) {
        QFile file(dir.filePath(fileNameFor(index)));
        if (!file.exists() || !file.open(QIODevice::ReadOnly))
            continue;
        while (!file.atEnd()) {
            const QByteArray line = file.readLine().trimmed();
            if (line.isEmpty())
                continue;
            QJsonParseError parseError;
            const QJsonDocument document = QJsonDocument::fromJson(line, &parseError);
            if (parseError.error != QJsonParseError::NoError || !document.isObject())
                continue;
            Entry entry = fromJson(document.object());
            if (entry.auditId.isEmpty())
                continue;
            if (!matchesFilter(entry, filter))
                continue;
            entries.append(entry);
        }
        file.close();
    }

    std::reverse(entries.begin(), entries.end());
    result.total = entries.size();
    const qint64 start = static_cast<qint64>(result.page - 1) * result.limit;
    for (int i = 0; i < entries.size(); ++i) {
        if (i < start)
            continue;
        if (i >= start + result.limit)
            break;
        result.items.append(entries.at(i));
    }
    return result;
}

QJsonObject AuditLog::entryToJson(const Entry &entry)
{
    QJsonObject object;
    object.insert(QStringLiteral("auditId"), entry.auditId);
    object.insert(QStringLiteral("ts"), isoTime(entry.ts));
    object.insert(QStringLiteral("tokenId"), entry.tokenId);
    object.insert(QStringLiteral("deviceName"), entry.deviceName);
    object.insert(QStringLiteral("role"), entry.role);
    object.insert(QStringLiteral("action"), entry.action);
    object.insert(QStringLiteral("target"), entry.target);
    object.insert(QStringLiteral("result"), entry.result);
    if (!entry.requestId.isEmpty())
        object.insert(QStringLiteral("requestId"), entry.requestId);
    if (!entry.errorCode.isEmpty())
        object.insert(QStringLiteral("errorCode"), entry.errorCode);
    return object;
}

QJsonObject AuditLog::listToJson(const QueryResult &result)
{
    QJsonArray items;
    for (const Entry &entry : result.items)
        items.append(entryToJson(entry));

    QJsonObject body;
    body.insert(QStringLiteral("items"), items);
    body.insert(QStringLiteral("page"), result.page);
    body.insert(QStringLiteral("limit"), result.limit);
    body.insert(QStringLiteral("total"), result.total);
    if (static_cast<qint64>(result.page) * result.limit < result.total)
        body.insert(QStringLiteral("nextPage"), result.page + 1);
    return body;
}

QString AuditLog::redactSecrets(const QString &value)
{
    return sanitizeText(value, 4096);
}

AuditLog::Entry AuditLog::fromJson(const QJsonObject &object)
{
    Entry entry;
    entry.auditId = object.value(QStringLiteral("auditId")).toString();
    const QDateTime ts =
        QDateTime::fromString(object.value(QStringLiteral("ts")).toString(), Qt::ISODate);
    entry.ts = ts.isValid() ? ts.toUTC() : QDateTime();
    entry.tokenId = object.value(QStringLiteral("tokenId")).toString();
    entry.deviceName = object.value(QStringLiteral("deviceName")).toString();
    entry.role = object.value(QStringLiteral("role")).toString();
    entry.action = object.value(QStringLiteral("action")).toString();
    entry.target = object.value(QStringLiteral("target")).toString();
    entry.result = object.value(QStringLiteral("result")).toString();
    entry.requestId = object.value(QStringLiteral("requestId")).toString();
    entry.errorCode = object.value(QStringLiteral("errorCode")).toString();
    return entry;
}
