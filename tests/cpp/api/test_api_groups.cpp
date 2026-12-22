#include "ApiConfig.h"
#include "ApiModule.h"
#include "CommandManager.h"
#include "GroupStore.h"
#include "HouseAdapter.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "TokenStore.h"

#include <QAbstractSocket>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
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
//  test_api_groups — T-23 : groupes d'appareils.
//  Couvre CM-11 (groupe de 4 appareils dont 1 hors ligne -> partial,
//  3 succès et 1 échec détaillé) et CM-11-RUN (commande group:<id>).
//  - CRUD /api/v1/groups, rôles lecture/pilotage/administration,
//    validation, persistance config/api/groups.json, idempotence.
//  - POST /api/v1/groups/{groupId}/run : X-Confirm si le groupe est à
//    risque, résultat par élément, événement groups.updated.
//  - Faux service domotique WebSocket : appareils en ligne et
//    entree-capteur-01 hors ligne.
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

struct FakeHomeGraph {
    QWebSocketServer server{ QStringLiteral("fake-homegraph-groups"),
                             QWebSocketServer::NonSecureMode };
    QList<QWebSocket *> sockets;
    QJsonArray rooms;
    QJsonArray devices;
    QUrl url;
    int applyCommandRequests = 0;
    int applyCommandDelayMs = 60;

    FakeHomeGraph()
    {
        rooms = QJsonArray{
            QJsonObject{ { QStringLiteral("id"), QStringLiteral("salon") },
                         { QStringLiteral("name"), QStringLiteral("Salon") },
                         { QStringLiteral("floor"), QStringLiteral("0") } },
            QJsonObject{ { QStringLiteral("id"), QStringLiteral("cuisine") },
                         { QStringLiteral("name"), QStringLiteral("Cuisine") },
                         { QStringLiteral("floor"), QStringLiteral("0") } },
            QJsonObject{ { QStringLiteral("id"), QStringLiteral("entree") },
                         { QStringLiteral("name"), QStringLiteral("Entrée") },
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
                           QJsonObject{ { QStringLiteral("on"), false },
                                        { QStringLiteral("level"), 0 } } },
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
            QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("cuisine-prise-01") },
                         { QStringLiteral("name"), QStringLiteral("Prise cuisine") },
                         { QStringLiteral("type"), QStringLiteral("plug") },
                         { QStringLiteral("room_id"), QStringLiteral("cuisine") },
                         { QStringLiteral("capabilities"),
                           QJsonArray{ QStringLiteral("on_off") } },
                         { QStringLiteral("state"),
                           QJsonObject{ { QStringLiteral("on"), false } } },
                         { QStringLiteral("online"), true },
                         { QStringLiteral("last_seen"), 1766304000.0 } },
            QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("entree-capteur-01") },
                         { QStringLiteral("name"), QStringLiteral("Capteur entrée") },
                         { QStringLiteral("type"), QStringLiteral("sensor") },
                         { QStringLiteral("room_id"), QStringLiteral("entree") },
                         { QStringLiteral("capabilities"),
                           QJsonArray{ QStringLiteral("read") } },
                         { QStringLiteral("state"), QJsonObject() },
                         { QStringLiteral("online"), false },
                         { QStringLiteral("last_seen"), 1766304000.0 } },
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

    static void applyCommandToState(const QString &action,
                                    const QJsonObject &params,
                                    QJsonObject *state)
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
        QTimer::singleShot(applyCommandDelayMs, &server,
                           [this, ws, index, action, actionParams]() {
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
                                                   { QStringLiteral("rooms"), rooms } } } });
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

struct GroupServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString lectureToken;
    QString pilotageToken;
    QString adminToken;

    ~GroupServer() { module.stop(); }

    QString groupsFile() const
    {
        return temp.filePath(QStringLiteral("groups.json"));
    }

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
        storage.insert(QStringLiteral("groupsFile"), groupsFile());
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
            QStringLiteral("Platine groupes"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("groups-lecture"));
        const TokenStore::IssueResult pilotage = store->issueToken(
            QStringLiteral("Smartphone groupes"), QStringLiteral("mobile"),
            QStringLiteral("pilotage"), QStringLiteral("groups-pilotage"));
        const TokenStore::IssueResult admin = store->issueToken(
            QStringLiteral("Poste groupes"), QStringLiteral("desktop"),
            QStringLiteral("administration"), QStringLiteral("groups-admin"));
        if (!lecture.ok || !pilotage.ok || !admin.ok)
            return false;
        lectureToken = lecture.plainToken;
        pilotageToken = pilotage.plainToken;
        adminToken = admin.plainToken;
        return true;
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

    Headers adminHeaders(const QString &key = QString()) const
    {
        Headers headers = bearerHeaders(adminToken);
        if (!key.isEmpty())
            headers.append({ QByteArrayLiteral("Idempotency-Key"), key.toLatin1() });
        return headers;
    }

    bool waitReady()
    {
        return waitFor([this]() {
            HouseAdapter *adapter = module.houseAdapter();
            return adapter && adapter->isConnected() && adapter->hasData();
        });
    }

    HttpResult createGroup(const QJsonObject &body,
                           const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/groups"),
                           jsonBody(body), headers);
    }

    HttpResult getGroup(const QString &groupId) const
    {
        return httpRequest(port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/groups/") + groupId,
                           QByteArray(), lectureHeaders());
    }

    HttpResult listGroups() const
    {
        return httpRequest(port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/groups"),
                           QByteArray(), lectureHeaders());
    }

    HttpResult updateGroup(const QString &groupId,
                           const QJsonObject &body,
                           const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("PATCH"),
                           QStringLiteral("/api/v1/groups/") + groupId,
                           jsonBody(body), headers);
    }

    HttpResult deleteGroup(const QString &groupId, const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("DELETE"),
                           QStringLiteral("/api/v1/groups/") + groupId,
                           QByteArray(), headers);
    }

    HttpResult runGroup(const QString &groupId,
                        const QByteArray &body = QByteArray(),
                        const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"),
                           QStringLiteral("/api/v1/groups/") + groupId
                               + QStringLiteral("/run"),
                           body, headers);
    }

    HttpResult getCommand(const QString &commandId) const
    {
        return httpRequest(port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/commands/") + commandId,
                           QByteArray(), pilotageHeaders());
    }

    HttpResult getDevice(const QString &deviceId) const
    {
        return httpRequest(port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/devices/") + deviceId,
                           QByteArray(), lectureHeaders());
    }
};

QJsonObject cm11GroupBody()
{
    return QJsonObject{
        { QStringLiteral("name"), QStringLiteral("Lumières salon") },
        { QStringLiteral("description"),
          QStringLiteral("Allume les deux lampes du salon et la prise café") },
        { QStringLiteral("icon"), QStringLiteral("bulb") },
        { QStringLiteral("requiresConfirmation"), false },
        { QStringLiteral("items"),
          QJsonArray{
              QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                           { QStringLiteral("action"), QStringLiteral("on") } },
              QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-02") },
                           { QStringLiteral("action"), QStringLiteral("on") } },
              QJsonObject{ { QStringLiteral("deviceId"),
                             QStringLiteral("cuisine-prise-01") },
                           { QStringLiteral("action"), QStringLiteral("on") } },
              QJsonObject{ { QStringLiteral("deviceId"),
                             QStringLiteral("entree-capteur-01") },
                           { QStringLiteral("action"), QStringLiteral("read") } },
          } },
    };
}

} // namespace

class TestApiGroups : public QObject
{
    Q_OBJECT

private slots:
    void testCm11GroupePartiel();
    void testCrudRolesValidationEtPersistance();
    void testConfirmationGroupeRisque();
};

// CM-11 : créer un groupe de 4 appareils dont 1 hors ligne, puis l'exécuter.
// La commande donne partial avec 3 résultats done et 1 résultat failed
// détaillé (device_offline). L'événement groups.updated est publié.
void TestApiGroups::testCm11GroupePartiel()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    GroupServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());
    server.module.houseAdapter()->setPollIntervalMs(40);

    // CM-11 : création avec Idempotency-Key.
    const QByteArray createBody = jsonBody(cm11GroupBody());
    const HttpResult created = server.createGroup(
        cm11GroupBody(), server.adminHeaders(QStringLiteral("grp-cle-0001")));
    QCOMPARE(created.status, 201);
    const QString groupId = created.json.value(QStringLiteral("groupId")).toString();
    QCOMPARE(groupId, QStringLiteral("grp_lumieres_salon"));
    QCOMPARE(created.json.value(QStringLiteral("name")).toString(),
             QStringLiteral("Lumières salon"));
    QCOMPARE(created.json.value(QStringLiteral("description")).toString(),
             QStringLiteral("Allume les deux lampes du salon et la prise café"));
    QCOMPARE(created.json.value(QStringLiteral("icon")).toString(),
             QStringLiteral("bulb"));
    QCOMPARE(created.json.value(QStringLiteral("requiresConfirmation")).toBool(), false);
    QCOMPARE(created.json.value(QStringLiteral("items")).toArray().size(), 4);
    QVERIFY(isIsoDate(created.json.value(QStringLiteral("createdAt")).toString()));
    QVERIFY(isIsoDate(created.json.value(QStringLiteral("updatedAt")).toString()));
    QCOMPARE(created.json.value(QStringLiteral("items")).toArray().at(0).toObject()
                 .value(QStringLiteral("deviceId")).toString(),
             QStringLiteral("salon-lampe-01"));
    QCOMPARE(created.json.value(QStringLiteral("items")).toArray().at(2).toObject()
                 .value(QStringLiteral("deviceId")).toString(),
             QStringLiteral("cuisine-prise-01"));
    QCOMPARE(created.json.value(QStringLiteral("items")).toArray().at(3).toObject()
                 .value(QStringLiteral("deviceId")).toString(),
             QStringLiteral("entree-capteur-01"));

    // Rejeu de la création : même réponse brute, aucun doublon.
    const HttpResult createReplay = server.createGroup(
        cm11GroupBody(), server.adminHeaders(QStringLiteral("grp-cle-0001")));
    QCOMPARE(createReplay.status, 201);
    QCOMPARE(createReplay.raw, created.raw);
    // Même clé avec un autre corps -> 409 idempotency_conflict.
    QJsonObject otherBody = cm11GroupBody();
    otherBody.insert(QStringLiteral("name"), QStringLiteral("Autre groupe"));
    const HttpResult createConflict = server.createGroup(
        otherBody, server.adminHeaders(QStringLiteral("grp-cle-0001")));
    QCOMPARE(createConflict.status, 409);
    QCOMPARE(errorCode(createConflict.json), QStringLiteral("idempotency_conflict"));

    // Lecture et liste.
    const HttpResult got = server.getGroup(groupId);
    QCOMPARE(got.status, 200);
    QCOMPARE(got.json, created.json);
    const HttpResult list = server.listGroups();
    QCOMPARE(list.status, 200);
    const QJsonArray listed = list.json.value(QStringLiteral("items")).toArray();
    QCOMPARE(listed.size(), 1);
    QCOMPARE(listed.at(0).toObject().value(QStringLiteral("groupId")).toString(), groupId);

    // CM-11-RUN : exécution avec Idempotency-Key.
    const QByteArray runBody =
        jsonBody(QJsonObject{ { QStringLiteral("params"), QJsonObject() } });
    const HttpResult run = server.runGroup(
        groupId, runBody, server.pilotageHeaders(QStringLiteral("grp-run-0001")));
    QCOMPARE(run.status, 202);
    const QString commandId = run.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(commandId.startsWith(QStringLiteral("cmd_")));
    QCOMPARE(run.json.value(QStringLiteral("status")).toString(), QStringLiteral("pending"));
    QCOMPARE(run.json.value(QStringLiteral("target")).toString(),
             QStringLiteral("group:") + groupId);
    QCOMPARE(run.json.value(QStringLiteral("action")).toString(), QStringLiteral("run"));
    QVERIFY(isIsoDate(run.json.value(QStringLiteral("createdAt")).toString()));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Rejeu de l'exécution : même réponse, une seule commande.
    const HttpResult runReplay = server.runGroup(
        groupId, runBody, server.pilotageHeaders(QStringLiteral("grp-run-0001")));
    QCOMPARE(runReplay.status, 202);
    QCOMPARE(runReplay.raw, run.raw);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Attente du résultat global partial.
    HttpResult command;
    QVERIFY(waitFor([&]() {
        command = server.getCommand(commandId);
        return command.status == 200
            && command.json.value(QStringLiteral("status")).toString()
                == QLatin1String("partial");
    }));
    QCOMPARE(command.json.value(QStringLiteral("target")).toString(),
             QStringLiteral("group:") + groupId);
    QCOMPARE(command.json.value(QStringLiteral("action")).toString(), QStringLiteral("run"));
    QVERIFY(isIsoDate(command.json.value(QStringLiteral("startedAt")).toString()));
    QVERIFY(isIsoDate(command.json.value(QStringLiteral("finishedAt")).toString()));

    const QJsonArray results = command.json.value(QStringLiteral("results")).toArray();
    QCOMPARE(results.size(), 4);
    QCOMPARE(results.at(0).toObject().value(QStringLiteral("target")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(results.at(0).toObject().value(QStringLiteral("status")).toString(),
             QStringLiteral("done"));
    QCOMPARE(results.at(1).toObject().value(QStringLiteral("target")).toString(),
             QStringLiteral("device:salon-lampe-02"));
    QCOMPARE(results.at(1).toObject().value(QStringLiteral("status")).toString(),
             QStringLiteral("done"));
    QCOMPARE(results.at(2).toObject().value(QStringLiteral("target")).toString(),
             QStringLiteral("device:cuisine-prise-01"));
    QCOMPARE(results.at(2).toObject().value(QStringLiteral("status")).toString(),
             QStringLiteral("done"));
    const QJsonObject failed = results.at(3).toObject();
    QCOMPARE(failed.value(QStringLiteral("target")).toString(),
             QStringLiteral("device:entree-capteur-01"));
    QCOMPARE(failed.value(QStringLiteral("action")).toString(), QStringLiteral("read"));
    QCOMPARE(failed.value(QStringLiteral("status")).toString(), QStringLiteral("failed"));
    const QJsonObject failedError = failed.value(QStringLiteral("error")).toObject();
    QCOMPARE(failedError.value(QStringLiteral("code")).toString(),
             QStringLiteral("device_offline"));
    QCOMPARE(failedError.value(QStringLiteral("message")).toString(),
             QStringLiteral("Appareil hors ligne"));

    // Seuls les 3 appareils en ligne ont reçu apply_command.
    QCOMPARE(fake.applyCommandRequests, 3);

    // Les états des appareils simulés sont modifiés.
    QVERIFY(waitFor([&]() {
        const HttpResult lamp = server.getDevice(QStringLiteral("salon-lampe-01"));
        const HttpResult lamp2 = server.getDevice(QStringLiteral("salon-lampe-02"));
        const HttpResult plug = server.getDevice(QStringLiteral("cuisine-prise-01"));
        return lamp.status == 200 && lamp2.status == 200 && plug.status == 200
            && lamp.json.value(QStringLiteral("state")).toObject()
                   .value(QStringLiteral("on")).toBool()
            && lamp2.json.value(QStringLiteral("state")).toObject()
                   .value(QStringLiteral("on")).toBool()
            && plug.json.value(QStringLiteral("state")).toObject()
                   .value(QStringLiteral("on")).toBool();
    }));
}

// CRUD, rôles, validation, X-Confirm non requis, horodatage et persistance.
void TestApiGroups::testCrudRolesValidationEtPersistance()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    GroupServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    QDateTime current =
        QDateTime::fromString(QStringLiteral("2026-12-21T08:20:00Z"), Qt::ISODate);
    server.module.groupStore()->setClock([&current]() { return current; });

    const QJsonObject validBody{
        { QStringLiteral("name"), QStringLiteral("Lumières salon") },
        { QStringLiteral("description"), QStringLiteral("Deux lampes") },
        { QStringLiteral("items"),
          QJsonArray{
              QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                           { QStringLiteral("action"), QStringLiteral("on") } },
              QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-02") },
                           { QStringLiteral("action"), QStringLiteral("on") } },
          } },
    };

    // Rôles : lecture et pilotage ne créent pas de groupe.
    const HttpResult lectureCreate =
        server.createGroup(validBody, server.lectureHeaders());
    QCOMPARE(lectureCreate.status, 403);
    QCOMPARE(errorCode(lectureCreate.json), QStringLiteral("forbidden"));
    const HttpResult pilotageCreate =
        server.createGroup(validBody, server.pilotageHeaders());
    QCOMPARE(pilotageCreate.status, 403);
    QCOMPARE(errorCode(pilotageCreate.json), QStringLiteral("forbidden"));
    QCOMPARE(server.module.groupStore()->groups().size(), 0);

    // Validation : champs manquants.
    const HttpResult emptyCreate =
        server.createGroup(QJsonObject(), server.adminHeaders());
    QCOMPARE(emptyCreate.status, 422);
    QCOMPARE(errorCode(emptyCreate.json), QStringLiteral("validation_failed"));
    const QJsonObject emptyDetails = errorDetails(emptyCreate.json);
    QVERIFY(emptyDetails.contains(QStringLiteral("name")));
    QVERIFY(emptyDetails.contains(QStringLiteral("items")));

    // Validation : item sans action.
    QJsonObject badItemBody = validBody;
    badItemBody.insert(QStringLiteral("items"),
                       QJsonArray{ QJsonObject{
                           { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                           { QStringLiteral("action"), QString() } } });
    const HttpResult badItem = server.createGroup(badItemBody, server.adminHeaders());
    QCOMPARE(badItem.status, 422);
    QCOMPARE(errorCode(badItem.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(badItem.json).contains(QStringLiteral("items[0].action")));

    // Création administration.
    const HttpResult created = server.createGroup(
        validBody, server.adminHeaders(QStringLiteral("grp-crud-create")));
    QCOMPARE(created.status, 201);
    const QString groupId = created.json.value(QStringLiteral("groupId")).toString();
    QCOMPARE(groupId, QStringLiteral("grp_lumieres_salon"));
    QCOMPARE(created.json.value(QStringLiteral("createdAt")).toString(),
             QStringLiteral("2026-12-21T08:20:00Z"));
    QCOMPARE(created.json.value(QStringLiteral("updatedAt")).toString(),
             QStringLiteral("2026-12-21T08:20:00Z"));
    QCOMPARE(created.json.value(QStringLiteral("requiresConfirmation")).toBool(), false);

    const HttpResult list = server.listGroups();
    QCOMPARE(list.status, 200);
    QCOMPARE(list.json.value(QStringLiteral("items")).toArray().size(), 1);

    const HttpResult unknown = server.getGroup(QStringLiteral("grp_inconnu"));
    QCOMPARE(unknown.status, 404);
    QCOMPARE(errorCode(unknown.json), QStringLiteral("not_found"));

    // Modification : updatedAt change, createdAt reste.
    current = QDateTime::fromString(QStringLiteral("2026-12-21T08:21:00Z"), Qt::ISODate);
    const HttpResult forbiddenPatch = server.updateGroup(
        groupId,
        QJsonObject{ { QStringLiteral("name"), QStringLiteral("Salon") },
                     { QStringLiteral("items"), validBody.value(QStringLiteral("items")) } },
        server.pilotageHeaders());
    QCOMPARE(forbiddenPatch.status, 403);

    const QJsonObject patchBody{
        { QStringLiteral("name"), QStringLiteral("Lumières salon") },
        { QStringLiteral("description"), QStringLiteral("Une seule lampe") },
        { QStringLiteral("icon"), QStringLiteral("bulb") },
        { QStringLiteral("requiresConfirmation"), false },
        { QStringLiteral("items"),
          QJsonArray{ QJsonObject{
              { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
              { QStringLiteral("action"), QStringLiteral("on") } } } },
    };
    const HttpResult updated = server.updateGroup(
        groupId, patchBody, server.adminHeaders(QStringLiteral("grp-crud-patch")));
    QCOMPARE(updated.status, 200);
    QCOMPARE(updated.json.value(QStringLiteral("groupId")).toString(), groupId);
    QCOMPARE(updated.json.value(QStringLiteral("description")).toString(),
             QStringLiteral("Une seule lampe"));
    QCOMPARE(updated.json.value(QStringLiteral("items")).toArray().size(), 1);
    QCOMPARE(updated.json.value(QStringLiteral("createdAt")).toString(),
             QStringLiteral("2026-12-21T08:20:00Z"));
    QCOMPARE(updated.json.value(QStringLiteral("updatedAt")).toString(),
             QStringLiteral("2026-12-21T08:21:00Z"));

    const HttpResult gotUpdated = server.getGroup(groupId);
    QCOMPARE(gotUpdated.status, 200);
    QCOMPARE(gotUpdated.json.value(QStringLiteral("description")).toString(),
             QStringLiteral("Une seule lampe"));
    QCOMPARE(gotUpdated.json.value(QStringLiteral("items")).toArray().size(), 1);

    // Suppression : rôle, 204, puis 404.
    const HttpResult forbiddenDelete =
        server.deleteGroup(groupId, server.pilotageHeaders());
    QCOMPARE(forbiddenDelete.status, 403);
    const HttpResult deleted =
        server.deleteGroup(groupId, server.adminHeaders(QStringLiteral("grp-crud-delete")));
    QCOMPARE(deleted.status, 204);
    QVERIFY(deleted.raw.isEmpty());
    const HttpResult gone = server.getGroup(groupId);
    QCOMPARE(gone.status, 404);
    const HttpResult goneDelete = server.deleteGroup(groupId, server.adminHeaders());
    QCOMPARE(goneDelete.status, 404);

    // Persistance : le fichier groups.json existe et se recharge.
    current = QDateTime::fromString(QStringLiteral("2026-12-21T08:22:00Z"), Qt::ISODate);
    const HttpResult persisted = server.createGroup(
        QJsonObject{ { QStringLiteral("name"), QStringLiteral("Persistance") },
                     { QStringLiteral("items"),
                       QJsonArray{ QJsonObject{
                           { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                           { QStringLiteral("action"), QStringLiteral("on") } } } } },
        server.adminHeaders());
    QCOMPARE(persisted.status, 201);
    QVERIFY(QFileInfo::exists(server.groupsFile()));

    GroupStore reloaded(server.groupsFile());
    QString loadError;
    QVERIFY2(reloaded.load(&loadError), qPrintable(loadError));
    QCOMPARE(reloaded.groups().size(), 1);
    QCOMPARE(reloaded.group(QStringLiteral("grp_persistance"))
                 .value(QStringLiteral("name")).toString(),
             QStringLiteral("Persistance"));
    QCOMPARE(reloaded.group(QStringLiteral("grp_persistance"))
                 .value(QStringLiteral("items")).toArray().size(), 1);
}

// Groupe requiresConfirmation : X-Confirm obligatoire, contrôlé avant
// l'idempotence ; avec confirmation, une seule exécution puis done.
void TestApiGroups::testConfirmationGroupeRisque()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    GroupServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const QJsonObject groupBody{
        { QStringLiteral("name"), QStringLiteral("Départ") },
        { QStringLiteral("description"), QStringLiteral("Éteint le salon") },
        { QStringLiteral("requiresConfirmation"), true },
        { QStringLiteral("items"),
          QJsonArray{ QJsonObject{
              { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
              { QStringLiteral("action"), QStringLiteral("off") } } } },
    };
    const HttpResult created =
        server.createGroup(groupBody, server.adminHeaders(QStringLiteral("grp-risque-create")));
    QCOMPARE(created.status, 201);
    QCOMPARE(created.json.value(QStringLiteral("requiresConfirmation")).toBool(), true);
    const QString groupId = created.json.value(QStringLiteral("groupId")).toString();
    QVERIFY(!groupId.isEmpty());

    const QByteArray runBody =
        jsonBody(QJsonObject{ { QStringLiteral("params"), QJsonObject() } });

    // Sans X-Confirm -> 422, aucune commande.
    const HttpResult refused = server.runGroup(
        groupId, runBody, server.pilotageHeaders(QStringLiteral("grp-risque-run")));
    QCOMPARE(refused.status, 422);
    QCOMPARE(errorCode(refused.json), QStringLiteral("confirmation_required"));
    QCOMPARE(errorMessage(refused.json),
             QStringLiteral("En-tête X-Confirm: true obligatoire pour ce groupe"));
    QCOMPARE(server.module.commandManager()->commandCount(), 0);
    QCOMPARE(fake.applyCommandRequests, 0);

    // Valeurs non valides : seul "true" confirme.
    for (const QByteArray &value : { QByteArrayLiteral("1"), QByteArrayLiteral("false"),
                                     QByteArrayLiteral("yes") }) {
        const HttpResult badConfirm = server.runGroup(
            groupId, runBody,
            server.pilotageHeaders(QString(), QString::fromLatin1(value)));
        QCOMPARE(badConfirm.status, 422);
        QCOMPARE(errorCode(badConfirm.json), QStringLiteral("confirmation_required"));
    }
    QCOMPARE(server.module.commandManager()->commandCount(), 0);

    // Avec X-Confirm: true -> 202, puis done.
    const HttpResult run = server.runGroup(
        groupId, runBody,
        server.pilotageHeaders(QStringLiteral("grp-risque-run"), QStringLiteral("true")));
    QCOMPARE(run.status, 202);
    const QString commandId = run.json.value(QStringLiteral("commandId")).toString();
    QCOMPARE(run.json.value(QStringLiteral("target")).toString(),
             QStringLiteral("group:") + groupId);
    QCOMPARE(run.json.value(QStringLiteral("action")).toString(), QStringLiteral("run"));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    HttpResult command;
    QVERIFY(waitFor([&]() {
        command = server.getCommand(commandId);
        return command.status == 200
            && command.json.value(QStringLiteral("status")).toString()
                == QLatin1String("done");
    }));
    const QJsonArray results = command.json.value(QStringLiteral("results")).toArray();
    QCOMPARE(results.size(), 1);
    QCOMPARE(results.at(0).toObject().value(QStringLiteral("target")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(results.at(0).toObject().value(QStringLiteral("action")).toString(),
             QStringLiteral("off"));
    QCOMPARE(results.at(0).toObject().value(QStringLiteral("status")).toString(),
             QStringLiteral("done"));
    QCOMPARE(fake.applyCommandRequests, 1);

    // Rejeu avec confirmation : même réponse, aucune nouvelle exécution.
    const HttpResult replay = server.runGroup(
        groupId, runBody,
        server.pilotageHeaders(QStringLiteral("grp-risque-run"), QStringLiteral("true")));
    QCOMPARE(replay.status, 202);
    QCOMPARE(replay.raw, run.raw);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);
    QTest::qWait(120);
    QCOMPARE(fake.applyCommandRequests, 1);

    // Rejeu sans confirmation : X-Confirm reste obligatoire.
    const HttpResult replayRefused = server.runGroup(
        groupId, runBody, server.pilotageHeaders(QStringLiteral("grp-risque-run")));
    QCOMPARE(replayRefused.status, 422);
    QCOMPARE(errorCode(replayRefused.json), QStringLiteral("confirmation_required"));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Groupe inconnu -> 404.
    const HttpResult unknown = server.runGroup(
        QStringLiteral("grp_inconnu"), runBody, server.pilotageHeaders());
    QCOMPARE(unknown.status, 404);
    QCOMPARE(errorCode(unknown.json), QStringLiteral("not_found"));
}

QTEST_MAIN(TestApiGroups)
#include "test_api_groups.moc"
