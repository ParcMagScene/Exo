#include "IdempotencyStore.h"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

void IdempotencyStore::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime IdempotencyStore::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

QString IdempotencyStore::compositeKey(const QString &tokenId, const QString &key)
{
    // Le séparateur (octet nul) n'apparaît ni dans un identifiant de jeton
    // ni dans une clé ASCII visible. Deux jetons ont donc des espaces de
    // clés séparés, même avec la même clé.
    return tokenId + QLatin1Char('\0') + key;
}

QByteArray IdempotencyStore::fingerprint(const QByteArray &body)
{
    QByteArray canonical = body;
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(body, &error);
    if (error.error == QJsonParseError::NoError && document.isObject())
        canonical = QJsonDocument(document.object()).toJson(QJsonDocument::Compact);
    return QCryptographicHash::hash(canonical, QCryptographicHash::Sha256);
}

void IdempotencyStore::purgeExpired(const QDateTime &nowUtc)
{
    for (auto it = m_entries.begin(); it != m_entries.end();) {
        if (it->expiresAt <= nowUtc)
            it = m_entries.erase(it);
        else
            ++it;
    }
}

IdempotencyStore::Lookup IdempotencyStore::lookup(const QString &tokenId,
                                                   const QString &key,
                                                   const QByteArray &fingerprint)
{
    Lookup result;
    const QDateTime current = now();
    purgeExpired(current);

    const auto it = m_entries.constFind(compositeKey(tokenId, key));
    if (it == m_entries.constEnd()) {
        result.outcome = Outcome::Miss;
        return result;
    }
    if (it->fingerprint != fingerprint) {
        result.outcome = Outcome::Conflict;
        return result;
    }
    result.outcome = Outcome::Hit;
    result.httpStatus = it->httpStatus;
    result.mimeType = it->mimeType;
    result.body = it->body;
    return result;
}

void IdempotencyStore::store(const QString &tokenId,
                             const QString &key,
                             const QByteArray &fingerprint,
                             int httpStatus,
                             const QByteArray &mimeType,
                             const QByteArray &body)
{
    const QDateTime current = now();
    purgeExpired(current);

    Entry entry;
    entry.fingerprint = fingerprint;
    entry.httpStatus = httpStatus;
    entry.mimeType = mimeType;
    entry.body = body;
    entry.expiresAt = current.addSecs(kRetentionSeconds);
    m_entries.insert(compositeKey(tokenId, key), entry);
}

int IdempotencyStore::size()
{
    purgeExpired(now());
    return m_entries.size();
}

void IdempotencyStore::clear()
{
    m_entries.clear();
}
