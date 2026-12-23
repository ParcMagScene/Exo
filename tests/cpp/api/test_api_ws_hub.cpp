#include "ApiConfig.h"
#include "ApiModule.h"
#include "EventBus.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "TokenController.h"
#include "TokenStore.h"
#include "TopicFilter.h"
#include "WsHub.h"
#include "WsTicketStore.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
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
#include <QUrl>
#include <QUrlQuery>
#include <QWebSocket>
#include <QtTest/QtTest>

#include <memory>
#include <vector>

// ═══════════════════════════════════════════════════════
//  test_api_ws_hub — T-14 : WebSocket d'état.
//  Cas du cahier api-v1-tests.md exécutés sur un vrai
//  ApiModule (HTTP + WebSocket) :
//    WS-01, WS-02, WS-03, WS-04, WS-05, WS-08, WS-09,
//    WS-10, WS-11, WS-12, WS-15,
//    JT-08, JT-09, JT-10, JT-11, JT-12, JT-13.
//  T-17 ajoute la reprise avec "since" et le resync.required
//  (WS-06, WS-07) et le refus d'un since invalide.
//  WS-05 : avec les tickets disponibles en T-14, un ticket
//  d'état présenté sur le WebSocket voix est refusé 4403 ;
//  la propriété complète des sessions voix arrive en T-32/T-33.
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

QString errorMessage(const QJsonObject &json)
{
    return json.value(QStringLiteral("error"))
        .toObject()
        .value(QStringLiteral("message"))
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

int sessionCount(WsHub *hub)
{
    return hub ? hub->activeSessionCount() : -1;
}

// Client WebSocket de test : collecte les messages JSON, les ping et la
// fermeture (code + raison).
struct WsClient {
    QWebSocket socket;
    QList<QJsonObject> messages;
    QList<qint64> pingTimesMs;
    QElapsedTimer elapsed;
    bool connected = false;
    bool disconnected = false;
    int closeCode = 0;
    QString closeReason;
    QString lastError;
    bool autoPong = false;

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
                             const QJsonObject object = document.object();
                             messages.append(object);
                             if (object.value(QStringLiteral("type")).toString()
                                 == QLatin1String("ping")) {
                                 pingTimesMs.append(elapsed.isValid() ? elapsed.elapsed() : 0);
                                 if (autoPong) {
                                     socket.sendTextMessage(
                                         QStringLiteral("{\"type\":\"pong\"}"));
                                 }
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

    bool waitSnapshot(int timeoutMs = 3000)
    {
        return waitFor([this]() { return countOfType(QStringLiteral("snapshot")) > 0; },
                       timeoutMs);
    }
};

struct HubServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString configPath;
    QString adminToken;
    QString adminTokenId;
    QString lectureToken;
    QString lectureTokenId;

    ~HubServer() { module.stop(); }

    QString tokensFilePath() const { return temp.filePath(QStringLiteral("tokens.json")); }
    QString auditDir() const { return temp.filePath(QStringLiteral("audit")); }
    Headers adminHeaders() const { return bearerHeaders(adminToken); }
    Headers lectureHeaders() const { return bearerHeaders(lectureToken); }

    bool writeConfig()
    {
        if (!temp.isValid())
            return false;
        port = freePort();
        if (port == 0)
            return false;
        const QString baseConfigPath =
            QDir(QStringLiteral(EXO_SOURCE_DIR))
                .filePath(QStringLiteral("config/api/api.test.json"));
        QJsonObject root;
        QString error;
        if (!JsonFileStore::readObject(baseConfigPath, &root, &error))
            return false;
        QJsonObject api = root.value(QStringLiteral("api")).toObject();
        api.insert(QStringLiteral("port"), static_cast<int>(port));
        root.insert(QStringLiteral("api"), api);
        QJsonObject storage = root.value(QStringLiteral("storage")).toObject();
        storage.insert(QStringLiteral("dataDir"), temp.filePath(QStringLiteral("data")));
        storage.insert(QStringLiteral("auditDir"), auditDir());
        storage.insert(QStringLiteral("layoutsFile"), temp.filePath(QStringLiteral("layouts.json")));
        storage.insert(QStringLiteral("groupsFile"), temp.filePath(QStringLiteral("groups.json")));
        storage.insert(QStringLiteral("macrosFile"), temp.filePath(QStringLiteral("macros.json")));
        storage.insert(QStringLiteral("tokensFile"), tokensFilePath());
        root.insert(QStringLiteral("storage"), storage);
        configPath = temp.filePath(QStringLiteral("api.json"));
        return JsonFileStore::writeObject(configPath, root, &error);
    }

    bool start()
    {
        if (!writeConfig())
            return false;
        module.setServiceRegistry(&registry);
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

    HttpResult requestTicket(const Headers &headers)
    {
        return httpRequest(port, QByteArrayLiteral("POST"),
                           QStringLiteral("/api/v1/ws-tickets"), QByteArray(), headers);
    }

    QString issueTicket(const QString &token, int *status = nullptr)
    {
        const HttpResult result = requestTicket(bearerHeaders(token));
        if (status)
            *status = result.status;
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
};

bool openAndHello(WsClient &client,
                  HubServer &server,
                  const QString &ticket,
                  const QJsonArray &topics = QJsonArray{ QStringLiteral("house"),
                                                         QStringLiteral("status") })
{
    client.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
    if (!client.waitConnected())
        return false;
    client.sendHello(topics);
    return client.waitSnapshot();
}

} // namespace

class TestApiWsHub : public QObject
{
    Q_OBJECT

private slots:
    void testTopicFilterAndTicketStore();
    void testWs01HelloSnapshot();
    void testWs02MissingOrInvalidTicket();
    void testWs03EventRoutingAndSequence();
    void testWs04DeviceFilterOnly();
    void testWs05VoiceSocketTicketKind();
    void testWs06ReconnectReplay();
    void testWs07ResyncAfterGap();
    void testHelloInvalidSince();
    void testWs08HeartbeatTimeout();
    void testWs09AndJt08Revocation();
    void testJt09DisableAndJt10RoleChange();
    void testWs10HeartbeatDefaultsAndInterval();
    void testWs11InvalidMessages();
    void testWs12SlowClient();
    void testWs15SessionLimit();
    void testJt11TicketReplay();
    void testJt12TicketExpiry();
    void testJt13TicketRateLimit();
};

// Vérifications directes du filtre de sujets et du magasin de tickets.
void TestApiWsHub::testTopicFilterAndTicketStore()
{
    QCOMPARE(TopicFilter::defaultTopics(),
             QStringList({ QStringLiteral("house"), QStringLiteral("status"),
                           QStringLiteral("commands"), QStringLiteral("ui.layout") }));
    QVERIFY(TopicFilter::isValidTopic(QStringLiteral("device:salon-lampe-01")));
    QVERIFY(!TopicFilter::isValidTopic(QStringLiteral("sujet avec espace")));
    QVERIFY(!TopicFilter::isValidTopic(QString()));
    QVERIFY(!TopicFilter::isValidTopic(QString(EventBus::kMaxTopicLength + 1, QLatin1Char('a'))));

    EventBus bus;
    const EventBus::Event deviceEvent =
        bus.publish(QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
                    QJsonObject{ { QStringLiteral("on"), true } });
    QVERIFY(deviceEvent.isValid());
    QVERIFY(TopicFilter::matches(QStringList{ QStringLiteral("house") }, deviceEvent));
    QVERIFY(TopicFilter::matches(QStringList{ QStringLiteral("device:salon-lampe-01") },
                                 deviceEvent));
    QVERIFY(!TopicFilter::matches(QStringList{ QStringLiteral("device:salon-cuisine") },
                                  deviceEvent));
    QVERIFY(!TopicFilter::matches(QStringList{ QStringLiteral("status") }, deviceEvent));

    const EventBus::Event commandEvent =
        bus.publish(QStringLiteral("command:cmd_1"), QStringLiteral("command.updated"));
    QVERIFY(TopicFilter::matches(QStringList{ QStringLiteral("commands") }, commandEvent));
    const EventBus::Event cameraEvent =
        bus.publish(QStringLiteral("camera:cam_1"), QStringLiteral("camera.state.changed"));
    QVERIFY(TopicFilter::matches(QStringList{ QStringLiteral("cameras") }, cameraEvent));

    QStringList topics;
    QString error;
    QVERIFY(TopicFilter::parseTopics(QJsonValue(), &topics, &error, true));
    QCOMPARE(topics, TopicFilter::defaultTopics());
    QVERIFY(TopicFilter::parseTopics(QJsonValue(QJsonArray()), &topics, &error, true));
    QCOMPARE(topics, TopicFilter::defaultTopics());
    QVERIFY(!TopicFilter::parseTopics(QJsonValue(), &topics, &error, false));
    QVERIFY(!TopicFilter::parseTopics(QJsonValue(QJsonArray{ 12 }), &topics, &error, true));
    QVERIFY(!TopicFilter::parseTopics(
        QJsonValue(QJsonArray{ QStringLiteral("topic invalide") }), &topics, &error, true));

    WsTicketStore store;
    QDateTime clock = QDateTime(QDate(2026, 12, 21), QTime(8, 0, 0), Qt::UTC);
    store.setClock([&clock]() { return clock; });
    ApiAuth::Identity identity;
    identity.tokenId = QStringLiteral("tok_test");
    identity.deviceName = QStringLiteral("Platine");
    identity.deviceId = QStringLiteral("panel-1");
    identity.deviceType = QStringLiteral("panel");
    identity.role = QStringLiteral("lecture");

    const WsTicketStore::IssueResult issued = store.issue(identity);
    QVERIFY(issued.ok);
    QVERIFY(issued.ticket.startsWith(QStringLiteral("wst_")));
    QCOMPARE(issued.expiresIn, 30);
    WsTicketStore::Ticket consumed;
    QVERIFY(store.consume(issued.ticket, &consumed));
    QCOMPARE(consumed.tokenId, identity.tokenId);
    QCOMPARE(consumed.role, identity.role);
    QCOMPARE(consumed.kind, WsTicketStore::Kind::State);
    QVERIFY(!store.consume(issued.ticket, &consumed)); // usage unique

    const WsTicketStore::IssueResult expired = store.issue(identity);
    QVERIFY(expired.ok);
    clock = clock.addSecs(30);
    QVERIFY(!store.consume(expired.ticket, &consumed));

    const WsTicketStore::IssueResult voice = store.issueVoice(identity, QStringLiteral("vs_1"));
    QVERIFY(voice.ok);
    QVERIFY(voice.ticket.startsWith(QStringLiteral("vct_")));
    QCOMPARE(voice.expiresIn, 60);
    WsTicketStore::Ticket voiceInfo;
    QVERIFY(store.consume(voice.ticket, &voiceInfo));
    QCOMPARE(voiceInfo.kind, WsTicketStore::Kind::Voice);
    QCOMPARE(voiceInfo.voiceSessionId, QStringLiteral("vs_1"));
}

// WS-01 : ticket valide, hello topics ["house","status"] -> snapshot avec seq,
// puis événements.
void TestApiWsHub::testWs01HelloSnapshot()
{
    HubServer server;
    QVERIFY(server.start());

    int ticketStatus = 0;
    const QString ticket = server.issueTicket(server.lectureToken, &ticketStatus);
    QCOMPARE(ticketStatus, 201);
    QVERIFY(ticket.startsWith(QStringLiteral("wst_")));

    WsClient client;
    client.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
    QVERIFY(client.waitConnected());
    client.sendHello(QJsonArray{ QStringLiteral("house"), QStringLiteral("status") });
    QVERIFY(client.waitSnapshot());

    const QJsonObject snapshot = client.firstOfType(QStringLiteral("snapshot"));
    QCOMPARE(client.messages.first().value(QStringLiteral("type")).toString(),
             QStringLiteral("snapshot"));
    QVERIFY(snapshot.contains(QStringLiteral("seq")));
    QVERIFY(snapshot.value(QStringLiteral("seq")).isDouble());
    QVERIFY(QDateTime::fromString(snapshot.value(QStringLiteral("ts")).toString(),
                                 Qt::ISODate)
                .isValid());
    QCOMPARE(snapshot.value(QStringLiteral("topics")).toArray(),
             QJsonArray({ QStringLiteral("house"), QStringLiteral("status") }));
    const QJsonObject data = snapshot.value(QStringLiteral("data")).toObject();
    QVERIFY(data.contains(QStringLiteral("house")));
    QVERIFY(data.contains(QStringLiteral("status")));
    const QJsonObject house = data.value(QStringLiteral("house")).toObject();
    QVERIFY(house.value(QStringLiteral("devices")).isArray());
    QVERIFY(house.value(QStringLiteral("rooms")).isArray());
    QVERIFY(house.value(QStringLiteral("scenes")).isArray());

    const qint64 snapshotSeq = snapshot.value(QStringLiteral("seq")).toVariant().toLongLong();
    const EventBus::Event published = server.module.eventBus()->publish(
        QStringLiteral("house"), QStringLiteral("device.updated"),
        QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") } });
    QVERIFY(published.isValid());
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("device.updated")) >= 1;
    }));

    const QJsonObject event = client.firstOfType(QStringLiteral("device.updated"));
    QCOMPARE(event.value(QStringLiteral("topic")).toString(), QStringLiteral("house"));
    QCOMPARE(event.value(QStringLiteral("data")).toObject().value(QStringLiteral("deviceId")).toString(),
             QStringLiteral("salon-lampe-01"));
    const qint64 eventSeq = event.value(QStringLiteral("seq")).toVariant().toLongLong();
    QVERIFY(eventSeq > snapshotSeq);
    QVERIFY(client.socket.closeCode() == QWebSocketProtocol::CloseCodeNormal
            || !client.disconnected);
}

// WS-02 : sans ticket ou avec un ticket invalide -> fermeture 4401, aucun snapshot.
void TestApiWsHub::testWs02MissingOrInvalidTicket()
{
    HubServer server;
    QVERIFY(server.start());

    {
        WsClient client;
        client.open(server.port, QStringLiteral("/api/v1/ws"), QString());
        QVERIFY2(client.waitDisconnected(), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4401);
        QCOMPARE(client.countOfType(QStringLiteral("snapshot")), 0);
        QVERIFY(client.messages.isEmpty());
    }
    {
        WsClient client;
        client.open(server.port, QStringLiteral("/api/v1/ws"),
                    QStringLiteral("wst_ticket_inconnu"));
        QVERIFY2(client.waitDisconnected(), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4401);
        QVERIFY(client.messages.isEmpty());
    }
    QCOMPARE(sessionCount(server.module.wsHub()), 0);
}

// WS-03 : state.changed sur device:<id> livré aux abonnés house, seq croissant.
void TestApiWsHub::testWs03EventRoutingAndSequence()
{
    HubServer server;
    QVERIFY(server.start());

    WsClient client;
    const QString ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    QVERIFY(openAndHello(client, server, ticket,
                         QJsonArray{ QStringLiteral("house"), QStringLiteral("status") }));

    server.module.eventBus()->publish(
        QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), true }, { QStringLiteral("level"), 40 } });
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("state.changed")) >= 1;
    }));
    server.module.eventBus()->publish(
        QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), false }, { QStringLiteral("level"), 0 } });
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("state.changed")) >= 2;
    }));

    const QList<QJsonObject> events = client.allOfType(QStringLiteral("state.changed"));
    QCOMPARE(events.size(), 2);
    QCOMPARE(events.at(0).value(QStringLiteral("topic")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(events.at(1).value(QStringLiteral("topic")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QVERIFY(QDateTime::fromString(events.at(0).value(QStringLiteral("ts")).toString(),
                                 Qt::ISODate)
                .isValid());
    QCOMPARE(events.at(0).value(QStringLiteral("data")).toObject().value(QStringLiteral("on")).toBool(),
             true);
    QCOMPARE(events.at(1).value(QStringLiteral("data")).toObject().value(QStringLiteral("on")).toBool(),
             false);
    const qint64 seq1 = events.at(0).value(QStringLiteral("seq")).toVariant().toLongLong();
    const qint64 seq2 = events.at(1).value(QStringLiteral("seq")).toVariant().toLongLong();
    QVERIFY(seq1 > 0);
    QVERIFY(seq2 > seq1);
}

// WS-04 : abonné à device:<id> seulement -> aucun événement d'un autre appareil.
void TestApiWsHub::testWs04DeviceFilterOnly()
{
    HubServer server;
    QVERIFY(server.start());

    WsClient client;
    const QString ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    QVERIFY(openAndHello(client, server, ticket,
                         QJsonArray{ QStringLiteral("device:salon-lampe-01") }));
    const QJsonObject snapshot = client.firstOfType(QStringLiteral("snapshot"));
    QCOMPARE(snapshot.value(QStringLiteral("topics")).toArray(),
             QJsonArray({ QStringLiteral("device:salon-lampe-01") }));
    QVERIFY(snapshot.value(QStringLiteral("data")).toObject().contains(
        QStringLiteral("device:salon-lampe-01")));

    server.module.eventBus()->publish(
        QStringLiteral("device:salon-cuisine"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), true } });
    server.module.eventBus()->publish(
        QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), true } });
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("state.changed")) >= 1;
    }));
    QVERIFY(waitFor([&client]() {
        for (const QJsonObject &message : client.messages) {
            if (message.value(QStringLiteral("type")).toString()
                    == QLatin1String("state.changed")
                && message.value(QStringLiteral("topic")).toString()
                    == QLatin1String("device:salon-lampe-01"))
                return true;
        }
        return false;
    }, 2000));
    QTest::qWait(150);
    for (const QJsonObject &message : client.messages) {
        if (message.value(QStringLiteral("type")).toString() == QLatin1String("state.changed"))
            QVERIFY(message.value(QStringLiteral("topic")).toString()
                    != QLatin1String("device:salon-cuisine"));
    }
    QCOMPARE(client.countOfType(QStringLiteral("state.changed")), 1);

    // subscribe / unsubscribe : ajout d'un sujet puis retrait.
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("subscribe") },
                                 { QStringLiteral("topics"),
                                   QJsonArray{ QStringLiteral("device:salon-cuisine") } } });
    QTest::qWait(50);
    server.module.eventBus()->publish(
        QStringLiteral("device:salon-cuisine"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), false } });
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("state.changed")) >= 2;
    }));
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("unsubscribe") },
                                 { QStringLiteral("topics"),
                                   QJsonArray{ QStringLiteral("device:salon-cuisine") } } });
    QTest::qWait(50);
    server.module.eventBus()->publish(
        QStringLiteral("device:salon-cuisine"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), true } });
    QTest::qWait(150);
    QCOMPARE(client.countOfType(QStringLiteral("state.changed")), 2);
}

// WS-05 : le WebSocket voix refuse le ticket d'état avec 4403, sans donnée.
// Un ticket voix ne peut pas ouvrir le WebSocket d'état (4401). La
// propriété complète d'une session voix par son jeton est en T-32/T-33.
void TestApiWsHub::testWs05VoiceSocketTicketKind()
{
    HubServer server;
    QVERIFY(server.start());

    const QString stateTicket = server.issueTicket(server.lectureToken);
    QVERIFY(stateTicket.startsWith(QStringLiteral("wst_")));

    // Ticket d'état sur /api/v1/voice/ws -> 4403.
    {
        WsClient client;
        client.open(server.port, QStringLiteral("/api/v1/voice/ws"), stateTicket);
        QVERIFY2(client.waitDisconnected(), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4403);
        QVERIFY(client.messages.isEmpty());
    }

    // Ticket voix sur le WebSocket d'état -> 4401 (mauvais type).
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
        QVERIFY2(client.waitDisconnected(), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4401);
        QVERIFY(client.messages.isEmpty());
    }

    // Sans ticket ou ticket invalide sur le WebSocket voix -> 4401.
    {
        WsClient client;
        client.open(server.port, QStringLiteral("/api/v1/voice/ws"), QStringLiteral("invalide"));
        QVERIFY2(client.waitDisconnected(), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4401);
        QVERIFY(client.messages.isEmpty());
    }
}

// WS-06 : coupure de 10 s, reconnexion avec since -> événements manquants
// rejoués dans l'ordre, aucun doublon, seq continu, puis direct.
void TestApiWsHub::testWs06ReconnectReplay()
{
    HubServer server;
    QVERIFY(server.start());
    EventBus *bus = server.module.eventBus();
    QDateTime clock = QDateTime(QDate(2026, 12, 21), QTime(8, 0, 0), Qt::UTC);
    bus->setClock([&clock]() { return clock; });

    // Session initiale : snapshot puis un premier événement recu (seq 1).
    WsClient first;
    QString ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    QVERIFY(openAndHello(first, server, ticket,
                         QJsonArray{ QStringLiteral("house"), QStringLiteral("status") }));
    QCOMPARE(first.firstOfType(QStringLiteral("snapshot"))
                 .value(QStringLiteral("seq"))
                 .toVariant()
                 .toLongLong(),
             qint64(0));

    const EventBus::Event initial = bus->publish(
        QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), true } });
    QCOMPARE(initial.seq, quint64(1));
    QVERIFY(waitFor([&first]() {
        return first.countOfType(QStringLiteral("state.changed")) >= 1;
    }));
    const qint64 lastReceivedSeq = first.firstOfType(QStringLiteral("state.changed"))
                                       .value(QStringLiteral("seq"))
                                       .toVariant()
                                       .toLongLong();
    QCOMPARE(lastReceivedSeq, qint64(1));

    // Coupure reseau du client.
    first.socket.close();
    QVERIFY(first.waitDisconnected(2000));
    QVERIFY(waitFor([&server]() { return sessionCount(server.module.wsHub()) == 0; }));

    // 10 secondes sans liaison : trois événements sont publies.
    clock = clock.addSecs(2);
    const EventBus::Event gap1 = bus->publish(
        QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), false } });
    QCOMPARE(gap1.seq, quint64(2));
    clock = clock.addSecs(3);
    const EventBus::Event gap2 = bus->publish(
        QStringLiteral("house"), QStringLiteral("device.updated"),
        QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") } });
    QCOMPARE(gap2.seq, quint64(3));
    clock = clock.addSecs(5);
    const EventBus::Event gap3 = bus->publish(
        QStringLiteral("device:salon-cuisine"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), true } });
    QCOMPARE(gap3.seq, quint64(4));
    QCOMPARE(bus->lastSeq(), quint64(4));

    // Reconnexion : nouveau ticket, hello avec le dernier seq recu.
    WsClient second;
    ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    second.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
    QVERIFY(second.waitConnected());
    second.sendHelloSince(lastReceivedSeq,
                          QJsonArray{ QStringLiteral("house"), QStringLiteral("status") });

    auto eventsOf = [](const WsClient &client) {
        QList<QJsonObject> events;
        for (const QJsonObject &message : client.messages) {
            if (message.contains(QStringLiteral("topic")))
                events.append(message);
        }
        return events;
    };
    auto seqsOf = [&eventsOf](const WsClient &client) {
        QList<qint64> seqs;
        for (const QJsonObject &event : eventsOf(client))
            seqs.append(event.value(QStringLiteral("seq")).toVariant().toLongLong());
        return seqs;
    };

    QVERIFY(waitFor([&eventsOf, &second]() { return eventsOf(second).size() >= 3; }));
    QCOMPARE(second.countOfType(QStringLiteral("snapshot")), 0);
    QCOMPARE(second.countOfType(QStringLiteral("resync.required")), 0);
    QCOMPARE(seqsOf(second), QList<qint64>({ 2, 3, 4 }));

    const QList<QJsonObject> replayed = eventsOf(second);
    QCOMPARE(replayed.at(0).value(QStringLiteral("topic")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(replayed.at(1).value(QStringLiteral("topic")).toString(),
             QStringLiteral("house"));
    QCOMPARE(replayed.at(2).value(QStringLiteral("topic")).toString(),
             QStringLiteral("device:salon-cuisine"));
    QCOMPARE(replayed.at(0).value(QStringLiteral("ts")).toString(),
             QStringLiteral("2026-12-21T08:00:02Z"));
    QCOMPARE(replayed.at(1).value(QStringLiteral("ts")).toString(),
             QStringLiteral("2026-12-21T08:00:05Z"));
    QCOMPARE(replayed.at(2).value(QStringLiteral("ts")).toString(),
             QStringLiteral("2026-12-21T08:00:10Z"));

    // Le direct reprend apres le rejeu, sans trou ni doublon de seq.
    const EventBus::Event live = bus->publish(
        QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), true } });
    QCOMPARE(live.seq, quint64(5));
    QVERIFY(waitFor([&eventsOf, &second]() { return eventsOf(second).size() >= 4; }));
    QCOMPARE(seqsOf(second), QList<qint64>({ 2, 3, 4, 5 }));
    QCOMPARE(second.countOfType(QStringLiteral("snapshot")), 0);
    QCOMPARE(second.countOfType(QStringLiteral("resync.required")), 0);
    QVERIFY(!second.disconnected);
}

// WS-07 : absence de plus de 5 min, reconnexion avec since -> snapshot
// complet puis resync.required ; le client remplace son etat et ne redemande
// pas de snapshot. Un since futur (compteur incoherent) suit le meme chemin.
void TestApiWsHub::testWs07ResyncAfterGap()
{
    HubServer server;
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

    // Session initiale : lampe eteinte, puis seq 1 allume la lampe.
    WsClient first;
    QString ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    QVERIFY(openAndHello(first, server, ticket,
                         QJsonArray{ QStringLiteral("house"), QStringLiteral("status") }));
    const QJsonObject firstSnapshot = first.firstOfType(QStringLiteral("snapshot"));
    const QJsonObject firstLamp =
        firstSnapshot.value(QStringLiteral("data"))
            .toObject()
            .value(QStringLiteral("house"))
            .toObject()
            .value(QStringLiteral("devices"))
            .toArray()
            .at(0)
            .toObject();
    QCOMPARE(firstLamp.value(QStringLiteral("state")).toObject().value(QStringLiteral("on")).toBool(),
             false);

    const EventBus::Event firstEvent = bus->publish(
        QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), true } });
    QCOMPARE(firstEvent.seq, quint64(1));
    lampOn = true;
    QVERIFY(waitFor([&first]() {
        return first.countOfType(QStringLiteral("state.changed")) >= 1;
    }));
    first.socket.close();
    QVERIFY(first.waitDisconnected(2000));
    QVERIFY(waitFor([&server]() { return sessionCount(server.module.wsHub()) == 0; }));

    // Absence : seq 2 a 08:00:05 (eteint la lampe), seq 3 a 08:05:06.
    clock = clock.addSecs(5);
    const EventBus::Event early = bus->publish(
        QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), false } });
    QCOMPARE(early.seq, quint64(2));
    lampOn = false;
    clock = clock.addSecs(301);
    const EventBus::Event recent = bus->publish(
        QStringLiteral("house"), QStringLiteral("room.updated"),
        QJsonObject{ { QStringLiteral("roomId"), QStringLiteral("salon") } });
    QCOMPARE(recent.seq, quint64(3));

    // Reconnexion avec since=1 : seq 2 est expire du tampon de 5 min.
    WsClient second;
    ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    second.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
    QVERIFY(second.waitConnected());
    second.sendHelloSince(1, QJsonArray{ QStringLiteral("house"), QStringLiteral("status") });
    QVERIFY(waitFor([&second]() {
        return second.countOfType(QStringLiteral("snapshot")) >= 1
            && second.countOfType(QStringLiteral("resync.required")) >= 1;
    }));

    // Ordre : snapshot complet, puis resync.required.
    QVERIFY(second.messages.size() >= 2);
    QCOMPARE(second.messages.at(0).value(QStringLiteral("type")).toString(),
             QStringLiteral("snapshot"));
    QCOMPARE(second.messages.at(1).value(QStringLiteral("type")).toString(),
             QStringLiteral("resync.required"));

    const QJsonObject snapshot = second.messages.at(0);
    QCOMPARE(snapshot.value(QStringLiteral("seq")).toVariant().toLongLong(), qint64(3));
    QVERIFY(QDateTime::fromString(snapshot.value(QStringLiteral("ts")).toString(), Qt::ISODate)
                .isValid());
    // Le snapshot remplace l'ancien etat (lampe allumee cote client) par
    // l'etat courant sur : lampe eteinte.
    const bool snapshotLampOn = snapshot.value(QStringLiteral("data"))
                                    .toObject()
                                    .value(QStringLiteral("house"))
                                    .toObject()
                                    .value(QStringLiteral("devices"))
                                    .toArray()
                                    .at(0)
                                    .toObject()
                                    .value(QStringLiteral("state"))
                                    .toObject()
                                    .value(QStringLiteral("on"))
                                    .toBool();
    QCOMPARE(snapshotLampOn, false);

    const QJsonObject resync = second.messages.at(1);
    QCOMPARE(resync.value(QStringLiteral("seq")).toVariant().toLongLong(), qint64(3));
    QCOMPARE(resync.value(QStringLiteral("topic")).toString(), QStringLiteral("tous"));
    QCOMPARE(resync.value(QStringLiteral("type")).toString(),
             QStringLiteral("resync.required"));
    QCOMPARE(resync.value(QStringLiteral("data")).toObject().value(QStringLiteral("reason")).toString(),
             QStringLiteral("gap_too_old"));
    QVERIFY(QDateTime::fromString(resync.value(QStringLiteral("ts")).toString(), Qt::ISODate)
                .isValid());

    // Le client ne redemande pas de snapshot et le serveur n'en renvoie pas.
    QTest::qWait(100);
    QCOMPARE(second.countOfType(QStringLiteral("snapshot")), 1);
    QCOMPARE(second.countOfType(QStringLiteral("resync.required")), 1);
    QCOMPARE(second.countOfType(QStringLiteral("state.changed")), 0);

    // Le direct reprend apres le resync, seq continu.
    const EventBus::Event live = bus->publish(
        QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"),
        QJsonObject{ { QStringLiteral("on"), true } });
    QCOMPARE(live.seq, quint64(4));
    QVERIFY(waitFor([&second]() {
        return second.countOfType(QStringLiteral("state.changed")) >= 1;
    }));
    const QJsonObject liveEvent = second.firstOfType(QStringLiteral("state.changed"));
    QCOMPARE(liveEvent.value(QStringLiteral("seq")).toVariant().toLongLong(), qint64(4));
    QCOMPARE(second.countOfType(QStringLiteral("snapshot")), 1);
    QCOMPARE(second.countOfType(QStringLiteral("resync.required")), 1);
    QVERIFY(!second.disconnected);
    second.socket.close();
    QVERIFY(second.waitDisconnected(2000));
    QVERIFY(waitFor([&server]() { return sessionCount(server.module.wsHub()) == 0; }));

    // since futur (compteur serveur incoherent) : snapshot + resync.required.
    WsClient third;
    ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    third.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
    QVERIFY(third.waitConnected());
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
    QCOMPARE(third.messages.at(0).value(QStringLiteral("seq")).toVariant().toLongLong(),
             qint64(4));
}

// hello avec un since invalide : erreur validation_failed, aucun snapshot.
void TestApiWsHub::testHelloInvalidSince()
{
    HubServer server;
    QVERIFY(server.start());
    WsClient client;
    const QString ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    client.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
    QVERIFY(client.waitConnected());

    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("hello") },
                                 { QStringLiteral("since"), QStringLiteral("abc") },
                                 { QStringLiteral("topics"),
                                   QJsonArray{ QStringLiteral("house") } } });
    QVERIFY(waitFor([&client]() { return client.countOfType(QStringLiteral("error")) >= 1; }));
    QCOMPARE(client.firstOfType(QStringLiteral("error"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("validation_failed"));
    QCOMPARE(client.countOfType(QStringLiteral("snapshot")), 0);

    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("hello") },
                                 { QStringLiteral("since"), -1 } });
    QVERIFY(waitFor([&client]() { return client.countOfType(QStringLiteral("error")) >= 2; }));
    QCOMPARE(client.countOfType(QStringLiteral("snapshot")), 0);

    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("hello") },
                                 { QStringLiteral("since"), 1.5 } });
    QVERIFY(waitFor([&client]() { return client.countOfType(QStringLiteral("error")) >= 3; }));
    QCOMPARE(client.countOfType(QStringLiteral("snapshot")), 0);
    QVERIFY(!client.disconnected);

    // Un hello valide sans since fonctionne ensuite normalement.
    client.sendHello(QJsonArray{ QStringLiteral("house") });
    QVERIFY(client.waitSnapshot());
    QCOMPARE(client.countOfType(QStringLiteral("snapshot")), 1);
    QCOMPARE(client.countOfType(QStringLiteral("error")), 3);
}

// WS-08 : sans pong, le serveur coupe avec 4408 après le délai.
void TestApiWsHub::testWs08HeartbeatTimeout()
{
    HubServer server;
    QVERIFY(server.start());
    WsHub *hub = server.module.wsHub();
    hub->setHeartbeatIntervalMs(60);
    hub->setPongTimeoutMs(180);

    WsClient client;
    const QString ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    QVERIFY(openAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));
    QVERIFY(client.pingTimesMs.isEmpty());

    QElapsedTimer timer;
    timer.start();
    QVERIFY2(client.waitDisconnected(3000), qPrintable(client.lastError));
    QCOMPARE(client.closeCode, 4408);
    QVERIFY(client.countOfType(QStringLiteral("ping")) >= 1);
    for (const QJsonObject &ping : client.allOfType(QStringLiteral("ping"))) {
        QVERIFY(QDateTime::fromString(ping.value(QStringLiteral("ts")).toString(), Qt::ISODate)
                    .isValid());
    }
    QVERIFY(timer.elapsed() >= 150);
    QVERIFY(waitFor([hub]() { return sessionCount(hub) == 0; }, 2000));
}

// WS-09 et JT-08 : révocation HTTP d'un jeton -> 204, puis 401 HTTP et
// fermeture WebSocket 4401.
void TestApiWsHub::testWs09AndJt08Revocation()
{
    HubServer server;
    QVERIFY(server.start());
    TokenStore *store = server.module.tokenStore();
    const TokenStore::IssueResult device = store->issueToken(
        QStringLiteral("Tablette"), QStringLiteral("mobile"), QStringLiteral("lecture"),
        QStringLiteral("tablette-ws"));
    QVERIFY(device.ok);
    const QString ticket = server.issueTicket(device.plainToken);
    QVERIFY(!ticket.isEmpty());

    WsClient client;
    QVERIFY(openAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));
    QCOMPARE(sessionCount(server.module.wsHub()), 1);

    const HttpResult revoked = server.deleteToken(device.token.tokenId);
    QCOMPARE(revoked.status, 204);
    QVERIFY2(client.waitDisconnected(2000), qPrintable(client.lastError));
    QCOMPARE(client.closeCode, 4401);

    const HttpResult info = httpRequest(server.port, QByteArrayLiteral("GET"),
                                        QStringLiteral("/api/v1/info"), QByteArray(),
                                        bearerHeaders(device.plainToken));
    QCOMPARE(info.status, 401);
    QCOMPARE(errorCode(info.json), QStringLiteral("unauthorized"));
    QVERIFY(waitFor([&server]() { return sessionCount(server.module.wsHub()) == 0; }, 2000));
}

// JT-09 et JT-10 : désactivation et changement de rôle pendant une session.
void TestApiWsHub::testJt09DisableAndJt10RoleChange()
{
    HubServer server;
    QVERIFY(server.start());
    TokenStore *store = server.module.tokenStore();

    // JT-09 : enabled:false -> fermeture 4401 et HTTP 401.
    {
        const TokenStore::IssueResult device = store->issueToken(
            QStringLiteral("Platine desactivee"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("panel-desactivee-ws"));
        QVERIFY(device.ok);
        const QString ticket = server.issueTicket(device.plainToken);
        QVERIFY(!ticket.isEmpty());
        WsClient client;
        QVERIFY(openAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));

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
        QCOMPARE(errorCode(info.json), QStringLiteral("unauthorized"));
    }

    // JT-10 : lecture -> pilotage -> fermeture 4401, effet HTTP immédiat.
    {
        const TokenStore::IssueResult device = store->issueToken(
            QStringLiteral("Platine changee"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("panel-role-ws"));
        QVERIFY(device.ok);
        const QString ticket = server.issueTicket(device.plainToken);
        QVERIFY(!ticket.isEmpty());
        WsClient client;
        QVERIFY(openAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));

        const HttpResult patch = server.patchToken(
            device.token.tokenId, QJsonObject{ { QStringLiteral("role"), QStringLiteral("pilotage") } });
        QCOMPARE(patch.status, 200);
        QCOMPARE(patch.json.value(QStringLiteral("role")).toString(), QStringLiteral("pilotage"));
        QVERIFY2(client.waitDisconnected(2000), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4401);

        const HttpResult status = httpRequest(server.port, QByteArrayLiteral("GET"),
                                              QStringLiteral("/api/v1/status"), QByteArray(),
                                              bearerHeaders(device.plainToken));
        QCOMPARE(status.status, 200);
    }

    // Un changement de nom d'appareil ne coupe pas la session.
    {
        const TokenStore::IssueResult device = store->issueToken(
            QStringLiteral("Platine renommee"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("panel-nom-ws"));
        QVERIFY(device.ok);
        const QString ticket = server.issueTicket(device.plainToken);
        QVERIFY(!ticket.isEmpty());
        WsClient client;
        QVERIFY(openAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));
        const HttpResult patch = server.patchToken(
            device.token.tokenId,
            QJsonObject{ { QStringLiteral("deviceName"), QStringLiteral("Platine 2") } });
        QCOMPARE(patch.status, 200);
        QTest::qWait(120);
        QVERIFY(!client.disconnected);
        client.socket.close();
    }
    QVERIFY(waitFor([&server]() { return sessionCount(server.module.wsHub()) == 0; }, 2000));
}

// WS-10 : valeurs par défaut (15 s / 30 s), intervalle des ping mesuré,
// réponse pong du serveur à un ping client.
void TestApiWsHub::testWs10HeartbeatDefaultsAndInterval()
{
    HubServer server;
    QVERIFY(server.start());
    WsHub *hub = server.module.wsHub();
    QCOMPARE(hub->heartbeatIntervalMs(), 15000);
    QCOMPARE(hub->pongTimeoutMs(), 30000);
    QCOMPARE(hub->maxStateSessions(), 20);
    QCOMPARE(hub->ticketRateLimit(), 20);
    QCOMPARE(hub->maxPendingEvents(), 1000);

    hub->setHeartbeatIntervalMs(120);
    hub->setPongTimeoutMs(600);

    WsClient client;
    client.autoPong = true;
    const QString ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    QVERIFY(openAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));

    QVERIFY(waitFor([&client]() { return client.pingTimesMs.size() >= 2; }, 3000));
    const qint64 interval = client.pingTimesMs.at(1) - client.pingTimesMs.at(0);
    QVERIFY2(interval >= 60 && interval <= 600,
             qPrintable(QStringLiteral("Intervalle ping mesure : %1 ms").arg(interval)));
    QVERIFY(!client.disconnected);

    // ping client -> pong avec le meme id.
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("ping") },
                                 { QStringLiteral("id"), QStringLiteral("p1") } });
    QVERIFY(waitFor([&client]() {
        for (const QJsonObject &message : client.messages) {
            if (message.value(QStringLiteral("type")).toString() == QLatin1String("pong")
                && message.value(QStringLiteral("id")).toString() == QLatin1String("p1"))
                return true;
        }
        return false;
    }));

    // Avec pong, la session reste ouverte au-dela du delai de pong.
    QTest::qWait(700);
    QVERIFY(!client.disconnected);
    client.socket.close();
    QVERIFY(waitFor([hub]() { return sessionCount(hub) == 0; }, 2000));
}

// WS-11 : 50 messages invalides -> erreurs, pas de crash, serveur vivant.
void TestApiWsHub::testWs11InvalidMessages()
{
    HubServer server;
    QVERIFY(server.start());

    WsClient client;
    const QString ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    QVERIFY(openAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));

    for (int i = 0; i < 50; ++i)
        client.socket.sendTextMessage(QStringLiteral("message invalide %1").arg(i));

    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("error")) >= 50;
    }, 5000));
    const QList<QJsonObject> errors = client.allOfType(QStringLiteral("error"));
    QCOMPARE(errors.size(), 50);
    for (const QJsonObject &error : errors) {
        QCOMPARE(error.value(QStringLiteral("data")).toObject().value(QStringLiteral("code")).toString(),
                 QStringLiteral("validation_failed"));
        QVERIFY(!error.value(QStringLiteral("data")).toObject().value(QStringLiteral("message")).toString().isEmpty());
    }
    QVERIFY(!client.disconnected);

    // Messages JSON valides mais type inconnu ou sujet invalide.
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("inconnu") } });
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("subscribe") },
                                 { QStringLiteral("topics"), QJsonArray{ 12 } } });
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("subscribe") } });
    QVERIFY(waitFor([&client]() { return client.countOfType(QStringLiteral("error")) >= 53; }));

    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/health/live")).status,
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
void TestApiWsHub::testWs12SlowClient()
{
    HubServer server;
    QVERIFY(server.start());
    WsHub *hub = server.module.wsHub();
    QCOMPARE(hub->maxPendingEvents(), 1000);

    WsClient client;
    const QString ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());
    QVERIFY(openAndHello(client, server, ticket, QJsonArray{ QStringLiteral("house") }));
    QCOMPARE(client.countOfType(QStringLiteral("snapshot")), 1);

    // Aucune boucle d'événements pendant la publication : le client ne lit
    // pas et la file d'envoi dépasse 1000 événements.
    EventBus *bus = server.module.eventBus();
    for (int i = 0; i < 1001; ++i) {
        const EventBus::Event event = bus->publish(
            QStringLiteral("house"), QStringLiteral("device.updated"),
            QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                         { QStringLiteral("index"), i } });
        QVERIFY(event.isValid());
    }
    QVERIFY2(client.waitDisconnected(3000), qPrintable(client.lastError));
    QCOMPARE(client.closeCode, 4429);
    QVERIFY(waitFor([hub]() { return sessionCount(hub) == 0; }, 2000));
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/health/live")).status,
             200);
}

// WS-15 : 20 sessions d'état ouvertes -> le 21e ticket renvoie
// 429 session_limit_reached avec Retry-After 30.
void TestApiWsHub::testWs15SessionLimit()
{
    HubServer server;
    QVERIFY(server.start());
    WsHub *hub = server.module.wsHub();
    QCOMPARE(hub->maxStateSessions(), 20);

    std::vector<std::unique_ptr<WsClient>> clients;
    for (int i = 0; i < 20; ++i) {
        int status = 0;
        const QString ticket = server.issueTicket(server.lectureToken, &status);
        QCOMPARE(status, 201);
        QVERIFY(!ticket.isEmpty());
        auto client = std::make_unique<WsClient>();
        QVERIFY(openAndHello(*client, server, ticket, QJsonArray{ QStringLiteral("house") }));
        QCOMPARE(client->countOfType(QStringLiteral("snapshot")), 1);
        clients.push_back(std::move(client));
    }
    QVERIFY(waitFor([hub]() { return sessionCount(hub) == 20; }));

    const HttpResult refused = server.requestTicket(server.lectureHeaders());
    QCOMPARE(refused.status, 429);
    QVERIFY(refused.contentType.startsWith("application/json"));
    QCOMPARE(errorCode(refused.json), QStringLiteral("session_limit_reached"));
    QVERIFY(!errorMessage(refused.json).isEmpty());
    QCOMPARE(refused.retryAfter, 30);
    QVERIFY(!refused.json.value(QStringLiteral("requestId")).toString().isEmpty());
    QVERIFY(refused.raw.contains("20"));

    for (auto &client : clients)
        client->socket.close();
    QVERIFY(waitFor([hub]() { return sessionCount(hub) == 0; }, 3000));
}

// JT-11 : un ticket utilisé une fois -> second essai refusé 4401.
void TestApiWsHub::testJt11TicketReplay()
{
    HubServer server;
    QVERIFY(server.start());
    const QString ticket = server.issueTicket(server.lectureToken);
    QVERIFY(!ticket.isEmpty());

    {
        WsClient first;
        QVERIFY(openAndHello(first, server, ticket, QJsonArray{ QStringLiteral("house") }));
        QCOMPARE(first.countOfType(QStringLiteral("snapshot")), 1);
        first.socket.close();
        QVERIFY(first.waitDisconnected(2000));
    }
    QVERIFY(waitFor([&server]() { return sessionCount(server.module.wsHub()) == 0; }, 2000));

    {
        WsClient second;
        second.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
        QVERIFY2(second.waitDisconnected(2000), qPrintable(second.lastError));
        QCOMPARE(second.closeCode, 4401);
        QVERIFY(second.messages.isEmpty());
    }
}

// JT-12 : ticket utilisé après 30 s -> refusé 4401.
void TestApiWsHub::testJt12TicketExpiry()
{
    HubServer server;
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
    QCOMPARE(sessionCount(server.module.wsHub()), 0);
}

// JT-13 : 21 tickets en une minute pour le même appareil -> 20 acceptés,
// le 21e renvoie 429 rate_limited.
void TestApiWsHub::testJt13TicketRateLimit()
{
    HubServer server;
    QVERIFY(server.start());
    QCOMPARE(server.module.wsHub()->ticketRateLimit(), 20);

    for (int i = 0; i < 20; ++i) {
        const HttpResult result = server.requestTicket(server.lectureHeaders());
        QCOMPARE(result.status, 201);
        const QString ticket = result.json.value(QStringLiteral("ticket")).toString();
        QVERIFY(ticket.startsWith(QStringLiteral("wst_")));
        QCOMPARE(result.json.value(QStringLiteral("expiresIn")).toInt(), 30);
        QVERIFY(!result.raw.contains(server.lectureToken.toUtf8()));
    }
    const HttpResult refused = server.requestTicket(server.lectureHeaders());
    QCOMPARE(refused.status, 429);
    QCOMPARE(errorCode(refused.json), QStringLiteral("rate_limited"));
    QVERIFY(refused.retryAfter >= 1 && refused.retryAfter <= 60);
    QVERIFY(!refused.json.contains(QStringLiteral("ticket")));
    QVERIFY(!refused.raw.contains(server.lectureToken.toUtf8()));

    // Un autre appareil garde son propre quota.
    TokenStore *store = server.module.tokenStore();
    const TokenStore::IssueResult other = store->issueToken(
        QStringLiteral("Smartphone"), QStringLiteral("mobile"), QStringLiteral("lecture"),
        QStringLiteral("mobile-ws"));
    QVERIFY(other.ok);
    const HttpResult otherResult = server.requestTicket(bearerHeaders(other.plainToken));
    QCOMPARE(otherResult.status, 201);
    QVERIFY(otherResult.json.value(QStringLiteral("ticket")).toString().startsWith(
        QStringLiteral("wst_")));
}

QTEST_MAIN(TestApiWsHub)
#include "test_api_ws_hub.moc"
