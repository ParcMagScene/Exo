#include "ApiConfig.h"
#include "ApiModule.h"
#include "CommandController.h"
#include "CommandManager.h"
#include "HouseAdapter.h"
#include "IdempotencyStore.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "TokenStore.h"

#include <QAbstractSocket>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QtTest/QtTest>

#include <functional>

// ═══════════════════════════════════════════════════════
//  test_api_idempotency — T-21 : idempotence des actions.
//  Couvre ID-01 à ID-07 (et le rejeu des lots) :
//  - Même clé et même corps : même commandId et même réponse, une seule
//    exécution réelle.
//  - Même clé et autre corps : 409 idempotency_conflict.
//  - Clé conservée 1 h, expirée après 24 h.
//  - Deux clés différentes : deux commandes, 409 device_busy si occupé.
//  - Coupure client juste après l'envoi : commande retrouvée par la clé.
//  - Clé trop courte : 422 validation_failed.
//  - Deux jetons avec la même clé : aucune collision.
//  Faux service domotique WebSocket avec appareils simulés.
// ═══════════════════════════════════════════════════════

namespace {

struct HttpResult {
    int status = 0;
    QByteArray raw;
    QJsonObject json;
};

using Headers = QList<QPair<QByteArray, QByteArray>>;

Headers bearerHeaders(const QString &token)
{
    return { { QByteArrayLiteral("Authorization"),
               QByteArrayLiteral("Bearer ") + token.toLatin1() } };
}

QByteArray jsonBody(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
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
    QNetworkRequest request(
        QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(port).arg(path)));
    request.setTransferTimeout(15000);
    for (const auto &header : headers)
        request.setRawHeader(header.first, header.second);

    QNetworkReply *reply = method == QByteArrayLiteral("GET")
        ? manager.get(request)
        : manager.sendCustomRequest(request, method, body);

    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(15000);
    loop.exec();

    if (reply->isFinished()) {
        result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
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
    return json.value(QStringLiteral("error"))
        .toObject()
        .value(QStringLiteral("code"))
        .toString();
}

QString errorMessage(const QJsonObject &json)
{
    return json.value(QStringLiteral("error"))
        .toObject()
        .value(QStringLiteral("message"))
        .toString();
}

QJsonObject errorDetails(const QJsonObject &json)
{
    return json.value(QStringLiteral("error"))
        .toObject()
        .value(QStringLiteral("details"))
        .toObject();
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

bool waitFor(const std::function<bool()> &predicate, int timeoutMs = 4000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate()) {
        if (timer.elapsed() >= timeoutMs)
            return false;
        QTest::qWait(10);
    }
    return true;
}

QJsonArray initialDevices()
{
    return QJsonArray{
        QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("salon-lampe-01") },
                     { QStringLiteral("name"), QStringLiteral("Lampe salon") },
                     { QStringLiteral("type"), QStringLiteral("light") },
                     { QStringLiteral("room_id"), QStringLiteral("salon") },
                     { QStringLiteral("capabilities"),
                       QJsonArray{ QStringLiteral("on_off"), QStringLiteral("brightness") } },
                     { QStringLiteral("state"),
                       QJsonObject{ { QStringLiteral("on"), true },
                                    { QStringLiteral("level"), 10 } } },
                     { QStringLiteral("online"), true },
                     { QStringLiteral("last_seen"), 1766304000.0 } },
        QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("salon-lampe-02") },
                     { QStringLiteral("name"), QStringLiteral("Lampe canapé") },
                     { QStringLiteral("type"), QStringLiteral("light") },
                     { QStringLiteral("room_id"), QStringLiteral("salon") },
                     { QStringLiteral("capabilities"),
                       QJsonArray{ QStringLiteral("on_off"), QStringLiteral("brightness") } },
                     { QStringLiteral("state"),
                       QJsonObject{ { QStringLiteral("on"), false },
                                    { QStringLiteral("level"), 0 } } },
                     { QStringLiteral("online"), true },
                     { QStringLiteral("last_seen"), 1766304000.0 } },
        QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("salon-volet-01") },
                     { QStringLiteral("name"), QStringLiteral("Volet salon") },
                     { QStringLiteral("type"), QStringLiteral("shutter") },
                     { QStringLiteral("room_id"), QStringLiteral("salon") },
                     { QStringLiteral("capabilities"),
                       QJsonArray{ QStringLiteral("position"), QStringLiteral("open"),
                                   QStringLiteral("close"), QStringLiteral("stop") } },
                     { QStringLiteral("state"),
                       QJsonObject{ { QStringLiteral("position"), 60 } } },
                     { QStringLiteral("online"), true },
                     { QStringLiteral("last_seen"), 1766304000.0 } },
    };
}

struct FakeHomeGraph {
    QWebSocketServer server{ QStringLiteral("fake-homegraph-idempotency"),
                             QWebSocketServer::NonSecureMode };
    QList<QWebSocket *> sockets;
    QJsonArray devices = initialDevices();
    QUrl url;
    int normalDelayMs = 150;
    int slowDelayMs = 60000;
    QString slowDeviceId = QStringLiteral("salon-volet-01");
    int applyCommandRequests = 0;

    ~FakeHomeGraph() { server.close(); }

    static void send(QWebSocket *ws, const QJsonObject &object)
    {
        if (!ws || ws->state() != QAbstractSocket::ConnectedState)
            return;
        ws->sendTextMessage(
            QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    }

    void applyCommandToState(const QString &action,
                             const QJsonObject &params,
                             QJsonObject *state) const
    {
        if (action == QLatin1String("setLevel")) {
            const int level = params.value(QStringLiteral("level")).toInt();
            state->insert(QStringLiteral("level"), level);
            state->insert(QStringLiteral("on"), level > 0);
        } else if (action == QLatin1String("on")) {
            state->insert(QStringLiteral("on"), true);
        } else if (action == QLatin1String("off")) {
            state->insert(QStringLiteral("on"), false);
        } else if (action == QLatin1String("setPosition")) {
            state->insert(QStringLiteral("position"),
                          params.value(QStringLiteral("position")).toInt());
        }
    }

    void handleApplyCommand(QWebSocket *ws, const QJsonObject &params)
    {
        ++applyCommandRequests;
        const QString deviceId = params.value(QStringLiteral("id_exo")).toString();
        const QString action = params.value(QStringLiteral("command")).toString();
        const QJsonObject actionParams = params.value(QStringLiteral("params")).toObject();

        int index = -1;
        for (int i = 0; i < devices.size(); ++i) {
            if (devices.at(i).toObject().value(QStringLiteral("id_exo")).toString()
                == deviceId) {
                index = i;
                break;
            }
        }
        if (index < 0) {
            send(ws, QJsonObject{ { QStringLiteral("ok"), false },
                                  { QStringLiteral("error"),
                                    QStringLiteral("Device not found") } });
            return;
        }

        const int delay = deviceId == slowDeviceId ? slowDelayMs : normalDelayMs;
        QTimer::singleShot(delay, &server, [this, ws, index, action, actionParams]() {
            if (index >= devices.size())
                return;
            QJsonObject device = devices.at(index).toObject();
            QJsonObject state = device.value(QStringLiteral("state")).toObject();
            applyCommandToState(action, actionParams, &state);
            device.insert(QStringLiteral("state"), state);
            devices.replace(index, device);
            send(ws, QJsonObject{ { QStringLiteral("ok"), true },
                                  { QStringLiteral("state"), state } });
        });
    }

    bool start()
    {
        if (!server.listen(QHostAddress::LocalHost, 0))
            return false;
        url = QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(server.serverPort()));
        QObject::connect(&server, &QWebSocketServer::newConnection, &server, [this]() {
            while (server.hasPendingConnections()) {
                QWebSocket *ws = server.nextPendingConnection();
                ws->setParent(&server);
                sockets.append(ws);
                send(ws, QJsonObject{ { QStringLiteral("type"), QStringLiteral("ready") },
                                      { QStringLiteral("service"),
                                        QStringLiteral("homegraph") },
                                      { QStringLiteral("version"), QStringLiteral("v2") } });
                QObject::connect(ws, &QWebSocket::textMessageReceived, ws,
                                 [this, ws](const QString &text) {
                                     const QJsonDocument document =
                                         QJsonDocument::fromJson(text.toUtf8());
                                     if (!document.isObject())
                                         return;
                                     const QJsonObject request = document.object();
                                     const QString action =
                                         request.value(QStringLiteral("action")).toString();
                                     const QJsonObject params =
                                         request.value(QStringLiteral("params")).toObject();
                                     if (action == QLatin1String("ping")) {
                                         send(ws, QJsonObject{ { QStringLiteral("type"),
                                                                 QStringLiteral("pong") } });
                                     } else if (action == QLatin1String("list_devices")) {
                                         send(ws, QJsonObject{
                                             { QStringLiteral("ok"), true },
                                             { QStringLiteral("data"),
                                               QJsonObject{
                                                   { QStringLiteral("devices"), devices },
                                                   { QStringLiteral("count"),
                                                     devices.size() } } } });
                                     } else if (action == QLatin1String("list_rooms")) {
                                         send(ws, QJsonObject{
                                             { QStringLiteral("ok"), true },
                                             { QStringLiteral("data"),
                                               QJsonObject{
                                                   { QStringLiteral("rooms"),
                                                     QJsonArray() } } } });
                                     } else if (action == QLatin1String("list_scenarios")) {
                                         send(ws, QJsonObject{
                                             { QStringLiteral("ok"), true },
                                             { QStringLiteral("data"),
                                               QJsonObject{
                                                   { QStringLiteral("scenarios"),
                                                     QJsonArray() } } } });
                                     } else if (action == QLatin1String("apply_command")) {
                                         handleApplyCommand(ws, params);
                                     } else {
                                         send(ws, QJsonObject{
                                             { QStringLiteral("ok"), false },
                                             { QStringLiteral("error"),
                                               QStringLiteral("Unknown action") } });
                                     }
                                 });
            }
        });
        return true;
    }
};

struct IdempotencyServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString lectureToken;
    QString pilotageToken;
    QString pilotageToken2;

    ~IdempotencyServer() { module.stop(); }

    bool start(const QUrl &homeGraphUrl)
    {
        if (!temp.isValid())
            return false;
        port = freePort();
        if (port == 0)
            return false;

        QJsonObject root;
        QString error;
        const QString base =
            QDir(QStringLiteral(EXO_SOURCE_DIR))
                .filePath(QStringLiteral("config/api/api.test.json"));
        if (!JsonFileStore::readObject(base, &root, &error))
            return false;
        QJsonObject api = root.value(QStringLiteral("api")).toObject();
        api.insert(QStringLiteral("port"), static_cast<int>(port));
        root.insert(QStringLiteral("api"), api);
        QJsonObject storage = root.value(QStringLiteral("storage")).toObject();
        storage.insert(QStringLiteral("dataDir"), temp.filePath(QStringLiteral("data")));
        storage.insert(QStringLiteral("auditDir"), temp.filePath(QStringLiteral("audit")));
        storage.insert(QStringLiteral("layoutsFile"), temp.filePath(QStringLiteral("layouts.json")));
        storage.insert(QStringLiteral("groupsFile"), temp.filePath(QStringLiteral("groups.json")));
        storage.insert(QStringLiteral("macrosFile"), temp.filePath(QStringLiteral("macros.json")));
        storage.insert(QStringLiteral("tokensFile"), temp.filePath(QStringLiteral("tokens.json")));
        root.insert(QStringLiteral("storage"), storage);
        const QString configPath = temp.filePath(QStringLiteral("api.json"));
        if (!JsonFileStore::writeObject(configPath, root, &error))
            return false;

        module.setServiceRegistry(&registry);
        module.setHomeGraphUrl(homeGraphUrl);
        if (!module.start(configPath) || module.port() != port)
            return false;

        TokenStore *store = module.tokenStore();
        const TokenStore::IssueResult lecture = store->issueToken(
            QStringLiteral("Platine idempotence"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("idem-lecture"));
        const TokenStore::IssueResult pilotage = store->issueToken(
            QStringLiteral("Smartphone idempotence"), QStringLiteral("mobile"),
            QStringLiteral("pilotage"), QStringLiteral("idem-pilotage"));
        const TokenStore::IssueResult pilotage2 = store->issueToken(
            QStringLiteral("Tablette idempotence"), QStringLiteral("mobile"),
            QStringLiteral("pilotage"), QStringLiteral("idem-pilotage-2"));
        if (!lecture.ok || !pilotage.ok || !pilotage2.ok)
            return false;
        lectureToken = lecture.plainToken;
        pilotageToken = pilotage.plainToken;
        pilotageToken2 = pilotage2.plainToken;
        return true;
    }

    Headers pilotageHeaders(const QString &key = QString()) const
    {
        Headers headers = bearerHeaders(pilotageToken);
        if (!key.isEmpty())
            headers.append({ QByteArrayLiteral("Idempotency-Key"), key.toLatin1() });
        return headers;
    }

    Headers headersForToken(const QString &token, const QString &key = QString()) const
    {
        Headers headers = bearerHeaders(token);
        if (!key.isEmpty())
            headers.append({ QByteArrayLiteral("Idempotency-Key"), key.toLatin1() });
        return headers;
    }

    Headers lectureHeaders() const { return bearerHeaders(lectureToken); }

    bool waitReady()
    {
        return waitFor([this]() {
            HouseAdapter *adapter = module.houseAdapter();
            return adapter && adapter->isConnected() && adapter->hasData();
        });
    }

    HttpResult getCommand(const QString &commandId,
                          const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/commands/") + commandId, QByteArray(),
                           headers.isEmpty() ? pilotageHeaders() : headers);
    }

    HttpResult postCommand(const QJsonObject &body,
                           const QString &key = QString(),
                           const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"),
                           QStringLiteral("/api/v1/commands"), jsonBody(body),
                           headers.isEmpty() ? pilotageHeaders(key) : headers);
    }

    HttpResult postCommandRaw(const QByteArray &body,
                              const QString &key,
                              const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"),
                           QStringLiteral("/api/v1/commands"), body,
                           headers.isEmpty() ? pilotageHeaders(key) : headers);
    }

    HttpResult postBatch(const QJsonObject &body,
                         const QString &key,
                         const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"),
                           QStringLiteral("/api/v1/commands/batch"), jsonBody(body),
                           headers.isEmpty() ? pilotageHeaders(key) : headers);
    }
};

QJsonObject commandBody(const QString &deviceId,
                        const QString &action,
                        const QJsonObject &params = QJsonObject(),
                        int timeoutMs = 0)
{
    QJsonObject body;
    body.insert(QStringLiteral("deviceId"), deviceId);
    body.insert(QStringLiteral("action"), action);
    if (!params.isEmpty())
        body.insert(QStringLiteral("params"), params);
    if (timeoutMs > 0)
        body.insert(QStringLiteral("timeoutMs"), timeoutMs);
    return body;
}

bool waitCommandStatus(const IdempotencyServer &server,
                       const QString &commandId,
                       const QString &status,
                       int timeoutMs = 4000)
{
    return waitFor([&server, &commandId, &status]() {
        const HttpResult command = server.getCommand(commandId);
        return command.status == 200
            && command.json.value(QStringLiteral("status")).toString() == status;
    }, timeoutMs);
}

// Envoie une requête HTTP brute, attend que le serveur ait traité la requête
// (ou un délai court), puis coupe la connexion sans lire la réponse (ID-05).
bool rawPostAndAbort(quint16 port,
                     const QByteArray &path,
                     const QByteArray &body,
                     const Headers &headers,
                     const std::function<bool()> &processed)
{
    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, port);
    if (!waitFor([&socket]() {
            return socket.state() == QAbstractSocket::ConnectedState;
        }, 2000)) {
        return false;
    }

    QByteArray request = "POST " + path + " HTTP/1.1\r\n";
    request += "Host: 127.0.0.1\r\n";
    request += "Content-Type: application/json\r\n";
    request += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    request += "Connection: close\r\n";
    for (const auto &header : headers) {
        request += header.first + ": " + header.second + "\r\n";
    }
    request += "\r\n";
    request += body;

    socket.write(request);
    socket.flush();
    const bool ok = waitFor(processed, 2000);
    socket.abort();
    return ok;
}

} // namespace

class TestApiIdempotency : public QObject
{
    Q_OBJECT

private slots:
    void testId01RejeuMemeReponseUneExecution();
    void testId02ConflitAutreCorps();
    void testId03ConservationUneHeureEtExpiration();
    void testId04DeuxClesDistinctes();
    void testId05CoupureClientEtRejeu();
    void testId06CleTropCourte();
    void testId07DeuxJetonsMemeCle();
    void testId08AutreJetonNeContournePasOccupation();
    void testId09RejeuStatutEtCorpsExacts();
    void testLotRejeuEtConflit();
};

// ID-01 : même clé et même corps -> même commandId, même réponse, une seule
// exécution réelle. L'ordre des clés JSON et les espaces ne changent pas le
// corps.
void TestApiIdempotency::testId01RejeuMemeReponseUneExecution()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    IdempotencyServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const QString key = QStringLiteral("cmd-cle-0001");
    const QJsonObject body = commandBody(QStringLiteral("salon-lampe-01"),
                                         QStringLiteral("setLevel"),
                                         QJsonObject{ { QStringLiteral("level"), 40 } },
                                         1000);

    const HttpResult first = server.postCommand(body, key);
    QCOMPARE(first.status, 202);
    QCOMPARE(first.json.value(QStringLiteral("status")).toString(),
             QStringLiteral("pending"));
    const QString commandId = first.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(commandId.startsWith(QStringLiteral("cmd_")));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Rejeu strict : même clé, même corps.
    const HttpResult replay = server.postCommand(body, key);
    QCOMPARE(replay.status, 202);
    QCOMPARE(replay.json.value(QStringLiteral("commandId")).toString(), commandId);
    QVERIFY(replay.json == first.json);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Rejeu avec le même corps mais d'autres espaces et un autre ordre de clés.
    const QByteArray reordered =
        "{\n  \"timeoutMs\": 1000,\n  \"action\": \"setLevel\",\n"
        "  \"params\": { \"level\": 40 },\n  \"deviceId\": \"salon-lampe-01\"\n}";
    const HttpResult reorderedResult = server.postCommandRaw(reordered, key);
    QCOMPARE(reorderedResult.status, 202);
    QCOMPARE(reorderedResult.json.value(QStringLiteral("commandId")).toString(), commandId);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Une seule exécution réelle et la commande est bien terminée.
    QVERIFY(waitCommandStatus(server, commandId, QStringLiteral("done")));
    QVERIFY(waitFor([&fake]() { return fake.applyCommandRequests == 1; }));
    QTest::qWait(250);
    QCOMPARE(fake.applyCommandRequests, 1);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);
}

// ID-02 : même clé avec un autre corps -> 409 idempotency_conflict.
void TestApiIdempotency::testId02ConflitAutreCorps()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    IdempotencyServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const QString key = QStringLiteral("cmd-cle-0002");
    const QJsonObject body = commandBody(QStringLiteral("salon-lampe-01"),
                                         QStringLiteral("setLevel"),
                                         QJsonObject{ { QStringLiteral("level"), 40 } },
                                         1000);
    const HttpResult first = server.postCommand(body, key);
    QCOMPARE(first.status, 202);
    const QString commandId = first.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(!commandId.isEmpty());

    const QJsonObject otherBody = commandBody(QStringLiteral("salon-lampe-01"),
                                              QStringLiteral("setLevel"),
                                              QJsonObject{ { QStringLiteral("level"), 30 } },
                                              1000);
    const HttpResult conflict = server.postCommand(otherBody, key);
    QCOMPARE(conflict.status, 409);
    QCOMPARE(errorCode(conflict.json), QStringLiteral("idempotency_conflict"));
    QCOMPARE(errorMessage(conflict.json),
             QStringLiteral("Même clé d'idempotence avec un autre corps"));
    QVERIFY(!conflict.json.value(QStringLiteral("requestId")).toString().isEmpty());
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    QVERIFY(waitCommandStatus(server, commandId, QStringLiteral("done")));
    QVERIFY(waitFor([&fake]() { return fake.applyCommandRequests == 1; }));
    QTest::qWait(200);
    QCOMPARE(fake.applyCommandRequests, 1);
}

// ID-03 : la clé est gardée 1 h (même réponse, aucune exécution), puis
// expirée après 24 h.
void TestApiIdempotency::testId03ConservationUneHeureEtExpiration()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    IdempotencyServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const QDateTime start =
        QDateTime::fromString(QStringLiteral("2026-12-21T08:00:00Z"), Qt::ISODate);
    QVERIFY(start.isValid());
    QDateTime current = start;
    server.module.commandController()->idempotencyStore()->setClock(
        [&current]() { return current; });

    const QString key = QStringLiteral("cmd-cle-0003");
    const QJsonObject body = commandBody(QStringLiteral("salon-lampe-01"),
                                         QStringLiteral("setLevel"),
                                         QJsonObject{ { QStringLiteral("level"), 45 } },
                                         1000);
    const HttpResult first = server.postCommand(body, key);
    QCOMPARE(first.status, 202);
    const QString commandId = first.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(!commandId.isEmpty());
    QCOMPARE(server.module.commandController()->idempotencyStore()->size(), 1);

    QVERIFY(waitCommandStatus(server, commandId, QStringLiteral("done")));
    QVERIFY(waitFor([&fake]() { return fake.applyCommandRequests == 1; }));

    // 1 h plus tard : même réponse, aucune seconde exécution.
    current = start.addSecs(3600);
    const HttpResult replay = server.postCommand(body, key);
    QCOMPARE(replay.status, 202);
    QCOMPARE(replay.json.value(QStringLiteral("commandId")).toString(), commandId);
    QVERIFY(replay.json == first.json);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);
    QTest::qWait(200);
    QCOMPARE(fake.applyCommandRequests, 1);
    QCOMPARE(server.module.commandController()->idempotencyStore()->size(), 1);

    // 25 h plus tard : la clé est expirée ; même corps crée une nouvelle commande.
    current = start.addSecs(25 * 3600);
    const HttpResult expiredReplay = server.postCommand(body, key);
    QCOMPARE(expiredReplay.status, 202);
    const QString newCommandId =
        expiredReplay.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(!newCommandId.isEmpty());
    QVERIFY(newCommandId != commandId);
    QCOMPARE(server.module.commandManager()->commandCount(), 2);
    QCOMPARE(server.module.commandController()->idempotencyStore()->size(), 1);
}

// ID-04 : même commande avec deux clés différentes -> deux commandes
// distinctes ; si l'appareil est occupé, 409 device_busy.
void TestApiIdempotency::testId04DeuxClesDistinctes()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    IdempotencyServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const QString keyA = QStringLiteral("cmd-cle-0004a");
    const QString keyB = QStringLiteral("cmd-cle-0004b");
    const QString keyC = QStringLiteral("cmd-cle-0004c");

    const QJsonObject slowBody = commandBody(QStringLiteral("salon-volet-01"),
                                             QStringLiteral("setPosition"),
                                             QJsonObject{ { QStringLiteral("position"), 30 } },
                                             1500);
    const HttpResult first = server.postCommand(slowBody, keyA);
    QCOMPARE(first.status, 202);
    const QString firstId = first.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(!firstId.isEmpty());

    // Autre clé sur le même appareil pendant l'exécution : pas un rejeu.
    const QJsonObject otherSlowBody = commandBody(
        QStringLiteral("salon-volet-01"), QStringLiteral("setPosition"),
        QJsonObject{ { QStringLiteral("position"), 20 } }, 1500);
    const HttpResult busy = server.postCommand(otherSlowBody, keyB);
    QCOMPARE(busy.status, 409);
    QCOMPARE(errorCode(busy.json), QStringLiteral("device_busy"));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Autre clé sur un autre appareil : seconde commande distincte.
    const QJsonObject lampBody = commandBody(QStringLiteral("salon-lampe-02"),
                                             QStringLiteral("on"));
    const HttpResult second = server.postCommand(lampBody, keyC);
    QCOMPARE(second.status, 202);
    const QString secondId = second.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(!secondId.isEmpty());
    QVERIFY(secondId != firstId);
    QCOMPARE(server.module.commandManager()->commandCount(), 2);
    // Deux commandes acceptées et la réponse 409 device_busy de la clé B.
    QCOMPARE(server.module.commandController()->idempotencyStore()->size(), 3);
}

// ID-05 : couper la connexion client juste après l'envoi, puis rejouer avec
// la même clé -> commande retrouvée, aucun doublon.
void TestApiIdempotency::testId05CoupureClientEtRejeu()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    IdempotencyServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const QString key = QStringLiteral("cmd-cle-0005");
    const QJsonObject body = commandBody(QStringLiteral("salon-lampe-01"),
                                         QStringLiteral("setLevel"),
                                         QJsonObject{ { QStringLiteral("level"), 35 } },
                                         1000);
    const bool sent = rawPostAndAbort(server.port, QByteArrayLiteral("/api/v1/commands"),
                                      jsonBody(body), server.pilotageHeaders(key),
                                      [&server]() {
                                          return server.module.commandManager()->commandCount() == 1;
                                      });
    QVERIFY(sent);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Rejeu après la coupure : la commande est retrouvée par la clé.
    const HttpResult replay = server.postCommand(body, key);
    QCOMPARE(replay.status, 202);
    const QString commandId = replay.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(commandId.startsWith(QStringLiteral("cmd_")));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);
    QVERIFY(waitCommandStatus(server, commandId, QStringLiteral("done")));
    QVERIFY(waitFor([&fake]() { return fake.applyCommandRequests == 1; }));
    QTest::qWait(200);
    QCOMPARE(fake.applyCommandRequests, 1);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);
}

// ID-06 : clé trop courte (moins de 8 caractères) -> 422 validation_failed.
void TestApiIdempotency::testId06CleTropCourte()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    IdempotencyServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const QJsonObject body = commandBody(QStringLiteral("salon-lampe-01"),
                                         QStringLiteral("on"));
    const HttpResult result = server.postCommand(body, QStringLiteral("court"));
    QCOMPARE(result.status, 422);
    QCOMPARE(errorCode(result.json), QStringLiteral("validation_failed"));
    QCOMPARE(errorMessage(result.json), QStringLiteral("Requête invalide"));
    QVERIFY(errorDetails(result.json).contains(QStringLiteral("Idempotency-Key")));
    QCOMPARE(server.module.commandManager()->commandCount(), 0);
    QCOMPARE(fake.applyCommandRequests, 0);
    QVERIFY(server.module.commandController()->idempotencyStore()->size() == 0);
}

// ID-07 : même clé sur deux clients (deux jetons) -> chaque jeton a sa propre
// commande, aucune collision.
void TestApiIdempotency::testId07DeuxJetonsMemeCle()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    IdempotencyServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const QString key = QStringLiteral("cmd-cle-0007");
    const QJsonObject body1 = commandBody(QStringLiteral("salon-lampe-01"),
                                          QStringLiteral("setLevel"),
                                          QJsonObject{ { QStringLiteral("level"), 20 } },
                                          1000);
    const QJsonObject body2 = commandBody(QStringLiteral("salon-lampe-02"),
                                          QStringLiteral("setLevel"),
                                          QJsonObject{ { QStringLiteral("level"), 70 } },
                                          1000);

    const Headers headers1 = server.headersForToken(server.pilotageToken, key);
    const Headers headers2 = server.headersForToken(server.pilotageToken2, key);

    const HttpResult first = server.postCommand(body1, QString(), headers1);
    QCOMPARE(first.status, 202);
    const QString firstId = first.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(!firstId.isEmpty());

    const HttpResult second = server.postCommand(body2, QString(), headers2);
    QCOMPARE(second.status, 202);
    const QString secondId = second.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(!secondId.isEmpty());
    QVERIFY(secondId != firstId);
    QCOMPARE(server.module.commandManager()->commandCount(), 2);
    QVERIFY(server.module.commandController()->idempotencyStore()->size() == 2);

    // Chaque jeton retrouve sa propre commande.
    const HttpResult replay1 = server.postCommand(body1, QString(), headers1);
    QCOMPARE(replay1.status, 202);
    QCOMPARE(replay1.json.value(QStringLiteral("commandId")).toString(), firstId);
    QVERIFY(replay1.json == first.json);

    const HttpResult replay2 = server.postCommand(body2, QString(), headers2);
    QCOMPARE(replay2.status, 202);
    QCOMPARE(replay2.json.value(QStringLiteral("commandId")).toString(), secondId);
    QVERIFY(replay2.json == second.json);

    // Le corps de l'autre client avec la même clé donne un conflit local au jeton.
    const HttpResult conflict = server.postCommand(body2, QString(), headers1);
    QCOMPARE(conflict.status, 409);
    QCOMPARE(errorCode(conflict.json), QStringLiteral("idempotency_conflict"));
    QCOMPARE(server.module.commandManager()->commandCount(), 2);
}

// ID-08 : une clé déjà acceptée par un jeton ne contourne jamais l'état
// d'occupation d'un autre jeton. L'autre jeton avec la même clé texte passe
// par le contrôle normal et reçoit 409 device_busy ; le rejeu du premier
// jeton garde sa réponse d'origine sans nouvelle exécution.
void TestApiIdempotency::testId08AutreJetonNeContournePasOccupation()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    IdempotencyServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const QString key = QStringLiteral("cmd-cle-0008");
    const QJsonObject body = commandBody(QStringLiteral("salon-volet-01"),
                                         QStringLiteral("setPosition"),
                                         QJsonObject{ { QStringLiteral("position"), 30 } },
                                         1500);

    // Jeton A : la commande est acceptée et l'appareil devient occupé.
    const HttpResult first = server.postCommand(body, key);
    QCOMPARE(first.status, 202);
    const QString commandIdA = first.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(!commandIdA.isEmpty());
    QCOMPARE(server.module.commandManager()->commandCount(), 1);
    QVERIFY(server.module.commandManager()->isDeviceBusy(QStringLiteral("salon-volet-01")));

    // Jeton B : même clé texte, même corps. Sa clé est distincte de celle du
    // jeton A : il ne reçoit pas la réponse du jeton A et voit l'appareil
    // occupé (409 device_busy).
    const Headers headersB = server.headersForToken(server.pilotageToken2, key);
    const HttpResult otherToken = server.postCommand(body, QString(), headersB);
    QCOMPARE(otherToken.status, 409);
    QCOMPARE(errorCode(otherToken.json), QStringLiteral("device_busy"));
    QCOMPARE(errorMessage(otherToken.json),
             QStringLiteral("Appareil occupé par une commande en cours"));
    QVERIFY(otherToken.json.value(QStringLiteral("commandId")).toString().isEmpty());
    QCOMPARE(server.module.commandManager()->commandCount(), 1);
    QVERIFY(server.module.commandManager()->isDeviceBusy(QStringLiteral("salon-volet-01")));

    // Le jeton B rejoue sa propre clé : même statut et même corps que la
    // première réponse 409, aucun contournement de l'occupation.
    const HttpResult otherTokenReplay = server.postCommand(body, QString(), headersB);
    QCOMPARE(otherTokenReplay.status, 409);
    QCOMPARE(otherTokenReplay.raw, otherToken.raw);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Le jeton A rejoue sa clé : réponse d'origine exacte, aucune nouvelle
    // exécution, l'appareil reste occupé par sa commande.
    const HttpResult replayA = server.postCommand(body, key);
    QCOMPARE(replayA.status, 202);
    QCOMPARE(replayA.raw, first.raw);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);
    QVERIFY(server.module.commandManager()->isDeviceBusy(QStringLiteral("salon-volet-01")));

    QVERIFY(waitFor([&fake]() { return fake.applyCommandRequests == 1; }));
    QTest::qWait(150);
    QCOMPARE(fake.applyCommandRequests, 1);
}

// ID-09 : la réponse rejouée conserve exactement le statut et le corps
// d'origine, octet pour octet, pour un succès comme pour une erreur.
void TestApiIdempotency::testId09RejeuStatutEtCorpsExacts()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    IdempotencyServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    // Succès 202 : même statut et même corps brut.
    const QString successKey = QStringLiteral("cmd-cle-0009a");
    const QJsonObject successBody = commandBody(QStringLiteral("salon-lampe-01"),
                                                QStringLiteral("setLevel"),
                                                QJsonObject{ { QStringLiteral("level"), 40 } },
                                                1000);
    const HttpResult success = server.postCommand(successBody, successKey);
    QCOMPARE(success.status, 202);
    const QString successId = success.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(!successId.isEmpty());
    const HttpResult successReplay = server.postCommand(successBody, successKey);
    QCOMPARE(successReplay.status, 202);
    QCOMPARE(successReplay.raw, success.raw);
    QCOMPARE(successReplay.json.value(QStringLiteral("commandId")).toString(), successId);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Erreur 404 : le statut et le corps d'origine (avec son requestId) sont
    // conservés exactement au rejeu.
    const QString errorKey = QStringLiteral("cmd-cle-0009b");
    const QJsonObject unknownBody = commandBody(QStringLiteral("appareil-inconnu"),
                                                QStringLiteral("on"));
    const HttpResult error = server.postCommand(unknownBody, errorKey);
    QCOMPARE(error.status, 404);
    QCOMPARE(errorCode(error.json), QStringLiteral("not_found"));
    const QString errorRequestId =
        error.json.value(QStringLiteral("requestId")).toString();
    QVERIFY(!errorRequestId.isEmpty());
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    const HttpResult errorReplay = server.postCommand(unknownBody, errorKey);
    QCOMPARE(errorReplay.status, 404);
    QCOMPARE(errorReplay.raw, error.raw);
    QCOMPARE(errorReplay.json.value(QStringLiteral("requestId")).toString(), errorRequestId);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Autre corps avec cette clé déjà vue : conflit, pas une nouvelle action.
    const QJsonObject otherBody = commandBody(QStringLiteral("salon-lampe-02"),
                                              QStringLiteral("on"));
    const HttpResult conflict = server.postCommand(otherBody, errorKey);
    QCOMPARE(conflict.status, 409);
    QCOMPARE(errorCode(conflict.json), QStringLiteral("idempotency_conflict"));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);
}

// Rejeu et conflit sur un lot : même commandId, une seule exécution par
// élément.
void TestApiIdempotency::testLotRejeuEtConflit()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    IdempotencyServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const QString key = QStringLiteral("batch-cle-0001");
    QJsonObject body;
    body.insert(QStringLiteral("items"), QJsonArray{
        QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                     { QStringLiteral("action"), QStringLiteral("on") } },
        QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-02") },
                     { QStringLiteral("action"), QStringLiteral("on") } } });
    body.insert(QStringLiteral("mode"), QStringLiteral("parallel"));

    const HttpResult first = server.postBatch(body, key);
    QCOMPARE(first.status, 202);
    const QString batchId = first.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(batchId.startsWith(QStringLiteral("cmd_")));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    const HttpResult replay = server.postBatch(body, key);
    QCOMPARE(replay.status, 202);
    QCOMPARE(replay.json.value(QStringLiteral("commandId")).toString(), batchId);
    QVERIFY(replay.json == first.json);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    QJsonObject otherBody;
    otherBody.insert(QStringLiteral("items"), QJsonArray{
        QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                     { QStringLiteral("action"), QStringLiteral("off") } } });
    otherBody.insert(QStringLiteral("mode"), QStringLiteral("parallel"));
    const HttpResult conflict = server.postBatch(otherBody, key);
    QCOMPARE(conflict.status, 409);
    QCOMPARE(errorCode(conflict.json), QStringLiteral("idempotency_conflict"));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    QVERIFY(waitCommandStatus(server, batchId, QStringLiteral("done")));
    QVERIFY(waitFor([&fake]() { return fake.applyCommandRequests == 2; }));
    QTest::qWait(250);
    QCOMPARE(fake.applyCommandRequests, 2);
}

QTEST_MAIN(TestApiIdempotency)
#include "test_api_idempotency.moc"
