#include "ApiConfig.h"
#include "ApiModule.h"
#include "CommandManager.h"
#include "EventBus.h"
#include "FloorplanAdapter.h"
#include "FloorplanCommandController.h"
#include "HouseAdapter.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "TokenStore.h"
#include "floorplan/FloorPlanController.h"
#include "floorplan/FloorPlanModel.h"

#include <QAbstractSocket>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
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
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QtTest/QtTest>

#include <functional>

// ═══════════════════════════════════════════════════════
//  test_api_floorplan_commands — T-25 : commandes du plan 2D.
//  Couvre CM-14 (updateItem avec expectedVersion correct -> 202,
//  floorplan.item.changed, plan rechargé), CM-15 (mauvaise version ->
//  409 version_conflict) et CM-16 (jeton lecture -> 403).
//  - POST /api/v1/floorplan/commands : createItem, updateItem, deleteItem,
//    applyScene, rôles, validation, idempotence, contrôle de version.
//  - Événements floorplan.updated, floorplan.item.changed,
//    floorplan.item.removed sur floorplan:<floor>.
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

bool isIsoDate(const QString &text)
{
    return QDateTime::fromString(text, Qt::ISODate).isValid();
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

bool waitFor(const std::function<bool()> &predicate, int timeoutMs = 5000)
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

int eventCount(ApiModule &module,
               const QString &type,
               const QString &itemId = QString())
{
    int count = 0;
    for (const EventBus::Event &event : module.eventBus()->bufferedEvents()) {
        if (event.topic != QLatin1String("floorplan:0") || event.type != type)
            continue;
        if (!itemId.isEmpty()) {
            const QJsonObject data = event.data;
            QString changed;
            if (type == QLatin1String("floorplan.updated"))
                changed = data.value(QStringLiteral("changedItemId")).toString();
            else if (type == QLatin1String("floorplan.item.removed"))
                changed = data.value(QStringLiteral("itemId")).toString();
            else
                changed = data.value(QStringLiteral("item")).toObject()
                              .value(QStringLiteral("id")).toString();
            if (changed != itemId)
                continue;
        }
        ++count;
    }
    return count;
}

struct FakeHomeGraph {
    QWebSocketServer server{ QStringLiteral("fake-homegraph-floorplan"),
                             QWebSocketServer::NonSecureMode };
    QList<QWebSocket *> sockets;
    QJsonArray scenarios;
    QUrl url;

    FakeHomeGraph()
    {
        scenarios = QJsonArray{
            QJsonObject{ { QStringLiteral("name"), QStringLiteral("Soirée") },
                         { QStringLiteral("description"),
                           QStringLiteral("Lumières tamisées du salon") },
                         { QStringLiteral("builtin"), true } },
            QJsonObject{ { QStringLiteral("name"), QStringLiteral("Nuit") },
                         { QStringLiteral("description"),
                           QStringLiteral("Éteint la maison et verrouille les portes") },
                         { QStringLiteral("builtin"), true } },
        };
    }

    ~FakeHomeGraph() { server.close(); }

    static void send(QWebSocket *ws, const QJsonObject &object)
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
                                     if (action == QLatin1String("ping")) {
                                         send(ws, QJsonObject{ { QStringLiteral("type"),
                                                                 QStringLiteral("pong") } });
                                     } else if (action == QLatin1String("list_rooms")) {
                                         send(ws, QJsonObject{
                                             { QStringLiteral("ok"), true },
                                             { QStringLiteral("data"),
                                               QJsonObject{ { QStringLiteral("rooms"),
                                                              QJsonArray() } } } });
                                     } else if (action == QLatin1String("list_scenarios")) {
                                         send(ws, QJsonObject{
                                             { QStringLiteral("ok"), true },
                                             { QStringLiteral("data"),
                                               QJsonObject{ { QStringLiteral("scenarios"),
                                                              scenarios } } } });
                                     } else if (action == QLatin1String("list_devices")) {
                                         send(ws, QJsonObject{
                                             { QStringLiteral("ok"), true },
                                             { QStringLiteral("data"),
                                               QJsonObject{ { QStringLiteral("devices"),
                                                              QJsonArray() } } } });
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

QJsonObject updateLampBody(const QString &version, double x = 2.4, double y = 3.2)
{
    return QJsonObject{
        { QStringLiteral("command"), QStringLiteral("updateItem") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("itemId"), QStringLiteral("item-lampe-salon") },
        { QStringLiteral("item"),
          QJsonObject{ { QStringLiteral("id"), QStringLiteral("item-lampe-salon") },
                       { QStringLiteral("type"), QStringLiteral("device") },
                       { QStringLiteral("name"), QStringLiteral("Lampe salon") },
                       { QStringLiteral("x"), x },
                       { QStringLiteral("y"), y },
                       { QStringLiteral("width"), 0.6 },
                       { QStringLiteral("height"), 0.6 },
                       { QStringLiteral("rotation"), 0 },
                       { QStringLiteral("roomId"), QStringLiteral("salon") },
                       { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                       { QStringLiteral("icon"), QStringLiteral("bulb") } } },
        { QStringLiteral("expectedVersion"), version },
    };
}

QJsonObject tvItemJson(const QString &name = QStringLiteral("TV salon"),
                       double x = 4.0,
                       double y = 1.0)
{
    return QJsonObject{
        { QStringLiteral("id"), QStringLiteral("item-tv-salon") },
        { QStringLiteral("type"), QStringLiteral("device") },
        { QStringLiteral("name"), name },
        { QStringLiteral("x"), x },
        { QStringLiteral("y"), y },
        { QStringLiteral("width"), 1.2 },
        { QStringLiteral("height"), 0.5 },
        { QStringLiteral("rotation"), 0 },
        { QStringLiteral("roomId"), QStringLiteral("salon") },
        { QStringLiteral("deviceId"), QStringLiteral("salon-tv-01") },
        { QStringLiteral("icon"), QStringLiteral("tv") },
    };
}

QJsonObject createTvBody(const QString &version)
{
    return QJsonObject{
        { QStringLiteral("command"), QStringLiteral("createItem") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("expectedVersion"), version },
        { QStringLiteral("item"), tvItemJson() },
    };
}

QJsonObject updateTvBody(const QString &version,
                         const QString &name,
                         double x,
                         double y)
{
    return QJsonObject{
        { QStringLiteral("command"), QStringLiteral("updateItem") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("itemId"), QStringLiteral("item-tv-salon") },
        { QStringLiteral("expectedVersion"), version },
        { QStringLiteral("item"), tvItemJson(name, x, y) },
    };
}

struct PlanServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString configPath;
    QString planPath;
    QString lectureToken;
    QString pilotageToken;

    ~PlanServer() { module.stop(); }

    bool start(const QUrl &homeGraphUrl = QUrl())
    {
        if (!temp.isValid())
            return false;
        port = freePort();
        if (port == 0)
            return false;

        planPath = temp.filePath(QStringLiteral("floorplan.json"));
        QFile planFile(planPath);
        if (!planFile.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return false;
        planFile.write(QJsonDocument(samplePlan()).toJson(QJsonDocument::Indented));
        planFile.close();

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
        module.setFloorplanPath(planPath);
        if (homeGraphUrl.isValid() && !homeGraphUrl.isEmpty())
            module.setHomeGraphUrl(homeGraphUrl);
        if (!module.start(configPath) || module.port() != port)
            return false;

        TokenStore *store = module.tokenStore();
        const TokenStore::IssueResult lecture = store->issueToken(
            QStringLiteral("Platine plan"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("plan-lecture"));
        const TokenStore::IssueResult pilotage = store->issueToken(
            QStringLiteral("Smartphone plan"), QStringLiteral("mobile"),
            QStringLiteral("pilotage"), QStringLiteral("plan-pilotage"));
        if (!lecture.ok || !pilotage.ok)
            return false;
        lectureToken = lecture.plainToken;
        pilotageToken = pilotage.plainToken;
        return true;
    }

    // Redémarre le module API sur la même configuration (même port, même
    // fichier de plan) sans réécrire le fichier de plan.
    bool restart()
    {
        return module.start(configPath) && module.port() == port;
    }

    Headers lectureHeaders() const { return bearerHeaders(lectureToken); }

    Headers pilotageHeaders(const QString &key = QString(),
                            const QString &confirm = QString()) const
    {
        Headers headers = bearerHeaders(pilotageToken);
        if (!key.isEmpty())
            headers.append({ QByteArrayLiteral("Idempotency-Key"), key.toLatin1() });
        if (!confirm.isEmpty())
            headers.append({ QByteArrayLiteral("X-Confirm"), confirm.toLatin1() });
        return headers;
    }

    HttpResult getPlan(const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/floorplan/0"), QByteArray(),
                           headers.isEmpty() ? lectureHeaders() : headers);
    }

    HttpResult postCommand(const QJsonObject &body,
                           const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"),
                           QStringLiteral("/api/v1/floorplan/commands"),
                           jsonBody(body), headers.isEmpty() ? pilotageHeaders() : headers);
    }

    HttpResult getCommand(const QString &commandId,
                          const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/commands/") + commandId,
                           QByteArray(), headers.isEmpty() ? pilotageHeaders() : headers);
    }
};

} // namespace

class TestApiFloorplanCommands : public QObject
{
    Q_OBJECT

private slots:
    void testCm14UpdateItemAvecVersion();
    void testCm15MauvaiseVersion();
    void testCm16RoleLecture();
    void testCreationSuppressionApplySceneEtValidation();
    void testPersistanceApresCommandes();
    void testRedemarrageModuleSurMemeFichier();
    void testEchecEnregistrement();
};

// CM-14 : déplacer un appareil avec expectedVersion correct -> 202,
// floorplan.item.changed, plan rechargé avec la nouvelle version.
void TestApiFloorplanCommands::testCm14UpdateItemAvecVersion()
{
    PlanServer server;
    QVERIFY(server.start());

    const HttpResult first = server.getPlan();
    QCOMPARE(first.status, 200);
    const QString firstVersion = first.json.value(QStringLiteral("version")).toString();
    QVERIFY(firstVersion.startsWith(QStringLiteral("v1-")));

    const HttpResult created = server.postCommand(
        updateLampBody(firstVersion), server.pilotageHeaders(QStringLiteral("fp-cle-0001")));
    QCOMPARE(created.status, 202);
    const QString commandId = created.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(commandId.startsWith(QStringLiteral("cmd_")));
    QCOMPARE(created.json.value(QStringLiteral("status")).toString(), QStringLiteral("done"));
    QCOMPARE(created.json.value(QStringLiteral("target")).toString(), QStringLiteral("floorplan:0"));
    QCOMPARE(created.json.value(QStringLiteral("action")).toString(), QStringLiteral("updateItem"));
    QVERIFY(isIsoDate(created.json.value(QStringLiteral("createdAt")).toString()));
    QVERIFY(isIsoDate(created.json.value(QStringLiteral("startedAt")).toString()));
    QVERIFY(isIsoDate(created.json.value(QStringLiteral("finishedAt")).toString()));
    const QJsonObject result = created.json.value(QStringLiteral("result")).toObject();
    QCOMPARE(result.value(QStringLiteral("itemId")).toString(), QStringLiteral("item-lampe-salon"));
    QCOMPARE(result.value(QStringLiteral("item")).toObject().value(QStringLiteral("x")).toDouble(),
             2.4);
    QCOMPARE(result.value(QStringLiteral("item")).toObject().value(QStringLiteral("y")).toDouble(),
             3.2);

    // Événements : floorplan.item.changed (item déplacé) et floorplan.updated.
    QVERIFY(waitFor([&]() {
        return eventCount(server.module, QStringLiteral("floorplan.item.changed"),
                          QStringLiteral("item-lampe-salon")) >= 1;
    }));
    const QJsonObject changedEvent = [&]() {
        for (const EventBus::Event &event : server.module.eventBus()->bufferedEvents()) {
            if (event.topic == QLatin1String("floorplan:0")
                && event.type == QLatin1String("floorplan.item.changed")) {
                return event.data;
            }
        }
        return QJsonObject();
    }();
    const QJsonObject changedItem = changedEvent.value(QStringLiteral("item")).toObject();
    QCOMPARE(changedItem.value(QStringLiteral("id")).toString(), QStringLiteral("item-lampe-salon"));
    QCOMPARE(changedItem.value(QStringLiteral("x")).toDouble(), 2.4);
    QCOMPARE(changedItem.value(QStringLiteral("y")).toDouble(), 3.2);
    QCOMPARE(changedItem.value(QStringLiteral("deviceId")).toString(),
             QStringLiteral("salon-lampe-01"));
    QVERIFY(eventCount(server.module, QStringLiteral("floorplan.updated"),
                       QStringLiteral("item-lampe-salon")) >= 1);

    // Plan rechargé : nouvelle version et position modifiée.
    const HttpResult second = server.getPlan();
    QCOMPARE(second.status, 200);
    const QString secondVersion = second.json.value(QStringLiteral("version")).toString();
    QVERIFY(secondVersion != firstVersion);
    QVERIFY(secondVersion.startsWith(QStringLiteral("v2-")));
    const QJsonObject moved = findById(
        second.json.value(QStringLiteral("items")).toArray(),
        QStringLiteral("id"), QStringLiteral("item-lampe-salon"));
    QVERIFY(!moved.isEmpty());
    QCOMPARE(moved.value(QStringLiteral("x")).toDouble(), 2.4);
    QCOMPARE(moved.value(QStringLiteral("y")).toDouble(), 3.2);

    // La commande créée est lisible par le jeton qui l'a créée.
    const HttpResult command = server.getCommand(commandId);
    QCOMPARE(command.status, 200);
    QCOMPARE(command.json.value(QStringLiteral("commandId")).toString(), commandId);
    QCOMPARE(command.json.value(QStringLiteral("status")).toString(), QStringLiteral("done"));
    const HttpResult otherToken = server.getCommand(commandId, server.lectureHeaders());
    QCOMPARE(otherToken.status, 404);

    // Rejeu de la même clé et du même corps : même réponse, aucune nouvelle
    // modification ni nouvel événement.
    const int changedBefore = eventCount(server.module,
                                         QStringLiteral("floorplan.item.changed"));
    const HttpResult replay = server.postCommand(
        updateLampBody(firstVersion), server.pilotageHeaders(QStringLiteral("fp-cle-0001")));
    QCOMPARE(replay.status, 202);
    QCOMPARE(replay.raw, created.raw);
    QCOMPARE(server.getPlan().json.value(QStringLiteral("version")).toString(), secondVersion);
    QCOMPARE(eventCount(server.module, QStringLiteral("floorplan.item.changed")), changedBefore);

    // Même clé avec un autre corps -> 409 idempotency_conflict.
    const HttpResult conflict = server.postCommand(
        updateLampBody(firstVersion, 2.4, 3.3),
        server.pilotageHeaders(QStringLiteral("fp-cle-0001")));
    QCOMPARE(conflict.status, 409);
    QCOMPARE(errorCode(conflict.json), QStringLiteral("idempotency_conflict"));
    QCOMPARE(server.getPlan().json.value(QStringLiteral("version")).toString(), secondVersion);
}

// CM-15 : mauvaise expectedVersion -> 409 version_conflict, plan inchangé.
void TestApiFloorplanCommands::testCm15MauvaiseVersion()
{
    PlanServer server;
    QVERIFY(server.start());

    const HttpResult before = server.getPlan();
    QCOMPARE(before.status, 200);
    const QString version = before.json.value(QStringLiteral("version")).toString();
    const QJsonObject lampBefore = findById(
        before.json.value(QStringLiteral("items")).toArray(),
        QStringLiteral("id"), QStringLiteral("item-lampe-salon"));
    QCOMPARE(lampBefore.value(QStringLiteral("x")).toDouble(), 2.0);
    QCOMPARE(lampBefore.value(QStringLiteral("y")).toDouble(), 3.0);

    const HttpResult conflict = server.postCommand(
        updateLampBody(QStringLiteral("v6-ancienne")),
        server.pilotageHeaders(QStringLiteral("fp-cle-ancienne")));
    QCOMPARE(conflict.status, 409);
    QCOMPARE(errorCode(conflict.json), QStringLiteral("version_conflict"));
    QCOMPARE(errorMessage(conflict.json), QStringLiteral("Version du plan périmée"));

    const HttpResult after = server.getPlan();
    QCOMPARE(after.status, 200);
    QCOMPARE(after.json.value(QStringLiteral("version")).toString(), version);
    const QJsonObject lampAfter = findById(
        after.json.value(QStringLiteral("items")).toArray(),
        QStringLiteral("id"), QStringLiteral("item-lampe-salon"));
    QCOMPARE(lampAfter.value(QStringLiteral("x")).toDouble(), 2.0);
    QCOMPARE(lampAfter.value(QStringLiteral("y")).toDouble(), 3.0);
    QCOMPARE(eventCount(server.module, QStringLiteral("floorplan.item.changed")), 0);
    QCOMPARE(eventCount(server.module, QStringLiteral("floorplan.updated")), 0);

    // Après une première modification réussie, l'ancienne version reste refusée.
    const HttpResult ok = server.postCommand(
        updateLampBody(version), server.pilotageHeaders(QStringLiteral("fp-cle-valide")));
    QCOMPARE(ok.status, 202);
    const HttpResult stale = server.postCommand(
        updateLampBody(version, 3.0, 3.0),
        server.pilotageHeaders(QStringLiteral("fp-cle-perimee")));
    QCOMPARE(stale.status, 409);
    QCOMPARE(errorCode(stale.json), QStringLiteral("version_conflict"));
}

// CM-16 : modifier le plan avec un jeton lecture -> 403, plan inchangé.
void TestApiFloorplanCommands::testCm16RoleLecture()
{
    PlanServer server;
    QVERIFY(server.start());

    const HttpResult before = server.getPlan();
    QCOMPARE(before.status, 200);
    const QString version = before.json.value(QStringLiteral("version")).toString();

    const HttpResult refused = server.postCommand(
        updateLampBody(version), server.lectureHeaders());
    QCOMPARE(refused.status, 403);
    QCOMPARE(errorCode(refused.json), QStringLiteral("forbidden"));

    // Sans jeton : 401.
    const HttpResult anonymous = httpRequest(
        server.port, QByteArrayLiteral("POST"),
        QStringLiteral("/api/v1/floorplan/commands"), jsonBody(updateLampBody(version)));
    QCOMPARE(anonymous.status, 401);
    QCOMPARE(errorCode(anonymous.json), QStringLiteral("unauthorized"));

    const HttpResult after = server.getPlan();
    QCOMPARE(after.json.value(QStringLiteral("version")).toString(), version);
    const QJsonObject lamp = findById(
        after.json.value(QStringLiteral("items")).toArray(),
        QStringLiteral("id"), QStringLiteral("item-lampe-salon"));
    QCOMPARE(lamp.value(QStringLiteral("x")).toDouble(), 2.0);
    QCOMPARE(lamp.value(QStringLiteral("y")).toDouble(), 3.0);
    QCOMPARE(eventCount(server.module, QStringLiteral("floorplan.item.changed")), 0);
}

// Création, modification, suppression, application de scène, validation
// et idempotence.
void TestApiFloorplanCommands::testCreationSuppressionApplySceneEtValidation()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    PlanServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(waitFor([&server]() {
        HouseAdapter *adapter = server.module.houseAdapter();
        return adapter && adapter->isConnected() && adapter->hasData();
    }));

    const HttpResult initial = server.getPlan();
    QCOMPARE(initial.status, 200);
    const QString v1 = initial.json.value(QStringLiteral("version")).toString();

    // Validation : champs obligatoires et types.
    const HttpResult noVersion = server.postCommand(QJsonObject{
        { QStringLiteral("command"), QStringLiteral("createItem") },
        { QStringLiteral("floor"), QStringLiteral("0") },
    });
    QCOMPARE(noVersion.status, 422);
    QCOMPARE(errorCode(noVersion.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(noVersion.json).contains(QStringLiteral("expectedVersion")));

    QJsonObject badCommand = updateLampBody(v1);
    badCommand.insert(QStringLiteral("command"), QStringLiteral("dropItem"));
    const HttpResult unknownCommand = server.postCommand(badCommand);
    QCOMPARE(unknownCommand.status, 422);
    QCOMPARE(errorCode(unknownCommand.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(unknownCommand.json).contains(QStringLiteral("command")));

    QJsonObject badFloor = updateLampBody(v1);
    badFloor.insert(QStringLiteral("floor"), QStringLiteral("1"));
    const HttpResult unknownFloor = server.postCommand(badFloor);
    QCOMPARE(unknownFloor.status, 404);
    QCOMPARE(errorCode(unknownFloor.json), QStringLiteral("not_found"));

    const HttpResult missingItem = server.postCommand(QJsonObject{
        { QStringLiteral("command"), QStringLiteral("createItem") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("expectedVersion"), v1 },
    });
    QCOMPARE(missingItem.status, 422);
    QCOMPARE(errorCode(missingItem.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(missingItem.json).contains(QStringLiteral("item")));

    QJsonObject badRotationBody{
        { QStringLiteral("command"), QStringLiteral("createItem") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("expectedVersion"), v1 },
        { QStringLiteral("item"),
          QJsonObject{ { QStringLiteral("type"), QStringLiteral("device") },
                       { QStringLiteral("name"), QStringLiteral("Prise") },
                       { QStringLiteral("x"), 1 },
                       { QStringLiteral("y"), 1 },
                       { QStringLiteral("width"), 0.5 },
                       { QStringLiteral("height"), 0.5 },
                       { QStringLiteral("rotation"), -5 } } },
    };
    const HttpResult badRotation = server.postCommand(badRotationBody);
    QCOMPARE(badRotation.status, 422);
    QCOMPARE(errorCode(badRotation.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(badRotation.json).contains(QStringLiteral("item.rotation")));

    const HttpResult missingUpdate = server.postCommand(QJsonObject{
        { QStringLiteral("command"), QStringLiteral("updateItem") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("itemId"), QStringLiteral("item-inconnu") },
        { QStringLiteral("expectedVersion"), v1 },
        { QStringLiteral("item"), QJsonObject{ { QStringLiteral("x"), 1 } } },
    });
    QCOMPARE(missingUpdate.status, 404);

    const HttpResult missingDelete = server.postCommand(QJsonObject{
        { QStringLiteral("command"), QStringLiteral("deleteItem") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("itemId"), QStringLiteral("item-inconnu") },
        { QStringLiteral("expectedVersion"), v1 },
    });
    QCOMPARE(missingDelete.status, 404);

    // Création d'un élément.
    const QJsonObject createBody = createTvBody(v1);
    const HttpResult created = server.postCommand(
        createBody, server.pilotageHeaders(QStringLiteral("fp-create-0001")));
    QCOMPARE(created.status, 202);
    QCOMPARE(created.json.value(QStringLiteral("action")).toString(),
             QStringLiteral("createItem"));
    QCOMPARE(created.json.value(QStringLiteral("target")).toString(), QStringLiteral("floorplan:0"));
    const QJsonObject createResult = created.json.value(QStringLiteral("result")).toObject();
    QCOMPARE(createResult.value(QStringLiteral("itemId")).toString(),
             QStringLiteral("item-tv-salon"));
    const QJsonObject createdItem = createResult.value(QStringLiteral("item")).toObject();
    QCOMPARE(createdItem.value(QStringLiteral("name")).toString(), QStringLiteral("TV salon"));
    QCOMPARE(createdItem.value(QStringLiteral("deviceId")).toString(),
             QStringLiteral("salon-tv-01"));
    QVERIFY(eventCount(server.module, QStringLiteral("floorplan.item.changed"),
                       QStringLiteral("item-tv-salon")) >= 1);

    const HttpResult afterCreate = server.getPlan();
    const QString v2 = afterCreate.json.value(QStringLiteral("version")).toString();
    QVERIFY(v2 != v1);
    const QJsonObject tvItem = findById(
        afterCreate.json.value(QStringLiteral("items")).toArray(),
        QStringLiteral("id"), QStringLiteral("item-tv-salon"));
    QVERIFY(!tvItem.isEmpty());
    QCOMPARE(tvItem.value(QStringLiteral("type")).toString(), QStringLiteral("device"));
    QCOMPARE(tvItem.value(QStringLiteral("name")).toString(), QStringLiteral("TV salon"));
    QCOMPARE(tvItem.value(QStringLiteral("x")).toDouble(), 4.0);
    QCOMPARE(tvItem.value(QStringLiteral("y")).toDouble(), 1.0);
    QCOMPARE(tvItem.value(QStringLiteral("width")).toDouble(), 1.2);
    QCOMPARE(tvItem.value(QStringLiteral("height")).toDouble(), 0.5);
    QCOMPARE(tvItem.value(QStringLiteral("roomId")).toString(), QStringLiteral("salon"));
    QCOMPARE(tvItem.value(QStringLiteral("deviceId")).toString(),
             QStringLiteral("salon-tv-01"));
    QCOMPARE(tvItem.value(QStringLiteral("icon")).toString(), QStringLiteral("tv"));

    // Rejeu de la création : même réponse, pas de doublon.
    const HttpResult createReplay = server.postCommand(
        createBody, server.pilotageHeaders(QStringLiteral("fp-create-0001")));
    QCOMPARE(createReplay.status, 202);
    QCOMPARE(createReplay.raw, created.raw);
    QCOMPARE(server.getPlan().json.value(QStringLiteral("items")).toArray().size(), 3);

    // Modification de l'élément créé.
    const QJsonObject renameBody =
        updateTvBody(v2, QStringLiteral("TV murale"), 4.5, 1.0);
    const HttpResult renamed = server.postCommand(
        renameBody, server.pilotageHeaders(QStringLiteral("fp-update-0001")));
    QCOMPARE(renamed.status, 202);
    QCOMPARE(renamed.json.value(QStringLiteral("action")).toString(),
             QStringLiteral("updateItem"));
    const HttpResult afterRename = server.getPlan();
    const QString v3 = afterRename.json.value(QStringLiteral("version")).toString();
    QVERIFY(v3 != v2);
    const QJsonObject tvRenamed = findById(
        afterRename.json.value(QStringLiteral("items")).toArray(),
        QStringLiteral("id"), QStringLiteral("item-tv-salon"));
    QCOMPARE(tvRenamed.value(QStringLiteral("name")).toString(), QStringLiteral("TV murale"));
    QCOMPARE(tvRenamed.value(QStringLiteral("x")).toDouble(), 4.5);

    // Suppression d'un élément.
    const QJsonObject deleteBody{
        { QStringLiteral("command"), QStringLiteral("deleteItem") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("itemId"), QStringLiteral("item-canape") },
        { QStringLiteral("expectedVersion"), v3 },
    };
    const HttpResult deleted = server.postCommand(
        deleteBody, server.pilotageHeaders(QStringLiteral("fp-delete-0001")));
    QCOMPARE(deleted.status, 202);
    QCOMPARE(deleted.json.value(QStringLiteral("action")).toString(),
             QStringLiteral("deleteItem"));
    QCOMPARE(deleted.json.value(QStringLiteral("result")).toObject()
                 .value(QStringLiteral("itemId")).toString(),
             QStringLiteral("item-canape"));
    QVERIFY(eventCount(server.module, QStringLiteral("floorplan.item.removed"),
                       QStringLiteral("item-canape")) >= 1);
    const HttpResult afterDelete = server.getPlan();
    const QString v4 = afterDelete.json.value(QStringLiteral("version")).toString();
    QVERIFY(v4 != v3);
    QVERIFY(findById(afterDelete.json.value(QStringLiteral("items")).toArray(),
                     QStringLiteral("id"), QStringLiteral("item-canape")).isEmpty());

    // Même clé d'idempotence avec un autre corps -> 409.
    const QJsonObject otherDelete{
        { QStringLiteral("command"), QStringLiteral("deleteItem") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("itemId"), QStringLiteral("item-lampe-salon") },
        { QStringLiteral("expectedVersion"), v3 },
    };
    const HttpResult idemConflict = server.postCommand(
        otherDelete, server.pilotageHeaders(QStringLiteral("fp-delete-0001")));
    QCOMPARE(idemConflict.status, 409);
    QCOMPARE(errorCode(idemConflict.json), QStringLiteral("idempotency_conflict"));

    // Scène inconnue -> 404.
    const HttpResult unknownScene = server.postCommand(QJsonObject{
        { QStringLiteral("command"), QStringLiteral("applyScene") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("sceneId"), QStringLiteral("scene-inconnue") },
        { QStringLiteral("expectedVersion"), v4 },
    });
    QCOMPARE(unknownScene.status, 404);
    QCOMPARE(errorCode(unknownScene.json), QStringLiteral("not_found"));

    // Scène à risque sans X-Confirm -> 422 confirmation_required.
    const QJsonObject nightScene{
        { QStringLiteral("command"), QStringLiteral("applyScene") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("sceneId"), QStringLiteral("scene-nuit") },
        { QStringLiteral("expectedVersion"), v4 },
    };
    const HttpResult refusedScene = server.postCommand(
        nightScene, server.pilotageHeaders(QStringLiteral("fp-scene-nuit")));
    QCOMPARE(refusedScene.status, 422);
    QCOMPARE(errorCode(refusedScene.json), QStringLiteral("confirmation_required"));
    QCOMPARE(errorMessage(refusedScene.json),
             QStringLiteral("En-tête X-Confirm: true obligatoire pour cette scène"));
    QCOMPARE(server.getPlan().json.value(QStringLiteral("version")).toString(), v4);

    // Application d'une scène normale : les éléments liés du plan changent.
    const QJsonObject eveningScene{
        { QStringLiteral("command"), QStringLiteral("applyScene") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("sceneId"), QStringLiteral("scene-soiree") },
        { QStringLiteral("expectedVersion"), v4 },
    };
    // La scène modifie tous les éléments liés (lampe et TV) en une seule
    // action annulable, avec une seule paire d'événements.
    FloorPlanController *planController =
        server.module.floorplanCommandController()->floorPlanController();
    QVERIFY(planController != nullptr);
    const int undoBefore = planController->undoCount();
    const int updatedEventsBefore =
        eventCount(server.module, QStringLiteral("floorplan.updated"));
    const int changedEventsBefore =
        eventCount(server.module, QStringLiteral("floorplan.item.changed"));
    const int tvChangedBefore =
        eventCount(server.module, QStringLiteral("floorplan.item.changed"),
                   QStringLiteral("item-tv-salon"));
    const HttpResult applied = server.postCommand(
        eveningScene, server.pilotageHeaders(QStringLiteral("fp-scene-0001")));
    QCOMPARE(applied.status, 202);
    QCOMPARE(applied.json.value(QStringLiteral("action")).toString(),
             QStringLiteral("applyScene"));
    const QJsonObject sceneResult = applied.json.value(QStringLiteral("result")).toObject();
    QCOMPARE(sceneResult.value(QStringLiteral("sceneId")).toString(),
             QStringLiteral("scene-soiree"));
    QCOMPARE(sceneResult.value(QStringLiteral("updatedItems")).toInt(), 2);
    const QJsonArray sceneItemIds = sceneResult.value(QStringLiteral("itemIds")).toArray();
    QCOMPARE(sceneItemIds.size(), 2);
    QVERIFY(sceneItemIds.contains(QStringLiteral("item-lampe-salon")));
    QVERIFY(sceneItemIds.contains(QStringLiteral("item-tv-salon")));
    QCOMPARE(planController->undoCount(), undoBefore + 1);
    QCOMPARE(eventCount(server.module, QStringLiteral("floorplan.updated")),
             updatedEventsBefore + 1);
    QCOMPARE(eventCount(server.module, QStringLiteral("floorplan.item.changed")),
             changedEventsBefore + 1);
    QCOMPARE(eventCount(server.module, QStringLiteral("floorplan.item.changed"),
                        QStringLiteral("item-lampe-salon")), 1);
    QCOMPARE(eventCount(server.module, QStringLiteral("floorplan.item.changed"),
                        QStringLiteral("item-tv-salon")),
             tvChangedBefore);
    const QVariantMap tvScene =
        server.module.floorplanAdapter()->model()->getItemData(
            QStringLiteral("item-tv-salon"));
    QCOMPARE(tvScene.value(QStringLiteral("properties")).toMap()
                 .value(QStringLiteral("sceneId")).toString(),
             QStringLiteral("scene-soiree"));
    const HttpResult afterScene = server.getPlan();
    const QString v5 = afterScene.json.value(QStringLiteral("version")).toString();
    QVERIFY(v5 != v4);
    const QVariantMap lampData =
        server.module.floorplanAdapter()->model()->getItemData(
            QStringLiteral("item-lampe-salon"));
    const QVariantMap lampProps = lampData.value(QStringLiteral("properties")).toMap();
    QCOMPARE(lampProps.value(QStringLiteral("sceneId")).toString(),
             QStringLiteral("scene-soiree"));
    QCOMPARE(lampProps.value(QStringLiteral("sceneName")).toString(),
             QStringLiteral("Soirée"));

    // Scène à risque avec X-Confirm: true -> acceptée.
    QJsonObject confirmedNight = nightScene;
    confirmedNight.insert(QStringLiteral("expectedVersion"), v5);
    const HttpResult appliedNight = server.postCommand(
        confirmedNight,
        server.pilotageHeaders(QStringLiteral("fp-scene-nuit-ok"), QStringLiteral("true")));
    QCOMPARE(appliedNight.status, 202);
    QCOMPARE(appliedNight.json.value(QStringLiteral("action")).toString(),
             QStringLiteral("applyScene"));
    QVERIFY(appliedNight.json.value(QStringLiteral("result")).toObject()
                .value(QStringLiteral("updatedItems")).toInt() >= 1);
}

// Chaque commande réussie enregistre le plan sur disque : un nouveau
// FloorPlanModel qui recharge le fichier retrouve les changements.
void TestApiFloorplanCommands::testPersistanceApresCommandes()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    PlanServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(waitFor([&server]() {
        HouseAdapter *adapter = server.module.houseAdapter();
        return adapter && adapter->isConnected() && adapter->hasData();
    }));

    const HttpResult initial = server.getPlan();
    QCOMPARE(initial.status, 200);
    const QString v1 = initial.json.value(QStringLiteral("version")).toString();

    // Création : le fichier rechargé contient le nouvel élément.
    const HttpResult created = server.postCommand(createTvBody(v1));
    QCOMPARE(created.status, 202);
    {
        FloorPlanModel reloaded;
        reloaded.load(server.planPath);
        const QVariantMap tv =
            reloaded.getItemData(QStringLiteral("item-tv-salon"));
        QVERIFY(!tv.isEmpty());
        QCOMPARE(tv.value(QStringLiteral("x")).toDouble(), 4.0);
        QCOMPARE(tv.value(QStringLiteral("y")).toDouble(), 1.0);
        QCOMPARE(tv.value(QStringLiteral("linkedDeviceId")).toString(),
                 QStringLiteral("salon-tv-01"));
        QCOMPARE(tv.value(QStringLiteral("properties")).toMap()
                     .value(QStringLiteral("name")).toString(),
                 QStringLiteral("TV salon"));
    }

    // Modification : la nouvelle position est dans le fichier.
    const QString v2 = server.getPlan().json.value(QStringLiteral("version")).toString();
    const QJsonObject renameBody =
        updateTvBody(v2, QStringLiteral("TV murale"), 4.5, 1.5);
    QCOMPARE(server.postCommand(renameBody).status, 202);
    {
        FloorPlanModel reloaded;
        reloaded.load(server.planPath);
        const QVariantMap tv =
            reloaded.getItemData(QStringLiteral("item-tv-salon"));
        QVERIFY(!tv.isEmpty());
        QCOMPARE(tv.value(QStringLiteral("x")).toDouble(), 4.5);
        QCOMPARE(tv.value(QStringLiteral("y")).toDouble(), 1.5);
        QCOMPARE(tv.value(QStringLiteral("properties")).toMap()
                     .value(QStringLiteral("name")).toString(),
                 QStringLiteral("TV murale"));
    }

    // Suppression : l'élément absent du fichier rechargé.
    const QString v3 = server.getPlan().json.value(QStringLiteral("version")).toString();
    const HttpResult deleted = server.postCommand(QJsonObject{
        { QStringLiteral("command"), QStringLiteral("deleteItem") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("itemId"), QStringLiteral("item-canape") },
        { QStringLiteral("expectedVersion"), v3 },
    });
    QCOMPARE(deleted.status, 202);
    {
        FloorPlanModel reloaded;
        reloaded.load(server.planPath);
        QVERIFY(reloaded.getItemData(QStringLiteral("item-canape")).isEmpty());
        QVERIFY(!reloaded.getItemData(QStringLiteral("item-tv-salon")).isEmpty());
        QCOMPARE(reloaded.getItemIds().size(), 4);
    }

    // Application de scène : les propriétés sont dans le fichier.
    const QString v4 = server.getPlan().json.value(QStringLiteral("version")).toString();
    const HttpResult applied = server.postCommand(QJsonObject{
        { QStringLiteral("command"), QStringLiteral("applyScene") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("sceneId"), QStringLiteral("scene-soiree") },
        { QStringLiteral("expectedVersion"), v4 },
    });
    QCOMPARE(applied.status, 202);
    {
        QFile file(server.planPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonDocument disk = QJsonDocument::fromJson(file.readAll());
        file.close();
        QVERIFY(disk.isObject());
        QCOMPARE(disk.object().value(QStringLiteral("version")).toInt(), 1);
        QVERIFY(disk.object().value(QStringLiteral("items")).isArray());

        FloorPlanModel reloaded;
        reloaded.load(server.planPath);
        const QVariantMap lamp =
            reloaded.getItemData(QStringLiteral("item-lampe-salon"));
        QVERIFY(!lamp.isEmpty());
        const QVariantMap props =
            lamp.value(QStringLiteral("properties")).toMap();
        QCOMPARE(props.value(QStringLiteral("sceneId")).toString(),
                 QStringLiteral("scene-soiree"));
        QCOMPARE(props.value(QStringLiteral("sceneName")).toString(),
                 QStringLiteral("Soirée"));
    }
}

// Redémarrage réel du module API sur le même fichier de plan : les
// modifications faites par les commandes sont toujours présentes.
void TestApiFloorplanCommands::testRedemarrageModuleSurMemeFichier()
{
    PlanServer server;
    QVERIFY(server.start());

    const HttpResult initial = server.getPlan();
    QCOMPARE(initial.status, 200);
    const QString v1 = initial.json.value(QStringLiteral("version")).toString();

    QCOMPARE(server.postCommand(updateLampBody(v1)).status, 202);
    const QString v2 = server.getPlan().json.value(QStringLiteral("version")).toString();
    QCOMPARE(server.postCommand(createTvBody(v2)).status, 202);
    const QString v3 = server.getPlan().json.value(QStringLiteral("version")).toString();
    const HttpResult deleted = server.postCommand(QJsonObject{
        { QStringLiteral("command"), QStringLiteral("deleteItem") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("itemId"), QStringLiteral("item-canape") },
        { QStringLiteral("expectedVersion"), v3 },
    });
    QCOMPARE(deleted.status, 202);

    // Arrêt du module, puis nouveau démarrage sur le même fichier de plan.
    server.module.stop();
    QVERIFY(!server.module.isRunning());
    QVERIFY(server.restart());
    QVERIFY(server.module.isRunning());

    const HttpResult reloaded = server.getPlan();
    QCOMPARE(reloaded.status, 200);
    QVERIFY(reloaded.json.value(QStringLiteral("version")).toString()
                .startsWith(QStringLiteral("v1-")));
    const QJsonArray items = reloaded.json.value(QStringLiteral("items")).toArray();
    const QJsonObject lamp =
        findById(items, QStringLiteral("id"), QStringLiteral("item-lampe-salon"));
    QVERIFY(!lamp.isEmpty());
    QCOMPARE(lamp.value(QStringLiteral("x")).toDouble(), 2.4);
    QCOMPARE(lamp.value(QStringLiteral("y")).toDouble(), 3.2);
    const QJsonObject tv =
        findById(items, QStringLiteral("id"), QStringLiteral("item-tv-salon"));
    QVERIFY(!tv.isEmpty());
    QCOMPARE(tv.value(QStringLiteral("name")).toString(), QStringLiteral("TV salon"));
    QVERIFY(findById(items, QStringLiteral("id"), QStringLiteral("item-canape")).isEmpty());
    QCOMPARE(items.size(), 2);

    // Le module redémarré accepte encore une commande avec la nouvelle version.
    const QString restartedVersion =
        reloaded.json.value(QStringLiteral("version")).toString();
    QCOMPARE(server.postCommand(updateLampBody(restartedVersion, 2.5, 3.5)).status, 202);
}

// Échec d'enregistrement du plan : la commande répond 500, les événements
// sont publiés et le fichier disque reste inchangé.
void TestApiFloorplanCommands::testEchecEnregistrement()
{
    PlanServer server;
    QVERIFY(server.start());

    const HttpResult initial = server.getPlan();
    QCOMPARE(initial.status, 200);
    const QString v1 = initial.json.value(QStringLiteral("version")).toString();
    const int changedBefore =
        eventCount(server.module, QStringLiteral("floorplan.item.changed"));
    const int updatedBefore =
        eventCount(server.module, QStringLiteral("floorplan.updated"));
    const int commandsBefore = server.module.commandManager()->commandCount();

    // Le chemin du plan devient un dossier : l'écriture du fichier échoue.
    const QString blockedPath = server.temp.filePath(QStringLiteral("plan-dossier"));
    QVERIFY(QDir().mkdir(blockedPath));
    server.module.floorplanAdapter()->setPlanPath(blockedPath);

    const HttpResult failed = server.postCommand(updateLampBody(v1));
    QCOMPARE(failed.status, 500);
    QCOMPARE(errorCode(failed.json), QStringLiteral("internal_error"));
    QCOMPARE(errorMessage(failed.json), QStringLiteral("Plan 2D non enregistré"));

    // Une paire d'événements est publiée malgré l'échec d'enregistrement.
    QCOMPARE(eventCount(server.module, QStringLiteral("floorplan.updated")),
             updatedBefore + 1);
    QCOMPARE(eventCount(server.module, QStringLiteral("floorplan.item.changed")),
             changedBefore + 1);
    QCOMPARE(eventCount(server.module, QStringLiteral("floorplan.item.changed"),
                        QStringLiteral("item-lampe-salon")),
             1);

    // Le plan en mémoire change, mais aucune commande n'est enregistrée.
    const HttpResult after = server.getPlan();
    QCOMPARE(after.status, 200);
    QVERIFY(after.json.value(QStringLiteral("version")).toString() != v1);
    const QJsonObject moved = findById(
        after.json.value(QStringLiteral("items")).toArray(),
        QStringLiteral("id"), QStringLiteral("item-lampe-salon"));
    QCOMPARE(moved.value(QStringLiteral("x")).toDouble(), 2.4);
    QCOMPARE(moved.value(QStringLiteral("y")).toDouble(), 3.2);
    QCOMPARE(server.module.commandManager()->commandCount(), commandsBefore);

    // Le fichier disque n'a pas changé.
    FloorPlanModel disk;
    disk.load(server.planPath);
    const QVariantMap lamp = disk.getItemData(QStringLiteral("item-lampe-salon"));
    QVERIFY(!lamp.isEmpty());
    QCOMPARE(lamp.value(QStringLiteral("x")).toDouble(), 2.0);
    QCOMPARE(lamp.value(QStringLiteral("y")).toDouble(), 3.0);
}

QTEST_MAIN(TestApiFloorplanCommands)
#include "test_api_floorplan_commands.moc"
