#include "ApiModule.h"
#include "JsonFileStore.h"
#include "PairingService.h"
#include "ServiceDescriptor.h"
#include "ServiceRegistry.h"
#include "ServiceState.h"
#include "TokenController.h"
#include "TokenStore.h"

#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

#include <memory>

// ═══════════════════════════════════════════════════════
//  test_api_token_routes — T-09 : routes HTTP d'appairage
//  et de gestion des jetons.
//  Cas JT-01 à JT-07, JT-10 (partie HTTP) et JT-14.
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

QStringList *gCaptured = nullptr;

void captureMessage(QtMsgType, const QMessageLogContext &, const QString &message)
{
    if (gCaptured)
        gCaptured->append(message);
}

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

QString isoTime(const QDateTime &value)
{
    return value.toUTC().toString(Qt::ISODate);
}

bool isSixDigits(const QString &code)
{
    static const QRegularExpression pattern(QStringLiteral("^[0-9]{6}$"));
    return pattern.match(code).hasMatch();
}

QByteArray jsonBody(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

struct TokenServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString adminToken;
    QString lectureToken;
    QString pilotageToken;

    ~TokenServer()
    {
        module.stop();
    }

    Headers adminHeaders() const { return bearerHeaders(adminToken); }
    Headers lectureHeaders() const { return bearerHeaders(lectureToken); }
    Headers pilotageHeaders() const { return bearerHeaders(pilotageToken); }

    QString tokensFilePath() const
    {
        return temp.filePath(QStringLiteral("tokens.json"));
    }

    HttpResult createCode(const QByteArray &body, const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"),
                           QStringLiteral("/api/v1/pairing-codes"), body, headers);
    }

    HttpResult pairCode(const QByteArray &body) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/pair"),
                           body);
    }

    HttpResult listTokens(const QString &query = QString(),
                          const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/tokens") + query, QByteArray(), headers);
    }

    HttpResult patchToken(const QString &tokenId, const QByteArray &body,
                          const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("PATCH"),
                           QStringLiteral("/api/v1/tokens/") + tokenId, body, headers);
    }

    HttpResult deleteToken(const QString &tokenId, const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("DELETE"),
                           QStringLiteral("/api/v1/tokens/") + tokenId, QByteArray(), headers);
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
        storage.insert(QStringLiteral("tokensFile"), tokensFilePath());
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
        const TokenStore::IssueResult admin = store->issueToken(
            QStringLiteral("PC admin"), QStringLiteral("desktop"),
            QStringLiteral("administration"), QStringLiteral("desktop-admin"));
        const TokenStore::IssueResult lecture = store->issueToken(
            QStringLiteral("Platine"), QStringLiteral("panel"), QStringLiteral("lecture"),
            QStringLiteral("panel-lecture"));
        const TokenStore::IssueResult pilotage = store->issueToken(
            QStringLiteral("Smartphone"), QStringLiteral("mobile"), QStringLiteral("pilotage"),
            QStringLiteral("mobile-pilotage"));
        if (!admin.ok || !lecture.ok || !pilotage.ok)
            return false;
        adminToken = admin.plainToken;
        lectureToken = lecture.plainToken;
        pilotageToken = pilotage.plainToken;
        return true;
    }
};

void checkError(const HttpResult &result, int expectedStatus, const QString &expectedCode)
{
    QCOMPARE(result.status, expectedStatus);
    QVERIFY(result.contentType.startsWith("application/json"));
    QCOMPARE(errorCode(result.json), expectedCode);
    QVERIFY(!errorMessage(result.json).isEmpty());
    QVERIFY(!result.json.value(QStringLiteral("requestId")).toString().isEmpty());
}

} // namespace

class TestApiTokenRoutes : public QObject
{
    Q_OBJECT

private slots:
    void testJT01CreatePairingCode();
    void testJT02CreateCodeRequiresAdministration();
    void testJT03PairMobile();
    void testJT04ReplayCode();
    void testJT05ExpiredCode();
    void testJT06FailureLimit();
    void testJT07ListTokens();
    void testJT10RoleChangeImmediateHttp();
    void testRevokeTokenHttp();
    void testJT14NoSecretInLogsOrDisk();
};

// JT-01 : code à 6 chiffres, rôle, expiration à +5 min.
void TestApiTokenRoutes::testJT01CreatePairingCode()
{
    TokenServer server;
    QVERIFY(server.start());
    QDateTime clockTime = QDateTime::currentDateTimeUtc();
    server.module.tokenController()->setClock([&clockTime]() { return clockTime; });

    const QJsonObject request{ { QStringLiteral("role"), QStringLiteral("pilotage") },
                               { QStringLiteral("deviceNameHint"),
                                 QStringLiteral("Platine entrée") } };
    const HttpResult result =
        server.createCode(jsonBody(request), server.adminHeaders());
    QCOMPARE(result.status, 201);
    QVERIFY(result.contentType.startsWith("application/json"));
    QCOMPARE(result.json.keys().size(), 3);
    QVERIFY2(isSixDigits(result.json.value(QStringLiteral("code")).toString()),
             qPrintable(result.json.value(QStringLiteral("code")).toString()));
    QCOMPARE(result.json.value(QStringLiteral("role")).toString(), QStringLiteral("pilotage"));
    QCOMPARE(result.json.value(QStringLiteral("expiresAt")).toString(),
             isoTime(clockTime.addSecs(300)));

    // Le nom d'appareil indicatif est facultatif.
    const QJsonObject minimal{ { QStringLiteral("role"), QStringLiteral("lecture") } };
    const HttpResult second = server.createCode(jsonBody(minimal), server.adminHeaders());
    QCOMPARE(second.status, 201);
    QCOMPARE(second.json.value(QStringLiteral("role")).toString(), QStringLiteral("lecture"));
    QCOMPARE(second.json.value(QStringLiteral("expiresAt")).toString(),
             isoTime(clockTime.addSecs(300)));

    // Requêtes invalides : 422 validation_failed.
    const QList<QByteArray> invalidBodies = {
        QByteArrayLiteral("{}"),
        QByteArrayLiteral("{\"role\":\"root\"}"),
        QByteArrayLiteral("{\"role\":123}"),
        QByteArrayLiteral("{\"role\":\"lecture\",\"deviceNameHint\":123}"),
        QByteArrayLiteral("{\"role\":\"lecture\",\"deviceNameHint\":\"")
            + QByteArray(81, 'a') + QByteArrayLiteral("\"}"),
        QByteArrayLiteral("{\"role\":\"lecture\",\"inconnu\":1}"),
        QByteArrayLiteral("[]"),
        QByteArrayLiteral("{ pas du json"),
        QByteArray(),
    };
    for (const QByteArray &body : invalidBodies) {
        const HttpResult invalid = server.createCode(body, server.adminHeaders());
        checkError(invalid, 422, QStringLiteral("validation_failed"));
        QVERIFY(!errorDetails(invalid.json).isEmpty());
    }
}

// JT-02 : créer un code exige le rôle administration.
void TestApiTokenRoutes::testJT02CreateCodeRequiresAdministration()
{
    TokenServer server;
    QVERIFY(server.start());

    const QByteArray body = jsonBody(QJsonObject{ { QStringLiteral("role"),
                                                   QStringLiteral("lecture") } });
    checkError(server.createCode(body, server.lectureHeaders()), 403,
               QStringLiteral("forbidden"));
    checkError(server.createCode(body, server.pilotageHeaders()), 403,
               QStringLiteral("forbidden"));
    checkError(server.createCode(body, Headers()), 401, QStringLiteral("unauthorized"));
    QCOMPARE(server.createCode(body, server.adminHeaders()).status, 201);
}

// JT-03 : appairer un téléphone avec un code valide.
void TestApiTokenRoutes::testJT03PairMobile()
{
    TokenServer server;
    QVERIFY(server.start());
    QDateTime clockTime = QDateTime::currentDateTimeUtc();
    server.module.tokenController()->setClock([&clockTime]() { return clockTime; });
    TokenStore *store = server.module.tokenStore();

    const HttpResult codeResult = server.createCode(
        jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("pilotage") },
                              { QStringLiteral("deviceNameHint"),
                                QStringLiteral("Smartphone") } }),
        server.adminHeaders());
    QCOMPARE(codeResult.status, 201);
    const QString code = codeResult.json.value(QStringLiteral("code")).toString();

    const int sizeBefore = store->size();
    const QJsonObject request{ { QStringLiteral("code"), code },
                               { QStringLiteral("deviceName"), QStringLiteral("Smartphone") },
                               { QStringLiteral("deviceType"), QStringLiteral("mobile") },
                               { QStringLiteral("deviceId"), QStringLiteral("tel-01") } };
    const HttpResult paired = server.pairCode(jsonBody(request));
    QCOMPARE(paired.status, 201);
    QVERIFY(paired.contentType.startsWith("application/json"));
    QVERIFY(!paired.json.contains(QStringLiteral("tokenHash")));
    QVERIFY(paired.json.value(QStringLiteral("tokenId")).toString().startsWith(
        QStringLiteral("tok_")));
    const QString plainToken = paired.json.value(QStringLiteral("token")).toString();
    QVERIFY(plainToken.startsWith(QStringLiteral("exo_")));
    QCOMPARE(paired.json.value(QStringLiteral("deviceName")).toString(),
             QStringLiteral("Smartphone"));
    QCOMPARE(paired.json.value(QStringLiteral("deviceType")).toString(),
             QStringLiteral("mobile"));
    QCOMPARE(paired.json.value(QStringLiteral("role")).toString(), QStringLiteral("pilotage"));
    QCOMPARE(paired.json.value(QStringLiteral("createdAt")).toString(), isoTime(clockTime));
    QCOMPARE(paired.json.value(QStringLiteral("expiresAt")).toString(),
             isoTime(clockTime.addYears(1)));
    QCOMPARE(store->size(), sizeBefore + 1);

    const TokenStore::DeviceToken *token = store->findById(
        paired.json.value(QStringLiteral("tokenId")).toString());
    QVERIFY(token != nullptr);
    QCOMPARE(token->role, QStringLiteral("pilotage"));
    QCOMPARE(token->deviceId, QStringLiteral("tel-01"));
    QCOMPARE(token->deviceType, QStringLiteral("mobile"));

    // Le jeton en clair fonctionne tout de suite en HTTP.
    const HttpResult info = httpRequest(server.port, QByteArrayLiteral("GET"),
                                        QStringLiteral("/api/v1/info"), QByteArray(),
                                        bearerHeaders(plainToken));
    QCOMPARE(info.status, 200);

    // Requêtes invalides : 422 validation_failed, aucun jeton créé.
    const QDateTime fresh = clockTime;
    Q_UNUSED(fresh)
    const QList<QByteArray> invalidBodies = {
        QByteArrayLiteral("{}"),
        jsonBody(QJsonObject{ { QStringLiteral("code"), QStringLiteral("12345") },
                              { QStringLiteral("deviceName"), QStringLiteral("Téléphone") },
                              { QStringLiteral("deviceType"), QStringLiteral("mobile") } }),
        jsonBody(QJsonObject{ { QStringLiteral("code"), code },
                              { QStringLiteral("deviceType"), QStringLiteral("mobile") } }),
        jsonBody(QJsonObject{ { QStringLiteral("code"), code },
                              { QStringLiteral("deviceName"), QStringLiteral("") },
                              { QStringLiteral("deviceType"), QStringLiteral("mobile") } }),
        jsonBody(QJsonObject{ { QStringLiteral("code"), code },
                              { QStringLiteral("deviceName"), QString(81, QLatin1Char('a')) },
                              { QStringLiteral("deviceType"), QStringLiteral("mobile") } }),
        jsonBody(QJsonObject{ { QStringLiteral("code"), code },
                              { QStringLiteral("deviceName"), QStringLiteral("Téléphone") },
                              { QStringLiteral("deviceType"), QStringLiteral("watch") } }),
        jsonBody(QJsonObject{ { QStringLiteral("code"), code },
                              { QStringLiteral("deviceName"), QStringLiteral("Téléphone") },
                              { QStringLiteral("deviceType"), QStringLiteral("mobile") },
                              { QStringLiteral("deviceId"), 42 } }),
        jsonBody(QJsonObject{ { QStringLiteral("code"), code },
                              { QStringLiteral("deviceName"), QStringLiteral("Téléphone") },
                              { QStringLiteral("deviceType"), QStringLiteral("mobile") },
                              { QStringLiteral("inconnu"), true } }),
        QByteArrayLiteral("[]"),
        QByteArrayLiteral("{ pas du json"),
    };
    for (const QByteArray &body : invalidBodies) {
        const HttpResult invalid = server.pairCode(body);
        checkError(invalid, 422, QStringLiteral("validation_failed"));
        QVERIFY(!errorDetails(invalid.json).isEmpty());
    }
    QCOMPARE(store->size(), sizeBefore + 1);
}

// JT-04 : rejouer le même code d'appairage -> 401, aucun second jeton.
void TestApiTokenRoutes::testJT04ReplayCode()
{
    TokenServer server;
    QVERIFY(server.start());
    TokenStore *store = server.module.tokenStore();

    const HttpResult codeResult = server.createCode(
        jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("lecture") } }),
        server.adminHeaders());
    QCOMPARE(codeResult.status, 201);
    const QString code = codeResult.json.value(QStringLiteral("code")).toString();

    const QByteArray firstBody = jsonBody(QJsonObject{
        { QStringLiteral("code"), code },
        { QStringLiteral("deviceName"), QStringLiteral("Platine entrée") },
        { QStringLiteral("deviceType"), QStringLiteral("panel") },
        { QStringLiteral("deviceId"), QStringLiteral("platine-entree") } });
    const HttpResult first = server.pairCode(firstBody);
    QCOMPARE(first.status, 201);
    const int sizeAfterFirst = store->size();

    const QByteArray replayBody = jsonBody(QJsonObject{
        { QStringLiteral("code"), code },
        { QStringLiteral("deviceName"), QStringLiteral("Tablette") },
        { QStringLiteral("deviceType"), QStringLiteral("mobile") } });
    const HttpResult replay = server.pairCode(replayBody);
    checkError(replay, 401, QStringLiteral("pairing_failed"));
    QVERIFY(errorMessage(replay.json).contains(QStringLiteral("inconnu"),
                                               Qt::CaseInsensitive));
    QVERIFY(!replay.json.contains(QStringLiteral("token")));
    QVERIFY(!replay.raw.contains("exo_"));
    QCOMPARE(store->size(), sizeAfterFirst);
}

// JT-05 : code expiré après 5 minutes -> 401, message clair.
void TestApiTokenRoutes::testJT05ExpiredCode()
{
    TokenServer server;
    QVERIFY(server.start());
    QDateTime clockTime = QDateTime::currentDateTimeUtc();
    server.module.tokenController()->setClock([&clockTime]() { return clockTime; });
    TokenStore *store = server.module.tokenStore();

    const HttpResult codeResult = server.createCode(
        jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("pilotage") },
                              { QStringLiteral("deviceNameHint"),
                                QStringLiteral("Smartphone") } }),
        server.adminHeaders());
    QCOMPARE(codeResult.status, 201);
    const QString code = codeResult.json.value(QStringLiteral("code")).toString();
    const int sizeBefore = store->size();

    clockTime = clockTime.addSecs(301);
    const HttpResult expired = server.pairCode(jsonBody(QJsonObject{
        { QStringLiteral("code"), code },
        { QStringLiteral("deviceName"), QStringLiteral("Smartphone") },
        { QStringLiteral("deviceType"), QStringLiteral("mobile") } }));
    checkError(expired, 401, QStringLiteral("pairing_failed"));
    QVERIFY2(errorMessage(expired.json).contains(QStringLiteral("expir"),
                                                 Qt::CaseInsensitive),
             qPrintable(errorMessage(expired.json)));
    QVERIFY(!expired.raw.contains("exo_"));
    QCOMPARE(store->size(), sizeBefore);

    // Le code expiré est consommé : un second essai donne "inconnu".
    const HttpResult again = server.pairCode(jsonBody(QJsonObject{
        { QStringLiteral("code"), code },
        { QStringLiteral("deviceName"), QStringLiteral("Smartphone") },
        { QStringLiteral("deviceType"), QStringLiteral("mobile") } }));
    checkError(again, 401, QStringLiteral("pairing_failed"));
    QVERIFY(errorMessage(again.json).contains(QStringLiteral("inconnu"),
                                              Qt::CaseInsensitive));
}

// JT-06 : 5 échecs en moins de 5 min, puis un 6e essai -> 429 avec Retry-After.
void TestApiTokenRoutes::testJT06FailureLimit()
{
    TokenServer server;
    QVERIFY(server.start());
    QDateTime clockTime = QDateTime::currentDateTimeUtc();
    server.module.tokenController()->setClock([&clockTime]() { return clockTime; });
    TokenStore *store = server.module.tokenStore();

    const HttpResult codeResult = server.createCode(
        jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("lecture") } }),
        server.adminHeaders());
    QCOMPARE(codeResult.status, 201);
    const QString validCode = codeResult.json.value(QStringLiteral("code")).toString();
    const QString wrongCode = validCode == QLatin1String("000000")
        ? QStringLiteral("000001")
        : QStringLiteral("000000");
    const int sizeBefore = store->size();

    for (int attempt = 1; attempt <= 5; ++attempt) {
        const HttpResult failed = server.pairCode(jsonBody(QJsonObject{
            { QStringLiteral("code"), wrongCode },
            { QStringLiteral("deviceName"), QStringLiteral("Intrus") },
            { QStringLiteral("deviceType"), QStringLiteral("mobile") } }));
        checkError(failed, 401, QStringLiteral("pairing_failed"));
    }
    QCOMPARE(store->size(), sizeBefore);

    // 6e essai, même avec un code valide : 429 avec Retry-After.
    const HttpResult blocked = server.pairCode(jsonBody(QJsonObject{
        { QStringLiteral("code"), validCode },
        { QStringLiteral("deviceName"), QStringLiteral("Smartphone") },
        { QStringLiteral("deviceType"), QStringLiteral("mobile") } }));
    checkError(blocked, 429, QStringLiteral("rate_limited"));
    QVERIFY(blocked.retryAfter >= 1 && blocked.retryAfter <= 300);
    QVERIFY(!blocked.raw.contains("exo_"));
    QCOMPARE(store->size(), sizeBefore);
}

// JT-07 : liste des jetons avec administration, sans aucune valeur secrète.
void TestApiTokenRoutes::testJT07ListTokens()
{
    TokenServer server;
    QVERIFY(server.start());
    TokenStore *store = server.module.tokenStore();

    const TokenStore::IssueResult first = store->issueToken(
        QStringLiteral("Platine entrée"), QStringLiteral("panel"), QStringLiteral("pilotage"));
    const TokenStore::IssueResult second = store->issueToken(
        QStringLiteral("Smartphone administration"), QStringLiteral("mobile"),
        QStringLiteral("administration"));
    QVERIFY(first.ok && second.ok);
    const int total = store->size();

    const HttpResult list = server.listTokens(QString(), server.adminHeaders());
    QCOMPARE(list.status, 200);
    QVERIFY(list.contentType.startsWith("application/json"));
    QCOMPARE(list.json.value(QStringLiteral("page")).toInt(), 1);
    QCOMPARE(list.json.value(QStringLiteral("limit")).toInt(), 50);
    QCOMPARE(list.json.value(QStringLiteral("total")).toInt(), total);
    const QJsonArray items = list.json.value(QStringLiteral("items")).toArray();
    QCOMPARE(items.size(), total);
    for (const QJsonValue &value : items) {
        const QJsonObject item = value.toObject();
        QVERIFY(!item.value(QStringLiteral("tokenId")).toString().isEmpty());
        QVERIFY(!item.contains(QStringLiteral("token")));
        QVERIFY(!item.contains(QStringLiteral("tokenHash")));
        QVERIFY(!item.contains(QStringLiteral("hash")));
        QVERIFY(!item.contains(QStringLiteral("plainToken")));
        for (const QString &key : item.keys()) {
            QVERIFY2(key == QLatin1String("tokenId") || key == QLatin1String("deviceName")
                         || key == QLatin1String("deviceType") || key == QLatin1String("role")
                         || key == QLatin1String("createdAt")
                         || key == QLatin1String("lastUsedAt")
                         || key == QLatin1String("expiresAt")
                         || key == QLatin1String("enabled"),
                     qPrintable(key));
        }
    }
    QVERIFY(!list.raw.contains(first.plainToken.toUtf8()));
    QVERIFY(!list.raw.contains(second.plainToken.toUtf8()));
    QVERIFY(!list.raw.contains(TokenStore::hashToken(first.plainToken).toUtf8()));
    QVERIFY(!list.raw.contains(TokenStore::hashToken(second.plainToken).toUtf8()));
    QVERIFY(list.raw.contains(first.token.tokenId.toUtf8()));

    // Pagination : limit 1 -> nextPage 2, puis dernier élément.
    const HttpResult page1 =
        server.listTokens(QStringLiteral("?page=1&limit=1"), server.adminHeaders());
    QCOMPARE(page1.status, 200);
    QCOMPARE(page1.json.value(QStringLiteral("items")).toArray().size(), 1);
    QCOMPARE(page1.json.value(QStringLiteral("limit")).toInt(), 1);
    QCOMPARE(page1.json.value(QStringLiteral("nextPage")).toInt(), 2);

    const HttpResult lastPage = server.listTokens(
        QStringLiteral("?page=%1&limit=1").arg(total), server.adminHeaders());
    QCOMPARE(lastPage.status, 200);
    QCOMPARE(lastPage.json.value(QStringLiteral("items")).toArray().size(), 1);
    QVERIFY(!lastPage.json.contains(QStringLiteral("nextPage")));

    const HttpResult pageEmpty = server.listTokens(
        QStringLiteral("?page=%1&limit=1").arg(total + 1), server.adminHeaders());
    QCOMPARE(pageEmpty.status, 200);
    QCOMPARE(pageEmpty.json.value(QStringLiteral("items")).toArray().size(), 0);
    QVERIFY(!pageEmpty.json.contains(QStringLiteral("nextPage")));

    // Paramètres invalides : 422 validation_failed.
    const QList<QString> invalidQueries = {
        QStringLiteral("?page=0"), QStringLiteral("?page=abc"), QStringLiteral("?limit=0"),
        QStringLiteral("?limit=201"), QStringLiteral("?limit=abc"),
    };
    for (const QString &query : invalidQueries) {
        const HttpResult invalid = server.listTokens(query, server.adminHeaders());
        checkError(invalid, 422, QStringLiteral("validation_failed"));
        QVERIFY(!errorDetails(invalid.json).isEmpty());
    }

    // Rôles inférieurs refusés.
    checkError(server.listTokens(QString(), server.lectureHeaders()), 403,
               QStringLiteral("forbidden"));
    checkError(server.listTokens(QString(), server.pilotageHeaders()), 403,
               QStringLiteral("forbidden"));
    checkError(server.listTokens(QString(), Headers()), 401, QStringLiteral("unauthorized"));
}

// JT-10 (partie HTTP) : un changement de rôle s'applique tout de suite en HTTP.
void TestApiTokenRoutes::testJT10RoleChangeImmediateHttp()
{
    TokenServer server;
    QVERIFY(server.start());
    TokenStore *store = server.module.tokenStore();

    const TokenStore::IssueResult target = store->issueToken(
        QStringLiteral("Smartphone T"), QStringLiteral("mobile"), QStringLiteral("lecture"),
        QStringLiteral("tel-t"));
    QVERIFY(target.ok);
    const QString tokenId = target.token.tokenId;
    const Headers targetHeaders = bearerHeaders(target.plainToken);

    // Jeton lecture : la liste des jetons est refusée.
    checkError(server.listTokens(QString(), targetHeaders), 403,
               QStringLiteral("forbidden"));

    // Passage lecture -> pilotage : effet immédiat (toujours refusé pour administration).
    HttpResult patched = server.patchToken(
        tokenId, jsonBody(QJsonObject{ { QStringLiteral("role"),
                                        QStringLiteral("pilotage") } }),
        server.adminHeaders());
    QCOMPARE(patched.status, 200);
    QCOMPARE(patched.json.value(QStringLiteral("role")).toString(),
             QStringLiteral("pilotage"));
    QCOMPARE(patched.json.value(QStringLiteral("tokenId")).toString(), tokenId);
    checkError(server.listTokens(QString(), targetHeaders), 403,
               QStringLiteral("forbidden"));

    // Passage pilotage -> administration : la même requête passe tout de suite.
    patched = server.patchToken(
        tokenId, jsonBody(QJsonObject{ { QStringLiteral("role"),
                                        QStringLiteral("administration") } }),
        server.adminHeaders());
    QCOMPARE(patched.status, 200);
    QCOMPARE(patched.json.value(QStringLiteral("role")).toString(),
             QStringLiteral("administration"));
    QCOMPARE(server.listTokens(QString(), targetHeaders).status, 200);

    // Retour en lecture : refus immédiat.
    patched = server.patchToken(
        tokenId, jsonBody(QJsonObject{ { QStringLiteral("role"),
                                        QStringLiteral("lecture") } }),
        server.adminHeaders());
    QCOMPARE(patched.status, 200);
    checkError(server.listTokens(QString(), targetHeaders), 403,
               QStringLiteral("forbidden"));

    // Renommage.
    patched = server.patchToken(
        tokenId, jsonBody(QJsonObject{ { QStringLiteral("deviceName"),
                                        QStringLiteral("Smartphone salon") } }),
        server.adminHeaders());
    QCOMPARE(patched.status, 200);
    QCOMPARE(patched.json.value(QStringLiteral("deviceName")).toString(),
             QStringLiteral("Smartphone salon"));

    // Désactivation immédiate puis réactivation.
    patched = server.patchToken(
        tokenId, jsonBody(QJsonObject{ { QStringLiteral("enabled"), false } }),
        server.adminHeaders());
    QCOMPARE(patched.status, 200);
    QCOMPARE(patched.json.value(QStringLiteral("enabled")).toBool(), false);
    checkError(httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/info"),
                           QByteArray(), targetHeaders),
               401, QStringLiteral("unauthorized"));
    patched = server.patchToken(
        tokenId, jsonBody(QJsonObject{ { QStringLiteral("enabled"), true } }),
        server.adminHeaders());
    QCOMPARE(patched.status, 200);
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/info"),
                         QByteArray(), targetHeaders)
                 .status,
             200);

    // Expiration fixée puis supprimée (null).
    const QDateTime future = QDateTime::currentDateTimeUtc().addYears(2);
    patched = server.patchToken(
        tokenId, jsonBody(QJsonObject{ { QStringLiteral("expiresAt"), isoTime(future) } }),
        server.adminHeaders());
    QCOMPARE(patched.status, 200);
    QCOMPARE(patched.json.value(QStringLiteral("expiresAt")).toString(), isoTime(future));
    patched = server.patchToken(
        tokenId, jsonBody(QJsonObject{ { QStringLiteral("expiresAt"), QJsonValue::Null } }),
        server.adminHeaders());
    QCOMPARE(patched.status, 200);
    QVERIFY(!patched.json.contains(QStringLiteral("expiresAt")));

    // Modifications invalides : 422 validation_failed.
    const QList<QByteArray> invalidBodies = {
        QByteArrayLiteral("{}"),
        QByteArrayLiteral("{\"role\":\"root\"}"),
        QByteArrayLiteral("{\"deviceName\":\"\"}"),
        QByteArrayLiteral("{\"deviceName\":\"") + QByteArray(81, 'a') + QByteArrayLiteral("\"}"),
        QByteArrayLiteral("{\"enabled\":\"oui\"}"),
        QByteArrayLiteral("{\"expiresAt\":\"pas une date\"}"),
        QByteArrayLiteral("{\"expiresAt\":123}"),
        QByteArrayLiteral("{\"inconnu\":1}"),
        QByteArrayLiteral("[]"),
        QByteArrayLiteral("{ pas du json"),
    };
    for (const QByteArray &body : invalidBodies) {
        const HttpResult invalid = server.patchToken(tokenId, body, server.adminHeaders());
        checkError(invalid, 422, QStringLiteral("validation_failed"));
        QVERIFY(!errorDetails(invalid.json).isEmpty());
    }

    // Jeton inconnu : 404 not_found.
    const HttpResult notFound = server.patchToken(
        QStringLiteral("tok_inconnu"),
        jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("lecture") } }),
        server.adminHeaders());
    checkError(notFound, 404, QStringLiteral("not_found"));
    QCOMPARE(errorMessage(notFound.json), QStringLiteral("Jeton inconnu"));

    // Rôles insuffisants.
    checkError(server.patchToken(tokenId,
                                 jsonBody(QJsonObject{ { QStringLiteral("enabled"), true } }),
                                 server.lectureHeaders()),
               403, QStringLiteral("forbidden"));
    checkError(server.patchToken(tokenId,
                                 jsonBody(QJsonObject{ { QStringLiteral("enabled"), true } }),
                                 Headers()),
               401, QStringLiteral("unauthorized"));
}

// Révocation : 204 sans corps, jeton refusé tout de suite, 404 ensuite.
void TestApiTokenRoutes::testRevokeTokenHttp()
{
    TokenServer server;
    QVERIFY(server.start());
    TokenStore *store = server.module.tokenStore();

    const TokenStore::IssueResult issued = store->issueToken(
        QStringLiteral("Tablette"), QStringLiteral("mobile"), QStringLiteral("pilotage"));
    QVERIFY(issued.ok);
    const QString tokenId = issued.token.tokenId;
    const Headers issuedHeaders = bearerHeaders(issued.plainToken);
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/info"),
                         QByteArray(), issuedHeaders)
                 .status,
             200);

    const HttpResult revoked = server.deleteToken(tokenId, server.adminHeaders());
    QCOMPARE(revoked.status, 204);
    QVERIFY(revoked.raw.isEmpty());
    QVERIFY(store->findById(tokenId) == nullptr);
    checkError(httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/info"),
                           QByteArray(), issuedHeaders),
               401, QStringLiteral("unauthorized"));
    QVERIFY(!server.listTokens(QString(), server.adminHeaders()).raw.contains(tokenId.toUtf8()));

    // Deuxième révocation et jeton inconnu : 404 not_found.
    const HttpResult again = server.deleteToken(tokenId, server.adminHeaders());
    checkError(again, 404, QStringLiteral("not_found"));
    QCOMPARE(errorMessage(again.json), QStringLiteral("Jeton inconnu"));

    // Rôles insuffisants.
    const TokenStore::IssueResult other = store->issueToken(
        QStringLiteral("Autre"), QStringLiteral("desktop"), QStringLiteral("lecture"));
    QVERIFY(other.ok);
    checkError(server.deleteToken(other.token.tokenId, server.lectureHeaders()), 403,
               QStringLiteral("forbidden"));
    checkError(server.deleteToken(other.token.tokenId, Headers()), 401,
               QStringLiteral("unauthorized"));
}

// JT-14 : ni le code ni le jeton en clair dans les journaux ou sur disque.
void TestApiTokenRoutes::testJT14NoSecretInLogsOrDisk()
{
    TokenServer server;
    QVERIFY(server.start());
    QDateTime clockTime = QDateTime::currentDateTimeUtc();
    server.module.tokenController()->setClock([&clockTime]() { return clockTime; });
    TokenStore *store = server.module.tokenStore();

    QStringList messages;
    gCaptured = &messages;
    QtMessageHandler previous = qInstallMessageHandler(captureMessage);

    const HttpResult codeResult = server.createCode(
        jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("pilotage") },
                              { QStringLiteral("deviceNameHint"),
                                QStringLiteral("Platine entrée") } }),
        server.adminHeaders());
    const QString code = codeResult.json.value(QStringLiteral("code")).toString();
    const HttpResult paired = server.pairCode(jsonBody(QJsonObject{
        { QStringLiteral("code"), code },
        { QStringLiteral("deviceName"), QStringLiteral("Platine entrée") },
        { QStringLiteral("deviceType"), QStringLiteral("panel") },
        { QStringLiteral("deviceId"), QStringLiteral("platine-entree") } }));
    const QString plainToken = paired.json.value(QStringLiteral("token")).toString();
    const QString tokenId = paired.json.value(QStringLiteral("tokenId")).toString();

    // Un échec est aussi journalisé, sans le code essayé.
    const QString wrongCode = code == QLatin1String("999999") ? QStringLiteral("999998")
                                                              : QStringLiteral("999999");
    server.pairCode(jsonBody(QJsonObject{
        { QStringLiteral("code"), wrongCode },
        { QStringLiteral("deviceName"), QStringLiteral("Intrus") },
        { QStringLiteral("deviceType"), QStringLiteral("mobile") } }));
    const int sizeAfterPair = store->size();

    qInstallMessageHandler(previous);
    gCaptured = nullptr;

    QVERIFY(codeResult.status == 201);
    QVERIFY2(paired.status == 201, qPrintable(QString::fromUtf8(paired.raw)));
    QVERIFY(isSixDigits(code));
    QVERIFY(plainToken.startsWith(QStringLiteral("exo_")));
    QCOMPARE(store->size(), sizeAfterPair);

    // Journaux : ni le code, ni le jeton en clair.
    const QString logs = messages.join(QLatin1Char('\n'));
    QVERIFY(!logs.isEmpty());
    QVERIFY2(!logs.contains(code), "Code d'appairage trouvé dans un journal");
    QVERIFY2(!logs.contains(plainToken), "Jeton en clair trouvé dans un journal");
    QVERIFY2(!logs.contains(wrongCode), "Code essayé trouvé dans un journal");

    // Fichier des jetons : empreinte seulement.
    QFile file(server.tokensFilePath());
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray disk = file.readAll();
    file.close();
    QVERIFY(!disk.isEmpty());
    QVERIFY2(!disk.contains(plainToken.toUtf8()), "Jeton en clair trouvé sur disque");
    QVERIFY2(!disk.contains(code.toUtf8()), "Code d'appairage trouvé sur disque");
    QVERIFY(!disk.contains("\"token\""));
    QVERIFY2(disk.contains("\"tokenHash\""), "Empreinte absente du fichier");
    QVERIFY(disk.contains(TokenStore::hashToken(plainToken).toUtf8()));

    // La liste HTTP ne renvoie ni jeton en clair ni empreinte.
    const HttpResult list = server.listTokens(QString(), server.adminHeaders());
    QCOMPARE(list.status, 200);
    QVERIFY(!list.raw.contains(plainToken.toUtf8()));
    QVERIFY(!list.raw.contains(TokenStore::hashToken(plainToken).toUtf8()));
    QVERIFY(list.raw.contains(tokenId.toUtf8()));
}

QTEST_GUILESS_MAIN(TestApiTokenRoutes)
#include "test_api_token_routes.moc"
