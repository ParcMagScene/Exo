#include "ApiConfig.h"
#include "ApiModule.h"
#include "CameraAdapter.h"
#include "CameraController.h"
#include "FloorplanAdapter.h"
#include "FloorplanController.h"
#include "NetworkAdapter.h"
#include "NetworkController.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "TokenStore.h"
#include "WsHub.h"
#include "floorplan/FloorPlanModel.h"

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
#include <QWebSocketServer>
#include <QtTest/QtTest>

#include <functional>

// ═══════════════════════════════════════════════════════
//  test_api_plan_reseau_cameras — T-16 : plan 2D, carte réseau (CM-18)
//  et liste des caméras en lecture, avec leurs événements.
//  - GET /api/v1/floorplan/{floor} lit le plan via app/floorplan
//    (lecture seule) ; une modification du plan publie floorplan.updated.
//  - GET /api/v1/network/map lit le service réseau existant (faux serveur
//    WebSocket, action get_topology) et publie network.updated (CM-18).
//  - GET /api/v1/cameras lit le service caméra existant (faux serveur
//    WebSocket, action list_cameras) et publie camera.state.changed sur
//    camera:<id>, routé aussi vers cameras.
//  Aucun secret (mot de passe, jeton, URL de flux) dans les réponses.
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

bool isIsoDate(const QString &text)
{
    const QDateTime parsed = QDateTime::fromString(text, Qt::ISODate);
    return parsed.isValid();
}

// Faux service WebSocket générique : même protocole que les services
// existants (message ready, actions en JSON avec ok/data).
struct FakeService {
    QWebSocketServer server{ QStringLiteral("fake-service"), QWebSocketServer::NonSecureMode };
    QList<QWebSocket *> sockets;
    std::function<QJsonObject(const QString &action)> handler;
    QJsonObject readyMessage;
    QUrl url;
    int requests = 0;

    ~FakeService() { server.close(); }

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
                send(ws, readyMessage);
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
                                     if (!handler)
                                         return;
                                     send(ws, handler(action));
                                 });
            }
        });
        return true;
    }
};

struct WsClient {
    QWebSocket socket;
    QList<QJsonObject> messages;
    bool connected = false;
    bool disconnected = false;

    WsClient()
    {
        QObject::connect(&socket, &QWebSocket::connected, &socket,
                         [this]() { connected = true; });
        QObject::connect(&socket, &QWebSocket::disconnected, &socket,
                         [this]() { disconnected = true; });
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

    bool waitSnapshot(int timeoutMs = 3000)
    {
        return waitFor([this]() { return countOfType(QStringLiteral("snapshot")) > 0; },
                       timeoutMs);
    }

    bool waitEvent(const QString &type, int count = 1, int timeoutMs = 4000)
    {
        return waitFor([this, &type, count]() { return countOfType(type) >= count; },
                       timeoutMs);
    }
};

struct PlanServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString configPath;
    QString lectureToken;

    ~PlanServer() { module.stop(); }

    QString writePlanFile(const QJsonObject &plan)
    {
        const QString path = temp.filePath(QStringLiteral("floorplan.json"));
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return QString();
        file.write(QJsonDocument(plan).toJson(QJsonDocument::Indented));
        file.close();
        return path;
    }

    bool start(const QUrl &networkUrl = QUrl(), const QUrl &cameraUrl = QUrl())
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
        if (networkUrl.isValid() && !networkUrl.isEmpty())
            module.setNetworkUrl(networkUrl);
        if (cameraUrl.isValid() && !cameraUrl.isEmpty())
            module.setCameraServiceUrl(cameraUrl);
        if (!module.start(configPath) || module.port() != port)
            return false;

        TokenStore *store = module.tokenStore();
        const TokenStore::IssueResult lecture = store->issueToken(
            QStringLiteral("Platine entree"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("plan-reseau-cameras"));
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

QJsonObject samplePlan()
{
    return QJsonObject{
        { QStringLiteral("version"), 1 },
        { QStringLiteral("name"), QStringLiteral("Rez-de-chaussée") },
        { QStringLiteral("items"),
          QJsonArray{
              QJsonObject{ { QStringLiteral("id"), QStringLiteral("room-salon") },
                           { QStringLiteral("type"), QStringLiteral("room") },
                           { QStringLiteral("position"), QJsonArray{ 0, 0 } },
                           { QStringLiteral("size"), QJsonArray{ 6, 5 } },
                           { QStringLiteral("rotation"), 0 },
                           { QStringLiteral("properties"),
                             QJsonObject{ { QStringLiteral("roomId"), QStringLiteral("salon") },
                                          { QStringLiteral("name"), QStringLiteral("Salon") } } } },
              QJsonObject{ { QStringLiteral("id"), QStringLiteral("wall-1") },
                           { QStringLiteral("type"), QStringLiteral("wall") },
                           { QStringLiteral("position"), QJsonArray{ 0, 0 } },
                           { QStringLiteral("size"), QJsonArray{ 6, 0 } },
                           { QStringLiteral("rotation"), 0 },
                           { QStringLiteral("properties"),
                             QJsonObject{ { QStringLiteral("thickness"), 0.2 } } } },
              QJsonObject{ { QStringLiteral("id"), QStringLiteral("item-lampe-salon") },
                           { QStringLiteral("type"), QStringLiteral("device") },
                           { QStringLiteral("position"), QJsonArray{ 2, 3 } },
                           { QStringLiteral("size"), QJsonArray{ 0.6, 0.6 } },
                           { QStringLiteral("rotation"), 0 },
                           { QStringLiteral("properties"),
                             QJsonObject{ { QStringLiteral("name"), QStringLiteral("Lampe salon") },
                                          { QStringLiteral("roomId"), QStringLiteral("salon") },
                                          { QStringLiteral("icon"), QStringLiteral("bulb") } } },
                           { QStringLiteral("linkedDeviceId"),
                             QStringLiteral("salon-lampe-01") } },
              QJsonObject{ { QStringLiteral("id"), QStringLiteral("item-canape") },
                           { QStringLiteral("type"), QStringLiteral("furniture") },
                           { QStringLiteral("position"), QJsonArray{ 1, 4 } },
                           { QStringLiteral("size"), QJsonArray{ 2, 0.9 } },
                           { QStringLiteral("rotation"), 0 },
                           { QStringLiteral("properties"),
                             QJsonObject{ { QStringLiteral("name"), QStringLiteral("Canapé") },
                                          { QStringLiteral("roomId"), QStringLiteral("salon") } } } },
          } }
    };
}

void fillNetwork(FakeService &fake, QJsonArray &nodes, QJsonArray &links)
{
    fake.readyMessage = QJsonObject{ { QStringLiteral("type"), QStringLiteral("ready") },
                                     { QStringLiteral("service"), QStringLiteral("network_map") },
                                     { QStringLiteral("version"), QStringLiteral("v2") } };
    fake.handler = [&nodes, &links](const QString &action) {
        if (action == QLatin1String("get_topology")) {
            return QJsonObject{
                { QStringLiteral("ok"), true },
                { QStringLiteral("data"),
                  QJsonObject{ { QStringLiteral("nodes"), nodes },
                               { QStringLiteral("links"), links },
                               { QStringLiteral("stats"),
                                 QJsonObject{ { QStringLiteral("nodes"), nodes.size() } } } } } };
        }
        return QJsonObject{ { QStringLiteral("ok"), false },
                            { QStringLiteral("error"), QStringLiteral("action inconnue") } };
    };
}

void fillCameras(FakeService &fake, QJsonArray &cameras)
{
    fake.readyMessage = QJsonObject{ { QStringLiteral("type"), QStringLiteral("ready") },
                                     { QStringLiteral("service"), QStringLiteral("camera") },
                                     { QStringLiteral("version"), QStringLiteral("v3") } };
    fake.handler = [&cameras](const QString &action) {
        if (action == QLatin1String("list_cameras")) {
            return QJsonObject{
                { QStringLiteral("ok"), true },
                { QStringLiteral("data"),
                  QJsonObject{ { QStringLiteral("devices"), cameras },
                               { QStringLiteral("error"), QString() } } } };
        }
        return QJsonObject{ { QStringLiteral("ok"), false },
                            { QStringLiteral("error"), QStringLiteral("action inconnue") } };
    };
}

void setCameraState(QJsonArray &cameras,
                    const QString &cameraId,
                    bool online,
                    bool isPrivate)
{
    for (int index = 0; index < cameras.size(); ++index) {
        QJsonObject camera = cameras.at(index).toObject();
        if (camera.value(QStringLiteral("id")).toString() != cameraId)
            continue;
        camera.insert(QStringLiteral("online"), online);
        camera.insert(QStringLiteral("private"), isPrivate);
        cameras.replace(index, camera);
        return;
    }
}

} // namespace

class TestApiPlanReseauCameras : public QObject
{
    Q_OBJECT

private slots:
    void testFloorplanLectureEtEvenement();
    void testNetworkMapCm18();
    void testCamerasEtEvenements();
    void testServicesIndisponibles();
};

// Plan 2D : GET /floorplan/{floor} au schéma Floorplan, 404 si étage
// inconnu, et modification du plan -> floorplan.updated + nouvelle version.
void TestApiPlanReseauCameras::testFloorplanLectureEtEvenement()
{
    PlanServer server;
    const QString planPath = server.writePlanFile(samplePlan());
    QVERIFY(!planPath.isEmpty());
    server.module.setFloorplanPath(planPath);
    QVERIFY(server.start());

    // Sans jeton : 401.
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/floorplan/0"))
                 .status,
             401);

    const HttpResult first = httpRequest(server.port, QByteArrayLiteral("GET"),
                                         QStringLiteral("/api/v1/floorplan/0"), QByteArray(),
                                         server.lectureHeaders());
    QCOMPARE(first.status, 200);
    const QJsonObject plan = first.json;
    QCOMPARE(plan.value(QStringLiteral("floorId")).toString(), QStringLiteral("0"));
    QCOMPARE(plan.value(QStringLiteral("name")).toString(),
             QStringLiteral("Rez-de-chaussée"));
    const QString firstVersion = plan.value(QStringLiteral("version")).toString();
    QVERIFY(firstVersion.startsWith(QStringLiteral("v1-")));
    QVERIFY(plan.value(QStringLiteral("width")).toDouble() > 0.0);
    QVERIFY(plan.value(QStringLiteral("height")).toDouble() > 0.0);
    QVERIFY(isIsoDate(plan.value(QStringLiteral("updatedAt")).toString()));

    const QJsonArray rooms = plan.value(QStringLiteral("rooms")).toArray();
    QCOMPARE(rooms.size(), 1);
    const QJsonObject salon = rooms.at(0).toObject();
    QCOMPARE(salon.value(QStringLiteral("roomId")).toString(), QStringLiteral("salon"));
    QCOMPARE(salon.value(QStringLiteral("name")).toString(), QStringLiteral("Salon"));
    QCOMPARE(salon.value(QStringLiteral("x")).toDouble(), 0.0);
    QCOMPARE(salon.value(QStringLiteral("y")).toDouble(), 0.0);
    QCOMPARE(salon.value(QStringLiteral("width")).toDouble(), 6.0);
    QCOMPARE(salon.value(QStringLiteral("height")).toDouble(), 5.0);

    const QJsonArray walls = plan.value(QStringLiteral("walls")).toArray();
    QCOMPARE(walls.size(), 1);
    const QJsonObject wall = walls.at(0).toObject();
    QCOMPARE(wall.value(QStringLiteral("id")).toString(), QStringLiteral("wall-1"));
    QCOMPARE(wall.value(QStringLiteral("x1")).toDouble(), 0.0);
    QCOMPARE(wall.value(QStringLiteral("y1")).toDouble(), 0.0);
    QCOMPARE(wall.value(QStringLiteral("x2")).toDouble(), 6.0);
    QCOMPARE(wall.value(QStringLiteral("y2")).toDouble(), 0.0);
    QCOMPARE(wall.value(QStringLiteral("thickness")).toDouble(), 0.2);

    const QJsonArray items = plan.value(QStringLiteral("items")).toArray();
    QCOMPARE(items.size(), 2);
    const QJsonObject lamp =
        findById(items, QStringLiteral("id"), QStringLiteral("item-lampe-salon"));
    QVERIFY(!lamp.isEmpty());
    QCOMPARE(lamp.value(QStringLiteral("type")).toString(), QStringLiteral("device"));
    QCOMPARE(lamp.value(QStringLiteral("name")).toString(), QStringLiteral("Lampe salon"));
    QCOMPARE(lamp.value(QStringLiteral("x")).toDouble(), 2.0);
    QCOMPARE(lamp.value(QStringLiteral("y")).toDouble(), 3.0);
    QCOMPARE(lamp.value(QStringLiteral("width")).toDouble(), 0.6);
    QCOMPARE(lamp.value(QStringLiteral("height")).toDouble(), 0.6);
    QCOMPARE(lamp.value(QStringLiteral("rotation")).toDouble(), 0.0);
    QCOMPARE(lamp.value(QStringLiteral("roomId")).toString(), QStringLiteral("salon"));
    QCOMPARE(lamp.value(QStringLiteral("deviceId")).toString(),
             QStringLiteral("salon-lampe-01"));
    QCOMPARE(lamp.value(QStringLiteral("icon")).toString(), QStringLiteral("bulb"));
    const QJsonObject sofa =
        findById(items, QStringLiteral("id"), QStringLiteral("item-canape"));
    QVERIFY(!sofa.isEmpty());
    QCOMPARE(sofa.value(QStringLiteral("type")).toString(), QStringLiteral("furniture"));
    QCOMPARE(sofa.value(QStringLiteral("name")).toString(), QStringLiteral("Canapé"));

    // Étage inconnu : 404 not_found.
    const HttpResult unknown = httpRequest(server.port, QByteArrayLiteral("GET"),
                                           QStringLiteral("/api/v1/floorplan/1"), QByteArray(),
                                           server.lectureHeaders());
    QCOMPARE(unknown.status, 404);
    QCOMPARE(errorCode(unknown.json), QStringLiteral("not_found"));

    // Snapshot WebSocket du sujet floorplan:0.
    WsClient client;
    const QString ticket = server.issueTicket();
    QVERIFY(!ticket.isEmpty());
    client.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
    QVERIFY(client.waitConnected());
    client.sendHello(QJsonArray{ QStringLiteral("floorplan:0") });
    QVERIFY(client.waitSnapshot());
    const QJsonObject snapshot = client.firstOfType(QStringLiteral("snapshot"));
    QCOMPARE(snapshot.value(QStringLiteral("data"))
                 .toObject()
                 .value(QStringLiteral("floorplan:0"))
                 .toObject()
                 .value(QStringLiteral("floorId"))
                 .toString(),
             QStringLiteral("0"));

    // Modification du plan : déplacement de la lampe -> floorplan.updated.
    FloorPlanModel *model = server.module.floorplanAdapter()->model();
    QVERIFY(model != nullptr);
    model->setGridSize(0.1);
    model->moveItem(QStringLiteral("item-lampe-salon"), 2.4, 3.2);
    QVERIFY(client.waitEvent(QStringLiteral("floorplan.updated")));
    const QJsonObject event = client.firstOfType(QStringLiteral("floorplan.updated"));
    QCOMPARE(event.value(QStringLiteral("topic")).toString(), QStringLiteral("floorplan:0"));
    const QJsonObject eventData = event.value(QStringLiteral("data")).toObject();
    QCOMPARE(eventData.value(QStringLiteral("floor")).toString(), QStringLiteral("0"));
    const QString newVersion = eventData.value(QStringLiteral("version")).toString();
    QVERIFY(!newVersion.isEmpty());
    QVERIFY(newVersion != firstVersion);
    QCOMPARE(eventData.value(QStringLiteral("changedItemId")).toString(),
             QStringLiteral("item-lampe-salon"));

    // Le plan relu reflète la modification et la nouvelle version.
    const HttpResult second = httpRequest(server.port, QByteArrayLiteral("GET"),
                                          QStringLiteral("/api/v1/floorplan/0"), QByteArray(),
                                          server.lectureHeaders());
    QCOMPARE(second.status, 200);
    QCOMPARE(second.json.value(QStringLiteral("version")).toString(), newVersion);
    const QJsonObject moved = findById(second.json.value(QStringLiteral("items")).toArray(),
                                       QStringLiteral("id"),
                                       QStringLiteral("item-lampe-salon"));
    QCOMPARE(moved.value(QStringLiteral("x")).toDouble(), 2.4);
    QCOMPARE(moved.value(QStringLiteral("y")).toDouble(), 3.2);

    client.socket.close();
    QVERIFY(client.waitDisconnected(2000));
}

// CM-18 : GET /network/map au schéma NetworkMap, sans secret, et
// network.updated quand la carte change.
void TestApiPlanReseauCameras::testNetworkMapCm18()
{
    QJsonArray nodes;
    QJsonArray links;
    FakeService fake;
    fillNetwork(fake, nodes, links);
    nodes = QJsonArray{
        QJsonObject{ { QStringLiteral("ip"), QStringLiteral("192.168.1.1") },
                     { QStringLiteral("mac"), QStringLiteral("AA:BB:CC:DD:EE:01") },
                     { QStringLiteral("name"), QStringLiteral("Livebox") },
                     { QStringLiteral("type"), QStringLiteral("router") },
                     { QStringLiteral("online"), true },
                     { QStringLiteral("vendor"), QStringLiteral("Orange") },
                     { QStringLiteral("password"), QStringLiteral("should-not-leak") } },
        QJsonObject{ { QStringLiteral("ip"), QStringLiteral("192.168.1.10") },
                     { QStringLiteral("mac"), QStringLiteral("AA:BB:CC:DD:EE:10") },
                     { QStringLiteral("hostname"), QStringLiteral("salon-lampe") },
                     { QStringLiteral("type"), QStringLiteral("light") },
                     { QStringLiteral("online"), true },
                     { QStringLiteral("vendor"), QStringLiteral("FakeVendor") },
                     { QStringLiteral("room_id"), QStringLiteral("salon") } },
        QJsonObject{ { QStringLiteral("ip"), QStringLiteral("192.168.1.11") },
                     { QStringLiteral("mac"), QString() },
                     { QStringLiteral("name"), QStringLiteral("Caméra garage") },
                     { QStringLiteral("type"), QStringLiteral("camera") },
                     { QStringLiteral("online"), false },
                     { QStringLiteral("vendor"), QStringLiteral("EZVIZ") } },
    };
    links = QJsonArray{
        QJsonObject{ { QStringLiteral("from_id"), QStringLiteral("AA:BB:CC:DD:EE:10") },
                     { QStringLiteral("to_id"), QStringLiteral("AA:BB:CC:DD:EE:01") },
                     { QStringLiteral("type"), QStringLiteral("wifi") } },
        QJsonObject{ { QStringLiteral("from_id"), QStringLiteral("192.168.1.11") },
                     { QStringLiteral("to_id"), QStringLiteral("AA:BB:CC:DD:EE:01") },
                     { QStringLiteral("type"), QStringLiteral("wired") } },
    };
    QVERIFY(fake.start());

    PlanServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(waitFor([&server]() {
        NetworkAdapter *adapter = server.module.networkAdapter();
        return adapter && adapter->isConnected() && adapter->hasData();
    }));
    server.module.networkAdapter()->setPollIntervalMs(40);

    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/network/map"))
                 .status,
             401);

    const HttpResult result = httpRequest(server.port, QByteArrayLiteral("GET"),
                                          QStringLiteral("/api/v1/network/map"), QByteArray(),
                                          server.lectureHeaders());
    QCOMPARE(result.status, 200);
    const QJsonObject map = result.json;
    QVERIFY(isIsoDate(map.value(QStringLiteral("generatedAt")).toString()));
    const QJsonArray apiNodes = map.value(QStringLiteral("nodes")).toArray();
    QCOMPARE(apiNodes.size(), 3);
    const QJsonArray apiLinks = map.value(QStringLiteral("links")).toArray();
    QCOMPARE(apiLinks.size(), 2);

    for (const QJsonValue &value : apiNodes) {
        const QJsonObject node = value.toObject();
        QVERIFY(node.value(QStringLiteral("id")).isString());
        QVERIFY(node.value(QStringLiteral("name")).isString());
        QVERIFY(node.value(QStringLiteral("type")).isString());
        QVERIFY(node.value(QStringLiteral("online")).isBool());
        // Aucun secret recopié du service réseau.
        QVERIFY(!node.contains(QStringLiteral("password")));
        QVERIFY(!node.contains(QStringLiteral("token")));
    }
    const QJsonObject gateway =
        findById(apiNodes, QStringLiteral("id"), QStringLiteral("AA:BB:CC:DD:EE:01"));
    QVERIFY(!gateway.isEmpty());
    QCOMPARE(gateway.value(QStringLiteral("name")).toString(), QStringLiteral("Livebox"));
    QCOMPARE(gateway.value(QStringLiteral("type")).toString(), QStringLiteral("router"));
    QVERIFY(gateway.value(QStringLiteral("online")).toBool());
    QCOMPARE(gateway.value(QStringLiteral("ip")).toString(),
             QStringLiteral("192.168.1.1"));
    QCOMPARE(gateway.value(QStringLiteral("vendor")).toString(), QStringLiteral("Orange"));
    const QJsonObject lamp =
        findById(apiNodes, QStringLiteral("id"), QStringLiteral("AA:BB:CC:DD:EE:10"));
    QVERIFY(!lamp.isEmpty());
    QCOMPARE(lamp.value(QStringLiteral("name")).toString(), QStringLiteral("salon-lampe"));
    QCOMPARE(lamp.value(QStringLiteral("roomId")).toString(), QStringLiteral("salon"));
    const QJsonObject cameraNode =
        findById(apiNodes, QStringLiteral("id"), QStringLiteral("192.168.1.11"));
    QVERIFY(!cameraNode.isEmpty());
    QCOMPARE(cameraNode.value(QStringLiteral("name")).toString(),
             QStringLiteral("Caméra garage"));
    QVERIFY(!cameraNode.value(QStringLiteral("online")).toBool());

    const QJsonObject link0 = apiLinks.at(0).toObject();
    QCOMPARE(link0.value(QStringLiteral("source")).toString(),
             QStringLiteral("AA:BB:CC:DD:EE:10"));
    QCOMPARE(link0.value(QStringLiteral("target")).toString(),
             QStringLiteral("AA:BB:CC:DD:EE:01"));
    QCOMPARE(link0.value(QStringLiteral("type")).toString(), QStringLiteral("wifi"));
    const QJsonObject link1 = apiLinks.at(1).toObject();
    QCOMPARE(link1.value(QStringLiteral("source")).toString(),
             QStringLiteral("192.168.1.11"));
    QCOMPARE(link1.value(QStringLiteral("type")).toString(), QStringLiteral("wired"));

    // Aucun secret dans la réponse brute.
    QVERIFY(!result.raw.contains("should-not-leak"));
    QVERIFY(!result.raw.contains("password"));

    // Snapshot WebSocket du sujet network.
    WsClient client;
    const QString ticket = server.issueTicket();
    QVERIFY(!ticket.isEmpty());
    client.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
    QVERIFY(client.waitConnected());
    client.sendHello(QJsonArray{ QStringLiteral("network") });
    QVERIFY(client.waitSnapshot());
    const QJsonObject snapshotData = client.firstOfType(QStringLiteral("snapshot"))
                                         .value(QStringLiteral("data"))
                                         .toObject();
    QCOMPARE(snapshotData.value(QStringLiteral("network"))
                 .toObject()
                 .value(QStringLiteral("nodes"))
                 .toArray()
                 .size(),
             3);

    // Changement de la carte : la lampe passe hors ligne -> network.updated.
    QJsonObject offlineLamp = nodes.at(1).toObject();
    offlineLamp.insert(QStringLiteral("online"), false);
    nodes.replace(1, offlineLamp);
    QVERIFY(client.waitEvent(QStringLiteral("network.updated"), 1, 4000));
    const QJsonObject event = client.firstOfType(QStringLiteral("network.updated"));
    QCOMPARE(event.value(QStringLiteral("topic")).toString(), QStringLiteral("network"));
    const QJsonObject eventData = event.value(QStringLiteral("data")).toObject();
    QVERIFY(isIsoDate(eventData.value(QStringLiteral("generatedAt")).toString()));
    QCOMPARE(eventData.value(QStringLiteral("nodeCount")).toInt(), 3);
    QCOMPARE(eventData.value(QStringLiteral("onlineCount")).toInt(), 1);

    client.socket.close();
    QVERIFY(client.waitDisconnected(2000));
}

// Caméras : GET /cameras au schéma Camera, puis camera.state.changed sur
// camera:<id> et routage vers cameras.
void TestApiPlanReseauCameras::testCamerasEtEvenements()
{
    QJsonArray cameras;
    FakeService fake;
    fillCameras(fake, cameras);
    cameras = QJsonArray{
        QJsonObject{ { QStringLiteral("id"), QStringLiteral("cam-salon-01") },
                     { QStringLiteral("name"), QStringLiteral("Caméra salon") },
                     { QStringLiteral("room_id"), QStringLiteral("salon") },
                     { QStringLiteral("online"), true },
                     { QStringLiteral("private"), false },
                     { QStringLiteral("stream_url"), QStringLiteral("rtsp://secret") } },
        QJsonObject{ { QStringLiteral("id"), QStringLiteral("cam-entree-01") },
                     { QStringLiteral("name"), QStringLiteral("Caméra entrée") },
                     { QStringLiteral("room_id"), QStringLiteral("entree") },
                     { QStringLiteral("online"), true },
                     { QStringLiteral("private"), true } },
        QJsonObject{ { QStringLiteral("id"), QStringLiteral("cam-garage-01") },
                     { QStringLiteral("name"), QStringLiteral("Caméra garage") },
                     { QStringLiteral("room_id"), QStringLiteral("garage") },
                     { QStringLiteral("online"), false },
                     { QStringLiteral("private"), false } },
    };
    QVERIFY(fake.start());

    PlanServer server;
    QVERIFY(server.start(QUrl(), fake.url));
    QVERIFY(waitFor([&server]() {
        CameraAdapter *adapter = server.module.cameraAdapter();
        return adapter && adapter->isConnected() && adapter->hasData();
    }));
    server.module.cameraAdapter()->setPollIntervalMs(40);

    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/cameras"))
                 .status,
             401);

    const HttpResult result = httpRequest(server.port, QByteArrayLiteral("GET"),
                                          QStringLiteral("/api/v1/cameras"), QByteArray(),
                                          server.lectureHeaders());
    QCOMPARE(result.status, 200);
    const QJsonArray items = result.json.value(QStringLiteral("items")).toArray();
    QCOMPARE(items.size(), 3);
    for (const QJsonValue &value : items) {
        const QJsonObject camera = value.toObject();
        QVERIFY(camera.value(QStringLiteral("cameraId")).isString());
        QVERIFY(camera.value(QStringLiteral("name")).isString());
        QVERIFY(camera.value(QStringLiteral("online")).isBool());
        QVERIFY(camera.value(QStringLiteral("private")).isBool());
        QVERIFY(camera.value(QStringLiteral("streamAvailable")).isBool());
        QVERIFY(camera.value(QStringLiteral("capabilities")).isArray());
    }
    QVERIFY(!result.raw.contains("rtsp://secret"));
    QVERIFY(!result.raw.contains("stream_url"));

    const QJsonObject salon =
        findById(items, QStringLiteral("cameraId"), QStringLiteral("cam-salon-01"));
    QVERIFY(!salon.isEmpty());
    QCOMPARE(salon.value(QStringLiteral("name")).toString(), QStringLiteral("Caméra salon"));
    QCOMPARE(salon.value(QStringLiteral("roomId")).toString(), QStringLiteral("salon"));
    QVERIFY(salon.value(QStringLiteral("online")).toBool());
    QVERIFY(!salon.value(QStringLiteral("private")).toBool());
    QVERIFY(salon.value(QStringLiteral("streamAvailable")).toBool());
    QVERIFY(salon.value(QStringLiteral("capabilities")).toArray().contains(
        QStringLiteral("snapshot")));
    const QJsonObject entree =
        findById(items, QStringLiteral("cameraId"), QStringLiteral("cam-entree-01"));
    QVERIFY(!entree.isEmpty());
    QVERIFY(entree.value(QStringLiteral("private")).toBool());
    const QJsonObject garage =
        findById(items, QStringLiteral("cameraId"), QStringLiteral("cam-garage-01"));
    QVERIFY(!garage.isEmpty());
    QVERIFY(!garage.value(QStringLiteral("online")).toBool());
    QVERIFY(!garage.value(QStringLiteral("streamAvailable")).toBool());

    // Clients WebSocket : sujet cameras et sujet camera:cam-salon-01.
    WsClient camerasClient;
    WsClient cameraClient;
    const QString ticket1 = server.issueTicket();
    const QString ticket2 = server.issueTicket();
    QVERIFY(!ticket1.isEmpty());
    QVERIFY(!ticket2.isEmpty());
    camerasClient.open(server.port, QStringLiteral("/api/v1/ws"), ticket1);
    cameraClient.open(server.port, QStringLiteral("/api/v1/ws"), ticket2);
    QVERIFY(camerasClient.waitConnected());
    QVERIFY(cameraClient.waitConnected());
    camerasClient.sendHello(QJsonArray{ QStringLiteral("cameras") });
    cameraClient.sendHello(QJsonArray{ QStringLiteral("camera:cam-salon-01") });
    QVERIFY(camerasClient.waitSnapshot());
    QVERIFY(cameraClient.waitSnapshot());
    const QJsonObject camerasData = camerasClient.firstOfType(QStringLiteral("snapshot"))
                                        .value(QStringLiteral("data"))
                                        .toObject();
    QCOMPARE(camerasData.value(QStringLiteral("cameras"))
                 .toObject()
                 .value(QStringLiteral("items"))
                 .toArray()
                 .size(),
             3);
    const QJsonObject cameraData = cameraClient.firstOfType(QStringLiteral("snapshot"))
                                       .value(QStringLiteral("data"))
                                       .toObject();
    QCOMPARE(cameraData.value(QStringLiteral("camera:cam-salon-01"))
                 .toObject()
                 .value(QStringLiteral("cameraId"))
                 .toString(),
             QStringLiteral("cam-salon-01"));

    // Changement d'état de la caméra salon : hors ligne et privée.
    setCameraState(cameras, QStringLiteral("cam-salon-01"), false, true);
    QVERIFY(camerasClient.waitEvent(QStringLiteral("camera.state.changed"), 1, 4000));
    QVERIFY(cameraClient.waitEvent(QStringLiteral("camera.state.changed"), 1, 4000));
    const QJsonObject event = cameraClient.firstOfType(QStringLiteral("camera.state.changed"));
    QCOMPARE(event.value(QStringLiteral("topic")).toString(),
             QStringLiteral("camera:cam-salon-01"));
    const QJsonObject eventData = event.value(QStringLiteral("data")).toObject();
    QCOMPARE(eventData.value(QStringLiteral("online")).toBool(), false);
    QCOMPARE(eventData.value(QStringLiteral("private")).toBool(), true);
    QCOMPARE(eventData.value(QStringLiteral("streamAvailable")).toBool(), false);
    // Le client cameras reçoit aussi l'événement routé par TopicFilter.
    const QJsonObject routed = camerasClient.firstOfType(QStringLiteral("camera.state.changed"));
    QCOMPARE(routed.value(QStringLiteral("topic")).toString(),
             QStringLiteral("camera:cam-salon-01"));

    // La liste HTTP reflète le nouvel état.
    const HttpResult updated = httpRequest(server.port, QByteArrayLiteral("GET"),
                                           QStringLiteral("/api/v1/cameras"), QByteArray(),
                                           server.lectureHeaders());
    QCOMPARE(updated.status, 200);
    const QJsonObject updatedSalon = findById(
        updated.json.value(QStringLiteral("items")).toArray(), QStringLiteral("cameraId"),
        QStringLiteral("cam-salon-01"));
    QVERIFY(!updatedSalon.value(QStringLiteral("online")).toBool());
    QVERIFY(updatedSalon.value(QStringLiteral("private")).toBool());
    QVERIFY(!updatedSalon.value(QStringLiteral("streamAvailable")).toBool());

    // Un autre changement (caméra entrée) n'est pas livré au client abonné
    // seulement à camera:cam-salon-01.
    setCameraState(cameras, QStringLiteral("cam-entree-01"), false, true);
    QVERIFY(camerasClient.waitEvent(QStringLiteral("camera.state.changed"), 2, 4000));
    QTest::qWait(150);
    QCOMPARE(cameraClient.countOfType(QStringLiteral("camera.state.changed")), 1);

    camerasClient.socket.close();
    cameraClient.socket.close();
    QVERIFY(camerasClient.waitDisconnected(2000));
    QVERIFY(cameraClient.waitDisconnected(2000));
}

// Sans services réseau et caméra : /network/map répond 503
// subsystem_unavailable, /cameras répond 200 avec une liste vide, et le plan
// d'un étage inconnu répond 404. Sans jeton : 401.
void TestApiPlanReseauCameras::testServicesIndisponibles()
{
    PlanServer server;
    QVERIFY(server.start());

    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/network/map"))
                 .status,
             401);
    const HttpResult network = httpRequest(server.port, QByteArrayLiteral("GET"),
                                           QStringLiteral("/api/v1/network/map"), QByteArray(),
                                           server.lectureHeaders());
    QCOMPARE(network.status, 503);
    QCOMPARE(errorCode(network.json), QStringLiteral("subsystem_unavailable"));

    const HttpResult cameras = httpRequest(server.port, QByteArrayLiteral("GET"),
                                           QStringLiteral("/api/v1/cameras"), QByteArray(),
                                           server.lectureHeaders());
    QCOMPARE(cameras.status, 200);
    QVERIFY(cameras.json.value(QStringLiteral("items")).isArray());
    QCOMPARE(cameras.json.value(QStringLiteral("items")).toArray().size(), 0);

    const HttpResult plan = httpRequest(server.port, QByteArrayLiteral("GET"),
                                        QStringLiteral("/api/v1/floorplan/0"), QByteArray(),
                                        server.lectureHeaders());
    QCOMPARE(plan.status, 200);
    QCOMPARE(plan.json.value(QStringLiteral("floorId")).toString(), QStringLiteral("0"));
    const HttpResult unknown = httpRequest(server.port, QByteArrayLiteral("GET"),
                                           QStringLiteral("/api/v1/floorplan/42"), QByteArray(),
                                           server.lectureHeaders());
    QCOMPARE(unknown.status, 404);
    QCOMPARE(errorCode(unknown.json), QStringLiteral("not_found"));
}

QTEST_MAIN(TestApiPlanReseauCameras)
#include "test_api_plan_reseau_cameras.moc"
