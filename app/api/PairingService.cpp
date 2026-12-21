#include "PairingService.h"

#include <QLoggingCategory>
#include <QRandomGenerator>
#include <QRegularExpression>

Q_LOGGING_CATEGORY(lcApiPairing, "exo.api.pairing")

namespace {

// Un code expiré reste en mémoire un moment pour donner un message clair
// ("expiré") au lieu de "inconnu". Au-delà, il est effacé.
constexpr qint64 kExpiredCodeRetentionSeconds = 3600;

QString isoTime(const QDateTime &value)
{
    return value.toUTC().toString(Qt::ISODate);
}

} // namespace

QJsonObject PairingService::PairingCode::toJson() const
{
    QJsonObject object;
    object.insert(QStringLiteral("code"), code);
    object.insert(QStringLiteral("role"), role);
    object.insert(QStringLiteral("expiresAt"), isoTime(expiresAt));
    return object;
}

PairingService::PairingService(TokenStore *store)
    : m_store(store)
    , m_failures(5, kFailureWindowSeconds * 1000)
{
}

void PairingService::setStore(TokenStore *store)
{
    m_store = store;
}

TokenStore *PairingService::store() const
{
    return m_store;
}

void PairingService::setFailureLimit(int maxFailures, qint64 windowMs)
{
    m_failures.setLimit(maxFailures, windowMs);
}

int PairingService::failureLimit() const
{
    return m_failures.maxEvents();
}

qint64 PairingService::failureWindowMs() const
{
    return m_failures.windowMs();
}

QString PairingService::normalizeCode(const QString &code)
{
    return code.trimmed();
}

bool PairingService::isValidCodeFormat(const QString &code)
{
    static const QRegularExpression pattern(QStringLiteral("^[0-9]{6}$"));
    return pattern.match(code).hasMatch();
}

void PairingService::pruneOldCodes(const QDateTime &now)
{
    const qint64 limitSeconds = kCodeTtlSeconds + kExpiredCodeRetentionSeconds;
    for (auto it = m_codes.begin(); it != m_codes.end();) {
        if (it.value().createdAt.secsTo(now) > limitSeconds)
            it = m_codes.erase(it);
        else
            ++it;
    }
}

PairingService::PairResult PairingService::failure(int httpStatus,
                                                   const QString &errorCode,
                                                   const QString &message,
                                                   int retryAfterSeconds) const
{
    PairResult result;
    result.ok = false;
    result.httpStatus = httpStatus;
    result.errorCode = errorCode;
    result.message = message;
    result.retryAfterSeconds = retryAfterSeconds;
    return result;
}

PairingService::CodeResult PairingService::createCode(const QString &role,
                                                      const QString &deviceNameHint,
                                                      const QDateTime &now)
{
    CodeResult result;
    if (!TokenStore::isValidRole(role)) {
        result.httpStatus = 422;
        result.errorCode = QStringLiteral("validation_failed");
        result.message = QStringLiteral("Rôle invalide");
        return result;
    }
    const QString hint = deviceNameHint.trimmed();
    if (hint.size() > TokenStore::kMaxDeviceNameLength) {
        result.httpStatus = 422;
        result.errorCode = QStringLiteral("validation_failed");
        result.message = QStringLiteral("Nom d'appareil trop long");
        return result;
    }

    pruneOldCodes(now);

    QString code;
    for (int attempt = 0; attempt < 64; ++attempt) {
        const int value = QRandomGenerator::system()->bounded(1000000);
        const QString candidate =
            QStringLiteral("%1").arg(value, kCodeDigits, 10, QLatin1Char('0'));
        if (!m_codes.contains(candidate)) {
            code = candidate;
            break;
        }
    }
    if (code.isEmpty()) {
        result.httpStatus = 500;
        result.errorCode = QStringLiteral("internal_error");
        result.message = QStringLiteral("Génération du code d'appairage impossible");
        return result;
    }

    PairingCode pairingCode;
    pairingCode.code = code;
    pairingCode.role = role;
    pairingCode.deviceNameHint = hint;
    pairingCode.createdAt = now.toUTC();
    pairingCode.expiresAt = now.toUTC().addSecs(kCodeTtlSeconds);
    m_codes.insert(code, pairingCode);

    // Le code en clair n'est jamais journalisé.
    qCInfo(lcApiPairing) << "Code d'appairage créé pour le rôle" << role;

    result.ok = true;
    result.httpStatus = 201;
    result.pairingCode = pairingCode;
    return result;
}

PairingService::PairResult PairingService::pair(const QString &code,
                                                const QString &deviceName,
                                                const QString &deviceType,
                                                const QString &deviceId,
                                                const QString &clientKey,
                                                const QDateTime &now)
{
    const QString normalizedCode = normalizeCode(code);
    const QString name = deviceName.trimmed();
    const QString type = deviceType.trimmed();
    const QString identifier = deviceId.trimmed();
    const QString client = clientKey.trimmed().isEmpty() ? QStringLiteral("local")
                                                         : clientKey.trimmed();

    if (!isValidCodeFormat(normalizedCode))
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Code d'appairage invalide (6 chiffres attendus)"));
    if (name.isEmpty() || name.size() > TokenStore::kMaxDeviceNameLength)
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Nom d'appareil invalide"));
    if (!TokenStore::isValidDeviceType(type))
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Type d'appareil invalide"));
    if (identifier.size() > TokenStore::kMaxDeviceNameLength)
        return failure(422, QStringLiteral("validation_failed"),
                       QStringLiteral("Identifiant d'appareil trop long"));

    const RateLimiter::Decision blocked = m_failures.probe(client, now);
    if (!blocked.allowed) {
        qCWarning(lcApiPairing) << "Appairage bloqué : trop d'échecs récents";
        return failure(429, QStringLiteral("rate_limited"),
                       QStringLiteral("Trop d'échecs d'appairage, réessayez plus tard"),
                       blocked.retryAfterSeconds);
    }

    pruneOldCodes(now);
    const auto it = m_codes.constFind(normalizedCode);
    if (it == m_codes.constEnd()) {
        m_failures.record(client, now);
        qCWarning(lcApiPairing) << "Échec d'appairage : code inconnu ou déjà utilisé";
        return failure(401, QStringLiteral("pairing_failed"),
                       QStringLiteral("Code d'appairage inconnu ou déjà utilisé"));
    }

    const PairingCode pairingCode = it.value();
    if (now.toUTC() >= pairingCode.expiresAt) {
        m_codes.remove(normalizedCode);
        m_failures.record(client, now);
        qCWarning(lcApiPairing) << "Échec d'appairage : code expiré";
        return failure(401, QStringLiteral("pairing_failed"),
                       QStringLiteral("Code d'appairage expiré"));
    }

    if (!m_store) {
        return failure(500, QStringLiteral("internal_error"),
                       QStringLiteral("Stockage des jetons indisponible"));
    }

    // Code à usage unique : retiré avant de créer le jeton.
    m_codes.remove(normalizedCode);

    const QDateTime expiresAt = now.toUTC().addYears(1);
    const TokenStore::IssueResult issued =
        m_store->issueToken(name, type, pairingCode.role, identifier, now, expiresAt);
    if (!issued.ok) {
        qCWarning(lcApiPairing) << "Échec d'appairage : création du jeton impossible";
        return failure(500, QStringLiteral("internal_error"),
                       QStringLiteral("Création du jeton impossible"));
    }

    m_failures.reset(client);

    // Seuls le type, le rôle et l'identifiant du jeton sont journalisés.
    qCInfo(lcApiPairing) << "Appareil appairé, type" << type << "rôle" << issued.token.role
                         << "jeton" << issued.token.tokenId;

    PairResult result;
    result.ok = true;
    result.httpStatus = 201;
    result.token = issued.token;
    result.plainToken = issued.plainToken;
    return result;
}

int PairingService::activeCodeCount(const QDateTime &now) const
{
    int count = 0;
    for (const PairingCode &code : m_codes) {
        if (now.toUTC() < code.expiresAt)
            ++count;
    }
    return count;
}

void PairingService::clearCodes()
{
    m_codes.clear();
}
