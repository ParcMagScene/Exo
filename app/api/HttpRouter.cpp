#include "HttpRouter.h"

#include "ApiErrors.h"

#include <QHttpHeaders>
#include <QHttpServer>
#include <QHttpServerResponder>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QUrl>

Q_LOGGING_CATEGORY(lcApiRouter, "exo.api.router")

namespace {

constexpr int kPilotageWindowMs = 60000;

struct ParsedPath {
    QString qtPath;
    QStringList paramNames;
};

bool parsePath(const QString &path, ParsedPath *parsed)
{
    if (path.trimmed().isEmpty() || !path.startsWith(QLatin1Char('/')))
        return false;

    QString qtPath = path;
    QStringList names;
    static const QRegularExpression openBrace(QStringLiteral("\\{([A-Za-z0-9_]+)\\}"));
    QRegularExpressionMatchIterator matches = openBrace.globalMatch(qtPath);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        names.append(match.captured(1));
    }
    // Qt 6.9 utilise le motif "<arg>" pour chaque paramètre.
    qtPath.replace(openBrace, QStringLiteral("<arg>"));

    // Contrat v1 : jusqu'à deux paramètres par chemin.
    if (names.size() > 2)
        return false;
    if (qtPath.count(QLatin1Char('<')) != names.size()
        || qtPath.count(QLatin1Char('>')) != names.size()) {
        return false;
    }
    parsed->qtPath = qtPath;
    parsed->paramNames = names;
    return true;
}

} // namespace

QString ApiQuery::value(const QUrlQuery &query, const QString &name)
{
    QString encoded = query.queryItemValue(name, QUrl::FullyEncoded);
    encoded.replace(QLatin1Char('+'), QLatin1Char(' '));
    return QUrl::fromPercentEncoding(encoded.toUtf8());
}

HttpRouter::HttpRouter(TokenStore *tokenStore)
    : m_tokenStore(tokenStore)
    , m_auth(tokenStore)
{
    m_pilotageLimiter.setLimit(m_pilotageLimit, kPilotageWindowMs);
}

HttpRouter::~HttpRouter() = default;

void HttpRouter::setTokenStore(TokenStore *tokenStore)
{
    m_tokenStore = tokenStore;
    m_auth.setTokenStore(tokenStore);
}

const TokenStore *HttpRouter::tokenStore() const
{
    return m_tokenStore;
}

ApiAuth &HttpRouter::auth()
{
    return m_auth;
}

const ApiAuth &HttpRouter::auth() const
{
    return m_auth;
}

void HttpRouter::setBodyLimit(qint64 maxBytes)
{
    if (maxBytes > 0)
        m_bodyLimit = maxBytes;
}

qint64 HttpRouter::bodyLimit() const
{
    return m_bodyLimit;
}

void HttpRouter::setPilotageLimit(int maxActionsPerMinute)
{
    if (maxActionsPerMinute < 1)
        return;
    m_pilotageLimit = maxActionsPerMinute;
    m_pilotageLimiter.setLimit(m_pilotageLimit, kPilotageWindowMs);
}

int HttpRouter::pilotageLimit() const
{
    return m_pilotageLimit;
}

void HttpRouter::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
    m_auth.setClock(m_clock);
}

RateLimiter &HttpRouter::pilotageLimiter()
{
    return m_pilotageLimiter;
}

const RateLimiter &HttpRouter::pilotageLimiter() const
{
    return m_pilotageLimiter;
}

QDateTime HttpRouter::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

bool HttpRouter::route(const QString &path,
                       QHttpServerRequest::Method method,
                       const QString &requiredRole,
                       Handler handler,
                       const Options &options)
{
    ParsedPath parsed;
    if (!parsePath(path, &parsed)) {
        qCWarning(lcApiRouter) << "Motif de route invalide :" << path;
        return false;
    }
    if (!handler) {
        qCWarning(lcApiRouter) << "Gestionnaire manquant pour :" << path;
        return false;
    }

    RouteDefinition definition;
    definition.path = path;
    definition.method = method;
    definition.requiredRole = requiredRole;
    definition.handler = std::move(handler);
    definition.options = options;

    if (m_server)
        registerRoute(definition);
    else
        m_pendingRoutes.append(definition);
    return true;
}

void HttpRouter::attach(QHttpServer &server)
{
    m_server = &server;
    for (const RouteDefinition &definition : m_pendingRoutes)
        registerRoute(definition);
    m_pendingRoutes.clear();

    server.setMissingHandler(
        &server, [this](const QHttpServerRequest &request, QHttpServerResponder &responder) {
            const QString requestId = ApiErrors::requestIdFor(request);
            responder.sendResponse(ApiErrors::notFound(requestId));
        });
}

bool HttpRouter::isAttached() const
{
    return m_server != nullptr;
}

void HttpRouter::registerRoute(const RouteDefinition &definition)
{
    if (!m_server)
        return;

    ParsedPath parsed;
    if (!parsePath(definition.path, &parsed))
        return;

    if (parsed.paramNames.isEmpty()) {
        m_server->route(parsed.qtPath, definition.method,
                        [this, definition](const QHttpServerRequest &request) {
                            return dispatch(request, QHash<QString, QString>(), definition);
                        });
        return;
    }

    if (parsed.paramNames.size() == 2) {
        const QString firstName = parsed.paramNames.at(0);
        const QString secondName = parsed.paramNames.at(1);
        m_server->route(parsed.qtPath, definition.method,
                        [this, definition, firstName, secondName](
                            const QString &firstValue, const QString &secondValue,
                            const QHttpServerRequest &request) {
                            QHash<QString, QString> params;
                            params.insert(firstName, firstValue);
                            params.insert(secondName, secondValue);
                            return dispatch(request, params, definition);
                        });
        return;
    }

    const QString paramName = parsed.paramNames.first();
    m_server->route(parsed.qtPath, definition.method,
                    [this, definition, paramName](const QString &value,
                                                  const QHttpServerRequest &request) {
                        QHash<QString, QString> params;
                        params.insert(paramName, value);
                        return dispatch(request, params, definition);
                    });
}

QHttpServerResponse HttpRouter::dispatch(const QHttpServerRequest &request,
                                         const QHash<QString, QString> &pathParams,
                                         const RouteDefinition &definition)
{
    const QDateTime nowUtc = now();

    ApiRequestContext context;
    context.requestId = ApiErrors::requestIdFor(request);
    context.request = &request;
    context.pathParams = pathParams;
    context.confirmed = ApiAuth::isConfirmed(request);
    context.body = request.body();

    // 1. Limite de taille du corps (1 Mo par défaut).
    if (context.body.size() > m_bodyLimit)
        return ApiErrors::payloadTooLarge(context.requestId);

    // 2. Jeton et rôle exigé.
    if (!ApiAuth::isPublicRole(definition.requiredRole)) {
        const ApiAuth::Result result = m_auth.authorize(request, definition.requiredRole);
        if (result.outcome == ApiAuth::Outcome::Unauthorized)
            return ApiErrors::unauthorized(context.requestId);
        if (result.outcome == ApiAuth::Outcome::Forbidden)
            return ApiErrors::forbidden(context.requestId);
        context.identity = result.identity;
    }

    // 3. Idempotency-Key : présente et invalide -> 422 validation_failed.
    if (ApiAuth::hasIdempotencyKey(request)) {
        const QString key = ApiAuth::idempotencyKey(request);
        if (!ApiAuth::isValidIdempotencyKey(key)) {
            QJsonObject details;
            details.insert(QStringLiteral("Idempotency-Key"),
                           QStringLiteral("Clé invalide : 8 à 128 caractères visibles"));
            return ApiErrors::validationFailed(context.requestId, details);
        }
        context.idempotencyKey = key;
    }

    // 4. Confirmation par en-tête X-Confirm: true seulement.
    if (definition.options.requiresConfirmation && !context.confirmed)
        return ApiErrors::confirmationRequired(context.requestId);

    // 5. Limite de débit des actions de pilotage, par appareil (jeton).
    if (definition.options.pilotageRateLimit) {
        const QString key = context.identity.tokenId.isEmpty()
            ? QStringLiteral("anonyme")
            : context.identity.tokenId;
        const RateLimiter::Decision decision = m_pilotageLimiter.consume(key, nowUtc);
        if (!decision.allowed) {
            const QString message = QStringLiteral("Limite de %1 actions par minute atteinte")
                                        .arg(m_pilotageLimit);
            return ApiErrors::rateLimited(context.requestId, decision.retryAfterSeconds, message);
        }
    }

    // 6. Gestionnaire de l'opération.
    if (!definition.handler)
        return ApiErrors::response(500, QStringLiteral("internal_error"),
                                   QStringLiteral("Erreur interne"), context.requestId);

    QHttpServerResponse response = definition.handler(context);
    QHttpHeaders headers = response.headers();
    headers.replaceOrAppend(QByteArrayLiteral("X-Request-Id"), context.requestId.toLatin1());
    response.setHeaders(std::move(headers));
    return response;
}
