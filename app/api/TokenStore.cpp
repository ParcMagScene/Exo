#include "TokenStore.h"

#include "JsonFileStore.h"

#include <QCryptographicHash>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QRandomGenerator>
#include <QRegularExpression>

#include <cstring>

Q_LOGGING_CATEGORY(lcApiTokens, "exo.api.tokens")

namespace {

bool constantTimeEquals(const QByteArray &left, const QByteArray &right)
{
    if (left.size() != right.size())
        return false;
    unsigned char diff = 0;
    for (int i = 0; i < left.size(); ++i)
        diff |= static_cast<unsigned char>(left.at(i) ^ right.at(i));
    return diff == 0;
}

QDateTime parseTime(const QJsonValue &value)
{
    if (!value.isString())
        return QDateTime();
    const QDateTime parsed = QDateTime::fromString(value.toString(), Qt::ISODate);
    if (!parsed.isValid())
        return QDateTime();
    return parsed.toUTC();
}

QString isoTime(const QDateTime &value)
{
    return value.toUTC().toString(Qt::ISODate);
}

bool parseStoredToken(const QJsonObject &object, TokenStore::DeviceToken *token)
{
    const QString tokenId = object.value(QStringLiteral("tokenId")).toString();
    const QString tokenHash = object.value(QStringLiteral("tokenHash")).toString();
    const QString deviceName = object.value(QStringLiteral("deviceName")).toString();
    const QString deviceType = object.value(QStringLiteral("deviceType")).toString();
    const QString role = object.value(QStringLiteral("role")).toString();
    const QDateTime createdAt = parseTime(object.value(QStringLiteral("createdAt")));

    if (tokenId.trimmed().isEmpty() || tokenHash.trimmed().isEmpty())
        return false;
    if (deviceName.trimmed().isEmpty())
        return false;
    if (!TokenStore::isValidDeviceType(deviceType) || !TokenStore::isValidRole(role))
        return false;
    if (!createdAt.isValid())
        return false;

    token->tokenId = tokenId;
    token->tokenHash = tokenHash.toLower();
    token->deviceName = deviceName;
    token->deviceId = object.value(QStringLiteral("deviceId")).toString();
    token->deviceType = deviceType;
    token->role = role;
    token->createdAt = createdAt;
    token->lastUsedAt = parseTime(object.value(QStringLiteral("lastUsedAt")));
    token->expiresAt = parseTime(object.value(QStringLiteral("expiresAt")));
    token->enabled = object.value(QStringLiteral("enabled")).toBool(true);
    return true;
}

int roleRank(const QString &role)
{
    if (role == QLatin1String("lecture"))
        return 1;
    if (role == QLatin1String("pilotage"))
        return 2;
    if (role == QLatin1String("administration"))
        return 3;
    return 0;
}

} // namespace

bool TokenStore::DeviceToken::isExpired(const QDateTime &now) const
{
    return expiresAt.isValid() && now >= expiresAt;
}

QJsonObject TokenStore::DeviceToken::toJson() const
{
    QJsonObject object;
    object.insert(QStringLiteral("tokenId"), tokenId);
    object.insert(QStringLiteral("deviceName"), deviceName);
    object.insert(QStringLiteral("deviceType"), deviceType);
    object.insert(QStringLiteral("role"), role);
    object.insert(QStringLiteral("createdAt"), isoTime(createdAt));
    if (lastUsedAt.isValid())
        object.insert(QStringLiteral("lastUsedAt"), isoTime(lastUsedAt));
    if (expiresAt.isValid())
        object.insert(QStringLiteral("expiresAt"), isoTime(expiresAt));
    object.insert(QStringLiteral("enabled"), enabled);
    return object;
}

QJsonObject TokenStore::DeviceToken::toStorageJson() const
{
    QJsonObject object;
    object.insert(QStringLiteral("tokenId"), tokenId);
    object.insert(QStringLiteral("tokenHash"), tokenHash);
    object.insert(QStringLiteral("deviceName"), deviceName);
    if (!deviceId.isEmpty())
        object.insert(QStringLiteral("deviceId"), deviceId);
    object.insert(QStringLiteral("deviceType"), deviceType);
    object.insert(QStringLiteral("role"), role);
    object.insert(QStringLiteral("createdAt"), isoTime(createdAt));
    if (lastUsedAt.isValid())
        object.insert(QStringLiteral("lastUsedAt"), isoTime(lastUsedAt));
    if (expiresAt.isValid())
        object.insert(QStringLiteral("expiresAt"), isoTime(expiresAt));
    object.insert(QStringLiteral("enabled"), enabled);
    return object;
}

bool TokenStore::TokenPatch::isEmpty() const
{
    return !hasDeviceName && !hasRole && !hasExpiresAt && !hasEnabled;
}

TokenStore::TokenStore(const QString &filePath)
    : m_filePath(filePath)
{
}

void TokenStore::setFilePath(const QString &filePath)
{
    m_filePath = filePath;
}

QString TokenStore::filePath() const
{
    return m_filePath;
}

bool TokenStore::isLoaded() const
{
    return m_loaded;
}

const QList<TokenStore::DeviceToken> &TokenStore::tokens() const
{
    return m_tokens;
}

int TokenStore::size() const
{
    return m_tokens.size();
}

const TokenStore::DeviceToken *TokenStore::findById(const QString &tokenId) const
{
    for (const DeviceToken &token : m_tokens) {
        if (token.tokenId == tokenId)
            return &token;
    }
    return nullptr;
}

bool TokenStore::load(QString *error)
{
    if (error)
        error->clear();
    m_tokens.clear();
    m_loaded = false;

    if (m_filePath.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("Chemin du fichier des jetons vide");
        return false;
    }

    // Un fichier absent est normal avant le premier appairage.
    if (!QFileInfo::exists(m_filePath)) {
        m_loaded = true;
        return true;
    }

    QJsonObject root;
    if (!JsonFileStore::readObject(m_filePath, &root, error))
        return false;

    const QJsonArray array = root.value(QStringLiteral("tokens")).toArray();
    for (const QJsonValue &value : array) {
        if (!value.isObject())
            continue;
        DeviceToken token;
        if (parseStoredToken(value.toObject(), &token))
            m_tokens.append(token);
        else
            qCWarning(lcApiTokens) << "Entrée de jeton ignorée : format invalide";
    }

    m_loaded = true;
    return true;
}

bool TokenStore::save(QString *error) const
{
    if (error)
        error->clear();
    if (m_filePath.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("Chemin du fichier des jetons vide");
        return false;
    }

    QJsonArray array;
    for (const DeviceToken &token : m_tokens)
        array.append(token.toStorageJson());

    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("tokens"), array);

    if (!JsonFileStore::writeObject(m_filePath, root, error)) {
        qCWarning(lcApiTokens) << "Écriture du fichier des jetons impossible";
        return false;
    }
    return true;
}

QString TokenStore::generateToken()
{
    QByteArray bytes(kTokenBytes, Qt::Uninitialized);
    for (int offset = 0; offset < kTokenBytes; offset += 8) {
        const quint64 value = QRandomGenerator::system()->generate64();
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
    }
    const QByteArray encoded =
        bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    return QStringLiteral("exo_") + QString::fromLatin1(encoded);
}

QString TokenStore::generateTokenId()
{
    const quint64 value = QRandomGenerator::system()->generate64();
    return QStringLiteral("tok_%1").arg(value, 16, 16, QLatin1Char('0'));
}

QString TokenStore::hashToken(const QString &plainToken)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(plainToken.toUtf8(), QCryptographicHash::Sha256).toHex());
}

QStringList TokenStore::roles()
{
    return { QStringLiteral("lecture"), QStringLiteral("pilotage"),
             QStringLiteral("administration") };
}

bool TokenStore::isValidRole(const QString &role)
{
    return roleRank(role) > 0;
}

bool TokenStore::isValidDeviceType(const QString &deviceType)
{
    return deviceType == QLatin1String("mobile") || deviceType == QLatin1String("desktop")
        || deviceType == QLatin1String("panel");
}

bool TokenStore::roleSatisfies(const QString &role, const QString &requiredRole)
{
    if (requiredRole == QLatin1String("none"))
        return true;
    const int have = roleRank(role);
    const int need = roleRank(requiredRole);
    if (have <= 0 || need <= 0)
        return false;
    return have >= need;
}

TokenStore::AuthResult TokenStore::verify(const QString &plainToken, const QDateTime &now) const
{
    AuthResult result;
    const QString candidate = plainToken.trimmed();
    if (candidate.isEmpty())
        return result;

    const QByteArray candidateHash = hashToken(candidate).toLatin1();
    for (const DeviceToken &token : m_tokens) {
        if (!constantTimeEquals(candidateHash, token.tokenHash.toLatin1()))
            continue;
        if (!token.enabled)
            return result;
        if (token.isExpired(now))
            return result;
        result.status = AuthStatus::Allowed;
        result.token = token;
        return result;
    }
    return result;
}

TokenStore::AuthResult TokenStore::authorize(const QString &plainToken,
                                             const QString &requiredRole,
                                             const QDateTime &now) const
{
    AuthResult result = verify(plainToken, now);
    if (!result.allowed())
        return result;

    if (requiredRole.trimmed().isEmpty() || requiredRole == QLatin1String("none"))
        return result;

    if (!roleSatisfies(result.token.role, requiredRole))
        result.status = AuthStatus::Forbidden;
    return result;
}

TokenStore::IssueResult TokenStore::issueToken(const QString &deviceName,
                                               const QString &deviceType,
                                               const QString &role,
                                               const QString &deviceId,
                                               const QDateTime &now,
                                               const QDateTime &expiresAt)
{
    IssueResult result;
    const QString name = deviceName.trimmed();
    if (name.isEmpty() || name.size() > kMaxDeviceNameLength) {
        result.error = QStringLiteral("Nom d'appareil invalide");
        return result;
    }
    if (!isValidDeviceType(deviceType)) {
        result.error = QStringLiteral("Type d'appareil invalide");
        return result;
    }
    if (!isValidRole(role)) {
        result.error = QStringLiteral("Rôle invalide");
        return result;
    }

    DeviceToken token;
    token.deviceName = name;
    token.deviceId = deviceId.trimmed();
    token.deviceType = deviceType;
    token.role = role;
    token.createdAt = now.toUTC();
    token.lastUsedAt = QDateTime();
    token.expiresAt = expiresAt.isValid() ? expiresAt.toUTC() : now.toUTC().addYears(1);
    token.enabled = true;

    // Identifiant unique.
    for (int attempt = 0; attempt < 32; ++attempt) {
        const QString tokenId = generateTokenId();
        if (!findById(tokenId)) {
            token.tokenId = tokenId;
            break;
        }
    }
    if (token.tokenId.isEmpty()) {
        result.error = QStringLiteral("Génération de l'identifiant du jeton impossible");
        return result;
    }

    const QString plainToken = generateToken();
    token.tokenHash = hashToken(plainToken);

    m_tokens.append(token);
    QString saveError;
    if (!save(&saveError)) {
        m_tokens.removeLast();
        result.error = QStringLiteral("Enregistrement du jeton impossible");
        return result;
    }

    result.ok = true;
    result.token = token;
    result.plainToken = plainToken;
    return result;
}

TokenStore::UpdateResult TokenStore::updateToken(const QString &tokenId,
                                                 const TokenPatch &patch,
                                                 const QDateTime &now)
{
    UpdateResult result;
    Q_UNUSED(now)
    if (patch.isEmpty()) {
        result.error = QStringLiteral("Aucun champ à modifier");
        return result;
    }

    int index = -1;
    for (int i = 0; i < m_tokens.size(); ++i) {
        if (m_tokens.at(i).tokenId == tokenId) {
            index = i;
            break;
        }
    }
    if (index < 0) {
        result.notFound = true;
        result.error = QStringLiteral("Jeton inconnu");
        return result;
    }

    if (patch.hasDeviceName) {
        const QString name = patch.deviceName.trimmed();
        if (name.isEmpty() || name.size() > kMaxDeviceNameLength) {
            result.error = QStringLiteral("Nom d'appareil invalide");
            return result;
        }
    }
    if (patch.hasRole && !isValidRole(patch.role)) {
        result.error = QStringLiteral("Rôle invalide");
        return result;
    }

    const DeviceToken previous = m_tokens.at(index);
    DeviceToken &token = m_tokens[index];
    if (patch.hasDeviceName)
        token.deviceName = patch.deviceName.trimmed();
    if (patch.hasRole)
        token.role = patch.role;
    if (patch.hasExpiresAt)
        token.expiresAt = patch.expiresAt.isValid() ? patch.expiresAt.toUTC() : QDateTime();
    if (patch.hasEnabled)
        token.enabled = patch.enabled;

    QString saveError;
    if (!save(&saveError)) {
        m_tokens[index] = previous;
        result.error = QStringLiteral("Enregistrement du jeton impossible");
        return result;
    }

    result.ok = true;
    result.token = m_tokens.at(index);
    return result;
}

bool TokenStore::revokeToken(const QString &tokenId, QString *error)
{
    if (error)
        error->clear();
    int index = -1;
    for (int i = 0; i < m_tokens.size(); ++i) {
        if (m_tokens.at(i).tokenId == tokenId) {
            index = i;
            break;
        }
    }
    if (index < 0) {
        if (error)
            *error = QStringLiteral("Jeton inconnu");
        return false;
    }

    const DeviceToken removed = m_tokens.takeAt(index);
    QString saveError;
    if (!save(&saveError)) {
        m_tokens.insert(index, removed);
        if (error)
            *error = QStringLiteral("Enregistrement du jeton impossible");
        return false;
    }
    return true;
}

bool TokenStore::markUsed(const QString &tokenId, const QDateTime &now)
{
    for (DeviceToken &token : m_tokens) {
        if (token.tokenId != tokenId)
            continue;
        token.lastUsedAt = now.toUTC();
        return save();
    }
    return false;
}

TokenStore::ListResult TokenStore::listTokens(int page, int limit) const
{
    ListResult result;
    result.page = page < 1 ? 1 : page;
    if (limit < 1)
        result.limit = kDefaultListLimit;
    else if (limit > kMaxListLimit)
        result.limit = kMaxListLimit;
    else
        result.limit = limit;
    result.total = m_tokens.size();

    const int start = (result.page - 1) * result.limit;
    for (int i = start; i < m_tokens.size() && i < start + result.limit; ++i)
        result.items.append(m_tokens.at(i));
    return result;
}

QJsonObject TokenStore::listToJson(const ListResult &result)
{
    QJsonArray items;
    for (const DeviceToken &token : result.items)
        items.append(token.toJson());

    QJsonObject body;
    body.insert(QStringLiteral("items"), items);
    body.insert(QStringLiteral("page"), result.page);
    body.insert(QStringLiteral("limit"), result.limit);
    body.insert(QStringLiteral("total"), result.total);
    if (result.page * result.limit < result.total)
        body.insert(QStringLiteral("nextPage"), result.page + 1);
    return body;
}
