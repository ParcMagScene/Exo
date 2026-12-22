#include "ApiConfig.h"
#include "ApiModule.h"
#include "AssistantController.h"
#include "AuditLog.h"
#include "CommandManager.h"
#include "GroupStore.h"
#include "HouseAdapter.h"
#include "JsonFileStore.h"
#include "MacroStore.h"
#include "ServiceRegistry.h"
#include "TokenStore.h"

#include <QAbstractSocket>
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
//  test_api_actions — T-27 : audit de toutes les actions,
//  refus des requêtes forgées et tests de l'étape 3.
//  Couvre CM-19 (journal d'audit après une commande, sans
//  paramètre sensible) et RL-14 (une requête forgée est refusée
//  par le serveur, même si le client masque le bouton).
//  Vérifie aussi l'audit des scènes, groupes, macros, plan 2D
//  et assistant.
// ═══════════════════════════════════════════════════════

namespace {

struct HttpResult {
    int status = 0;
    QByteArray raw;
    QByteArray requestIdHeader;
    QJsonObject json;
};

using Headers = QList<QPair<QByteArray, QByteArray>>;

Headers bearerHeaders(const QString &token)
{
    return { { QByteArrayLiteral("Authorization"),
               QByteArrayLiteral("Bearer ") + token.toLatin1() } };
}

Headers withHeader(Headers headers, const QByteArray &name, const QByteArray &value)
{
    headers.append({ name, value });
    return headers;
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
        result.requestIdHeader = reply->rawHeader("X-Request-Id");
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
          } }
    };
}

QJsonObject updateLampBody(const QString &version)
{
    return QJsonObject{
        { QStringLiteral("command"), QStringLiteral("updateItem") },
        { QStringLiteral("floor"), QStringLiteral("0") },
        { QStringLiteral("itemId"), QStringLiteral("item-lampe-salon") },
        { QStringLiteral("item"),
          QJsonObject{ { QStringLiteral("id"), QStringLiteral("item-lampe-salon") },
                       { QStringLiteral("type"), QStringLiteral("device") },
                       { QStringLiteral("name"), QStringLiteral("Lampe salon") },
                       { QStringLiteral("x"), 2.4 },
                       { QStringLiteral("y"), 3.2 },
                       { QStringLiteral("width"), 0.6 },
                       { QStringLiteral("height"), 0.6 },
                       { QStringLiteral("rotation"), 0 },
                       { QStringLiteral("roomId"), QStringLiteral("salon") },
                       { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                       { QStringLiteral("icon"), QStringLiteral("bulb") } } },
        { QStringLiteral("expectedVersion"), version },
    };
}

// Faux service HomeGraph : lecture (pièces, appareils, scènes) et exécution
// des commandes et des scènes.
struct FakeHomeGraph {
    QWebSocketServer server{ QStringLiteral("fake-homegraph-actions"),
                             QWebSocketServer::NonSecureMode };
    QList<QWebSocket *> sockets;
    QJsonArray rooms;
    QJsonArray devices;
    QJsonArray scenarios;
    QUrl url;
    int applyCommandRequests = 0;
    int runScenarioRequests = 0;

    FakeHomeGraph()
    {
        rooms = QJsonArray{
            QJsonObject{ { QStringLiteral("id"), QStringLiteral("salon") },
                         { QStringLiteral("name"), QStringLiteral("Salon") },
                         { QStringLiteral("floor"), QStringLiteral("0") } },
        };
        devices = QJsonArray{
            QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("salon-lampe-01") },
                         { QStringLiteral("name"), QStringLiteral("Lampe salon") },
                         { QStringLiteral("type"), QStringLiteral("light") },
                         { QStringLiteral("room_id"), QStringLiteral("salon") },
                         { QStringLiteral("capabilities"),
                           QJsonArray{ QStringLiteral("on_off"),
                                       QStringLiteral("brightness") } },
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
                           QJsonArray{ QStringLiteral("on_off"),
                                       QStringLiteral("brightness") } },
                         { QStringLiteral("state"),
                           QJsonObject{ { QStringLiteral("on"), false },
                                        { QStringLiteral("level"), 0 } } },
                         { QStringLiteral("online"), true },
                         { QStringLiteral("last_seen"), 1766304000.0 } },
        };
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
        } else if (action == QLatin1String("toggle")) {
            state->insert(QStringLiteral("on"),
                          !state->value(QStringLiteral("on")).toBool());
        }
    }

    void handleApplyCommand(QWebSocket *ws, const QJsonObject &params)
    {
        ++applyCommandRequests;
        const QString deviceId = params.value(QStringLiteral("id_exo")).toString();
        const QString action = params.value(QStringLiteral("command")).toString();
        const QJsonObject actionParams =
            params.value(QStringLiteral("params")).toObject();
        for (int index = 0; index < devices.size(); ++index) {
            QJsonObject device = devices.at(index).toObject();
            if (device.value(QStringLiteral("id_exo")).toString() != deviceId)
                continue;
            QJsonObject state = device.value(QStringLiteral("state")).toObject();
            applyCommandToState(action, actionParams, &state);
            device.insert(QStringLiteral("state"), state);
            devices.replace(index, device);
            send(ws, QJsonObject{ { QStringLiteral("ok"), true },
                                  { QStringLiteral("state"), state } });
            return;
        }
        send(ws, QJsonObject{ { QStringLiteral("ok"), false },
                              { QStringLiteral("error"),
                                QStringLiteral("Device not found") } });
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
                                                   { QStringLiteral("rooms"), rooms } } } });
                                     } else if (action == QLatin1String("list_scenarios")) {
                                         send(ws, QJsonObject{
                                             { QStringLiteral("ok"), true },
                                             { QStringLiteral("data"),
                                               QJsonObject{
                                                   { QStringLiteral("scenarios"),
                                                     scenarios } } } });
                                     } else if (action == QLatin1String("apply_command")) {
                                         handleApplyCommand(ws, params);
                                     } else if (action == QLatin1String("run_scenario")) {
                                         ++runScenarioRequests;
                                         send(ws, QJsonObject{
                                             { QStringLiteral("ok"), true },
                                             { QStringLiteral("result"),
                                               QJsonObject{
                                                   { QStringLiteral("scenario"),
                                                     params.value(QStringLiteral("name"))
                                                         .toString() },
                                                   { QStringLiteral("steps_executed"),
                                                     2 } } } });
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


struct ActionServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    AssistantBackend assistantBackend;
    ApiModule module;
    quint16 port = 0;
    QString planPath;
    QString lectureToken;
    QString pilotageToken;
    QString adminToken;
    QString lectureTokenId;
    QString pilotageTokenId;
    QString adminTokenId;

    ~ActionServer() { module.stop(); }

    bool start(const QUrl &homeGraphUrl)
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
        storage.insert(QStringLiteral("layoutsFile"),
                       temp.filePath(QStringLiteral("layouts.json")));
        storage.insert(QStringLiteral("groupsFile"),
                       temp.filePath(QStringLiteral("groups.json")));
        storage.insert(QStringLiteral("macrosFile"),
                       temp.filePath(QStringLiteral("macros.json")));
        storage.insert(QStringLiteral("tokensFile"),
                       temp.filePath(QStringLiteral("tokens.json")));
        root.insert(QStringLiteral("storage"), storage);
        const QString configPath = temp.filePath(QStringLiteral("api.json"));
        if (!JsonFileStore::writeObject(configPath, root, &error))
            return false;

        module.setServiceRegistry(&registry);
        assistantBackend.send = [this](const QString &) {
            emit assistantBackend.responseReceived(QStringLiteral("Bonjour."));
            return true;
        };
        module.setAssistantBackend(&assistantBackend);
        module.setHomeGraphUrl(homeGraphUrl);
        module.setFloorplanPath(planPath);
        if (!module.start(configPath) || module.port() != port)
            return false;

        TokenStore *store = module.tokenStore();
        const TokenStore::IssueResult lecture = store->issueToken(
            QStringLiteral("Platine actions"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("actions-lecture"));
        const TokenStore::IssueResult pilotage = store->issueToken(
            QStringLiteral("Smartphone actions"), QStringLiteral("mobile"),
            QStringLiteral("pilotage"), QStringLiteral("actions-pilotage"));
        const TokenStore::IssueResult admin = store->issueToken(
            QStringLiteral("PC actions"), QStringLiteral("desktop"),
            QStringLiteral("administration"), QStringLiteral("actions-admin"));
        if (!lecture.ok || !pilotage.ok || !admin.ok)
            return false;
        lectureToken = lecture.plainToken;
        pilotageToken = pilotage.plainToken;
        adminToken = admin.plainToken;
        lectureTokenId = lecture.token.tokenId;
        pilotageTokenId = pilotage.token.tokenId;
        adminTokenId = admin.token.tokenId;
        return true;
    }

    Headers lectureHeaders() const { return bearerHeaders(lectureToken); }
    Headers pilotageHeaders() const { return bearerHeaders(pilotageToken); }
    Headers adminHeaders() const { return bearerHeaders(adminToken); }

    bool waitReady()
    {
        return waitFor([this]() {
            HouseAdapter *adapter = module.houseAdapter();
            return adapter && adapter->isConnected() && adapter->hasData();
        });
    }

    HttpResult getAudit(const QString &query, const Headers &headers) const
    {
        QString path = QStringLiteral("/api/v1/audit");
        if (!query.isEmpty())
            path += QStringLiteral("?") + query;
        return httpRequest(port, QByteArrayLiteral("GET"), path, QByteArray(), headers);
    }
};

QJsonObject findAuditEntry(const QJsonObject &list, const QByteArray &requestId)
{
    const QJsonArray items = list.value(QStringLiteral("items")).toArray();
    for (const QJsonValue &value : items) {
        const QJsonObject item = value.toObject();
        if (item.value(QStringLiteral("requestId")).toString().toUtf8() == requestId)
            return item;
    }
    return QJsonObject();
}

} // namespace

class TestApiActions : public QObject
{
    Q_OBJECT

private slots:
    void testCm19AuditSurToutesLesActions();
    void testRl14RequetesForgeesRefusees();
};

// CM-19 : après une commande, le journal contient une entrée avec le jeton,
// la cible, l'action et le résultat, sans paramètre sensible. Les autres
// actions de l'étape 3 sont aussi auditées.
void TestApiActions::testCm19AuditSurToutesLesActions()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    ActionServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    // Commande setLevel avec un paramètre : le journal ne doit pas le contenir.
    const QJsonObject command{
        { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
        { QStringLiteral("action"), QStringLiteral("setLevel") },
        { QStringLiteral("params"), QJsonObject{ { QStringLiteral("level"), 42 } } },
    };
    const HttpResult sent = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands"),
        jsonBody(command),
        withHeader(server.pilotageHeaders(), QByteArrayLiteral("X-Request-Id"),
                   QByteArrayLiteral("req_actions_0001")));
    QCOMPARE(sent.status, 202);
    QCOMPARE(sent.requestIdHeader, QByteArrayLiteral("req_actions_0001"));

    const HttpResult auditList =
        server.getAudit(QStringLiteral("target=device:salon-lampe-01"),
                        server.adminHeaders());
    QCOMPARE(auditList.status, 200);
    const QJsonObject entry =
        findAuditEntry(auditList.json, QByteArrayLiteral("req_actions_0001"));
    QVERIFY(!entry.isEmpty());
    QCOMPARE(entry.value(QStringLiteral("tokenId")).toString(), server.pilotageTokenId);
    QCOMPARE(entry.value(QStringLiteral("deviceName")).toString(),
             QStringLiteral("Smartphone actions"));
    QCOMPARE(entry.value(QStringLiteral("role")).toString(), QStringLiteral("pilotage"));
    QCOMPARE(entry.value(QStringLiteral("action")).toString(), QStringLiteral("setLevel"));
    QCOMPARE(entry.value(QStringLiteral("target")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(entry.value(QStringLiteral("result")).toString(), QStringLiteral("ok"));
    QCOMPARE(entry.value(QStringLiteral("requestId")).toString(),
             QStringLiteral("req_actions_0001"));
    QVERIFY(!entry.contains(QStringLiteral("params")));

    QFile auditFile(server.module.auditLog()->currentFilePath());
    QVERIFY(auditFile.open(QIODevice::ReadOnly));
    const QByteArray auditRaw = auditFile.readAll();
    auditFile.close();
    QVERIFY(!auditRaw.contains("\"params\""));
    QVERIFY(!auditRaw.contains("\"level\""));
    QVERIFY(!auditRaw.contains("exo_"));

    // Scène.
    const HttpResult scene = httpRequest(
        server.port, QByteArrayLiteral("POST"),
        QStringLiteral("/api/v1/scenes/scene-soiree/run"),
        jsonBody(QJsonObject{ { QStringLiteral("params"), QJsonObject() } }),
        withHeader(server.pilotageHeaders(), QByteArrayLiteral("X-Request-Id"),
                   QByteArrayLiteral("req_actions_0002")));
    QCOMPARE(scene.status, 202);
    QJsonObject entryScene = findAuditEntry(
        server.getAudit(QStringLiteral("target=scene:scene-soiree"),
                        server.adminHeaders())
            .json,
        QByteArrayLiteral("req_actions_0002"));
    QVERIFY(!entryScene.isEmpty());
    QCOMPARE(entryScene.value(QStringLiteral("action")).toString(), QStringLiteral("run"));
    QCOMPARE(entryScene.value(QStringLiteral("result")).toString(), QStringLiteral("ok"));

    // Groupe : création (administration) puis exécution (pilotage).
    const QJsonObject groupBody{
        { QStringLiteral("name"), QStringLiteral("Lumières salon") },
        { QStringLiteral("items"),
          QJsonArray{ QJsonObject{ { QStringLiteral("deviceId"),
                                     QStringLiteral("salon-lampe-01") },
                                   { QStringLiteral("action"), QStringLiteral("on") } } } },
    };
    const HttpResult groupCreated = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/groups"),
        jsonBody(groupBody),
        withHeader(server.adminHeaders(), QByteArrayLiteral("X-Request-Id"),
                   QByteArrayLiteral("req_actions_0003")));
    QCOMPARE(groupCreated.status, 201);
    const QString groupId =
        groupCreated.json.value(QStringLiteral("groupId")).toString();
    QVERIFY(!groupId.isEmpty());
    QJsonObject entryGroupCreate = findAuditEntry(
        server.getAudit(QStringLiteral("target=group:") + groupId,
                        server.adminHeaders())
            .json,
        QByteArrayLiteral("req_actions_0003"));
    QVERIFY(!entryGroupCreate.isEmpty());
    QCOMPARE(entryGroupCreate.value(QStringLiteral("action")).toString(),
             QStringLiteral("group.create"));
    QCOMPARE(entryGroupCreate.value(QStringLiteral("result")).toString(),
             QStringLiteral("ok"));
    QCOMPARE(entryGroupCreate.value(QStringLiteral("tokenId")).toString(),
             server.adminTokenId);

    const HttpResult groupRun = httpRequest(
        server.port, QByteArrayLiteral("POST"),
        QStringLiteral("/api/v1/groups/") + groupId + QStringLiteral("/run"),
        QByteArrayLiteral("{}"),
        withHeader(server.pilotageHeaders(), QByteArrayLiteral("X-Request-Id"),
                   QByteArrayLiteral("req_actions_0004")));
    QCOMPARE(groupRun.status, 202);
    QJsonObject entryGroupRun = findAuditEntry(
        server.getAudit(QStringLiteral("target=group:") + groupId,
                        server.adminHeaders())
            .json,
        QByteArrayLiteral("req_actions_0004"));
    QVERIFY(!entryGroupRun.isEmpty());
    QCOMPARE(entryGroupRun.value(QStringLiteral("action")).toString(),
             QStringLiteral("run"));
    QCOMPARE(entryGroupRun.value(QStringLiteral("result")).toString(),
             QStringLiteral("ok"));

    // Macro : création puis exécution.
    const QJsonObject macroBody{
        { QStringLiteral("name"), QStringLiteral("Matin") },
        { QStringLiteral("steps"),
          QJsonArray{ QJsonObject{ { QStringLiteral("deviceId"),
                                     QStringLiteral("salon-lampe-01") },
                                   { QStringLiteral("action"), QStringLiteral("on") } } } },
    };
    const HttpResult macroCreated = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/macros"),
        jsonBody(macroBody),
        withHeader(server.adminHeaders(), QByteArrayLiteral("X-Request-Id"),
                   QByteArrayLiteral("req_actions_0005")));
    QCOMPARE(macroCreated.status, 201);
    const QString macroId =
        macroCreated.json.value(QStringLiteral("macroId")).toString();
    QVERIFY(!macroId.isEmpty());
    QJsonObject entryMacroCreate = findAuditEntry(
        server.getAudit(QStringLiteral("target=macro:") + macroId,
                        server.adminHeaders())
            .json,
        QByteArrayLiteral("req_actions_0005"));
    QVERIFY(!entryMacroCreate.isEmpty());
    QCOMPARE(entryMacroCreate.value(QStringLiteral("action")).toString(),
             QStringLiteral("macro.create"));
    QCOMPARE(entryMacroCreate.value(QStringLiteral("result")).toString(),
             QStringLiteral("ok"));

    const HttpResult macroRun = httpRequest(
        server.port, QByteArrayLiteral("POST"),
        QStringLiteral("/api/v1/macros/") + macroId + QStringLiteral("/run"),
        QByteArrayLiteral("{}"),
        withHeader(server.pilotageHeaders(), QByteArrayLiteral("X-Request-Id"),
                   QByteArrayLiteral("req_actions_0006")));
    QCOMPARE(macroRun.status, 202);
    QJsonObject entryMacroRun = findAuditEntry(
        server.getAudit(QStringLiteral("target=macro:") + macroId,
                        server.adminHeaders())
            .json,
        QByteArrayLiteral("req_actions_0006"));
    QVERIFY(!entryMacroRun.isEmpty());
    QCOMPARE(entryMacroRun.value(QStringLiteral("action")).toString(),
             QStringLiteral("run"));
    QCOMPARE(entryMacroRun.value(QStringLiteral("result")).toString(),
             QStringLiteral("ok"));

    // Plan 2D : updateItem avec la bonne version.
    const HttpResult plan = httpRequest(
        server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/floorplan/0"),
        QByteArray(), server.lectureHeaders());
    QCOMPARE(plan.status, 200);
    const QString planVersion = plan.json.value(QStringLiteral("version")).toString();
    QVERIFY(planVersion.startsWith(QStringLiteral("v1-")));
    const HttpResult floorplan = httpRequest(
        server.port, QByteArrayLiteral("POST"),
        QStringLiteral("/api/v1/floorplan/commands"), jsonBody(updateLampBody(planVersion)),
        withHeader(server.pilotageHeaders(), QByteArrayLiteral("X-Request-Id"),
                   QByteArrayLiteral("req_actions_0007")));
    QCOMPARE(floorplan.status, 202);
    QJsonObject entryFloorplan = findAuditEntry(
        server.getAudit(QStringLiteral("target=floorplan:0"), server.adminHeaders()).json,
        QByteArrayLiteral("req_actions_0007"));
    QVERIFY(!entryFloorplan.isEmpty());
    QCOMPARE(entryFloorplan.value(QStringLiteral("action")).toString(),
             QStringLiteral("updateItem"));
    QCOMPARE(entryFloorplan.value(QStringLiteral("result")).toString(),
             QStringLiteral("ok"));

    // Assistant : réponse immédiate.
    const QJsonObject askBody{
        { QStringLiteral("text"), QStringLiteral("Bonjour") },
        { QStringLiteral("conversationId"), QStringLiteral("conv_actions_1") },
    };
    const HttpResult ask = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/assistant/ask"),
        jsonBody(askBody),
        withHeader(server.pilotageHeaders(), QByteArrayLiteral("X-Request-Id"),
                   QByteArrayLiteral("req_actions_0008")));
    QCOMPARE(ask.status, 200);
    QJsonObject entryAssistant = findAuditEntry(
        server.getAudit(QStringLiteral("target=assistant:conv_actions_1"),
                        server.adminHeaders())
            .json,
        QByteArrayLiteral("req_actions_0008"));
    QVERIFY(!entryAssistant.isEmpty());
    QCOMPARE(entryAssistant.value(QStringLiteral("action")).toString(),
             QStringLiteral("assistant.ask"));
    QCOMPARE(entryAssistant.value(QStringLiteral("result")).toString(),
             QStringLiteral("ok"));
}

// RL-14 : un client peut masquer un bouton interdit, mais le serveur refuse
// toute requête forgée. Aucune commande n'est créée et aucune action n'est
// exécutée.
void TestApiActions::testRl14RequetesForgeesRefusees()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    ActionServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const QJsonObject command{
        { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
        { QStringLiteral("action"), QStringLiteral("on") },
    };
    const QList<QPair<QByteArray, QString>> forged = {
        { QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands") },
        { QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands/batch") },
        { QByteArrayLiteral("POST"), QStringLiteral("/api/v1/scenes/scene-soiree/run") },
        { QByteArrayLiteral("POST"), QStringLiteral("/api/v1/groups") },
        { QByteArrayLiteral("POST"), QStringLiteral("/api/v1/macros") },
        { QByteArrayLiteral("POST"), QStringLiteral("/api/v1/floorplan/commands") },
        { QByteArrayLiteral("POST"), QStringLiteral("/api/v1/assistant/ask") },
    };

    QJsonObject batchBody;
    batchBody.insert(QStringLiteral("items"), QJsonArray{ command });
    QJsonObject groupBody{
        { QStringLiteral("name"), QStringLiteral("Forge") },
        { QStringLiteral("items"), QJsonArray{ QJsonObject{
            { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
            { QStringLiteral("action"), QStringLiteral("on") } } } },
    };
    QJsonObject macroBody{
        { QStringLiteral("name"), QStringLiteral("Forge") },
        { QStringLiteral("steps"), QJsonArray{ QJsonObject{
            { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
            { QStringLiteral("action"), QStringLiteral("on") } } } },
    };
    const QJsonObject askBody{ { QStringLiteral("text"), QStringLiteral("Bonjour") } };

    const int initialCommands = server.module.commandManager()->commandCount();
    for (const auto &entry : forged) {
        QByteArray body = jsonBody(command);
        if (entry.second == QLatin1String("/api/v1/commands/batch"))
            body = jsonBody(batchBody);
        else if (entry.second == QLatin1String("/api/v1/groups"))
            body = jsonBody(groupBody);
        else if (entry.second == QLatin1String("/api/v1/macros"))
            body = jsonBody(macroBody);
        else if (entry.second == QLatin1String("/api/v1/floorplan/commands"))
            body = jsonBody(updateLampBody("1"));
        else if (entry.second == QLatin1String("/api/v1/assistant/ask"))
            body = jsonBody(askBody);

        const HttpResult result = httpRequest(server.port, entry.first, entry.second,
                                              body, server.lectureHeaders());
        QCOMPARE(result.status, 403);
        QCOMPARE(errorCode(result.json), QStringLiteral("forbidden"));
    }
    QCOMPARE(server.module.commandManager()->commandCount(), initialCommands);
    QCOMPARE(fake.applyCommandRequests, 0);
    QCOMPARE(fake.runScenarioRequests, 0);
    QCOMPARE(server.module.groupStore()->groups().size(), 0);
    QCOMPARE(server.module.macroStore()->macros().size(), 0);

    // Un jeton pilotage ne peut pas faire les actions d'administration
    // (groupes, macros, audit, jetons).
    const HttpResult pilotageGroup = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/groups"),
        jsonBody(groupBody), server.pilotageHeaders());
    QCOMPARE(pilotageGroup.status, 403);
    const HttpResult pilotageMacro = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/macros"),
        jsonBody(macroBody), server.pilotageHeaders());
    QCOMPARE(pilotageMacro.status, 403);
    QCOMPARE(server.getAudit(QString(), server.pilotageHeaders()).status, 403);
    const HttpResult pilotagePairing = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/pairing-codes"),
        jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("lecture") } }),
        server.pilotageHeaders());
    QCOMPARE(pilotagePairing.status, 403);

    // Scène à risque forgée sans X-Confirm : refusée, aucune exécution.
    const HttpResult risky = httpRequest(
        server.port, QByteArrayLiteral("POST"),
        QStringLiteral("/api/v1/scenes/scene-nuit/run"), QByteArray(),
        server.pilotageHeaders());
    QCOMPARE(risky.status, 422);
    QCOMPARE(errorCode(risky.json), QStringLiteral("confirmation_required"));
    QCOMPARE(server.module.commandManager()->commandCount(), initialCommands);
    QCOMPARE(fake.runScenarioRequests, 0);
}

QTEST_MAIN(TestApiActions)
#include "test_api_actions.moc"
