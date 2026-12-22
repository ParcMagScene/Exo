#pragma once

#include <QHttpServerResponse>
#include <QJsonObject>
#include <QString>

class QHttpServerRequest;

// Format d'erreur unique de l'API v1 (T-08) :
//   {"error": {"code": "...", "message": "...", "details": {...}}, "requestId": "..."}
// Le champ details est optionnel. L'en-tête Retry-After est ajouté pour 429.
// Aucun secret ne doit être placé dans un message ou dans details.
namespace ApiErrors {

constexpr int kMaxRequestIdLength = 64;

// Identifiant de requête : en-tête X-Request-Id valide s'il existe,
// sinon identifiant généré "req_" + 16 caractères hexadécimaux.
QString requestIdFor(const QHttpServerRequest &request);

// Vrai si l'identifiant est de 1 à 64 caractères [A-Za-z0-9_.-].
bool isValidRequestId(const QString &requestId);

// Réponse JSON d'erreur au format ErrorResponse du contrat.
// retryAfterSeconds < 0 : pas d'en-tête Retry-After.
QHttpServerResponse response(int httpStatus,
                             const QString &code,
                             const QString &message,
                             const QString &requestId,
                             const QJsonObject &details = QJsonObject(),
                             int retryAfterSeconds = -1);

QHttpServerResponse response(QHttpServerResponse::StatusCode status,
                             const QString &code,
                             const QString &message,
                             const QString &requestId,
                             const QJsonObject &details = QJsonObject(),
                             int retryAfterSeconds = -1);

QHttpServerResponse unauthorized(const QString &requestId);
QHttpServerResponse forbidden(const QString &requestId);
QHttpServerResponse notFound(const QString &requestId);
QHttpServerResponse payloadTooLarge(const QString &requestId);
QHttpServerResponse validationFailed(const QString &requestId,
                                     const QJsonObject &details = QJsonObject());
QHttpServerResponse confirmationRequired(const QString &requestId);
QHttpServerResponse rateLimited(const QString &requestId,
                                int retryAfterSeconds,
                                const QString &message);

} // namespace ApiErrors
