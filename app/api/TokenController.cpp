#include "TokenController.h"

#include "ApiErrors.h"
#include "AuditLog.h"
#include "HttpRouter.h"
#include "PairingService.h"
#include "TokenStore.h"

#include <QHostAddress>
#include <QHttpServerRequest>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QUrlQuery>

Q_LOGGING_CATEGORY(lcApiTokenRoutes, "exo.api.tokenroutes")

namespace {

const QString kTokenNotFound = QStringLiteral("Jeton inconnu");

bool parseJsonObject(const QByteArray &payload, QJsonObject *object, QString *error)
{
    if (payload.trimmed().isEmpty()) {
        *error = QStringLiteral("Corps JSON manquant");
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        *error = QStringLiteral("JSON invalide");
        return false;
    }
    if (!document.isObject()) {
        *error = QStringLiteral("Objet JSON attendu");
        return false;
    }
    *object = document.object();
    return true;
}

QHttpServerResponse validationError(const ApiRequestContext &context,
                                    const QString &field,
                                    const QString &message)
{
    QJsonObject details;
    details.insert(field, message);
    return ApiErrors::validationFailed(context.requestId, details);
}

QHttpServerResponse validationErrors(const ApiRequestContext &context, const QJsonObject &details)
{
    return ApiErrors::validationFailed(context.requestId, details);
}

bool parseIsoDate(const QString &text, QDateTime *result)
{
    const QDateTime parsed = QDateTime::fromString(text, Qt::ISODate);
    if (!parsed.isValid())
        return false;
    *result = parsed.toUTC();
    return true;
}

QString isoTime(const QDateTime &value)
{
    return value.toUTC().toString(Qt::ISODate);
}

bool parseBoundedInt(const QUrlQuery &query,
                     const QString &name,
                     int defaultValue,
                     int minimum,
                     int maximum,
                     int *result,
                     QString *error)
{
    if (!query.hasQueryItem(name)) {
        *result = defaultValue;
        return true;
    }
    const QString raw = ApiQuery::value(query, name).trimmed();
    bool ok = false;
    const int value = raw.toInt(&ok);
    if (!ok || value < minimum || value > maximum) {
        *error = QStringLiteral("Entier entre %1 et %2 attendu").arg(minimum).arg(maximum);
        return false;
    }
    *result = value;
    return true;
}

} // namespace

TokenController::TokenController(TokenStore *store, PairingService *pairing)
    : m_store(store)
    , m_pairing(pairing)
{
}

void TokenController::registerRoutes(HttpRouter &router)
{
    router.route(QStringLiteral("/api/v1/pairing-codes"), QHttpServerRequest::Method::Post,
                 QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return createCode(context); });
    router.route(QStringLiteral("/api/v1/pair"), QHttpServerRequest::Method::Post,
                 QStringLiteral("none"),
                 [this](const ApiRequestContext &context) { return pair(context); });
    router.route(QStringLiteral("/api/v1/tokens"), QHttpServerRequest::Method::Get,
                 QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return listTokens(context); });
    router.route(QStringLiteral("/api/v1/tokens/{tokenId}"), QHttpServerRequest::Method::Patch,
                 QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return updateToken(context); });
    router.route(QStringLiteral("/api/v1/tokens/{tokenId}"), QHttpServerRequest::Method::Delete,
                 QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return revokeToken(context); });
}

void TokenController::setAuditLog(AuditLog *auditLog)
{
    m_auditLog = auditLog;
}

AuditLog *TokenController::auditLog() const
{
    return m_auditLog;
}

void TokenController::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

void TokenController::setTokenChangedCallback(std::function<void(const QString &)> callback)
{
    m_tokenChangedCallback = std::move(callback);
}

TokenStore *TokenController::store() const
{
    return m_store;
}

PairingService *TokenController::pairing() const
{
    return m_pairing;
}

QDateTime TokenController::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

void TokenController::recordAudit(const ApiRequestContext &context,
                                  const QString &action,
                                  const QString &target,
                                  const QString &result,
                                  const QString &errorCode,
                                  const QString &subjectTokenId,
                                  const QString &subjectDeviceName,
                                  const QString &subjectRole) const
{
    if (!m_auditLog)
        return;

    AuditLog::Entry entry;
    entry.ts = now();
    entry.action = action;
    entry.target = target;
    entry.result = result;
    entry.requestId = context.requestId;
    entry.errorCode = errorCode;
    if (!subjectTokenId.isEmpty()) {
        entry.tokenId = subjectTokenId;
        entry.deviceName = subjectDeviceName;
        entry.role = subjectRole;
    } else if (context.identity.isValid()) {
        entry.tokenId = context.identity.tokenId;
        entry.deviceName = context.identity.deviceName;
        entry.role = context.identity.role;
    } else {
        entry.tokenId = QStringLiteral("anonyme");
        entry.deviceName = QStringLiteral("Non authentifié");
        entry.role = QStringLiteral("lecture");
    }

    QString error;
    if (!m_auditLog->record(entry, &error))
        qCWarning(lcApiTokenRoutes) << "Écriture du journal d'audit impossible";
}

QHttpServerResponse TokenController::createCode(const ApiRequestContext &context)
{
    const QString action = QStringLiteral("pairing.code.create");
    const QString target = QStringLiteral("pairing:code");

    QJsonObject body;
    QString parseError;
    if (!parseJsonObject(context.body, &body, &parseError)) {
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("validation_failed"));
        return validationError(context, QStringLiteral("body"), parseError);
    }

    QJsonObject details;
    const QJsonValue roleValue = body.value(QStringLiteral("role"));
    if (!roleValue.isString() || !TokenStore::isValidRole(roleValue.toString()))
        details.insert(QStringLiteral("role"),
                       QStringLiteral("Rôle invalide (lecture, pilotage ou administration)"));

    QString hint;
    if (body.contains(QStringLiteral("deviceNameHint"))) {
        const QJsonValue hintValue = body.value(QStringLiteral("deviceNameHint"));
        if (!hintValue.isString()) {
            details.insert(QStringLiteral("deviceNameHint"), QStringLiteral("Chaîne attendue"));
        } else if (hintValue.toString().trimmed().size() > TokenStore::kMaxDeviceNameLength) {
            details.insert(QStringLiteral("deviceNameHint"),
                           QStringLiteral("Nom d'appareil trop long (80 caractères au plus)"));
        } else {
            hint = hintValue.toString();
        }
    }
    for (auto it = body.begin(); it != body.end(); ++it) {
        const QString key = it.key();
        if (key != QLatin1String("role") && key != QLatin1String("deviceNameHint"))
            details.insert(key, QStringLiteral("Champ inconnu"));
    }
    if (!details.isEmpty()) {
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("validation_failed"));
        return validationErrors(context, details);
    }

    if (!m_pairing) {
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("internal_error"));
        return ApiErrors::response(500, QStringLiteral("internal_error"),
                                   QStringLiteral("Service d'appairage indisponible"),
                                   context.requestId);
    }

    const PairingService::CodeResult result =
        m_pairing->createCode(roleValue.toString(), hint, now());
    if (!result.ok) {
        if (result.httpStatus == 422) {
            recordAudit(context, action, target, QStringLiteral("failed"),
                        QStringLiteral("validation_failed"));
            return validationError(context, QStringLiteral("role"), result.message);
        }
        const QString errorCode =
            result.errorCode.isEmpty() ? QStringLiteral("internal_error") : result.errorCode;
        recordAudit(context, action, target, QStringLiteral("failed"), errorCode);
        return ApiErrors::response(result.httpStatus > 0 ? result.httpStatus : 500, errorCode,
                                   result.message, context.requestId);
    }
    recordAudit(context, action, target, QStringLiteral("ok"));
    return QHttpServerResponse(result.pairingCode.toJson(),
                               QHttpServerResponse::StatusCode::Created);
}

QHttpServerResponse TokenController::pair(const ApiRequestContext &context)
{
    const QString action = QStringLiteral("device.pair");
    const QString target = QStringLiteral("pairing:code");

    QJsonObject body;
    QString parseError;
    if (!parseJsonObject(context.body, &body, &parseError)) {
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("validation_failed"));
        return validationError(context, QStringLiteral("body"), parseError);
    }

    QJsonObject details;
    QString code;
    QString deviceName;
    QString deviceType;
    QString deviceId;

    static const QRegularExpression codePattern(QStringLiteral("^[0-9]{6}$"));
    const QJsonValue codeValue = body.value(QStringLiteral("code"));
    if (!codeValue.isString()) {
        details.insert(QStringLiteral("code"),
                       QStringLiteral("Code d'appairage requis (6 chiffres)"));
    } else {
        code = codeValue.toString().trimmed();
        if (!codePattern.match(code).hasMatch())
            details.insert(QStringLiteral("code"),
                           QStringLiteral("Code d'appairage invalide (6 chiffres attendus)"));
    }

    const QJsonValue nameValue = body.value(QStringLiteral("deviceName"));
    if (!nameValue.isString()) {
        details.insert(QStringLiteral("deviceName"), QStringLiteral("Nom d'appareil requis"));
    } else {
        deviceName = nameValue.toString().trimmed();
        if (deviceName.isEmpty() || deviceName.size() > TokenStore::kMaxDeviceNameLength) {
            details.insert(QStringLiteral("deviceName"),
                           QStringLiteral("Nom d'appareil invalide (1 à 80 caractères)"));
        }
    }

    const QJsonValue typeValue = body.value(QStringLiteral("deviceType"));
    if (!typeValue.isString()
        || !TokenStore::isValidDeviceType(typeValue.toString().trimmed())) {
        details.insert(QStringLiteral("deviceType"),
                       QStringLiteral("Type d'appareil invalide (mobile, desktop ou panel)"));
    } else {
        deviceType = typeValue.toString().trimmed();
    }

    if (body.contains(QStringLiteral("deviceId"))) {
        const QJsonValue idValue = body.value(QStringLiteral("deviceId"));
        if (!idValue.isString()) {
            details.insert(QStringLiteral("deviceId"), QStringLiteral("Chaîne attendue"));
        } else if (idValue.toString().trimmed().size() > TokenStore::kMaxDeviceNameLength) {
            details.insert(QStringLiteral("deviceId"),
                           QStringLiteral("Identifiant d'appareil trop long"));
        } else {
            deviceId = idValue.toString();
        }
    }
    for (auto it = body.begin(); it != body.end(); ++it) {
        const QString key = it.key();
        if (key != QLatin1String("code") && key != QLatin1String("deviceName")
            && key != QLatin1String("deviceType") && key != QLatin1String("deviceId")) {
            details.insert(key, QStringLiteral("Champ inconnu"));
        }
    }
    if (!details.isEmpty()) {
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("validation_failed"));
        return validationErrors(context, details);
    }

    if (!m_pairing) {
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("internal_error"));
        return ApiErrors::response(500, QStringLiteral("internal_error"),
                                   QStringLiteral("Service d'appairage indisponible"),
                                   context.requestId);
    }

    QString clientKey = QStringLiteral("local");
    if (context.request) {
        const QString address = context.request->remoteAddress().toString();
        if (!address.isEmpty())
            clientKey = address;
    }

    const PairingService::PairResult result =
        m_pairing->pair(code, deviceName, deviceType, deviceId, clientKey, now());
    if (!result.ok) {
        if (result.httpStatus == 422) {
            recordAudit(context, action, target, QStringLiteral("failed"),
                        QStringLiteral("validation_failed"));
            return validationError(context, QStringLiteral("body"), result.message);
        }
        const QString errorCode =
            result.httpStatus == 401
                ? QStringLiteral("pairing_failed")
                : (result.errorCode.isEmpty() ? QStringLiteral("internal_error")
                                              : result.errorCode);
        recordAudit(context, action, target, QStringLiteral("failed"), errorCode);
        return ApiErrors::response(result.httpStatus > 0 ? result.httpStatus : 500, errorCode,
                                   result.message, context.requestId, QJsonObject(),
                                   result.httpStatus == 429 ? result.retryAfterSeconds : -1);
    }

    recordAudit(context, action, QStringLiteral("token:") + result.token.tokenId,
                QStringLiteral("ok"), QString(), result.token.tokenId, result.token.deviceName,
                result.token.role);

    QJsonObject response;
    response.insert(QStringLiteral("tokenId"), result.token.tokenId);
    response.insert(QStringLiteral("token"), result.plainToken);
    response.insert(QStringLiteral("deviceName"), result.token.deviceName);
    response.insert(QStringLiteral("deviceType"), result.token.deviceType);
    response.insert(QStringLiteral("role"), result.token.role);
    response.insert(QStringLiteral("createdAt"), isoTime(result.token.createdAt));
    if (result.token.expiresAt.isValid())
        response.insert(QStringLiteral("expiresAt"), isoTime(result.token.expiresAt));
    return QHttpServerResponse(response, QHttpServerResponse::StatusCode::Created);
}

QHttpServerResponse TokenController::listTokens(const ApiRequestContext &context)
{
    if (!m_store)
        return ApiErrors::response(500, QStringLiteral("internal_error"),
                                   QStringLiteral("Stockage des jetons indisponible"),
                                   context.requestId);

    int page = 1;
    int limit = TokenStore::kDefaultListLimit;
    QJsonObject details;
    const QUrlQuery query = context.request ? context.request->query() : QUrlQuery();
    QString error;
    if (!parseBoundedInt(query, QStringLiteral("page"), 1, 1, 1000000, &page, &error))
        details.insert(QStringLiteral("page"), error);
    if (!parseBoundedInt(query, QStringLiteral("limit"), TokenStore::kDefaultListLimit, 1,
                         TokenStore::kMaxListLimit, &limit, &error)) {
        details.insert(QStringLiteral("limit"), error);
    }
    if (!details.isEmpty())
        return validationErrors(context, details);

    return QHttpServerResponse(TokenStore::listToJson(m_store->listTokens(page, limit)));
}

QHttpServerResponse TokenController::updateToken(const ApiRequestContext &context)
{
    const QString tokenId = context.pathParams.value(QStringLiteral("tokenId")).trimmed();
    const QString action = QStringLiteral("token.update");
    const QString target = QStringLiteral("token:") + tokenId;

    if (!m_store) {
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("internal_error"));
        return ApiErrors::response(500, QStringLiteral("internal_error"),
                                   QStringLiteral("Stockage des jetons indisponible"),
                                   context.requestId);
    }

    if (tokenId.isEmpty()) {
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("not_found"));
        return ApiErrors::response(404, QStringLiteral("not_found"), kTokenNotFound,
                                   context.requestId);
    }

    QJsonObject body;
    QString parseError;
    if (!parseJsonObject(context.body, &body, &parseError)) {
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("validation_failed"));
        return validationError(context, QStringLiteral("body"), parseError);
    }

    QJsonObject details;
    if (body.isEmpty())
        details.insert(QStringLiteral("body"),
                       QStringLiteral("Au moins un champ à modifier est requis"));

    TokenStore::TokenPatch patch;
    for (auto it = body.begin(); it != body.end(); ++it) {
        const QString key = it.key();
        const QJsonValue value = it.value();
        if (key == QLatin1String("deviceName")) {
            if (!value.isString()) {
                details.insert(key, QStringLiteral("Chaîne attendue"));
                continue;
            }
            const QString name = value.toString().trimmed();
            if (name.isEmpty() || name.size() > TokenStore::kMaxDeviceNameLength) {
                details.insert(key, QStringLiteral("Nom d'appareil invalide (1 à 80 caractères)"));
                continue;
            }
            patch.hasDeviceName = true;
            patch.deviceName = name;
        } else if (key == QLatin1String("role")) {
            if (!value.isString() || !TokenStore::isValidRole(value.toString())) {
                details.insert(key,
                               QStringLiteral("Rôle invalide (lecture, pilotage ou administration)"));
                continue;
            }
            patch.hasRole = true;
            patch.role = value.toString();
        } else if (key == QLatin1String("expiresAt")) {
            if (value.isNull()) {
                patch.hasExpiresAt = true;
                patch.expiresAt = QDateTime();
            } else if (value.isString()) {
                QDateTime parsedDate;
                if (!parseIsoDate(value.toString(), &parsedDate)) {
                    details.insert(key, QStringLiteral("Date ISO 8601 attendue ou null"));
                    continue;
                }
                patch.hasExpiresAt = true;
                patch.expiresAt = parsedDate;
            } else {
                details.insert(key, QStringLiteral("Date ISO 8601 attendue ou null"));
            }
        } else if (key == QLatin1String("enabled")) {
            if (!value.isBool()) {
                details.insert(key, QStringLiteral("Booléen attendu"));
                continue;
            }
            patch.hasEnabled = true;
            patch.enabled = value.toBool();
        } else {
            details.insert(key, QStringLiteral("Champ inconnu"));
        }
    }
    if (!details.isEmpty()) {
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("validation_failed"));
        return validationErrors(context, details);
    }

    const TokenStore::UpdateResult result = m_store->updateToken(tokenId, patch, now());
    if (!result.ok) {
        if (result.notFound) {
            recordAudit(context, action, target, QStringLiteral("failed"),
                        QStringLiteral("not_found"));
            return ApiErrors::response(404, QStringLiteral("not_found"), kTokenNotFound,
                                       context.requestId);
        }
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("validation_failed"));
        QJsonObject updateDetails;
        updateDetails.insert(QStringLiteral("body"), result.error);
        return validationErrors(context, updateDetails);
    }
    recordAudit(context, action, target, QStringLiteral("ok"));
    const bool invalidatesSessions = patch.hasRole
        || (patch.hasEnabled && !patch.enabled)
        || result.token.isExpired(now());
    if (invalidatesSessions && m_tokenChangedCallback)
        m_tokenChangedCallback(tokenId);
    return QHttpServerResponse(result.token.toJson());
}

QHttpServerResponse TokenController::revokeToken(const ApiRequestContext &context)
{
    const QString tokenId = context.pathParams.value(QStringLiteral("tokenId")).trimmed();
    const QString action = QStringLiteral("token.revoke");
    const QString target = QStringLiteral("token:") + tokenId;

    if (!m_store) {
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("internal_error"));
        return ApiErrors::response(500, QStringLiteral("internal_error"),
                                   QStringLiteral("Stockage des jetons indisponible"),
                                   context.requestId);
    }

    if (tokenId.isEmpty()) {
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("not_found"));
        return ApiErrors::response(404, QStringLiteral("not_found"), kTokenNotFound,
                                   context.requestId);
    }

    QString error;
    if (!m_store->revokeToken(tokenId, &error)) {
        if (error.contains(QStringLiteral("inconnu"))) {
            recordAudit(context, action, target, QStringLiteral("failed"),
                        QStringLiteral("not_found"));
            return ApiErrors::response(404, QStringLiteral("not_found"), kTokenNotFound,
                                       context.requestId);
        }
        recordAudit(context, action, target, QStringLiteral("failed"),
                    QStringLiteral("internal_error"));
        return ApiErrors::response(500, QStringLiteral("internal_error"),
                                   QStringLiteral("Enregistrement du jeton impossible"),
                                   context.requestId);
    }
    recordAudit(context, action, target, QStringLiteral("ok"));
    if (m_tokenChangedCallback)
        m_tokenChangedCallback(tokenId);
    return QHttpServerResponse(QHttpServerResponse::StatusCode::NoContent);
}
