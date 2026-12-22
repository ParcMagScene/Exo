#include "ApiAuth.h"

#include "TokenStore.h"

#include <QByteArray>
#include <QHttpHeaders>

namespace {

constexpr int kMinIdempotencyKeyLength = 8;
constexpr int kMaxIdempotencyKeyLength = 128;

bool isVisibleAscii(const QString &value)
{
    for (const QChar character : value) {
        const ushort code = character.unicode();
        if (code < 0x21 || code > 0x7E)
            return false;
    }
    return true;
}

} // namespace

ApiAuth::ApiAuth(const TokenStore *store)
    : m_store(store)
{
}

void ApiAuth::setTokenStore(const TokenStore *store)
{
    m_store = store;
}

const TokenStore *ApiAuth::tokenStore() const
{
    return m_store;
}

void ApiAuth::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime ApiAuth::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

QString ApiAuth::extractBearerToken(const QHttpServerRequest &request)
{
    const QByteArray header = request.value("Authorization").trimmed();
    if (header.isEmpty())
        return QString();

    const qsizetype space = header.indexOf(' ');
    if (space <= 0)
        return QString();
    const QByteArray scheme = header.left(space);
    if (scheme.compare("Bearer", Qt::CaseInsensitive) != 0)
        return QString();

    const QByteArray value = header.mid(space + 1).trimmed();
    if (value.isEmpty())
        return QString();
    // Un jeton ne contient jamais d'espace.
    for (const char character : value) {
        if (character == ' ' || character == '\t')
            return QString();
    }
    return QString::fromLatin1(value);
}

ApiAuth::Result ApiAuth::authorize(const QHttpServerRequest &request,
                                   const QString &requiredRole) const
{
    return authorizeToken(extractBearerToken(request), requiredRole, now());
}

ApiAuth::Result ApiAuth::authorizeToken(const QString &plainToken,
                                        const QString &requiredRole,
                                        const QDateTime &now) const
{
    Result result;
    if (plainToken.isEmpty() || !m_store)
        return result;

    const TokenStore::AuthResult stored = m_store->authorize(plainToken, requiredRole, now);
    switch (stored.status) {
    case TokenStore::AuthStatus::Allowed:
        result.outcome = Outcome::Allowed;
        result.identity.tokenId = stored.token.tokenId;
        result.identity.deviceName = stored.token.deviceName;
        result.identity.deviceId = stored.token.deviceId;
        result.identity.deviceType = stored.token.deviceType;
        result.identity.role = stored.token.role;
        break;
    case TokenStore::AuthStatus::Forbidden:
        result.outcome = Outcome::Forbidden;
        break;
    case TokenStore::AuthStatus::Unauthorized:
    default:
        result.outcome = Outcome::Unauthorized;
        break;
    }
    return result;
}

bool ApiAuth::isPublicRole(const QString &requiredRole)
{
    const QString role = requiredRole.trimmed();
    return role.isEmpty() || role == QLatin1String("none");
}

bool ApiAuth::isConfirmed(const QHttpServerRequest &request)
{
    const QByteArray value = request.value("X-Confirm").trimmed();
    return value.compare("true", Qt::CaseInsensitive) == 0;
}

bool ApiAuth::hasIdempotencyKey(const QHttpServerRequest &request)
{
    return request.headers().contains(QStringLiteral("Idempotency-Key"));
}

QString ApiAuth::idempotencyKey(const QHttpServerRequest &request)
{
    return QString::fromLatin1(request.value("Idempotency-Key").trimmed());
}

bool ApiAuth::isValidIdempotencyKey(const QString &key)
{
    if (key.size() < kMinIdempotencyKeyLength || key.size() > kMaxIdempotencyKeyLength)
        return false;
    return isVisibleAscii(key);
}
