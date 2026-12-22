#include "ApiConfig.h"
#include "ApiModule.h"
#include "CommandManager.h"
#include "HouseAdapter.h"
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
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QtTest/QtTest>

#include <functional>

// ═══════════════════════════════════════════════════════
//  test_api_scenes — T-22 : lancement des scènes.
//  Couvre CM-09 (scène à risque sans X-Confirm), CM-10 (scène normale),
//  RL-12 (action à risque sans X-Confirm) et RL-13 (action à risque avec
//  X-Confirm, une seule exécution).
//  - POST /api/v1/scenes/{sceneId}/run (pilotage, idempotence).
//  - Faux service domotique WebSocket : scènes simulées « Soirée » (low) et
//    « Nuit » (high), run_scenario modifiant l'état des appareils simulés.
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

struct FakeHomeGraph {
    QWebSocketServer server{ QStringLiteral("fake-homegraph-scenes"),
                             QWebSocketServer::NonSecureMode };
    QList<QWebSocket *> sockets;
    QJsonArray rooms;
    QJsonArray devices;
    QJsonArray scenarios;
    QUrl url;
    int runScenarioRequests = 0;
    int applyCommandRequests = 0;
    QString lastScenarioName;
    int runScenarioDelayMs = 80;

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
            QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("salon-prise-01") },
                         { QStringLiteral("name"), QStringLiteral("Prise salon") },
                         { QStringLiteral("type"), QStringLiteral("plug") },
                         { QStringLiteral("room_id"), QStringLiteral("salon") },
                         { QStringLiteral("capabilities"),
                           QJsonArray{ QStringLiteral("on_off") } },
                         { QStringLiteral("state"),
                           QJsonObject{ { QStringLiteral("on"), true } } },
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

    void setState(const QString &deviceId, const QJsonObject &state)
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

    QJsonObject applyScenario(const QString &name)
    {
        if (name.compare(QStringLiteral("Soirée"), Qt::CaseInsensitive) == 0
            || name.compare(QStringLiteral("Soiree"), Qt::CaseInsensitive) == 0) {
            setState(QStringLiteral("salon-lampe-01"),
                     QJsonObject{ { QStringLiteral("on"), true },
                                  { QStringLiteral("level"), 35 } });
            setState(QStringLiteral("salon-lampe-02"),
                     QJsonObject{ { QStringLiteral("on"), true },
                                  { QStringLiteral("level"), 15 } });
            return QJsonObject{ { QStringLiteral("ok"), true },
                                { QStringLiteral("scenario"), name },
                                { QStringLiteral("steps_executed"), 2 },
                                { QStringLiteral("results"), QJsonArray() } };
        }
        if (name.compare(QStringLiteral("Nuit"), Qt::CaseInsensitive) == 0) {
            setState(QStringLiteral("salon-lampe-01"),
                     QJsonObject{ { QStringLiteral("on"), false },
                                  { QStringLiteral("level"), 0 } });
            setState(QStringLiteral("salon-lampe-02"),
                     QJsonObject{ { QStringLiteral("on"), false },
                                  { QStringLiteral("level"), 0 } });
            setState(QStringLiteral("salon-prise-01"),
                     QJsonObject{ { QStringLiteral("on"), false } });
            return QJsonObject{ { QStringLiteral("ok"), true },
                                { QStringLiteral("scenario"), name },
                                { QStringLiteral("steps_executed"), 3 },
                                { QStringLiteral("results"), QJsonArray() } };
        }
        return QJsonObject{ { QStringLiteral("ok"), false },
                            { QStringLiteral("scenario"), name },
                            { QStringLiteral("error"),
                              QStringLiteral("Scenario not found") } };
    }

    void handleRunScenario(QWebSocket *ws, const QJsonObject &params)
    {
        ++runScenarioRequests;
        const QString name = params.value(QStringLiteral("name")).toString().trimmed();
        lastScenarioName = name;
        QTimer::singleShot(runScenarioDelayMs, &server, [this, ws, name]() {
            send(ws, QJsonObject{ { QStringLiteral("ok"), true },
                                  { QStringLiteral("data"), applyScenario(name) } });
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
                                                     scenarios } } } });
                                     } else if (action == QLatin1String("run_scenario")) {
                                         handleRunScenario(ws, params);
                                     } else if (action == QLatin1String("apply_command")) {
                                         ++applyCommandRequests;
                                         send(ws, QJsonObject{
                                             { QStringLiteral("ok"), false },
                                             { QStringLiteral("error"),
                                               QStringLiteral("Non simulé") } });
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

struct SceneServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString lectureToken;
    QString pilotageToken;

    ~SceneServer() { module.stop(); }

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
            QStringLiteral("Platine scènes"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("scene-lecture"));
        const TokenStore::IssueResult pilotage = store->issueToken(
            QStringLiteral("Smartphone scènes"), QStringLiteral("mobile"),
            QStringLiteral("pilotage"), QStringLiteral("scene-pilotage"));
        if (!lecture.ok || !pilotage.ok)
            return false;
        lectureToken = lecture.plainToken;
        pilotageToken = pilotage.plainToken;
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

    bool waitReady()
    {
        return waitFor([this]() {
            HouseAdapter *adapter = module.houseAdapter();
            return adapter && adapter->isConnected() && adapter->hasData();
        });
    }

    HttpResult runScene(const QString &sceneId,
                        const QByteArray &body = QByteArray(),
                        const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"),
                           QStringLiteral("/api/v1/scenes/") + sceneId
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

} // namespace

class TestApiScenes : public QObject
{
    Q_OBJECT

private slots:
    void testCm09SceneRisqueSansConfirmation();
    void testCm10SceneNormale();
    void testRl12RisqueSansConfirmation();
    void testRl13RisqueAvecConfirmation();
};

// CM-09 : scène à risque sans X-Confirm: true -> 422 confirmation_required,
// aucune exécution.
void TestApiScenes::testCm09SceneRisqueSansConfirmation()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    SceneServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const HttpResult refused = server.runScene(
        QStringLiteral("scene-nuit"),
        jsonBody(QJsonObject{ { QStringLiteral("params"), QJsonObject() } }),
        server.pilotageHeaders(QStringLiteral("scene-cle-risque")));
    QCOMPARE(refused.status, 422);
    QCOMPARE(errorCode(refused.json), QStringLiteral("confirmation_required"));
    QCOMPARE(errorMessage(refused.json),
             QStringLiteral("En-tête X-Confirm: true obligatoire pour cette scène"));
    QCOMPARE(server.module.commandManager()->commandCount(), 0);
    QCOMPARE(fake.runScenarioRequests, 0);

    // Valeurs non valides pour X-Confirm : seul "true" confirme.
    for (const QByteArray &value : { QByteArrayLiteral("1"), QByteArrayLiteral("false"),
                                     QByteArrayLiteral("yes") }) {
        const HttpResult badConfirm = server.runScene(
            QStringLiteral("scene-nuit"), QByteArray(),
            server.pilotageHeaders(QString(), QString::fromLatin1(value)));
        QCOMPARE(badConfirm.status, 422);
        QCOMPARE(errorCode(badConfirm.json), QStringLiteral("confirmation_required"));
    }
    QCOMPARE(server.module.commandManager()->commandCount(), 0);
    QCOMPARE(fake.runScenarioRequests, 0);

    // Aucun état d'appareil modifié.
    QTest::qWait(120);
    const HttpResult lamp = server.getDevice(QStringLiteral("salon-lampe-01"));
    QCOMPARE(lamp.status, 200);
    QCOMPARE(lamp.json.value(QStringLiteral("state"))
                 .toObject()
                 .value(QStringLiteral("on"))
                 .toBool(),
             true);
    QCOMPARE(lamp.json.value(QStringLiteral("state"))
                 .toObject()
                 .value(QStringLiteral("level"))
                 .toInt(),
             10);
}

// CM-10 : scène normale -> 202 pending target scene:<id> action run, puis
// commande done et état des appareils simulés modifié.
void TestApiScenes::testCm10SceneNormale()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    SceneServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());
    server.module.houseAdapter()->setPollIntervalMs(40);

    const QByteArray body =
        jsonBody(QJsonObject{ { QStringLiteral("params"), QJsonObject() } });
    const QString key = QStringLiteral("scene-cle-0001");
    const HttpResult first = server.runScene(
        QStringLiteral("scene-soiree"), body, server.pilotageHeaders(key));
    QCOMPARE(first.status, 202);
    const QString commandId =
        first.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(commandId.startsWith(QStringLiteral("cmd_")));
    QCOMPARE(first.json.value(QStringLiteral("status")).toString(),
             QStringLiteral("pending"));
    QCOMPARE(first.json.value(QStringLiteral("target")).toString(),
             QStringLiteral("scene:scene-soiree"));
    QCOMPARE(first.json.value(QStringLiteral("action")).toString(),
             QStringLiteral("run"));
    QVERIFY(isIsoDate(first.json.value(QStringLiteral("createdAt")).toString()));
    QVERIFY(!first.json.contains(QStringLiteral("result")));

    // Rejeu idempotent : même réponse exacte, aucune seconde exécution.
    const HttpResult replay = server.runScene(
        QStringLiteral("scene-soiree"), body, server.pilotageHeaders(key));
    QCOMPARE(replay.status, 202);
    QCOMPARE(replay.raw, first.raw);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // La commande passe à done après l'exécution de run_scenario.
    QJsonObject command;
    QVERIFY(waitFor([&server, &commandId, &command]() {
        const HttpResult result = server.getCommand(commandId);
        if (result.status == 200
            && result.json.value(QStringLiteral("status")).toString()
                == QLatin1String("done")) {
            command = result.json;
            return true;
        }
        return false;
    }));
    QVERIFY(isIsoDate(command.value(QStringLiteral("startedAt")).toString()));
    QVERIFY(isIsoDate(command.value(QStringLiteral("finishedAt")).toString()));
    QCOMPARE(command.value(QStringLiteral("target")).toString(),
             QStringLiteral("scene:scene-soiree"));
    QCOMPARE(command.value(QStringLiteral("action")).toString(), QStringLiteral("run"));
    QCOMPARE(command.value(QStringLiteral("result"))
                 .toObject()
                 .value(QStringLiteral("scenario"))
                 .toString(),
             QStringLiteral("Soirée"));
    QCOMPARE(fake.runScenarioRequests, 1);
    QCOMPARE(fake.lastScenarioName, QStringLiteral("Soirée"));

    // L'état des appareils simulés est modifié et relu par HouseAdapter.
    QVERIFY(waitFor([&server]() {
        const HttpResult device = server.getDevice(QStringLiteral("salon-lampe-01"));
        return device.status == 200
            && device.json.value(QStringLiteral("state"))
                   .toObject()
                   .value(QStringLiteral("level"))
                   .toInt()
               == 35
            && device.json.value(QStringLiteral("state"))
                   .toObject()
                   .value(QStringLiteral("on"))
                   .toBool();
    }));
    QVERIFY(waitFor([&server]() {
        const HttpResult device = server.getDevice(QStringLiteral("salon-lampe-02"));
        return device.status == 200
            && device.json.value(QStringLiteral("state"))
                   .toObject()
                   .value(QStringLiteral("on"))
                   .toBool();
    }));
    QTest::qWait(150);
    QCOMPARE(fake.runScenarioRequests, 1);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Scène inconnue : 404 not_found.
    const HttpResult unknown = server.runScene(
        QStringLiteral("scene-inconnue"), body, server.pilotageHeaders());
    QCOMPARE(unknown.status, 404);
    QCOMPARE(errorCode(unknown.json), QStringLiteral("not_found"));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);
}

// RL-12 : action à risque high avec pilotage sans X-Confirm: true ->
// 422 confirmation_required, aucune exécution. Le rôle lecture est aussi
// refusé.
void TestApiScenes::testRl12RisqueSansConfirmation()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    SceneServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const HttpResult refused = server.runScene(
        QStringLiteral("scene-nuit"), QByteArray(), server.pilotageHeaders());
    QCOMPARE(refused.status, 422);
    QCOMPARE(errorCode(refused.json), QStringLiteral("confirmation_required"));
    QCOMPARE(errorMessage(refused.json),
             QStringLiteral("En-tête X-Confirm: true obligatoire pour cette scène"));
    QCOMPARE(server.module.commandManager()->commandCount(), 0);
    QCOMPARE(fake.runScenarioRequests, 0);

    const HttpResult lecture = server.runScene(
        QStringLiteral("scene-nuit"), QByteArray(),
        server.lectureHeaders());
    QCOMPARE(lecture.status, 403);
    QCOMPARE(errorCode(lecture.json), QStringLiteral("forbidden"));
    QCOMPARE(server.module.commandManager()->commandCount(), 0);
    QCOMPARE(fake.runScenarioRequests, 0);
}

// RL-13 : action à risque avec X-Confirm: true -> 202, commande exécutée
// une seule fois. Un rejeu sans en-tête reste refusé.
void TestApiScenes::testRl13RisqueAvecConfirmation()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    SceneServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());
    server.module.houseAdapter()->setPollIntervalMs(40);

    const QByteArray body =
        jsonBody(QJsonObject{ { QStringLiteral("params"), QJsonObject() } });
    const QString key = QStringLiteral("scene-cle-risque-ok");
    const HttpResult accepted = server.runScene(
        QStringLiteral("scene-nuit"), body,
        server.pilotageHeaders(key, QStringLiteral("true")));
    QCOMPARE(accepted.status, 202);
    const QString commandId =
        accepted.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(commandId.startsWith(QStringLiteral("cmd_")));
    QCOMPARE(accepted.json.value(QStringLiteral("status")).toString(),
             QStringLiteral("pending"));
    QCOMPARE(accepted.json.value(QStringLiteral("target")).toString(),
             QStringLiteral("scene:scene-nuit"));
    QCOMPARE(accepted.json.value(QStringLiteral("action")).toString(),
             QStringLiteral("run"));

    QJsonObject command;
    QVERIFY(waitFor([&server, &commandId, &command]() {
        const HttpResult result = server.getCommand(commandId);
        if (result.status == 200
            && result.json.value(QStringLiteral("status")).toString()
                == QLatin1String("done")) {
            command = result.json;
            return true;
        }
        return false;
    }));
    QCOMPARE(command.value(QStringLiteral("status")).toString(), QStringLiteral("done"));
    QCOMPARE(command.value(QStringLiteral("result"))
                 .toObject()
                 .value(QStringLiteral("scenario"))
                 .toString(),
             QStringLiteral("Nuit"));
    QCOMPARE(fake.runScenarioRequests, 1);

    // L'appareil simulé est éteint par la scène Nuit.
    QVERIFY(waitFor([&server]() {
        const HttpResult device = server.getDevice(QStringLiteral("salon-lampe-01"));
        return device.status == 200
            && !device.json.value(QStringLiteral("state"))
                    .toObject()
                    .value(QStringLiteral("on"))
                    .toBool()
            && device.json.value(QStringLiteral("state"))
                   .toObject()
                   .value(QStringLiteral("level"))
                   .toInt()
               == 0;
    }));

    // Rejeu avec la même clé et X-Confirm: true : même réponse, exécution unique.
    const HttpResult replay = server.runScene(
        QStringLiteral("scene-nuit"), body,
        server.pilotageHeaders(key, QStringLiteral("true")));
    QCOMPARE(replay.status, 202);
    QCOMPARE(replay.raw, accepted.raw);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Rejeu de la clé sans X-Confirm: true : refus de confirmation prioritaire.
    const HttpResult replayWithoutConfirm = server.runScene(
        QStringLiteral("scene-nuit"), body, server.pilotageHeaders(key));
    QCOMPARE(replayWithoutConfirm.status, 422);
    QCOMPARE(errorCode(replayWithoutConfirm.json),
             QStringLiteral("confirmation_required"));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    QTest::qWait(150);
    QCOMPARE(fake.runScenarioRequests, 1);
}

QTEST_MAIN(TestApiScenes)
#include "test_api_scenes.moc"
