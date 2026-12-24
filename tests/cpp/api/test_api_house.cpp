#include "ApiConfig.h"
#include "ApiModule.h"
#include "HouseAdapter.h"
#include "HouseController.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "TokenStore.h"
#include "WsHub.h"

#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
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
#include <QWebSocketServer>
#include <QtTest/QtTest>

// ═══════════════════════════════════════════════════════
//  test_api_house — T-15 : pièces, appareils et scènes en lecture,
//  et publication des événements d'appareil.
//  Un faux service HomeGraph (WebSocket) simule le service domotique
//  existant. Un vrai ApiModule (HTTP + WebSocket) lit ce service.
//  Couvre : RL-01 (routes /rooms, /devices, /devices/{id}, /scenes),
//  filtres et pagination, WS-03 (state.changed routé vers device:<id>
//  et house depuis un changement simulé du service), WS-04 (filtre),
//  snapshot house et 503 quand le service domotique n'a pas de données.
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

QJsonObject findById(const QJsonArray &items, const QString &key, const QString &value)
{
    for (const QJsonValue &item : items) {
        const QJsonObject object = item.toObject();
        if (object.value(key).toString() == value)
            return object;
    }
    return QJsonObject();
}

struct WsClient {
    QWebSocket socket;
    QList<QJsonObject> messages;
    bool connected = false;
    bool disconnected = false;
    int closeCode = 0;

    WsClient()
    {
        QObject::connect(&socket, &QWebSocket::connected, &socket,
                         [this]() { connected = true; });
        QObject::connect(&socket, &QWebSocket::disconnected, &socket, [this]() {
            disconnected = true;
            closeCode = static_cast<int>(socket.closeCode());
        });
        QObject::connect(&socket, &QWebSocket::textMessageReceived, &socket,
                         [this](const QString &text) {
                             const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
                             if (!document.isObject())
                                 return;
                             const QJsonObject message = document.object();
                             messages.append(message);
                             if (message.value(QStringLiteral("type")).toString()
                                 == QLatin1String("ping")) {
                                 QJsonObject pong;
                                 pong.insert(QStringLiteral("type"), QStringLiteral("pong"));
                                 if (message.contains(QStringLiteral("id")))
                                     pong.insert(QStringLiteral("id"),
                                                 message.value(QStringLiteral("id")));
                                 sendJson(pong);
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
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("ticket"), ticket);
        url.setQuery(query);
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
};

// Faux service HomeGraph : même protocole WebSocket que
// python/domotique/homegraph_server.py (message ready, actions en JSON).
struct FakeHomeGraph {
    QWebSocketServer server{ QStringLiteral("fake-homegraph"),
                             QWebSocketServer::NonSecureMode };
    QList<QWebSocket *> sockets;
    QJsonArray devices;
    QJsonArray rooms;
    QJsonArray scenarios;
    int listDevicesRequests = 0;
    int listRoomsRequests = 0;
    int listScenariosRequests = 0;
    QUrl url;

    ~FakeHomeGraph()
    {
        server.close();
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
                                      { QStringLiteral("service"), QStringLiteral("homegraph") },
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
                                     } else if (action == QLatin1String("list_devices")) {
                                         ++listDevicesRequests;
                                         send(ws, QJsonObject{
                                                       { QStringLiteral("ok"), true },
                                                       { QStringLiteral("data"),
                                                         QJsonObject{
                                                             { QStringLiteral("devices"), devices },
                                                             { QStringLiteral("count"),
                                                               devices.size() } } } });
                                     } else if (action == QLatin1String("list_rooms")) {
                                         ++listRoomsRequests;
                                         send(ws, QJsonObject{
                                                       { QStringLiteral("ok"), true },
                                                       { QStringLiteral("data"),
                                                         QJsonObject{
                                                             { QStringLiteral("rooms"), rooms } } } });
                                     } else if (action == QLatin1String("list_scenarios")) {
                                         ++listScenariosRequests;
                                         send(ws, QJsonObject{
                                                       { QStringLiteral("ok"), true },
                                                       { QStringLiteral("data"),
                                                         QJsonObject{
                                                             { QStringLiteral("scenarios"),
                                                               scenarios } } } });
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

    static void send(QWebSocket *ws, const QJsonObject &object)
    {
        if (!ws || ws->state() != QAbstractSocket::ConnectedState)
            return;
        ws->sendTextMessage(
            QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    }

    void setDeviceState(const QString &deviceId, const QJsonObject &state)
    {
        for (int index = 0; index < devices.size(); ++index) {
            QJsonObject device = devices.at(index).toObject();
            if (device.value(QStringLiteral("id_exo")).toString() != deviceId)
                continue;
            device.insert(QStringLiteral("state"), state);
            devices.replace(index, device);
            return;
        }
    }
};

void fillFakeHomeGraph(FakeHomeGraph &fake)
{
    fake.rooms = QJsonArray{
        QJsonObject{ { QStringLiteral("id"), QStringLiteral("salon") },
                     { QStringLiteral("name"), QStringLiteral("Salon") },
                     { QStringLiteral("floor"), QStringLiteral("0") },
                     { QStringLiteral("icon"), QStringLiteral("sofa") } },
        QJsonObject{ { QStringLiteral("id"), QStringLiteral("cuisine") },
                     { QStringLiteral("name"), QStringLiteral("Cuisine") },
                     { QStringLiteral("floor"), QStringLiteral("0") },
                     { QStringLiteral("icon"), QStringLiteral("kitchen") } },
    };
    fake.devices = QJsonArray{
        QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("salon-lampe-01") },
                     { QStringLiteral("name"), QStringLiteral("Lampe salon") },
                     { QStringLiteral("type"), QStringLiteral("light") },
                     { QStringLiteral("room_id"), QStringLiteral("salon") },
                     { QStringLiteral("capabilities"),
                       QJsonArray{ QStringLiteral("on_off"), QStringLiteral("brightness") } },
                     { QStringLiteral("state"),
                       QJsonObject{ { QStringLiteral("on"), true },
                                    { QStringLiteral("level"), 40 } } },
                     { QStringLiteral("online"), true },
                     { QStringLiteral("vendor"), QStringLiteral("FakeVendor") },
                     { QStringLiteral("source"), QStringLiteral("test-fake") },
                     { QStringLiteral("last_seen"), 1766304000.0 } },
        QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("salon-volet-01") },
                     { QStringLiteral("name"), QStringLiteral("Volet salon") },
                     { QStringLiteral("type"), QStringLiteral("shutter") },
                     { QStringLiteral("room_id"), QStringLiteral("salon") },
                     { QStringLiteral("capabilities"),
                       QJsonArray{ QStringLiteral("on_off"), QStringLiteral("position") } },
                     { QStringLiteral("state"),
                       QJsonObject{ { QStringLiteral("position"), 60 } } },
                     { QStringLiteral("online"), true },
                     { QStringLiteral("vendor"), QStringLiteral("FakeVendor") },
                     { QStringLiteral("source"), QStringLiteral("test-fake") },
                     { QStringLiteral("last_seen"), 1766304000.0 } },
        QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("salon-capteur-01") },
                     { QStringLiteral("name"), QStringLiteral("Capteur salon") },
                     { QStringLiteral("type"), QStringLiteral("sensor") },
                     { QStringLiteral("room_id"), QStringLiteral("salon") },
                     { QStringLiteral("capabilities"), QJsonArray() },
                     { QStringLiteral("state"), QJsonObject() },
                     { QStringLiteral("online"), false },
                     { QStringLiteral("source"), QStringLiteral("test-fake") },
                     { QStringLiteral("last_seen"), 1766304000.0 } },
        QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("salon-cuisine-prise-01") },
                     { QStringLiteral("name"), QStringLiteral("Prise cuisine") },
                     { QStringLiteral("type"), QStringLiteral("plug") },
                     { QStringLiteral("room_id"), QStringLiteral("cuisine") },
                     { QStringLiteral("capabilities"),
                       QJsonArray{ QStringLiteral("on_off") } },
                     { QStringLiteral("state"),
                       QJsonObject{ { QStringLiteral("on"), false },
                                    { QStringLiteral("power"), 0 } } },
                     { QStringLiteral("online"), true },
                     { QStringLiteral("vendor"), QStringLiteral("FakeVendor") },
                     { QStringLiteral("source"), QStringLiteral("test-fake") },
                     { QStringLiteral("last_seen"), 1766304000.0 } },
    };
    fake.scenarios = QJsonArray{
        QJsonObject{ { QStringLiteral("name"), QStringLiteral("Soirée") },
                     { QStringLiteral("description"),
                       QStringLiteral("Lumières tamisées du salon") },
                     { QStringLiteral("builtin"), true } },
        QJsonObject{ { QStringLiteral("name"), QStringLiteral("Nuit") },
                     { QStringLiteral("description"),
                       QStringLiteral("Éteint la maison") },
                     { QStringLiteral("builtin"), true } },
    };
}

struct HouseServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString configPath;
    QString lectureToken;

    ~HouseServer() { module.stop(); }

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
        configPath = temp.filePath(QStringLiteral("api.json"));
        if (!JsonFileStore::writeObject(configPath, root, &error))
            return false;

        module.setServiceRegistry(&registry);
        module.setHomeGraphUrl(homeGraphUrl);
        if (!module.start(configPath) || module.port() != port)
            return false;

        TokenStore *store = module.tokenStore();
        const TokenStore::IssueResult lecture = store->issueToken(
            QStringLiteral("Platine entree"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("house-platine"));
        if (!lecture.ok)
            return false;
        lectureToken = lecture.plainToken;
        return true;
    }

    Headers lectureHeaders() const { return bearerHeaders(lectureToken); }

    QString issueTicket()
    {
        const HttpResult result = httpRequest(port, QByteArrayLiteral("POST"),
                                              QStringLiteral("/api/v1/ws-tickets"),
                                              QByteArray(), lectureHeaders());
        if (result.status != 201)
            return QString();
        return result.json.value(QStringLiteral("ticket")).toString();
    }
};

} // namespace

class TestApiHouse : public QObject
{
    Q_OBJECT

private slots:
    void testRoutesLecture();
    void testStateChangedRoutingWs03();
    void testServiceIndisponible();
};

// RL-01 : GET /rooms, /devices, /devices/{id}, /scenes répondent en lecture,
// avec filtres, pagination et erreurs du contrat.
void TestApiHouse::testRoutesLecture()
{
    FakeHomeGraph fake;
    fillFakeHomeGraph(fake);
    QVERIFY(fake.start());
    HouseServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(waitFor([&server]() {
        HouseAdapter *adapter = server.module.houseAdapter();
        return adapter && adapter->isConnected() && adapter->hasData();
    }));
    QVERIFY(fake.listRoomsRequests >= 1);
    QVERIFY(fake.listScenariosRequests >= 1);
    QVERIFY(fake.listDevicesRequests >= 1);

    // Sans jeton : 401. Avec un jeton lecture : 200.
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/rooms"))
                 .status,
             401);

    const HttpResult rooms = httpRequest(server.port, QByteArrayLiteral("GET"),
                                         QStringLiteral("/api/v1/rooms"), QByteArray(),
                                         server.lectureHeaders());
    QCOMPARE(rooms.status, 200);
    const QJsonArray roomItems = rooms.json.value(QStringLiteral("items")).toArray();
    QCOMPARE(roomItems.size(), 2);
    const QJsonObject salon =
        findById(roomItems, QStringLiteral("roomId"), QStringLiteral("salon"));
    QVERIFY(!salon.isEmpty());
    QCOMPARE(salon.value(QStringLiteral("name")).toString(), QStringLiteral("Salon"));
    QCOMPARE(salon.value(QStringLiteral("floor")).toString(), QStringLiteral("0"));
    QCOMPARE(salon.value(QStringLiteral("deviceCount")).toInt(), 3);
    QCOMPARE(salon.value(QStringLiteral("activeCount")).toInt(), 1);
    QCOMPARE(salon.value(QStringLiteral("icon")).toString(), QStringLiteral("sofa"));
    const QJsonObject cuisine =
        findById(roomItems, QStringLiteral("roomId"), QStringLiteral("cuisine"));
    QVERIFY(!cuisine.isEmpty());
    QCOMPARE(cuisine.value(QStringLiteral("deviceCount")).toInt(), 1);
    QCOMPARE(cuisine.value(QStringLiteral("activeCount")).toInt(), 0);

    // Liste complète des appareils.
    const HttpResult allDevices = httpRequest(server.port, QByteArrayLiteral("GET"),
                                              QStringLiteral("/api/v1/devices"), QByteArray(),
                                              server.lectureHeaders());
    QCOMPARE(allDevices.status, 200);
    QCOMPARE(allDevices.json.value(QStringLiteral("page")).toInt(), 1);
    QCOMPARE(allDevices.json.value(QStringLiteral("limit")).toInt(), 50);
    QCOMPARE(allDevices.json.value(QStringLiteral("total")).toInt(), 4);
    const QJsonArray deviceItems = allDevices.json.value(QStringLiteral("items")).toArray();
    QCOMPARE(deviceItems.size(), 4);

    // Chaque appareil a les champs obligatoires du schéma Device.
    for (const QJsonValue &value : deviceItems) {
        const QJsonObject device = value.toObject();
        QVERIFY(device.value(QStringLiteral("deviceId")).isString());
        QVERIFY(device.value(QStringLiteral("name")).isString());
        QVERIFY(device.value(QStringLiteral("type")).isString());
        QVERIFY(device.value(QStringLiteral("capabilities")).isArray());
        QVERIFY(device.value(QStringLiteral("state")).isObject());
        const QString quality = device.value(QStringLiteral("quality")).toString();
        QVERIFY(quality == QLatin1String("confirmed")
                || quality == QLatin1String("estimated") || quality == QLatin1String("stale"));
        QVERIFY(device.value(QStringLiteral("online")).isBool());
        QVERIFY(QDateTime::fromString(device.value(QStringLiteral("lastSeen")).toString(),
                                      Qt::ISODate)
                    .isValid());
    }

    const QJsonObject lamp = findById(deviceItems, QStringLiteral("deviceId"),
                                      QStringLiteral("salon-lampe-01"));
    QVERIFY(!lamp.isEmpty());
    QCOMPARE(lamp.value(QStringLiteral("name")).toString(), QStringLiteral("Lampe salon"));
    QCOMPARE(lamp.value(QStringLiteral("type")).toString(), QStringLiteral("light"));
    QCOMPARE(lamp.value(QStringLiteral("roomId")).toString(), QStringLiteral("salon"));
    QCOMPARE(lamp.value(QStringLiteral("floor")).toString(), QStringLiteral("0"));
    const QJsonArray lampCaps = lamp.value(QStringLiteral("capabilities")).toArray();
    QVERIFY(lampCaps.contains(QJsonValue(QStringLiteral("on"))));
    QVERIFY(lampCaps.contains(QJsonValue(QStringLiteral("off"))));
    QVERIFY(lampCaps.contains(QJsonValue(QStringLiteral("toggle"))));
    QVERIFY(lampCaps.contains(QJsonValue(QStringLiteral("setLevel"))));
    QCOMPARE(lamp.value(QStringLiteral("state")).toObject().value(QStringLiteral("on")).toBool(),
             true);
    QCOMPARE(lamp.value(QStringLiteral("state")).toObject().value(QStringLiteral("level")).toInt(),
             40);
    QCOMPARE(lamp.value(QStringLiteral("quality")).toString(), QStringLiteral("confirmed"));
    QCOMPARE(lamp.value(QStringLiteral("online")).toBool(), true);
    QCOMPARE(lamp.value(QStringLiteral("vendor")).toString(), QStringLiteral("FakeVendor"));
    QCOMPARE(lamp.value(QStringLiteral("source")).toString(), QStringLiteral("test-fake"));

    const QJsonObject sensor = findById(deviceItems, QStringLiteral("deviceId"),
                                        QStringLiteral("salon-capteur-01"));
    QVERIFY(!sensor.isEmpty());
    QCOMPARE(sensor.value(QStringLiteral("online")).toBool(), false);
    QCOMPARE(sensor.value(QStringLiteral("quality")).toString(), QStringLiteral("stale"));

    // Filtres.
    const auto filteredTotal = [&server](const QString &query) {
        const HttpResult result = httpRequest(
            server.port, QByteArrayLiteral("GET"),
            QStringLiteral("/api/v1/devices?") + query, QByteArray(), server.lectureHeaders());
        return result.status == 200 ? result.json.value(QStringLiteral("total")).toInt() : -1;
    };
    QCOMPARE(filteredTotal(QStringLiteral("room=salon")), 3);
    QCOMPARE(filteredTotal(QStringLiteral("type=light")), 1);
    QCOMPARE(filteredTotal(QStringLiteral("state=on")), 1);
    QCOMPARE(filteredTotal(QStringLiteral("state=off")), 1);
    QCOMPARE(filteredTotal(QStringLiteral("q=prise")), 1);
    QCOMPARE(filteredTotal(QStringLiteral("room=salon&type=shutter")), 1);

    // Paramètres encodés : %XX, espace en '+' et espace en %20 décodés.
    QCOMPARE(filteredTotal(QStringLiteral("room=sal%6Fn")), 3);
    for (const QString &space : { QStringLiteral("+"), QStringLiteral("%20") })
        QCOMPARE(filteredTotal(QStringLiteral("q=Prise") + space + QStringLiteral("cuisine")),
                 1);

    // Pagination.
    const HttpResult page1 = httpRequest(
        server.port, QByteArrayLiteral("GET"),
        QStringLiteral("/api/v1/devices?page=1&limit=2"), QByteArray(), server.lectureHeaders());
    QCOMPARE(page1.status, 200);
    QCOMPARE(page1.json.value(QStringLiteral("items")).toArray().size(), 2);
    QCOMPARE(page1.json.value(QStringLiteral("total")).toInt(), 4);
    QCOMPARE(page1.json.value(QStringLiteral("nextPage")).toInt(), 2);
    const HttpResult page2 = httpRequest(
        server.port, QByteArrayLiteral("GET"),
        QStringLiteral("/api/v1/devices?page=2&limit=2"), QByteArray(), server.lectureHeaders());
    QCOMPARE(page2.status, 200);
    QCOMPARE(page2.json.value(QStringLiteral("items")).toArray().size(), 2);
    QVERIFY(!page2.json.contains(QStringLiteral("nextPage")));

    // Validation.
    const HttpResult badLimit = httpRequest(
        server.port, QByteArrayLiteral("GET"),
        QStringLiteral("/api/v1/devices?limit=0"), QByteArray(), server.lectureHeaders());
    QCOMPARE(badLimit.status, 422);
    QCOMPARE(errorCode(badLimit.json), QStringLiteral("validation_failed"));
    const HttpResult badPage = httpRequest(
        server.port, QByteArrayLiteral("GET"),
        QStringLiteral("/api/v1/devices?page=abc"), QByteArray(), server.lectureHeaders());
    QCOMPARE(badPage.status, 422);

    // Fiche d'un appareil.
    const HttpResult one = httpRequest(
        server.port, QByteArrayLiteral("GET"),
        QStringLiteral("/api/v1/devices/salon-lampe-01"), QByteArray(), server.lectureHeaders());
    QCOMPARE(one.status, 200);
    QCOMPARE(one.json.value(QStringLiteral("deviceId")).toString(),
             QStringLiteral("salon-lampe-01"));
    const HttpResult unknown = httpRequest(
        server.port, QByteArrayLiteral("GET"),
        QStringLiteral("/api/v1/devices/inconnu"), QByteArray(), server.lectureHeaders());
    QCOMPARE(unknown.status, 404);
    QCOMPARE(errorCode(unknown.json), QStringLiteral("not_found"));

    // Scènes.
    const HttpResult scenes = httpRequest(server.port, QByteArrayLiteral("GET"),
                                          QStringLiteral("/api/v1/scenes"), QByteArray(),
                                          server.lectureHeaders());
    QCOMPARE(scenes.status, 200);
    const QJsonArray sceneItems = scenes.json.value(QStringLiteral("items")).toArray();
    QCOMPARE(sceneItems.size(), 2);
    const QJsonObject evening =
        findById(sceneItems, QStringLiteral("sceneId"), QStringLiteral("scene-soiree"));
    QVERIFY(!evening.isEmpty());
    QCOMPARE(evening.value(QStringLiteral("name")).toString(), QStringLiteral("Soirée"));
    QCOMPARE(evening.value(QStringLiteral("requiresConfirmation")).toBool(), false);
    QCOMPARE(evening.value(QStringLiteral("riskLevel")).toString(), QStringLiteral("low"));
    const QJsonObject night =
        findById(sceneItems, QStringLiteral("sceneId"), QStringLiteral("scene-nuit"));
    QVERIFY(!night.isEmpty());
    QCOMPARE(night.value(QStringLiteral("requiresConfirmation")).toBool(), true);
    QCOMPARE(night.value(QStringLiteral("riskLevel")).toString(), QStringLiteral("high"));
}

// WS-03 : un changement d'appareil simulé dans le service domotique produit
// state.changed, livré aux abonnés de device:<id> et de house, avec un seq
// croissant. WS-04 : l'abonné device:<id> ne reçoit rien d'un autre appareil.
void TestApiHouse::testStateChangedRoutingWs03()
{
    FakeHomeGraph fake;
    fillFakeHomeGraph(fake);
    QVERIFY(fake.start());
    HouseServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(waitFor([&server]() {
        HouseAdapter *adapter = server.module.houseAdapter();
        return adapter && adapter->isConnected() && adapter->hasData();
    }));
    server.module.houseAdapter()->setPollIntervalMs(40);

    const QString houseTicket = server.issueTicket();
    QVERIFY(!houseTicket.isEmpty());
    WsClient houseClient;
    houseClient.open(server.port, QStringLiteral("/api/v1/ws"), houseTicket);
    QVERIFY(houseClient.waitConnected());
    houseClient.sendHello(QJsonArray{ QStringLiteral("house"), QStringLiteral("status") });
    QVERIFY(houseClient.waitSnapshot());
    const QJsonObject houseSnapshot = houseClient.firstOfType(QStringLiteral("snapshot"));
    const QJsonObject snapshotHouse = houseSnapshot.value(QStringLiteral("data"))
                                          .toObject()
                                          .value(QStringLiteral("house"))
                                          .toObject();
    QCOMPARE(snapshotHouse.value(QStringLiteral("devices")).toArray().size(), 4);
    QCOMPARE(snapshotHouse.value(QStringLiteral("rooms")).toArray().size(), 2);
    QCOMPARE(snapshotHouse.value(QStringLiteral("scenes")).toArray().size(), 2);
    const qint64 snapshotSeq =
        houseSnapshot.value(QStringLiteral("seq")).toVariant().toLongLong();

    const QString deviceTicket = server.issueTicket();
    QVERIFY(!deviceTicket.isEmpty());
    WsClient deviceClient;
    deviceClient.open(server.port, QStringLiteral("/api/v1/ws"), deviceTicket);
    QVERIFY(deviceClient.waitConnected());
    deviceClient.sendHello(QJsonArray{ QStringLiteral("device:salon-lampe-01") });
    QVERIFY(deviceClient.waitSnapshot());
    const QJsonObject deviceSnapshot = deviceClient.firstOfType(QStringLiteral("snapshot"));
    const QJsonObject deviceSnapshotData =
        deviceSnapshot.value(QStringLiteral("data")).toObject();
    QCOMPARE(deviceSnapshotData.value(QStringLiteral("device:salon-lampe-01"))
                 .toObject()
                 .value(QStringLiteral("deviceId"))
                 .toString(),
             QStringLiteral("salon-lampe-01"));
    QVERIFY(!deviceSnapshotData.contains(QStringLiteral("house")));

    // Changement d'appareil simulé côté service domotique.
    fake.setDeviceState(QStringLiteral("salon-lampe-01"),
                        QJsonObject{ { QStringLiteral("on"), false },
                                     { QStringLiteral("level"), 0 } });
    QVERIFY(waitFor([&]() {
        return houseClient.countOfType(QStringLiteral("state.changed")) >= 1
            && deviceClient.countOfType(QStringLiteral("state.changed")) >= 1;
    }));

    const QJsonObject houseEvent = houseClient.firstOfType(QStringLiteral("state.changed"));
    QCOMPARE(houseEvent.value(QStringLiteral("topic")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(houseEvent.value(QStringLiteral("type")).toString(),
             QStringLiteral("state.changed"));
    const qint64 firstSeq = houseEvent.value(QStringLiteral("seq")).toVariant().toLongLong();
    QVERIFY(firstSeq > snapshotSeq);
    const QJsonObject data = houseEvent.value(QStringLiteral("data")).toObject();
    QCOMPARE(data.value(QStringLiteral("on")).toBool(), false);
    QCOMPARE(data.value(QStringLiteral("level")).toInt(), 0);
    QCOMPARE(data.value(QStringLiteral("quality")).toString(), QStringLiteral("confirmed"));
    QCOMPARE(data.value(QStringLiteral("online")).toBool(), true);

    const QJsonObject deviceEvent = deviceClient.firstOfType(QStringLiteral("state.changed"));
    QCOMPARE(deviceEvent.value(QStringLiteral("seq")).toVariant().toLongLong(), firstSeq);
    QCOMPARE(deviceEvent.value(QStringLiteral("topic")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(deviceEvent.value(QStringLiteral("data")).toObject().value(QStringLiteral("on")).toBool(),
             false);

    // La lecture HTTP reflète le nouvel état.
    const HttpResult lamp = httpRequest(
        server.port, QByteArrayLiteral("GET"),
        QStringLiteral("/api/v1/devices/salon-lampe-01"), QByteArray(), server.lectureHeaders());
    QCOMPARE(lamp.status, 200);
    QCOMPARE(lamp.json.value(QStringLiteral("state")).toObject()
                 .value(QStringLiteral("on")).toBool(),
             false);

    // Changement d'un autre appareil : house le reçoit, device:<id> non.
    fake.setDeviceState(QStringLiteral("salon-cuisine-prise-01"),
                        QJsonObject{ { QStringLiteral("on"), true },
                                     { QStringLiteral("power"), 12 } });
    QVERIFY(waitFor([&houseClient]() {
        return houseClient.countOfType(QStringLiteral("state.changed")) >= 2;
    }));
    QTest::qWait(150);
    QCOMPARE(deviceClient.countOfType(QStringLiteral("state.changed")), 1);
    const QJsonObject second = houseClient.allOfType(QStringLiteral("state.changed")).last();
    QCOMPARE(second.value(QStringLiteral("topic")).toString(),
             QStringLiteral("device:salon-cuisine-prise-01"));
    QVERIFY(second.value(QStringLiteral("seq")).toVariant().toLongLong() > firstSeq);

    houseClient.socket.close();
    deviceClient.socket.close();
    QVERIFY(houseClient.waitDisconnected(2000));
    QVERIFY(deviceClient.waitDisconnected(2000));
}

// Sans données du service domotique : 503 subsystem_unavailable ; sans jeton
// la réponse reste 401 (contrôle d'authentification d'abord).
void TestApiHouse::testServiceIndisponible()
{
    const quint16 deadPort = freePort();
    QVERIFY(deadPort != 0);
    HouseServer server;
    QVERIFY(server.start(QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(deadPort))));
    QTest::qWait(100);
    QVERIFY(server.module.houseAdapter() != nullptr);
    QVERIFY(!server.module.houseAdapter()->hasData());

    const QByteArray paths[] = {
        QByteArrayLiteral("/api/v1/rooms"),
        QByteArrayLiteral("/api/v1/devices"),
        QByteArrayLiteral("/api/v1/devices/salon-lampe-01"),
        QByteArrayLiteral("/api/v1/scenes"),
    };
    for (const QByteArray &path : paths) {
        const HttpResult result = httpRequest(
            server.port, QByteArrayLiteral("GET"), QString::fromLatin1(path), QByteArray(),
            server.lectureHeaders());
        QCOMPARE(result.status, 503);
        QCOMPARE(errorCode(result.json), QStringLiteral("subsystem_unavailable"));
    }
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/devices"))
                 .status,
             401);
}

QTEST_MAIN(TestApiHouse)
#include "test_api_house.moc"
