#pragma once

#include "ApiAuth.h"
#include "RateLimiter.h"

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QHttpServerRequest>
#include <QHttpServerResponse>
#include <QString>
#include <QUrlQuery>
#include <QVector>

#include <functional>

// Lecture décodée d'un paramètre de requête : %XX décodé et '+' converti en espace.
namespace ApiQuery {
QString value(const QUrlQuery &query, const QString &name);
}

class QHttpServer;
class TokenStore;

// Contexte d'une requête HTTP après le contrôle commun (T-08).
struct ApiRequestContext {
    QString requestId;
    ApiAuth::Identity identity;
    QHash<QString, QString> pathParams;
    QByteArray body;
    QString idempotencyKey;
    bool confirmed = false;
    const QHttpServerRequest *request = nullptr;

    bool hasIdempotencyKey() const { return !idempotencyKey.isEmpty(); }
};

// Routeur HTTP commun de l'API v1 (T-08).
// Chaque route déclare son rôle exigé et ses options. Le routeur applique,
// dans l'ordre : X-Request-Id, limite de taille du corps (1 Mo), jeton et
// rôle, Idempotency-Key, X-Confirm, limite de débit de pilotage, puis le
// gestionnaire. Toutes les erreurs utilisent le format unique ApiErrors.
class HttpRouter
{
public:
    struct Options {
        // Limite de 60 actions de pilotage par minute et par appareil.
        bool pilotageRateLimit = false;
        // En-tête X-Confirm: true obligatoire (422 confirmation_required).
        bool requiresConfirmation = false;
    };

    using Handler = std::function<QHttpServerResponse(const ApiRequestContext &)>;

    explicit HttpRouter(TokenStore *tokenStore = nullptr);
    ~HttpRouter();

    void setTokenStore(TokenStore *tokenStore);
    const TokenStore *tokenStore() const;

    ApiAuth &auth();
    const ApiAuth &auth() const;

    void setBodyLimit(qint64 maxBytes);
    qint64 bodyLimit() const;

    void setPilotageLimit(int maxActionsPerMinute);
    int pilotageLimit() const;

    void setClock(std::function<QDateTime()> clock);
    RateLimiter &pilotageLimiter();
    const RateLimiter &pilotageLimiter() const;

    // Enregistre une route. Le chemin accepte {nom} ou <nom> pour un
    // paramètre (un ou deux paramètres par chemin). Retourne false si le
    // motif est invalide (plus de deux paramètres ou motif vide).
    bool route(const QString &path,
               QHttpServerRequest::Method method,
               const QString &requiredRole,
               Handler handler,
               const Options &options = Options());

    // Associe le routeur au serveur HTTP : enregistre les routes en attente
    // et le gestionnaire des routes inconnues (404 au format JSON).
    void attach(QHttpServer &server);
    bool isAttached() const;

private:
    struct RouteDefinition {
        QString path;
        QHttpServerRequest::Method method;
        QString requiredRole;
        Handler handler;
        Options options;
    };

    void registerRoute(const RouteDefinition &definition);
    QHttpServerResponse dispatch(const QHttpServerRequest &request,
                                 const QHash<QString, QString> &pathParams,
                                 const RouteDefinition &definition);
    QDateTime now() const;

    TokenStore *m_tokenStore = nullptr;
    ApiAuth m_auth;
    RateLimiter m_pilotageLimiter;
    int m_pilotageLimit = 60;
    qint64 m_bodyLimit = 1048576;
    std::function<QDateTime()> m_clock;
    QHttpServer *m_server = nullptr;
    QVector<RouteDefinition> m_pendingRoutes;
};
