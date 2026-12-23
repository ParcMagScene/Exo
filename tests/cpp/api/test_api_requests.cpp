#include "ApiAuth.h"
#include "ApiErrors.h"
#include "ApiModule.h"
#include "HttpRouter.h"
#include "JsonFileStore.h"
#include "ServiceDescriptor.h"
#include "ServiceRegistry.h"
#include "ServiceState.h"
#include "TokenStore.h"

#include <QEventLoop>
#include <QHostAddress>
#include <QHttpServerRequest>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

#include <memory>

// ═══════════════════════════════════════════════════════
//  test_api_requests — T-08 : contrôle commun des requêtes
//  Cas SC-02, SC-03 et RL-04 du cahier de tests API v1,
//  plus jeton, rôle, X-Request-Id, Idempotency-Key, X-Confirm,
//  format d'erreur unique, limite de taille et de débit.
// ═══════════════════════════════════════════════════════

namespace {

struct HttpResult {
    int status = 0;
    QByteArray contentType;
    QByteArray requestIdHeader;
    int retryAfter = -1;
    QByteArray raw;
    QJsonObject json;
};

using Headers = QList<QPair<QByteArray, QByteArray>>;

Headers bearerHeaders(const QString &token)
{
    return { { QByteArrayLiteral("Authorization"),
               QByteArrayLiteral("Bearer ") + token.toLatin1() } };
}

HttpResult httpRequest(quint16 port,
                       const QByteArray &method,
                       const QString &path,
                       const QByteArray &body = QByteArray(),
                       const Headers &headers = Headers())
{
    HttpResult result;
    QNetworkAccessManager manager;
    manager.setProxy(QNetworkProxy::NoProxy);

    QNetworkRequest request(QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(port).arg(path)));
    request.setTransferTimeout(10000);
    for (const auto &header : headers)
        request.setRawHeader(header.first, header.second);

    QNetworkReply *reply = nullptr;
    if (method == QByteArrayLiteral("GET"))
        reply = manager.get(request);
    else
        reply = manager.sendCustomRequest(request, method, body);

    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(10000);
    loop.exec();

    if (reply->isFinished()) {
        result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        result.contentType = reply->rawHeader("Content-Type");
        result.requestIdHeader = reply->rawHeader("X-Request-Id");
        const QByteArray retryAfter = reply->rawHeader("Retry-After");
        if (!retryAfter.isEmpty())
            result.retryAfter = retryAfter.toInt();
        result.raw = reply->readAll();
        const QJsonDocument document = QJsonDocument::fromJson(result.raw);
        if (document.isObject())
            result.json = document.object();
    }
    timeout.stop();
    reply->deleteLater();
    return result;
}

QString errorCode(const QJsonObject &json)
{
    return json.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toString();
}

QString errorMessage(const QJsonObject &json)
{
    return json.value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString();
}

QJsonObject errorDetails(const QJsonObject &json)
{
    return json.value(QStringLiteral("error")).toObject().value(QStringLiteral("details")).toObject();
}

quint16 freePort()
{
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost, 0))
        return 0;
    const quint16 port = server.serverPort();
    server.close();
    return port;
}

struct RequestServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString lectureToken;
    QString pilotageToken;
    QString adminToken;
    std::shared_ptr<int> commandCalls = std::make_shared<int>(0);
    std::shared_ptr<int> sceneCalls = std::make_shared<int>(0);

    ~RequestServer()
    {
        module.stop();
    }

    bool start()
    {
        port = freePort();
        if (port == 0 || !temp.isValid())
            return false;

        const QString baseConfigPath =
            QDir(QStringLiteral(EXO_SOURCE_DIR)).filePath(QStringLiteral("config/api/api.json"));
        QJsonObject root;
        QString error;
        if (!JsonFileStore::readObject(baseConfigPath, &root, &error))
            return false;
        QJsonObject api = root.value(QStringLiteral("api")).toObject();
        api.insert(QStringLiteral("port"), static_cast<int>(port));
        root.insert(QStringLiteral("api"), api);
        QJsonObject storage = root.value(QStringLiteral("storage")).toObject();
        storage.insert(QStringLiteral("tokensFile"),
                       temp.filePath(QStringLiteral("tokens.json")));
        storage.insert(QStringLiteral("auditDir"), temp.filePath(QStringLiteral("audit")));
        root.insert(QStringLiteral("storage"), storage);
        const QString configPath = temp.filePath(QStringLiteral("api.json"));
        if (!JsonFileStore::writeObject(configPath, root, &error))
            return false;

        Exo::ServiceDescriptor descriptor;
        descriptor.name = QStringLiteral("assistant");
        registry.registerService(descriptor);
        registry.setState(QStringLiteral("assistant"), Exo::ServiceState::Ready);
        module.setServiceRegistry(&registry);
        if (!(module.start(configPath) && module.port() == port))
            return false;

        TokenStore *store = module.tokenStore();
        const TokenStore::IssueResult lecture = store->issueToken(
            QStringLiteral("Platine"), QStringLiteral("panel"), QStringLiteral("lecture"),
            QStringLiteral("panel-01"));
        const TokenStore::IssueResult pilotage = store->issueToken(
            QStringLiteral("Smartphone"), QStringLiteral("mobile"), QStringLiteral("pilotage"),
            QStringLiteral("mobile-01"));
        const TokenStore::IssueResult admin = store->issueToken(
            QStringLiteral("PC admin"), QStringLiteral("desktop"),
            QStringLiteral("administration"), QStringLiteral("desktop-01"));
        if (!lecture.ok || !pilotage.ok || !admin.ok)
            return false;
        lectureToken = lecture.plainToken;
        pilotageToken = pilotage.plainToken;
        adminToken = admin.plainToken;

        HttpRouter *router = module.router();
        const bool routesOk =
            router->route(
                QStringLiteral("/api/v1/test/commands"), QHttpServerRequest::Method::Post,
                QStringLiteral("pilotage"),
                [this](const ApiRequestContext &context) {
                    ++(*commandCalls);
                    QJsonObject body;
                    body.insert(QStringLiteral("accepted"), true);
                    body.insert(QStringLiteral("requestId"), context.requestId);
                    body.insert(QStringLiteral("idempotencyKey"), context.idempotencyKey);
                    body.insert(QStringLiteral("confirmed"), context.confirmed);
                    body.insert(QStringLiteral("role"), context.identity.role);
                    return QHttpServerResponse(body);
                },
                HttpRouter::Options{ true, false })
            && router->route(
                QStringLiteral("/api/v1/test/scenes/{sceneId}/run"),
                QHttpServerRequest::Method::Post, QStringLiteral("pilotage"),
                [this](const ApiRequestContext &context) {
                    ++(*sceneCalls);
                    QJsonObject body;
                    body.insert(QStringLiteral("sceneId"),
                                context.pathParams.value(QStringLiteral("sceneId")));
                    body.insert(QStringLiteral("confirmed"), context.confirmed);
                    return QHttpServerResponse(body);
                },
                HttpRouter::Options{ false, true })
            && router->route(
                QStringLiteral("/api/v1/items/{itemId}"), QHttpServerRequest::Method::Get,
                QStringLiteral("lecture"),
                [](const ApiRequestContext &context) {
                    QJsonObject body;
                    body.insert(QStringLiteral("itemId"),
                                context.pathParams.value(QStringLiteral("itemId")));
                    body.insert(QStringLiteral("role"), context.identity.role);
                    body.insert(QStringLiteral("tokenId"), context.identity.tokenId);
                    return QHttpServerResponse(body);
                });
        return routesOk;
    }
};

} // namespace

class TestApiRequests : public QObject
{
    Q_OBJECT

private slots:
    void testRequestIdAndErrorFormat();
    void testApiQueryDecoding();
    void testAuthenticationAndRoles();
    void testRL04LectureForbiddenOnAdminRoutes();
    void testSC02RevokedExpiredDisabledTokens();
    void testSC03BodyTooLarge();
    void testIdempotencyKeyValidation();
    void testXConfirmHeader();
    void testPilotageRateLimit();
};

// X-Request-Id, format d'erreur unique, 404 JSON.
void TestApiRequests::testApiQueryDecoding()
{
    const QUrlQuery query(QStringLiteral(
        "target=token%3Atok_a&lower=token%3atok_b&q=lampe+salon&plus=a%2Bb&space=a%20b&percent=100%25&bad=%ZZ"));
    QCOMPARE(ApiQuery::value(query, QStringLiteral("target")), QStringLiteral("token:tok_a"));
    QCOMPARE(ApiQuery::value(query, QStringLiteral("lower")), QStringLiteral("token:tok_b"));
    QCOMPARE(ApiQuery::value(query, QStringLiteral("q")), QStringLiteral("lampe salon"));
    QCOMPARE(ApiQuery::value(query, QStringLiteral("plus")), QStringLiteral("a+b"));
    QCOMPARE(ApiQuery::value(query, QStringLiteral("space")), QStringLiteral("a b"));
    QCOMPARE(ApiQuery::value(query, QStringLiteral("percent")), QStringLiteral("100%"));
    QCOMPARE(ApiQuery::value(query, QStringLiteral("bad")), QStringLiteral("%ZZ"));
    QCOMPARE(ApiQuery::value(query, QStringLiteral("absent")), QString());
}

void TestApiRequests::testRequestIdAndErrorFormat()
{
    RequestServer server;
    QVERIFY(server.start());

    // Sans jeton : 401 au format unique, identifiant généré et renvoyé.
    const HttpResult noAuth =
        httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/audit"));
    QCOMPARE(noAuth.status, 401);
    QVERIFY(noAuth.contentType.startsWith("application/json"));
    QCOMPARE(errorCode(noAuth.json), QStringLiteral("unauthorized"));
    QCOMPARE(errorMessage(noAuth.json),
             QStringLiteral("Jeton absent, inconnu, expiré ou révoqué"));
    QVERIFY(!errorDetails(noAuth.json).size());
    const QString generatedId = noAuth.json.value(QStringLiteral("requestId")).toString();
    QVERIFY(generatedId.startsWith(QStringLiteral("req_")));
    QVERIFY(ApiErrors::isValidRequestId(generatedId));
    QCOMPARE(QString::fromLatin1(noAuth.requestIdHeader), generatedId);

    // Identifiant client valide repris dans le corps et l'en-tête de réponse.
    Headers withId = { { QByteArrayLiteral("X-Request-Id"),
                         QByteArrayLiteral("req_client-123") } };
    const HttpResult echoed = httpRequest(server.port, QByteArrayLiteral("GET"),
                                          QStringLiteral("/api/v1/audit"), QByteArray(), withId);
    QCOMPARE(echoed.status, 401);
    QCOMPARE(echoed.json.value(QStringLiteral("requestId")).toString(),
             QStringLiteral("req_client-123"));
    QCOMPARE(QString::fromLatin1(echoed.requestIdHeader), QStringLiteral("req_client-123"));

    // Identifiant client invalide remplacé par un identifiant généré.
    Headers badId = { { QByteArrayLiteral("X-Request-Id"),
                        QByteArrayLiteral("valeur avec espaces") } };
    const HttpResult replaced = httpRequest(server.port, QByteArrayLiteral("GET"),
                                            QStringLiteral("/api/v1/audit"), QByteArray(), badId);
    const QString replacedId = replaced.json.value(QStringLiteral("requestId")).toString();
    QVERIFY(replacedId != QStringLiteral("valeur avec espaces"));
    QVERIFY(ApiErrors::isValidRequestId(replacedId));

    // Route inconnue : 404 not_found au format JSON unique.
    const HttpResult missing = httpRequest(server.port, QByteArrayLiteral("GET"),
                                           QStringLiteral("/api/v1/route-inconnue"));
    QCOMPARE(missing.status, 404);
    QVERIFY(missing.contentType.startsWith("application/json"));
    QCOMPARE(errorCode(missing.json), QStringLiteral("not_found"));
    QVERIFY(!errorMessage(missing.json).isEmpty());
    QVERIFY(!missing.json.value(QStringLiteral("requestId")).toString().isEmpty());

    // Aide de validation des identifiants.
    QVERIFY(ApiErrors::isValidRequestId(QStringLiteral("req_ABC-1.2")));
    QVERIFY(!ApiErrors::isValidRequestId(QString()));
    QVERIFY(!ApiErrors::isValidRequestId(QString(65, QLatin1Char('a'))));
    QVERIFY(!ApiErrors::isValidRequestId(QStringLiteral("req espaces")));
}

// Jeton porteur, hiérarchie des rôles et refus des en-têtes mal formés.
void TestApiRequests::testAuthenticationAndRoles()
{
    RequestServer server;
    QVERIFY(server.start());

    // Hiérarchie : lecture, pilotage et administration lisent /api/v1/info.
    for (const QString &token :
         { server.lectureToken, server.pilotageToken, server.adminToken }) {
        const HttpResult info = httpRequest(server.port, QByteArrayLiteral("GET"),
                                            QStringLiteral("/api/v1/info"), QByteArray(),
                                            bearerHeaders(token));
        QCOMPARE(info.status, 200);
        QCOMPARE(info.json.value(QStringLiteral("apiVersion")).toString(),
                 QStringLiteral("1.0.0"));
    }

    // En-têtes absents ou mal formés : 401 unauthorized.
    const Headers malformed[] = {
        Headers(),
        { { QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer") } },
        { { QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer ") } },
        { { QByteArrayLiteral("Authorization"), QByteArrayLiteral("Basic exo_test") } },
        { { QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer exo_inconnu") } },
        { { QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer deux jetons") } },
    };
    for (const Headers &headers : malformed) {
        const HttpResult result = httpRequest(server.port, QByteArrayLiteral("GET"),
                                              QStringLiteral("/api/v1/info"), QByteArray(),
                                              headers);
        QCOMPARE(result.status, 401);
        QCOMPARE(errorCode(result.json), QStringLiteral("unauthorized"));
        QVERIFY(!result.json.value(QStringLiteral("requestId")).toString().isEmpty());
    }

    // Paramètre de chemin et identité transmis au gestionnaire.
    const HttpResult item = httpRequest(
        server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/items/salon-lampe-01"),
        QByteArray(), bearerHeaders(server.lectureToken));
    QCOMPARE(item.status, 200);
    QCOMPARE(item.json.value(QStringLiteral("itemId")).toString(),
             QStringLiteral("salon-lampe-01"));
    QCOMPARE(item.json.value(QStringLiteral("role")).toString(), QStringLiteral("lecture"));
    QVERIFY(!item.requestIdHeader.isEmpty());

    // Action de pilotage : lecture refusée, pilotage et administration acceptées.
    const HttpResult lectureCommand =
        httpRequest(server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/test/commands"),
                    QByteArrayLiteral("{}"), bearerHeaders(server.lectureToken));
    QCOMPARE(lectureCommand.status, 403);
    QCOMPARE(errorCode(lectureCommand.json), QStringLiteral("forbidden"));
    const HttpResult pilotageCommand =
        httpRequest(server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/test/commands"),
                    QByteArrayLiteral("{}"), bearerHeaders(server.pilotageToken));
    QCOMPARE(pilotageCommand.status, 200);
    QCOMPARE(pilotageCommand.json.value(QStringLiteral("role")).toString(),
             QStringLiteral("pilotage"));
    const HttpResult adminCommand =
        httpRequest(server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/test/commands"),
                    QByteArrayLiteral("{}"), bearerHeaders(server.adminToken));
    QCOMPARE(adminCommand.status, 200);
    QCOMPARE(adminCommand.json.value(QStringLiteral("role")).toString(),
             QStringLiteral("administration"));
}

// RL-04 : avec lecture, lire le journal d'audit ou gérer les jetons -> 403.
void TestApiRequests::testRL04LectureForbiddenOnAdminRoutes()
{
    RequestServer server;
    QVERIFY(server.start());

    for (const QString &path :
         { QStringLiteral("/api/v1/audit"), QStringLiteral("/api/v1/tokens") }) {
        const HttpResult lecture = httpRequest(server.port, QByteArrayLiteral("GET"), path,
                                               QByteArray(), bearerHeaders(server.lectureToken));
        QCOMPARE(lecture.status, 403);
        QVERIFY(lecture.contentType.startsWith("application/json"));
        QCOMPARE(errorCode(lecture.json), QStringLiteral("forbidden"));
        QCOMPARE(errorMessage(lecture.json), QStringLiteral("Rôle insuffisant pour cette action"));
        QVERIFY(!lecture.json.value(QStringLiteral("requestId")).toString().isEmpty());

        // pilotage ne couvre pas administration.
        const HttpResult pilotage = httpRequest(server.port, QByteArrayLiteral("GET"), path,
                                                QByteArray(), bearerHeaders(server.pilotageToken));
        QCOMPARE(pilotage.status, 403);
        QCOMPARE(errorCode(pilotage.json), QStringLiteral("forbidden"));

        // administration autorisé.
        const HttpResult admin = httpRequest(server.port, QByteArrayLiteral("GET"), path,
                                             QByteArray(), bearerHeaders(server.adminToken));
        QCOMPARE(admin.status, 200);
        QVERIFY(admin.json.value(QStringLiteral("items")).isArray());
    }
}

// SC-02 : jeton révoqué, expiré ou désactivé refusé.
void TestApiRequests::testSC02RevokedExpiredDisabledTokens()
{
    RequestServer server;
    QVERIFY(server.start());

    TokenStore *store = server.module.tokenStore();
    const TokenStore::IssueResult deviceA = store->issueToken(
        QStringLiteral("PC admin"), QStringLiteral("desktop"), QStringLiteral("administration"),
        QStringLiteral("pc-02"));
    const TokenStore::IssueResult deviceB = store->issueToken(
        QStringLiteral("Smartphone"), QStringLiteral("mobile"), QStringLiteral("pilotage"),
        QStringLiteral("tel-02"));
    const TokenStore::IssueResult deviceC = store->issueToken(
        QStringLiteral("Platine"), QStringLiteral("panel"), QStringLiteral("lecture"),
        QStringLiteral("panel-02"));
    QVERIFY(deviceA.ok && deviceB.ok && deviceC.ok);

    // Avant révocation, les jetons fonctionnent.
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/items/lampe-01"), QByteArray(),
                         bearerHeaders(deviceB.plainToken))
                 .status,
             200);
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/audit"),
                         QByteArray(), bearerHeaders(deviceA.plainToken))
                 .status,
             200);

    // Révocation d'un jeton d'un autre appareil : refus immédiat.
    QVERIFY(store->revokeToken(deviceB.token.tokenId));
    const HttpResult revoked = httpRequest(server.port, QByteArrayLiteral("GET"),
                                           QStringLiteral("/api/v1/items/lamp-01"), QByteArray(),
                                           bearerHeaders(deviceB.plainToken));
    QCOMPARE(revoked.status, 401);
    QCOMPARE(errorCode(revoked.json), QStringLiteral("unauthorized"));
    QCOMPARE(errorMessage(revoked.json),
             QStringLiteral("Jeton absent, inconnu, expiré ou révoqué"));

    // Jeton expiré : refus.
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const TokenStore::IssueResult expiredToken = store->issueToken(
        QStringLiteral("Platine expirée"), QStringLiteral("panel"), QStringLiteral("lecture"),
        QStringLiteral("panel-03"), now.addSecs(-10), now.addSecs(-5));
    QVERIFY(expiredToken.ok);
    const HttpResult expired = httpRequest(server.port, QByteArrayLiteral("GET"),
                                           QStringLiteral("/api/v1/items/lamp-02"), QByteArray(),
                                           bearerHeaders(expiredToken.plainToken));
    QCOMPARE(expired.status, 401);
    QCOMPARE(errorCode(expired.json), QStringLiteral("unauthorized"));

    // Jeton désactivé : refus.
    TokenStore::TokenPatch patch;
    patch.hasEnabled = true;
    patch.enabled = false;
    const TokenStore::UpdateResult disabled =
        store->updateToken(deviceC.token.tokenId, patch);
    QVERIFY(disabled.ok);
    const HttpResult disabledResult = httpRequest(
        server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/items/lamp-03"),
        QByteArray(), bearerHeaders(deviceC.plainToken));
    QCOMPARE(disabledResult.status, 401);
    QCOMPARE(errorCode(disabledResult.json), QStringLiteral("unauthorized"));

    // Le jeton d'un autre appareil reste valide.
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/audit"),
                         QByteArray(), bearerHeaders(deviceA.plainToken))
                 .status,
             200);
}

// SC-03 : corps HTTP de plus de 1 Mo -> 413 payload_too_large, pas de crash.
void TestApiRequests::testSC03BodyTooLarge()
{
    RequestServer server;
    QVERIFY(server.start());
    const Headers pilotage = bearerHeaders(server.pilotageToken);

    // Exactement 1 Mo : accepté par la limite de taille.
    const QByteArray atLimit(1048576, 'a');
    const HttpResult accepted = httpRequest(server.port, QByteArrayLiteral("POST"),
                                            QStringLiteral("/api/v1/test/commands"), atLimit,
                                            pilotage);
    QCOMPARE(accepted.status, 200);

    // 1 Mo + 1 octet : 413 payload_too_large au format JSON.
    const QByteArray tooLarge(1048576 + 1, 'b');
    const HttpResult refused = httpRequest(server.port, QByteArrayLiteral("POST"),
                                           QStringLiteral("/api/v1/test/commands"), tooLarge,
                                           pilotage);
    QCOMPARE(refused.status, 413);
    QVERIFY(refused.contentType.startsWith("application/json"));
    QCOMPARE(errorCode(refused.json), QStringLiteral("payload_too_large"));
    QCOMPARE(errorMessage(refused.json), QStringLiteral("Corps HTTP de plus de 1 Mo"));
    QVERIFY(!refused.json.value(QStringLiteral("requestId")).toString().isEmpty());

    // Le serveur reste vivant après le refus.
    const HttpResult after = httpRequest(
        server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/items/lamp-01"),
        QByteArray(), bearerHeaders(server.lectureToken));
    QCOMPARE(after.status, 200);
    QCOMPARE(after.json.value(QStringLiteral("itemId")).toString(), QStringLiteral("lamp-01"));
}

// Idempotency-Key : extraction, bornes 8..128, refus 422 validation_failed.
void TestApiRequests::testIdempotencyKeyValidation()
{
    RequestServer server;
    QVERIFY(server.start());
    const Headers pilotage = bearerHeaders(server.pilotageToken);

    // Clé valide : transmise au gestionnaire.
    Headers withKey = pilotage;
    withKey.append({ QByteArrayLiteral("Idempotency-Key"), QByteArrayLiteral("cmd-cle-0001") });
    HttpResult result = httpRequest(server.port, QByteArrayLiteral("POST"),
                                    QStringLiteral("/api/v1/test/commands"), QByteArrayLiteral("{}"),
                                    withKey);
    QCOMPARE(result.status, 200);
    QCOMPARE(result.json.value(QStringLiteral("idempotencyKey")).toString(),
             QStringLiteral("cmd-cle-0001"));

    // Sans en-tête : clé vide.
    result = httpRequest(server.port, QByteArrayLiteral("POST"),
                         QStringLiteral("/api/v1/test/commands"), QByteArrayLiteral("{}"), pilotage);
    QCOMPARE(result.status, 200);
    QVERIFY(result.json.value(QStringLiteral("idempotencyKey")).toString().isEmpty());

    // Bornes acceptées : 8 et 128 caractères.
    const int callsBefore = *server.commandCalls;
    for (const QByteArray &key : { QByteArray(8, 'k'), QByteArray(128, 'k') }) {
        Headers headers = pilotage;
        headers.append({ QByteArrayLiteral("Idempotency-Key"), key });
        result = httpRequest(server.port, QByteArrayLiteral("POST"),
                             QStringLiteral("/api/v1/test/commands"), QByteArrayLiteral("{}"), headers);
        QCOMPARE(result.status, 200);
        QCOMPARE(result.json.value(QStringLiteral("idempotencyKey")).toVariant().toByteArray(),
                 key);
    }
    QCOMPARE(*server.commandCalls, callsBefore + 2);

    // Clés invalides : trop courte, trop longue, espace.
    const QList<QByteArray> invalidKeys = {
        QByteArrayLiteral("court"),
        QByteArray(129, 'k'),
        QByteArrayLiteral("cle avec espace"),
        QByteArrayLiteral("cle\tavec\ttabulation"),
    };
    for (const QByteArray &key : invalidKeys) {
        Headers headers = pilotage;
        headers.append({ QByteArrayLiteral("Idempotency-Key"), key });
        result = httpRequest(server.port, QByteArrayLiteral("POST"),
                             QStringLiteral("/api/v1/test/commands"), QByteArrayLiteral("{}"), headers);
        QCOMPARE(result.status, 422);
        QCOMPARE(errorCode(result.json), QStringLiteral("validation_failed"));
        QVERIFY(errorDetails(result.json).contains(QStringLiteral("Idempotency-Key")));
        QVERIFY(!result.json.value(QStringLiteral("requestId")).toString().isEmpty());
    }
    QCOMPARE(*server.commandCalls, callsBefore + 2);
}

// X-Confirm : seul l'en-tête "X-Confirm: true" confirme.
void TestApiRequests::testXConfirmHeader()
{
    RequestServer server;
    QVERIFY(server.start());
    const Headers pilotage = bearerHeaders(server.pilotageToken);
    const int callsBefore = *server.sceneCalls;

    // Sans en-tête : 422 confirmation_required, aucune exécution.
    HttpResult result = httpRequest(server.port, QByteArrayLiteral("POST"),
                                    QStringLiteral("/api/v1/test/scenes/scene-nuit/run"),
                                    QByteArrayLiteral("{}"), pilotage);
    QCOMPARE(result.status, 422);
    QCOMPARE(errorCode(result.json), QStringLiteral("confirmation_required"));
    QVERIFY(!errorMessage(result.json).isEmpty());
    QCOMPARE(*server.sceneCalls, callsBefore);

    // Valeurs autres que true : refus.
    for (const QByteArray &value : { QByteArrayLiteral("false"), QByteArrayLiteral("1"),
                                     QByteArrayLiteral("yes"), QByteArrayLiteral("") }) {
        Headers headers = pilotage;
        headers.append({ QByteArrayLiteral("X-Confirm"), value });
        result = httpRequest(server.port, QByteArrayLiteral("POST"),
                             QStringLiteral("/api/v1/test/scenes/scene-nuit/run"),
                             QByteArrayLiteral("{}"), headers);
        QCOMPARE(result.status, 422);
        QCOMPARE(errorCode(result.json), QStringLiteral("confirmation_required"));
    }

    // Un champ dans le corps ne confirme pas.
    result = httpRequest(server.port, QByteArrayLiteral("POST"),
                         QStringLiteral("/api/v1/test/scenes/scene-nuit/run"),
                         QByteArrayLiteral("{\"confirm\":true}"), pilotage);
    QCOMPARE(result.status, 422);
    QCOMPARE(errorCode(result.json), QStringLiteral("confirmation_required"));
    QCOMPARE(*server.sceneCalls, callsBefore);

    // En-tête X-Confirm: true : exécution acceptée.
    Headers confirmed = pilotage;
    confirmed.append({ QByteArrayLiteral("X-Confirm"), QByteArrayLiteral("true") });
    result = httpRequest(server.port, QByteArrayLiteral("POST"),
                         QStringLiteral("/api/v1/test/scenes/scene-nuit/run"),
                         QByteArrayLiteral("{}"), confirmed);
    QCOMPARE(result.status, 200);
    QCOMPARE(result.json.value(QStringLiteral("sceneId")).toString(),
             QStringLiteral("scene-nuit"));
    QCOMPARE(result.json.value(QStringLiteral("confirmed")).toBool(), true);
    QCOMPARE(*server.sceneCalls, callsBefore + 1);
}

// Limite de débit : 60 actions de pilotage par minute et par appareil (ici 3).
void TestApiRequests::testPilotageRateLimit()
{
    RequestServer server;
    QVERIFY(server.start());
    server.module.router()->setPilotageLimit(3);
    const Headers pilotage = bearerHeaders(server.pilotageToken);

    for (int attempt = 0; attempt < 3; ++attempt) {
        const HttpResult ok = httpRequest(server.port, QByteArrayLiteral("POST"),
                                          QStringLiteral("/api/v1/test/commands"),
                                          QByteArrayLiteral("{}"), pilotage);
        QCOMPARE(ok.status, 200);
    }

    const HttpResult blocked = httpRequest(server.port, QByteArrayLiteral("POST"),
                                           QStringLiteral("/api/v1/test/commands"),
                                           QByteArrayLiteral("{}"), pilotage);
    QCOMPARE(blocked.status, 429);
    QVERIFY(blocked.contentType.startsWith("application/json"));
    QCOMPARE(errorCode(blocked.json), QStringLiteral("rate_limited"));
    QVERIFY(errorMessage(blocked.json).contains(QStringLiteral("3")));
    QVERIFY(blocked.retryAfter >= 1 && blocked.retryAfter <= 60);
    QVERIFY(!blocked.json.value(QStringLiteral("requestId")).toString().isEmpty());
    // La requête refusée n'atteint pas le gestionnaire.
    QCOMPARE(*server.commandCalls, 3);

    // Un autre appareil n'est pas bloqué.
    const TokenStore::IssueResult other = server.module.tokenStore()->issueToken(
        QStringLiteral("Smartphone 2"), QStringLiteral("mobile"), QStringLiteral("pilotage"),
        QStringLiteral("mobile-02"));
    QVERIFY(other.ok);
    const HttpResult otherOk = httpRequest(server.port, QByteArrayLiteral("POST"),
                                           QStringLiteral("/api/v1/test/commands"),
                                           QByteArrayLiteral("{}"),
                                           bearerHeaders(other.plainToken));
    QCOMPARE(otherOk.status, 200);

    // Une lecture n'est pas concernée par la limite de pilotage.
    const HttpResult read = httpRequest(
        server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/items/lamp-01"),
        QByteArray(), bearerHeaders(server.lectureToken));
    QCOMPARE(read.status, 200);
}

QTEST_GUILESS_MAIN(TestApiRequests)
#include "test_api_requests.moc"
