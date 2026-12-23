#include "ApiConfig.h"
#include "ApiModule.h"
#include "EventBus.h"
#include "JsonFileStore.h"
#include "NetworkAdapter.h"
#include "ServiceRegistry.h"
#include "TokenController.h"
#include "TokenStore.h"
#include "WsHub.h"
#include "WsTicketStore.h"

#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QtTest/QtTest>

#include <memory>
#include <vector>

// ═══════════════════════════════════════════════════════
//  test_api_ws — T-18 : tests d'intégration WebSocket de l'étape 2.
//  Un vrai ApiModule (HTTP + WebSocket) est démarré pour chaque cas.
//  Cas couverts (api-v1-tests.md §3.4 et §3.2) :
//    WS-01, WS-02, WS-03, WS-04, WS-05, WS-06, WS-07,
//    WS-08, WS-09, WS-10, WS-11, WS-12, WS-15,
//    JT-08, JT-09, JT-10, JT-11, JT-12, JT-13.
//  CM-18 et CM-18-EVT (carte réseau, T-16) sont couverts par
//  testCm18CarteReseau. WS-13 et WS-14 sont manuels (T-40).
// ═══════════════════════════════════════════════════════

namespace {

struct HttpResult {
    int status = 0;
    QByteArray contentType;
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
        result.contentType = reply->rawHeader("Content-Type");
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
    return json.value(QStringLiteral("error"))
        .toObject()
        .value(QStringLiteral("code"))
        .toString();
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

bool waitFor(const std::function<bool()> &predicate, int timeoutMs = 3000)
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

// Résumé local d'état côté client : le snapshot remplace tout l'état,
// chaque state.changed met à jour l'appareil concerné.
struct ClientState {
    QMap<QString, bool> deviceOn;
    QJsonObject snapshotData;

    void applySnapshot(const QJsonObject &snapshot)
    {
        deviceOn.clear();
        snapshotData = snapshot.value(QStringLiteral("data")).toObject();
        const QJsonArray devices = snapshotData.value(QStringLiteral("house"))
                                       .toObject()
                                       .value(QStringLiteral("devices"))
                                       .toArray();
        for (const QJsonValue &value : devices) {
            const QJsonObject device = value.toObject();
            deviceOn.insert(device.value(QStringLiteral("deviceId")).toString(),
                            device.value(QStringLiteral("state"))
                                .toObject()
                                .value(QStringLiteral("on"))
                                .toBool());
        }
    }

    void applyEvent(const QJsonObject &event)
    {
        if (event.value(QStringLiteral("type")).toString() != QLatin1String("state.changed"))
            return;
        const QString topic = event.value(QStringLiteral("topic")).toString();
        if (!topic.startsWith(QLatin1String("device:")))
            return;
        deviceOn.insert(topic.mid(7), event.value(QStringLiteral("data"))
                                          .toObject()
                                          .value(QStringLiteral("on"))
                                          .toBool());
    }
};

struct WsClient {
    QWebSocket socket;
    QList<QJsonObject> messages;
    QList<qint64> pingTimesMs;
    QElapsedTimer elapsed;
    bool connected = false;
    bool disconnected = false;
    bool autoPong = true;
    int closeCode = 0;
    QString closeReason;
    QString lastError;
    QList<QJsonObject> appliedEvents;
    ClientState state;

    WsClient()
    {
        QObject::connect(&socket, &QWebSocket::connected, &socket,
                         [this]() { connected = true; });
        QObject::connect(&socket, &QWebSocket::disconnected, &socket, [this]() {
            disconnected = true;
            closeCode = static_cast<int>(socket.closeCode());
            closeReason = socket.closeReason();
        });
        QObject::connect(&socket, &QWebSocket::errorOccurred, &socket,
                         [this](QAbstractSocket::SocketError) { lastError = socket.errorString(); });
        QObject::connect(&socket, &QWebSocket::textMessageReceived, &socket,
                         [this](const QString &text) {
                             const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
                             if (!document.isObject())
                                 return;
                             const QJsonObject message = document.object();
                             messages.append(message);
                             const QString type =
                                 message.value(QStringLiteral("type")).toString();
                             if (type == QLatin1String("ping")) {
                                 pingTimesMs.append(elapsed.isValid() ? elapsed.elapsed() : 0);
                                 QJsonObject pong;
                                 pong.insert(QStringLiteral("type"), QStringLiteral("pong"));
                                 if (message.contains(QStringLiteral("id")))
                                     pong.insert(QStringLiteral("id"),
                                                 message.value(QStringLiteral("id")));
                                 if (autoPong)
                                     sendJson(pong);
                             } else if (type == QLatin1String("snapshot")) {
                                 state.applySnapshot(message);
                             } else if (message.contains(QStringLiteral("topic"))
                                        && type != QLatin1String("resync.required")) {
                                 appliedEvents.append(message);
                                 state.applyEvent(message);
                             }
                         });
    }

    void open(quint16 port, const QString &path, const QString &ticket)
    {
        QUrl url;
        url.setScheme(QStringLiteral("ws"));
        url.setHost(QStringLiteral("127.0.0.1"));
        url.setPort(port);
        url.setPath(path);
        if (!ticket.isNull()) {
            QUrlQuery query;
            query.addQueryItem(QStringLiteral("ticket"), ticket);
            url.setQuery(query);
        }
        elapsed.start();
        socket.open(url);
    }

    bool waitConnected(int timeoutMs = 3000)
    {
        return waitFor([this]() { return connected; }, timeoutMs);
    }

    bool waitDisconnected(int timeoutMs = 3000)
    {
        return waitFor([this]() { return disconnected; }, timeoutMs);
    }

    void sendJson(const QJsonObject &object)
    {
        socket.sendTextMessage(
            QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    }

    void sendHello(const QJsonArray &topics)
    {
        QJsonObject hello;
        hello.insert(QStringLiteral("type"), QStringLiteral("hello"));
        hello.insert(QStringLiteral("topics"), topics);
        sendJson(hello);
    }

    void sendHelloSince(qint64 since, const QJsonArray &topics)
    {
        QJsonObject hello;
        hello.insert(QStringLiteral("type"), QStringLiteral("hello"));
        hello.insert(QStringLiteral("since"), since);
        hello.insert(QStringLiteral("topics"), topics);
        sendJson(hello);
    }

    int countOfType(const QString &type) const
    {
        int count = 0;
        for (const QJsonObject &message : messages) {
            if (message.value(QStringLiteral("type")).toString() == type)
                ++count;
        }
        return count;
    }

    QJsonObject firstOfType(const QString &type) const
    {
        for (const QJsonObject &message : messages) {
            if (message.value(QStringLiteral("type")).toString() == type)
                return message;
        }
        return QJsonObject();
    }

    QList<QJsonObject> allOfType(const QString &type) const
    {
        QList<QJsonObject> result;
        for (const QJsonObject &message : messages) {
            if (message.value(QStringLiteral("type")).toString() == type)
                result.append(message);
        }
        return result;
    }

    bool waitSnapshot(int timeoutMs = 3000)
    {
        return waitFor([this]() { return countOfType(QStringLiteral("snapshot")) > 0; },
                       timeoutMs);
    }

    QList<qint64> eventSeqs() const
    {
        QList<qint64> seqs;
        for (const QJsonObject &event : appliedEvents)
            seqs.append(event.value(QStringLiteral("seq")).toVariant().toLongLong());
        return seqs;
    }
};

// Faux service réseau existant : même protocole WebSocket que
// python/network/network_map_service.py (ready, action get_topology).
struct FakeNetworkService {
    QWebSocketServer server{ QStringLiteral("fake-network"), QWebSocketServer::NonSecureMode };
    QList<QWebSocket *> sockets;
    QJsonArray nodes;
    QJsonArray links;
    QUrl url;
    int requests = 0;

    ~FakeNetworkService() { server.close(); }

    void send(QWebSocket *ws, const QJsonObject &object)
    {
        if (!ws || ws->state() != QAbstractSocket::ConnectedState)
            return;
        ws->sendTextMessage(
            QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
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
                                        QStringLiteral("network_map") },
                                      { QStringLiteral("version"), QStringLiteral("v2") } });
                QObject::connect(ws, &QWebSocket::textMessageReceived, ws,
                                 [this, ws](const QString &text) {
                                     const QJsonDocument document =
                                         QJsonDocument::fromJson(text.toUtf8());
                                     if (!document.isObject())
                                         return;
                                     const QString action =
                                         document.object().value(QStringLiteral("action")).toString();
                                     if (action == QLatin1String("ping")) {
                                         send(ws, QJsonObject{ { QStringLiteral("type"),
                                                                 QStringLiteral("pong") } });
                                         return;
                                     }
                                     ++requests;
                                     if (action == QLatin1String("get_topology")) {
                                         send(ws, QJsonObject{
                                                       { QStringLiteral("ok"), true },
                                                       { QStringLiteral("data"),
                                                         QJsonObject{
                                                             { QStringLiteral("nodes"), nodes },
                                                             { QStringLiteral("links"), links } } } });
                                         return;
                                     }
                                     send(ws, QJsonObject{ { QStringLiteral("ok"), false },
                                                           { QStringLiteral("error"),
                                                             QStringLiteral("action inconnue") } });
                                 });
            }
        });
        return true;
    }
};

struct Step2Server {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString configPath;
    QString adminToken;
    QString adminTokenId;
    QString lectureToken;
    QString lectureTokenId;

    ~Step2Server() { module.stop(); }

    QString tokensFilePath() const { return temp.filePath(QStringLiteral("tokens.json")); }
    Headers adminHeaders() const { return bearerHeaders(adminToken); }
    Headers lectureHeaders() const { return bearerHeaders(lectureToken); }

    bool start(const QUrl &networkUrl = QUrl())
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
        storage.insert(QStringLiteral("tokensFile"), tokensFilePath());
        root.insert(QStringLiteral("storage"), storage);
        configPath = temp.filePath(QStringLiteral("api.json"));
        if (!JsonFileStore::writeObject(configPath, root, &error))
            return false;

        module.setServiceRegistry(&registry);
        if (networkUrl.isValid() && !networkUrl.isEmpty())
            module.setNetworkUrl(networkUrl);
        if (!module.start(configPath) || module.port() != port)
            return false;

        TokenStore *store = module.tokenStore();
        const TokenStore::IssueResult admin = store->issueToken(
            QStringLiteral("PC admin"), QStringLiteral("desktop"),
            QStringLiteral("administration"), QStringLiteral("ws-admin"));
        const TokenStore::IssueResult lecture = store->issueToken(
            QStringLiteral("Platine entree"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("ws-platine"));
        if (!admin.ok || !lecture.ok)
            return false;
        adminToken = admin.plainToken;
        adminTokenId = admin.token.tokenId;
        lectureToken = lecture.plainToken;
        lectureTokenId = lecture.token.tokenId;
        return true;
    }

    HttpResult requestTicket(const QString &token, int *status = nullptr)
    {
        const HttpResult result = httpRequest(port, QByteArrayLiteral("POST"),
                                              QStringLiteral("/api/v1/ws-tickets"),
                                              QByteArray(), bearerHeaders(token));
        if (status)
            *status = result.status;
        return result;
    }

    QString issueTicket(const QString &token, int *status = nullptr)
    {
        const HttpResult result = requestTicket(token, status);
        if (result.status != 201)
            return QString();
        return result.json.value(QStringLiteral("ticket")).toString();
    }

    HttpResult patchToken(const QString &tokenId, const QJsonObject &body)
    {
        return httpRequest(port, QByteArrayLiteral("PATCH"),
                           QStringLiteral("/api/v1/tokens/") + tokenId, jsonBody(body),
                           adminHeaders());
    }

    HttpResult deleteToken(const QString &tokenId)
    {
        return httpRequest(port, QByteArrayLiteral("DELETE"),
                           QStringLiteral("/api/v1/tokens/") + tokenId, QByteArray(),
                           adminHeaders());
    }

    TokenStore::IssueResult issueDevice(const QString &name, const QString &role,
                                        const QString &deviceId)
    {
        return module.tokenStore()->issueToken(name, QStringLiteral("mobile"), role, deviceId);
    }
};

bool connectState(WsClient &client, Step2Server &server, const QString &ticket)
{
    client.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
    return client.waitConnected();
}

bool connectAndHello(WsClient &client,
                     Step2Server &server,
                     const QString &ticket,
                     const QJsonArray &topics)
{
    if (!connectState(client, server, ticket))
        return false;
    client.sendHello(topics);
    return client.waitSnapshot();
}

} // namespace

class TestApiWs : public QObject
{
    Q_OBJECT

private slots:
    void testWs01SnapshotEtEvenements();
    void testWs02TicketAbsentOuInvalide();
    void testWs03EtWs04RoutageEtFiltre();
    void testWs05WebsocketVoix();
    void testWs06Reconnexion10s();
    void testWs07ResyncEtatSur();
    void testWs08EtWs10BattementDeCoeur();
    void testWs11MessagesInvalides();
    void testWs12ClientLent();
    void testWs15LimiteSessions();
    void testJt08Jt09Jt10CoupeSessions();
    void testJt11Jt12Jt13Tickets();
    void testCm18CarteReseau();
};

// WS-01 : ticket valide, hello topics ["house","status"] -> snapshot avec
// seq, puis événements. Le ticket est créé par POST /api/v1/ws-tickets.
void TestApiWs::testWs01SnapshotEtEvenements()
{
    Step2Server server;
    QVERIFY(server.start());

    // Sans jeton : 401. Avec lecture : 201 {ticket, expiresIn:30}.
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("POST"),
                         QStringLiteral("/api/v1/ws-tickets"))
                 .status,
             401);
    int status = 0;
    const HttpResult ticketResult = server.requestTicket(server.lectureToken, &status);
    QCOMPARE(status, 201);
    QVERIFY(ticketResult.contentType.startsWith("application/json"));
    const QString ticket = ticketResult.json.value(QStringLiteral("ticket")).toString();
    QVERIFY(ticket.startsWith(QStringLiteral("wst_")));
    QCOMPARE(ticketResult.json.value(QStringLiteral("expiresIn")).toInt(), 30);
    QVERIFY(!ticketResult.raw.contains(server.lectureToken.toUtf8()));

    WsClient client;
    client.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
    QVERIFY(client.waitConnected());
    client.sendHello(QJsonArray{ QStringLiteral("house"), QStringLiteral("status") });
    QVERIFY(client.waitSnapshot());

    const QJsonObject snapshot = client.firstOfType(QStringLiteral("snapshot"));
    QCOMPARE(client.messages.first().value(QStringLiteral("type")).toString(),
             QStringLiteral("snapshot"));
    QVERIFY(snapshot.value(QStringLiteral("seq")).isDouble());
    QVERIFY(QDateTime::fromString(snapshot.value(QStringLiteral("ts")).toString(), Qt::ISODate)
                .isValid());
    QCOMPARE(snapshot.value(QStringLiteral("topics")).toArray(),
             QJsonArray({ QStringLiteral("house"), QStringLiteral("status") }));
    const QJsonObject data = snapshot.value(QStringLiteral("data")).toObject();
    QVERIFY(data.value(QStringLiteral("house")).toObject().value(QStringLiteral("devices")).isArray());
    QVERIFY(data.value(QStringLiteral("house")).toObject().value(QStringLiteral("rooms")).isArray());
    QVERIFY(data.value(QStringLiteral("house")).toObject().value(QStringLiteral("scenes")).isArray());
    QVERIFY(data.value(QStringLiteral("status")).toObject().contains(QStringLiteral("ready")));
    QVERIFY(data.value(QStringLiteral("status")).toObject().contains(QStringLiteral("subsystems")));

    const qint64 snapshotSeq = snapshot.value(QStringLiteral("seq")).toVariant().toLongLong();
    const EventBus::Event event = server.module.eventBus()->publish(
        QStringLiteral("house"), QStringLiteral("device.updated"),
        QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") } });
    QVERIFY(event.isValid());
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("device.updated")) >= 1;
    }));
    const QJsonObject received = client.firstOfType(QStringLiteral("device.updated"));
    QCOMPARE(received.value(QStringLiteral("topic")).toString(), QStringLiteral("house"));
    QCOMPARE(received.value(QStringLiteral("type")).toString(),
             QStringLiteral("device.updated"));
    QVERIFY(received.value(QStringLiteral("seq")).toVariant().toLongLong() > snapshotSeq);
    QVERIFY(QDateTime::fromString(received.value(QStringLiteral("ts")).toString(), Qt::ISODate)
                .isValid());
    QVERIFY(!client.disconnected);
}

// WS-02 : sans ticket ou avec un ticket invalide -> fermeture 4401, aucun snapshot.
void TestApiWs::testWs02TicketAbsentOuInvalide()
{
    Step2Server server;
    QVERIFY(server.start());

    for (const QString &ticket :
         { QString(), QStringLiteral("wst_inconnu"), QStringLiteral("nimporte_quoi") }) {
        WsClient client;
        client.open(server.port, QStringLiteral("/api/v1/ws"), ticket.isNull() ? QString()
                                                                              : ticket);
        QVERIFY2(client.waitDisconnected(2000), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4401);
        QCOMPARE(client.countOfType(QStringLiteral("snapshot")), 0);
        QVERIFY(client.messages.isEmpty());
    }
    QCOMPARE(server.module.wsHub()->activeSessionCount(), 0);
}

// WS-03 : state.changed routé device:<id> -> house, seq croissant.
// WS-04 : abonné à device:<id> seulement ne reçoit rien d'un autre appareil.
void TestApiWs::testWs03EtWs04RoutageEtFiltre()
{
    Step2Server server;
    QVERIFY(server.start());

    WsClient houseClient;
    const QString houseTicket = server.issueTicket(server.lectureToken);
    QVERIFY(!houseTicket.isEmpty());
    QVERIFY(connectAndHello(houseClient, server, houseTicket,
                            QJsonArray{ QStringLiteral("house"), QStringLiteral("status") }));
    WsClient deviceClient;
    const QString deviceTicket = server.issueTicket(server.lectureToken);
    QVERIFY(!deviceTicket.isEmpty());
    QVERIFY(connectAndHello(deviceClient, server, deviceTicket,
                            QJsonArray{ QStringLiteral("device:salon-lampe-01") }));

    server.module.eventBus()->publish(
        QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), true }, { QStringLiteral("level"), 40 } });
    server.module.eventBus()->publish(
        QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), false }, { QStringLiteral("level"), 0 } });
    server.module.eventBus()->publish(
        QStringLiteral("device:salon-cuisine"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), true } });

    QVERIFY(waitFor([&]() {
        return houseClient.countOfType(QStringLiteral("state.changed")) >= 3
            && deviceClient.countOfType(QStringLiteral("state.changed")) >= 2;
    }));

    const QList<QJsonObject> houseEvents =
        houseClient.allOfType(QStringLiteral("state.changed"));
    QCOMPARE(houseEvents.size(), 3);
    QCOMPARE(houseEvents.at(0).value(QStringLiteral("topic")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(houseEvents.at(0).value(QStringLiteral("seq")).toVariant().toLongLong() + 1,
             houseEvents.at(1).value(QStringLiteral("seq")).toVariant().toLongLong());
    QCOMPARE(houseEvents.at(1).value(QStringLiteral("seq")).toVariant().toLongLong() + 1,
             houseEvents.at(2).value(QStringLiteral("seq")).toVariant().toLongLong());
    QVERIFY(houseClient.state.deviceOn.value(QStringLiteral("salon-lampe-01")) == false);
    QVERIFY(houseClient.state.deviceOn.value(QStringLiteral("salon-cuisine")) == true);

    const QList<QJsonObject> deviceEvents =
        deviceClient.allOfType(QStringLiteral("state.changed"));
    QCOMPARE(deviceEvents.size(), 2);
    for (const QJsonObject &event : deviceEvents) {
        QCOMPARE(event.value(QStringLiteral("topic")).toString(),
                 QStringLiteral("device:salon-lampe-01"));
    }
    QVERIFY(!deviceClient.state.deviceOn.contains(QStringLiteral("salon-cuisine")));

    // subscribe puis unsubscribe sur le client filtré.
    deviceClient.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("subscribe") },
                                       { QStringLiteral("topics"),
                                         QJsonArray{ QStringLiteral("device:salon-cuisine") } } });
    QTest::qWait(50);
    server.module.eventBus()->publish(
        QStringLiteral("device:salon-cuisine"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), false } });
    QVERIFY(waitFor([&deviceClient]() {
        return deviceClient.countOfType(QStringLiteral("state.changed")) >= 3;
    }));
    deviceClient.sendJson(
        QJsonObject{ { QStringLiteral("type"), QStringLiteral("unsubscribe") },
                     { QStringLiteral("topics"),
                       QJsonArray{ QStringLiteral("device:salon-cuisine") } } });
    QTest::qWait(50);
    server.module.eventBus()->publish(
        QStringLiteral("device:salon-cuisine"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), true } });
    QTest::qWait(150);
    QCOMPARE(deviceClient.countOfType(QStringLiteral("state.changed")), 3);
}

// WS-05 : ticket d'état sur le WebSocket voix -> 4403, aucune donnée.
// Un ticket voix sur le WebSocket d'état -> 4401. La propriété complète
// d'une session voix par son jeton est en T-32/T-33.
void TestApiWs::testWs05WebsocketVoix()
{
    Step2Server server;
    QVERIFY(server.start());

    const QString stateTicket = server.issueTicket(server.lectureToken);
    QVERIFY(!stateTicket.isEmpty());
    {
        WsClient client;
        client.open(server.port, QStringLiteral("/api/v1/voice/ws"), stateTicket);
        QVERIFY2(client.waitDisconnected(2000), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4403);
        QVERIFY(client.messages.isEmpty());
    }

    const TokenStore::DeviceToken *lecture =
        server.module.tokenStore()->findById(server.lectureTokenId);
    QVERIFY(lecture != nullptr);
    ApiAuth::Identity identity;
    identity.tokenId = lecture->tokenId;
    identity.deviceName = lecture->deviceName;
    identity.deviceId = lecture->deviceId;
    identity.deviceType = lecture->deviceType;
    identity.role = lecture->role;
    const WsTicketStore::IssueResult voiceTicket =
        server.module.wsTicketStore()->issueVoice(identity, QStringLiteral("vs_autre_platine"));
    QVERIFY(voiceTicket.ok);
    {
        WsClient client;
        client.open(server.port, QStringLiteral("/api/v1/ws"), voiceTicket.ticket);
        QVERIFY2(client.waitDisconnected(2000), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4401);
        QVERIFY(client.messages.isEmpty());
    }
    {
        WsClient client;
        client.open(server.port, QStringLiteral("/api/v1/voice/ws"),
                    QStringLiteral("vct_inconnu"));
        QVERIFY2(client.waitDisconnected(2000), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4401);
        QVERIFY(client.messages.isEmpty());
    }
}

// WS-06 : coupure de 10 s, reconnexion avec since -> événements manquants
// rejoués dans l'ordre, aucun doublon, seq continu, état client juste.
void TestApiWs::testWs06Reconnexion10s()
{
    Step2Server server;
    QVERIFY(server.start());
    EventBus *bus = server.module.eventBus();
    QDateTime clock = QDateTime(QDate(2026, 12, 21), QTime(8, 0, 0), Qt::UTC);
    bus->setClock([&clock]() { return clock; });

    WsClient first;
    const QString ticket1 = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket1.isEmpty());
    QVERIFY(connectAndHello(
        first, server, ticket1,
        QJsonArray{ QStringLiteral("house"), QStringLiteral("status") }));

    bus->publish(QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
                 QJsonObject{ { QStringLiteral("on"), true } });
    QVERIFY(waitFor([&first]() {
        return first.countOfType(QStringLiteral("state.changed")) >= 1;
    }));
    qint64 lastSeq = first.firstOfType(QStringLiteral("state.changed"))
                         .value(QStringLiteral("seq"))
                         .toVariant()
                         .toLongLong();
    QCOMPARE(lastSeq, qint64(1));
    QVERIFY(first.state.deviceOn.value(QStringLiteral("salon-lampe-01")) == true);

    // Coupure réseau du client.
    first.socket.close();
    QVERIFY(first.waitDisconnected(2000));
    QVERIFY(waitFor([&server]() {
        return server.module.wsHub()->activeSessionCount() == 0;
    }));

    // 10 s sans liaison : 3 événements publiés.
    clock = clock.addSecs(2);
    bus->publish(QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
                 QJsonObject{ { QStringLiteral("on"), false } });
    clock = clock.addSecs(3);
    bus->publish(QStringLiteral("house"), QStringLiteral("device.updated"),
                 QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") } });
    clock = clock.addSecs(5);
    bus->publish(QStringLiteral("device:salon-cuisine"), QStringLiteral("state.changed"),
                 QJsonObject{ { QStringLiteral("on"), true } });
    QCOMPARE(bus->lastSeq(), quint64(4));

    WsClient second;
    const QString ticket2 = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket2.isEmpty());
    QVERIFY(connectState(second, server, ticket2));
    second.sendHelloSince(lastSeq, QJsonArray{ QStringLiteral("house"),
                                               QStringLiteral("status") });
    QVERIFY(waitFor([&second]() { return second.appliedEvents.size() >= 3; }));

    QCOMPARE(second.countOfType(QStringLiteral("snapshot")), 0);
    QCOMPARE(second.countOfType(QStringLiteral("resync.required")), 0);
    QCOMPARE(second.eventSeqs(), QList<qint64>({ 2, 3, 4 }));
    QCOMPARE(second.appliedEvents.at(0).value(QStringLiteral("topic")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(second.appliedEvents.at(1).value(QStringLiteral("topic")).toString(),
             QStringLiteral("house"));
    QCOMPARE(second.appliedEvents.at(2).value(QStringLiteral("topic")).toString(),
             QStringLiteral("device:salon-cuisine"));
    QCOMPARE(second.state.deviceOn.value(QStringLiteral("salon-lampe-01")), false);
    QCOMPARE(second.state.deviceOn.value(QStringLiteral("salon-cuisine")), true);

    // Le direct reprend : seq 5, ordre continu, aucun doublon.
    const EventBus::Event live =
        bus->publish(QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
                     QJsonObject{ { QStringLiteral("on"), true } });
    QCOMPARE(live.seq, quint64(5));
    QVERIFY(waitFor([&second]() { return second.appliedEvents.size() >= 4; }));
    QCOMPARE(second.eventSeqs(), QList<qint64>({ 2, 3, 4, 5 }));
    QCOMPARE(second.state.deviceOn.value(QStringLiteral("salon-lampe-01")), true);
    QCOMPARE(second.countOfType(QStringLiteral("snapshot")), 0);
}

// WS-07 : absence de plus de 5 min, reconnexion avec since -> snapshot
// complet puis resync.required ; le client remplace son état sans redemander
// de snapshot. Un since futur suit le même chemin.
void TestApiWs::testWs07ResyncEtatSur()
{
    Step2Server server;
    QVERIFY(server.start());
    EventBus *bus = server.module.eventBus();
    QDateTime clock = QDateTime(QDate(2026, 12, 21), QTime(8, 0, 0), Qt::UTC);
    bus->setClock([&clock]() { return clock; });

    bool lampOn = false;
    server.module.wsHub()->setSnapshotProvider(
        [&lampOn](const QStringList &topics, const ApiAuth::Identity &, const QString &) {
            QJsonObject data;
            for (const QString &topic : topics) {
                if (topic == QLatin1String("house")) {
                    const QJsonObject lamp{
                        { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                        { QStringLiteral("state"),
                          QJsonObject{ { QStringLiteral("on"), lampOn } } },
                    };
                    data.insert(topic,
                                QJsonObject{ { QStringLiteral("devices"), QJsonArray{ lamp } },
                                             { QStringLiteral("rooms"), QJsonArray() },
                                             { QStringLiteral("scenes"), QJsonArray() } });
                } else if (topic == QLatin1String("status")) {
                    data.insert(topic, QJsonObject{ { QStringLiteral("ready"), true },
                                                    { QStringLiteral("subsystems"), QJsonArray() } });
                } else {
                    data.insert(topic, QJsonObject());
                }
            }
            return data;
        });

    WsClient first;
    const QString ticket1 = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket1.isEmpty());
    QVERIFY(connectAndHello(
        first, server, ticket1,
        QJsonArray{ QStringLiteral("house"), QStringLiteral("status") }));
    QCOMPARE(first.state.deviceOn.value(QStringLiteral("salon-lampe-01")), false);

    bus->publish(QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
                 QJsonObject{ { QStringLiteral("on"), true } });
    lampOn = true;
    QVERIFY(waitFor([&first]() {
        return first.countOfType(QStringLiteral("state.changed")) >= 1;
    }));
    QVERIFY(first.state.deviceOn.value(QStringLiteral("salon-lampe-01")) == true);
    first.socket.close();
    QVERIFY(first.waitDisconnected(2000));
    QVERIFY(waitFor([&server]() {
        return server.module.wsHub()->activeSessionCount() == 0;
    }));

    // Seq 2 à 08:00:05 (expire avant la reconnexion), seq 3 à 08:05:06.
    clock = clock.addSecs(5);
    bus->publish(QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
                 QJsonObject{ { QStringLiteral("on"), false } });
    lampOn = false;
    clock = clock.addSecs(301);
    const EventBus::Event recent =
        bus->publish(QStringLiteral("house"), QStringLiteral("room.updated"),
                     QJsonObject{ { QStringLiteral("roomId"), QStringLiteral("salon") } });
    QCOMPARE(recent.seq, quint64(3));

    WsClient second;
    const QString ticket2 = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket2.isEmpty());
    QVERIFY(connectState(second, server, ticket2));
    second.sendHelloSince(1, QJsonArray{ QStringLiteral("house"), QStringLiteral("status") });
    QVERIFY(waitFor([&second]() {
        return second.countOfType(QStringLiteral("snapshot")) >= 1
            && second.countOfType(QStringLiteral("resync.required")) >= 1;
    }));

    // Snapshot complet d'abord, puis resync.required.
    QVERIFY(second.messages.size() >= 2);
    QCOMPARE(second.messages.at(0).value(QStringLiteral("type")).toString(),
             QStringLiteral("snapshot"));
    QCOMPARE(second.messages.at(1).value(QStringLiteral("type")).toString(),
             QStringLiteral("resync.required"));
    const QJsonObject snapshot = second.messages.at(0);
    QCOMPARE(snapshot.value(QStringLiteral("seq")).toVariant().toLongLong(), qint64(3));
    // L'état client est remplacé par le snapshot courant : lampe éteinte.
    QCOMPARE(second.state.deviceOn.value(QStringLiteral("salon-lampe-01")), false);
    const QJsonObject resync = second.messages.at(1);
    QCOMPARE(resync.value(QStringLiteral("seq")).toVariant().toLongLong(), qint64(3));
    QCOMPARE(resync.value(QStringLiteral("topic")).toString(), QStringLiteral("tous"));
    QCOMPARE(resync.value(QStringLiteral("type")).toString(),
             QStringLiteral("resync.required"));
    QCOMPARE(resync.value(QStringLiteral("data")).toObject().value(QStringLiteral("reason")).toString(),
             QStringLiteral("gap_too_old"));
    QVERIFY(QDateTime::fromString(resync.value(QStringLiteral("ts")).toString(), Qt::ISODate)
                .isValid());

    // Pas de second snapshot, le client ne redemande rien.
    QTest::qWait(100);
    QCOMPARE(second.countOfType(QStringLiteral("snapshot")), 1);
    QCOMPARE(second.countOfType(QStringLiteral("resync.required")), 1);

    // Le direct reprend après le resync, seq continu.
    const EventBus::Event live =
        bus->publish(QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
                     QJsonObject{ { QStringLiteral("on"), true } });
    QCOMPARE(live.seq, quint64(4));
    QVERIFY(waitFor([&second]() { return second.appliedEvents.size() >= 1; }));
    QCOMPARE(second.appliedEvents.first().value(QStringLiteral("seq")).toVariant().toLongLong(),
             qint64(4));
    QCOMPARE(second.state.deviceOn.value(QStringLiteral("salon-lampe-01")), true);
    QCOMPARE(second.countOfType(QStringLiteral("snapshot")), 1);
    second.socket.close();
    QVERIFY(second.waitDisconnected(2000));
    QVERIFY(waitFor([&server]() {
        return server.module.wsHub()->activeSessionCount() == 0;
    }));

    // since futur : snapshot + resync.required également.
    WsClient third;
    const QString ticket3 = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket3.isEmpty());
    QVERIFY(connectState(third, server, ticket3));
    third.sendHelloSince(999, QJsonArray{ QStringLiteral("house") });
    QVERIFY(waitFor([&third]() {
        return third.countOfType(QStringLiteral("snapshot")) >= 1
            && third.countOfType(QStringLiteral("resync.required")) >= 1;
    }));
    QCOMPARE(third.messages.at(0).value(QStringLiteral("type")).toString(),
             QStringLiteral("snapshot"));
    QCOMPARE(third.messages.at(1).value(QStringLiteral("type")).toString(),
             QStringLiteral("resync.required"));
    QCOMPARE(third.messages.at(1).value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("gap_too_old"));
    QVERIFY(!third.disconnected);
}

// WS-10 : intervalle des ping (15 s par défaut, mesuré court en test).
// WS-08 : sans pong, fermeture 4408 après le délai.
void TestApiWs::testWs08EtWs10BattementDeCoeur()
{
    {
        Step2Server server;
        QVERIFY(server.start());
        WsHub *hub = server.module.wsHub();
        QCOMPARE(hub->heartbeatIntervalMs(), 15000);
        QCOMPARE(hub->pongTimeoutMs(), 30000);
        hub->setHeartbeatIntervalMs(120);
        hub->setPongTimeoutMs(600);

        WsClient client;
        const QString ticket = server.issueTicket(server.lectureToken);
        QVERIFY(!ticket.isEmpty());
        QVERIFY(connectAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));
        client.autoPong = true;

        QVERIFY(waitFor([&client]() { return client.pingTimesMs.size() >= 2; }, 3000));
        const qint64 interval = client.pingTimesMs.at(1) - client.pingTimesMs.at(0);
        QVERIFY2(interval >= 60 && interval <= 600,
                 qPrintable(QStringLiteral("Intervalle ping mesuré : %1 ms").arg(interval)));
        for (const QJsonObject &ping : client.allOfType(QStringLiteral("ping"))) {
            QVERIFY(QDateTime::fromString(ping.value(QStringLiteral("ts")).toString(), Qt::ISODate)
                        .isValid());
        }
        // Avec pong, la session reste vivante.
        QTest::qWait(500);
        QVERIFY(!client.disconnected);

        // ping client -> pong avec le même id.
        client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("ping") },
                                     { QStringLiteral("id"), QStringLiteral("t18") } });
        QVERIFY(waitFor([&client]() {
            for (const QJsonObject &message : client.messages) {
                if (message.value(QStringLiteral("type")).toString() == QLatin1String("pong")
                    && message.value(QStringLiteral("id")).toString() == QLatin1String("t18"))
                    return true;
            }
            return false;
        }));
    }

    {
        Step2Server server;
        QVERIFY(server.start());
        WsHub *hub = server.module.wsHub();
        hub->setHeartbeatIntervalMs(60);
        hub->setPongTimeoutMs(180);

        WsClient client;
        client.autoPong = false;
        const QString ticket = server.issueTicket(server.lectureToken);
        QVERIFY(!ticket.isEmpty());
        QVERIFY(connectAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));
        QCOMPARE(client.pingTimesMs.size(), 0);

        QVERIFY2(client.waitDisconnected(3000), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4408);
        QVERIFY(client.countOfType(QStringLiteral("ping")) >= 1);
        QVERIFY(waitFor([hub]() { return hub->activeSessionCount() == 0; }, 2000));
    }
}

// WS-11 : 50 messages invalides -> erreurs, pas de crash, serveur vivant.
void TestApiWs::testWs11MessagesInvalides()
{
    Step2Server server;
    QVERIFY(server.start());

    WsClient client;
    const QString ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    QVERIFY(connectAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));

    for (int i = 0; i < 50; ++i)
        client.socket.sendTextMessage(QStringLiteral("message invalide %1").arg(i));
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("error")) >= 50;
    }, 5000));
    const QList<QJsonObject> errors = client.allOfType(QStringLiteral("error"));
    QCOMPARE(errors.size(), 50);
    for (const QJsonObject &error : errors) {
        const QJsonObject data = error.value(QStringLiteral("data")).toObject();
        QCOMPARE(data.value(QStringLiteral("code")).toString(),
                 QStringLiteral("validation_failed"));
        QVERIFY(!data.value(QStringLiteral("message")).toString().isEmpty());
    }
    QVERIFY(!client.disconnected);

    // JSON valide mais type inconnu ou sujet invalide.
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("inconnu") } });
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("subscribe") },
                                 { QStringLiteral("topics"), QJsonArray{ 12 } } });
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("hello") },
                                 { QStringLiteral("since"), -5 } });
    QVERIFY(waitFor([&client]() { return client.countOfType(QStringLiteral("error")) >= 53; }));

    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/health/live"))
                 .status,
             200);
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("ping") },
                                 { QStringLiteral("id"), QStringLiteral("vivant") } });
    QVERIFY(waitFor([&client]() {
        for (const QJsonObject &message : client.messages) {
            if (message.value(QStringLiteral("type")).toString() == QLatin1String("pong")
                && message.value(QStringLiteral("id")).toString() == QLatin1String("vivant"))
                return true;
        }
        return false;
    }));
    QVERIFY(!client.disconnected);
}

// WS-12 : client lent, plus de 1000 événements en attente -> fermeture 4429.
void TestApiWs::testWs12ClientLent()
{
    Step2Server server;
    QVERIFY(server.start());
    WsHub *hub = server.module.wsHub();
    QCOMPARE(hub->maxPendingEvents(), 1000);

    WsClient client;
    const QString ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    QVERIFY(connectAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));
    QCOMPARE(client.countOfType(QStringLiteral("snapshot")), 1);

    // Aucune boucle d'événements : le client ne lit pas et la file dépasse 1000.
    EventBus *bus = server.module.eventBus();
    for (int i = 0; i < 1001; ++i) {
        QVERIFY(bus->publish(QStringLiteral("house"), QStringLiteral("device.updated"),
                             QJsonObject{ { QStringLiteral("deviceId"),
                                            QStringLiteral("salon-lampe-01") },
                                          { QStringLiteral("index"), i } })
                    .isValid());
    }
    QVERIFY2(client.waitDisconnected(3000), qPrintable(client.lastError));
    QCOMPARE(client.closeCode, 4429);
    QVERIFY(waitFor([hub]() { return hub->activeSessionCount() == 0; }, 2000));
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/health/live"))
                 .status,
             200);
}

// WS-15 : 20 sessions d'état ouvertes -> le 21e ticket renvoie
// 429 session_limit_reached avec Retry-After 30.
void TestApiWs::testWs15LimiteSessions()
{
    Step2Server server;
    QVERIFY(server.start());
    WsHub *hub = server.module.wsHub();
    QCOMPARE(hub->maxStateSessions(), 20);

    std::vector<std::unique_ptr<WsClient>> clients;
    for (int i = 0; i < 20; ++i) {
        const QString ticket = server.issueTicket(server.lectureToken);
        QVERIFY(!ticket.isEmpty());
        auto client = std::make_unique<WsClient>();
        QVERIFY(connectAndHello(*client, server, ticket, QJsonArray{ QStringLiteral("house") }));
        QCOMPARE(client->countOfType(QStringLiteral("snapshot")), 1);
        clients.push_back(std::move(client));
    }
    QVERIFY(waitFor([hub]() { return hub->activeSessionCount() == 20; }));

    const HttpResult refused = server.requestTicket(server.lectureToken);
    QCOMPARE(refused.status, 429);
    QVERIFY(refused.contentType.startsWith("application/json"));
    QCOMPARE(errorCode(refused.json), QStringLiteral("session_limit_reached"));
    QCOMPARE(refused.retryAfter, 30);
    QVERIFY(!refused.json.value(QStringLiteral("requestId")).toString().isEmpty());
    QVERIFY(refused.json.value(QStringLiteral("error"))
                .toObject()
                .value(QStringLiteral("message"))
                .toString()
                .contains(QStringLiteral("20")));

    for (auto &client : clients)
        client->socket.close();
    QVERIFY(waitFor([hub]() { return hub->activeSessionCount() == 0; }, 3000));
}

// JT-08 : révocation HTTP -> 204, puis 401 HTTP et session WebSocket 4401.
// JT-09 : enabled:false -> 401 HTTP et session 4401.
// JT-10 : lecture -> pilotage -> session 4401, effet HTTP immédiat.
void TestApiWs::testJt08Jt09Jt10CoupeSessions()
{
    Step2Server server;
    QVERIFY(server.start());

    // JT-08 et WS-09.
    {
        const TokenStore::IssueResult device =
            server.issueDevice(QStringLiteral("Tablette"), QStringLiteral("lecture"),
                               QStringLiteral("tab-t18"));
        QVERIFY(device.ok);
        const QString ticket = server.issueTicket(device.plainToken);
        QVERIFY(!ticket.isEmpty());
        WsClient client;
        QVERIFY(connectAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));

        QCOMPARE(server.deleteToken(device.token.tokenId).status, 204);
        QVERIFY2(client.waitDisconnected(2000), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4401);
        const HttpResult info = httpRequest(server.port, QByteArrayLiteral("GET"),
                                            QStringLiteral("/api/v1/info"), QByteArray(),
                                            bearerHeaders(device.plainToken));
        QCOMPARE(info.status, 401);
        QCOMPARE(errorCode(info.json), QStringLiteral("unauthorized"));
    }

    // JT-09.
    {
        const TokenStore::IssueResult device =
            server.issueDevice(QStringLiteral("Platine desactivee"), QStringLiteral("lecture"),
                               QStringLiteral("panel-t18-off"));
        QVERIFY(device.ok);
        const QString ticket = server.issueTicket(device.plainToken);
        QVERIFY(!ticket.isEmpty());
        WsClient client;
        QVERIFY(connectAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));

        const HttpResult patch = server.patchToken(
            device.token.tokenId, QJsonObject{ { QStringLiteral("enabled"), false } });
        QCOMPARE(patch.status, 200);
        QCOMPARE(patch.json.value(QStringLiteral("enabled")).toBool(), false);
        QVERIFY2(client.waitDisconnected(2000), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4401);
        const HttpResult info = httpRequest(server.port, QByteArrayLiteral("GET"),
                                            QStringLiteral("/api/v1/info"), QByteArray(),
                                            bearerHeaders(device.plainToken));
        QCOMPARE(info.status, 401);
    }

    // JT-10.
    {
        const TokenStore::IssueResult device =
            server.issueDevice(QStringLiteral("Platine role"), QStringLiteral("lecture"),
                               QStringLiteral("panel-t18-role"));
        QVERIFY(device.ok);
        const QString ticket = server.issueTicket(device.plainToken);
        QVERIFY(!ticket.isEmpty());
        WsClient client;
        QVERIFY(connectAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));

        const HttpResult patch = server.patchToken(
            device.token.tokenId,
            QJsonObject{ { QStringLiteral("role"), QStringLiteral("pilotage") } });
        QCOMPARE(patch.status, 200);
        QCOMPARE(patch.json.value(QStringLiteral("role")).toString(),
                 QStringLiteral("pilotage"));
        QVERIFY2(client.waitDisconnected(2000), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4401);
        // Le nouveau rôle s'applique tout de suite en HTTP.
        QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                             QStringLiteral("/api/v1/status"), QByteArray(),
                             bearerHeaders(device.plainToken))
                     .status,
                 200);
    }
    QVERIFY(waitFor([&server]() {
        return server.module.wsHub()->activeSessionCount() == 0;
    }));
}

// JT-11 : ticket utilisé deux fois -> premier accepté, second 4401.
// JT-12 : ticket utilisé après 30 s -> 4401.
// JT-13 : 21 tickets en une minute -> 20 acceptés, 21e 429 rate_limited.
void TestApiWs::testJt11Jt12Jt13Tickets()
{
    // JT-11.
    {
        Step2Server server;
        QVERIFY(server.start());
        const QString ticket = server.issueTicket(server.lectureToken);
        QVERIFY(!ticket.isEmpty());
        {
            WsClient first;
            QVERIFY(connectAndHello(first, server, ticket,
                                    QJsonArray{ QStringLiteral("house") }));
            first.socket.close();
            QVERIFY(first.waitDisconnected(2000));
        }
        QVERIFY(waitFor([&server]() {
            return server.module.wsHub()->activeSessionCount() == 0;
        }));
        WsClient second;
        second.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
        QVERIFY2(second.waitDisconnected(2000), qPrintable(second.lastError));
        QCOMPARE(second.closeCode, 4401);
        QVERIFY(second.messages.isEmpty());
    }

    // JT-12.
    {
        Step2Server server;
        QVERIFY(server.start());
        QDateTime clock = QDateTime::currentDateTimeUtc();
        server.module.wsHub()->setClock([&clock]() { return clock; });
        int status = 0;
        const QString ticket = server.issueTicket(server.lectureToken, &status);
        QCOMPARE(status, 201);
        QVERIFY(!ticket.isEmpty());
        clock = clock.addSecs(31);
        WsClient client;
        client.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
        QVERIFY2(client.waitDisconnected(2000), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4401);
        QVERIFY(client.messages.isEmpty());
    }

    // JT-13.
    {
        Step2Server server;
        QVERIFY(server.start());
        for (int i = 0; i < 20; ++i) {
            int status = 0;
            const HttpResult result = server.requestTicket(server.lectureToken, &status);
            QCOMPARE(status, 201);
            QVERIFY(result.json.value(QStringLiteral("ticket")).toString().startsWith(
                QStringLiteral("wst_")));
            QCOMPARE(result.json.value(QStringLiteral("expiresIn")).toInt(), 30);
        }
        const HttpResult refused = server.requestTicket(server.lectureToken);
        QCOMPARE(refused.status, 429);
        QCOMPARE(errorCode(refused.json), QStringLiteral("rate_limited"));
        QVERIFY(refused.retryAfter >= 1 && refused.retryAfter <= 60);
        QVERIFY(!refused.json.contains(QStringLiteral("ticket")));
        QVERIFY(!refused.raw.contains(server.lectureToken.toUtf8()));

        // Un autre appareil garde son propre quota.
        const TokenStore::IssueResult other =
            server.issueDevice(QStringLiteral("Smartphone"), QStringLiteral("lecture"),
                               QStringLiteral("mobile-t18"));
        QVERIFY(other.ok);
        const HttpResult otherResult = server.requestTicket(other.plainToken);
        QCOMPARE(otherResult.status, 201);
        QVERIFY(otherResult.json.value(QStringLiteral("ticket")).toString().startsWith(
            QStringLiteral("wst_")));
    }
}

// CM-18 : GET /api/v1/network/map répond 200 avec les champs attendus et
// aucun secret (contrat http-plan-reseau.json). CM-18-EVT : un changement
// de carte publié par le service réseau produit network.updated sur le
// sujet network (compteurs seulement), et le snapshot network vient du cache.
void TestApiWs::testCm18CarteReseau()
{
    FakeNetworkService fake;
    fake.nodes = QJsonArray{
        QJsonObject{ { QStringLiteral("id"), QStringLiteral("hal9000") },
                     { QStringLiteral("name"), QStringLiteral("HAL9000") },
                     { QStringLiteral("type"), QStringLiteral("server") },
                     { QStringLiteral("ip"), QStringLiteral("192.168.1.40") },
                     { QStringLiteral("mac"), QStringLiteral("DC:21:48:7E:05:EA") },
                     { QStringLiteral("online"), true },
                     { QStringLiteral("roomId"), QStringLiteral("bureau") },
                     { QStringLiteral("vendor"), QStringLiteral("EXO") } },
        QJsonObject{ { QStringLiteral("ip"), QStringLiteral("192.168.1.61") },
                     { QStringLiteral("mac"), QStringLiteral("D8:3A:DD:11:22:33") },
                     { QStringLiteral("hostname"), QStringLiteral("pi-platine-entree") },
                     { QStringLiteral("name"), QStringLiteral("Platine entrée") },
                     { QStringLiteral("type"), QStringLiteral("panel") },
                     { QStringLiteral("online"), true },
                     { QStringLiteral("room_id"), QStringLiteral("entree") },
                     { QStringLiteral("vendor"), QStringLiteral("Raspberry Pi") },
                     { QStringLiteral("password"),
                       QStringLiteral("secret-reseau-ne-doit-pas-fuiter") } },
        QJsonObject{ { QStringLiteral("ip"), QStringLiteral("192.168.1.71") },
                     { QStringLiteral("mac"), QStringLiteral("AA:BB:CC:DD:EE:71") },
                     { QStringLiteral("name"), QStringLiteral("Caméra salon") },
                     { QStringLiteral("type"), QStringLiteral("camera") },
                     { QStringLiteral("online"), true },
                     { QStringLiteral("vendor"), QStringLiteral("EZVIZ") },
                     { QStringLiteral("stream_url"),
                       QStringLiteral("rtsp://secret-flux-ne-doit-pas-fuiter") } },
    };
    fake.links = QJsonArray{
        QJsonObject{ { QStringLiteral("from_id"), QStringLiteral("D8:3A:DD:11:22:33") },
                     { QStringLiteral("to_id"), QStringLiteral("DC:21:48:7E:05:EA") },
                     { QStringLiteral("type"), QStringLiteral("wifi") } },
        QJsonObject{ { QStringLiteral("from_id"), QStringLiteral("AA:BB:CC:DD:EE:71") },
                     { QStringLiteral("to_id"), QStringLiteral("DC:21:48:7E:05:EA") },
                     { QStringLiteral("type"), QStringLiteral("wired") } },
    };
    QVERIFY(fake.start());

    Step2Server server;
    QVERIFY(server.start(fake.url));
    QVERIFY(waitFor([&server]() {
        NetworkAdapter *adapter = server.module.networkAdapter();
        return adapter && adapter->isConnected() && adapter->hasData();
    }));
    QVERIFY(fake.requests >= 1);

    // Sans jeton : 401. Avec un jeton lecture : 200 au schéma NetworkMap.
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/network/map"))
                 .status,
             401);
    const HttpResult map = httpRequest(server.port, QByteArrayLiteral("GET"),
                                       QStringLiteral("/api/v1/network/map"), QByteArray(),
                                       server.lectureHeaders());
    QCOMPARE(map.status, 200);
    QVERIFY(map.contentType.startsWith("application/json"));
    QVERIFY(QDateTime::fromString(map.json.value(QStringLiteral("generatedAt")).toString(),
                                  Qt::ISODate)
                .isValid());
    const QJsonArray nodes = map.json.value(QStringLiteral("nodes")).toArray();
    QCOMPARE(nodes.size(), 3);
    for (const QJsonValue &value : nodes) {
        const QJsonObject node = value.toObject();
        QVERIFY(node.value(QStringLiteral("id")).isString());
        QVERIFY(!node.value(QStringLiteral("id")).toString().isEmpty());
        QVERIFY(node.value(QStringLiteral("name")).isString());
        QVERIFY(node.value(QStringLiteral("type")).isString());
        QVERIFY(node.value(QStringLiteral("online")).isBool());
    }
    QJsonObject hal9000;
    QJsonObject panel;
    for (const QJsonValue &value : nodes) {
        const QJsonObject node = value.toObject();
        if (node.value(QStringLiteral("id")).toString() == QLatin1String("hal9000"))
            hal9000 = node;
        if (node.value(QStringLiteral("ip")).toString() == QLatin1String("192.168.1.61"))
            panel = node;
    }
    QVERIFY(!hal9000.isEmpty());
    QCOMPARE(hal9000.value(QStringLiteral("name")).toString(), QStringLiteral("HAL9000"));
    QCOMPARE(hal9000.value(QStringLiteral("type")).toString(), QStringLiteral("server"));
    QCOMPARE(hal9000.value(QStringLiteral("ip")).toString(), QStringLiteral("192.168.1.40"));
    QCOMPARE(hal9000.value(QStringLiteral("mac")).toString(),
             QStringLiteral("DC:21:48:7E:05:EA"));
    QVERIFY(hal9000.value(QStringLiteral("online")).toBool());
    QCOMPARE(hal9000.value(QStringLiteral("roomId")).toString(), QStringLiteral("bureau"));
    QCOMPARE(hal9000.value(QStringLiteral("vendor")).toString(), QStringLiteral("EXO"));
    QVERIFY(!panel.isEmpty());
    QCOMPARE(panel.value(QStringLiteral("id")).toString(),
             QStringLiteral("D8:3A:DD:11:22:33"));
    QCOMPARE(panel.value(QStringLiteral("name")).toString(), QStringLiteral("Platine entrée"));
    QCOMPARE(panel.value(QStringLiteral("roomId")).toString(), QStringLiteral("entree"));

    const QJsonArray links = map.json.value(QStringLiteral("links")).toArray();
    QCOMPARE(links.size(), 2);
    for (const QJsonValue &value : links) {
        const QJsonObject link = value.toObject();
        QVERIFY(!link.value(QStringLiteral("source")).toString().isEmpty());
        QVERIFY(!link.value(QStringLiteral("target")).toString().isEmpty());
        QVERIFY(!link.value(QStringLiteral("type")).toString().isEmpty());
    }
    QCOMPARE(links.at(0).toObject().value(QStringLiteral("source")).toString(),
             QStringLiteral("D8:3A:DD:11:22:33"));
    QCOMPARE(links.at(0).toObject().value(QStringLiteral("target")).toString(),
             QStringLiteral("DC:21:48:7E:05:EA"));
    QCOMPARE(links.at(0).toObject().value(QStringLiteral("type")).toString(),
             QStringLiteral("wifi"));

    // Aucun secret dans la réponse brute ni dans les nœuds.
    QVERIFY(!map.raw.contains("secret-reseau-ne-doit-pas-fuiter"));
    QVERIFY(!map.raw.contains("rtsp://"));
    QVERIFY(!map.raw.contains("password"));
    QVERIFY(!map.raw.contains("stream_url"));

    // Snapshot WS du sujet network depuis le cache de l'adaptateur.
    WsClient client;
    const QString ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    QVERIFY(connectAndHello(client, server, ticket, QJsonArray{ QStringLiteral("network") }));
    const QJsonObject snapshot = client.firstOfType(QStringLiteral("snapshot"));
    const QJsonObject snapshotMap = snapshot.value(QStringLiteral("data"))
                                        .toObject()
                                        .value(QStringLiteral("network"))
                                        .toObject();
    QCOMPARE(snapshotMap.value(QStringLiteral("nodes")).toArray().size(), 3);
    QCOMPARE(snapshotMap.value(QStringLiteral("links")).toArray().size(), 2);
    QVERIFY(!snapshot.value(QStringLiteral("data"))
                 .toObject()
                 .value(QStringLiteral("network"))
                 .toObject()
                 .contains(QStringLiteral("password")));
    const qint64 snapshotSeq = snapshot.value(QStringLiteral("seq")).toVariant().toLongLong();

    // Changement de la carte : un nœud passe hors ligne -> network.updated.
    server.module.networkAdapter()->setPollIntervalMs(40);
    QJsonObject offline = fake.nodes.at(2).toObject();
    offline.insert(QStringLiteral("online"), false);
    fake.nodes.replace(2, offline);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("network.updated")) >= 1;
    }, 4000));
    const QJsonObject event = client.firstOfType(QStringLiteral("network.updated"));
    QCOMPARE(event.value(QStringLiteral("topic")).toString(), QStringLiteral("network"));
    QVERIFY(event.value(QStringLiteral("seq")).toVariant().toLongLong() > snapshotSeq);
    QVERIFY(QDateTime::fromString(event.value(QStringLiteral("ts")).toString(), Qt::ISODate)
                .isValid());
    const QJsonObject data = event.value(QStringLiteral("data")).toObject();
    const QStringList dataKeys = data.keys();
    QCOMPARE(dataKeys.size(), 3);
    QVERIFY(dataKeys.contains(QStringLiteral("generatedAt")));
    QVERIFY(dataKeys.contains(QStringLiteral("nodeCount")));
    QVERIFY(dataKeys.contains(QStringLiteral("onlineCount")));
    QVERIFY(QDateTime::fromString(data.value(QStringLiteral("generatedAt")).toString(),
                                  Qt::ISODate)
                .isValid());
    QCOMPARE(data.value(QStringLiteral("nodeCount")).toInt(), 3);
    QCOMPARE(data.value(QStringLiteral("onlineCount")).toInt(), 2);
    QVERIFY(!QJsonDocument(event).toJson(QJsonDocument::Compact).contains("secret"));

    client.socket.close();
    QVERIFY(client.waitDisconnected(2000));
}

QTEST_MAIN(TestApiWs)
#include "test_api_ws.moc"
