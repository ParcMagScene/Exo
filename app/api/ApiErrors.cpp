#include "ApiErrors.h"

#include <QByteArray>
#include <QHttpHeaders>
#include <QHttpServerRequest>
#include <QUuid>

namespace {

const QString kUnauthorizedMessage = QStringLiteral("Jeton absent, inconnu, expiré ou révoqué");
const QString kForbiddenMessage = QStringLiteral("Rôle insuffisant pour cette action");
const QString kNotFoundMessage = QStringLiteral("Ressource inconnue");
const QString kPayloadTooLargeMessage = QStringLiteral("Corps HTTP de plus de 1 Mo");
const QString kValidationMessage = QStringLiteral("Requête invalide");
const QString kConfirmationMessage =
    QStringLiteral("En-tête X-Confirm: true obligatoire pour cette action");

QHttpServerResponse makeResponse(QHttpServerResponse::StatusCode status,
                                 const QString &code,
                                 const QString &message,
                                 const QString &requestId,
                                 const QJsonObject &details,
                                 int retryAfterSeconds)
{
    QJsonObject error;
    error.insert(QStringLiteral("code"), code);
    error.insert(QStringLiteral("message"), message);
    if (!details.isEmpty())
        error.insert(QStringLiteral("details"), details);

    QJsonObject body;
    body.insert(QStringLiteral("error"), error);
    body.insert(QStringLiteral("requestId"), requestId);

    QHttpServerResponse response(body, status);
    QHttpHeaders headers = response.headers();
    headers.replaceOrAppend(QByteArrayLiteral("X-Request-Id"), requestId.toLatin1());
    if (retryAfterSeconds >= 0) {
        headers.replaceOrAppend(QByteArrayLiteral("Retry-After"),
                                QByteArray::number(retryAfterSeconds));
    }
    response.setHeaders(std::move(headers));
    return response;
}

} // namespace

namespace ApiErrors {

bool isValidRequestId(const QString &requestId)
{
    if (requestId.isEmpty() || requestId.size() > kMaxRequestIdLength)
        return false;
    for (const QChar character : requestId) {
        const ushort code = character.unicode();
        const bool allowed = (code >= 'a' && code <= 'z') || (code >= 'A' && code <= 'Z')
            || (code >= '0' && code <= '9') || code == '_' || code == '-' || code == '.';
        if (!allowed)
            return false;
    }
    return true;
}

QString requestIdFor(const QHttpServerRequest &request)
{
    const QByteArray raw = request.value("X-Request-Id").trimmed();
    if (!raw.isEmpty()) {
        const QString candidate = QString::fromLatin1(raw);
        if (isValidRequestId(candidate))
            return candidate;
    }
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces).left(16);
    return QStringLiteral("req_") + id;
}

QHttpServerResponse response(int httpStatus,
                             const QString &code,
                             const QString &message,
                             const QString &requestId,
                             const QJsonObject &details,
                             int retryAfterSeconds)
{
    return makeResponse(static_cast<QHttpServerResponse::StatusCode>(httpStatus), code, message,
                        requestId, details, retryAfterSeconds);
}

QHttpServerResponse response(QHttpServerResponse::StatusCode status,
                             const QString &code,
                             const QString &message,
                             const QString &requestId,
                             const QJsonObject &details,
                             int retryAfterSeconds)
{
    return makeResponse(status, code, message, requestId, details, retryAfterSeconds);
}

QHttpServerResponse unauthorized(const QString &requestId)
{
    return response(QHttpServerResponse::StatusCode::Unauthorized, QStringLiteral("unauthorized"),
                    kUnauthorizedMessage, requestId);
}

QHttpServerResponse forbidden(const QString &requestId)
{
    return response(QHttpServerResponse::StatusCode::Forbidden, QStringLiteral("forbidden"),
                    kForbiddenMessage, requestId);
}

QHttpServerResponse notFound(const QString &requestId)
{
    return response(QHttpServerResponse::StatusCode::NotFound, QStringLiteral("not_found"),
                    kNotFoundMessage, requestId);
}

QHttpServerResponse payloadTooLarge(const QString &requestId)
{
    return response(QHttpServerResponse::StatusCode::PayloadTooLarge,
                    QStringLiteral("payload_too_large"), kPayloadTooLargeMessage, requestId);
}

QHttpServerResponse validationFailed(const QString &requestId, const QJsonObject &details)
{
    return response(QHttpServerResponse::StatusCode::UnprocessableEntity,
                    QStringLiteral("validation_failed"), kValidationMessage, requestId, details);
}

QHttpServerResponse confirmationRequired(const QString &requestId)
{
    return response(QHttpServerResponse::StatusCode::UnprocessableEntity,
                    QStringLiteral("confirmation_required"), kConfirmationMessage, requestId);
}

QHttpServerResponse rateLimited(const QString &requestId,
                                int retryAfterSeconds,
                                const QString &message)
{
    return response(QHttpServerResponse::StatusCode::TooManyRequests,
                    QStringLiteral("rate_limited"), message, requestId, QJsonObject(),
                    retryAfterSeconds);
}

} // namespace ApiErrors
