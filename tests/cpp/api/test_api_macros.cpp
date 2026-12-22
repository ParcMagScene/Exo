#include "ApiConfig.h"
#include "ApiModule.h"
#include "CommandManager.h"
#include "EventBus.h"
#include "HouseAdapter.h"
#include "JsonFileStore.h"
#include "MacroStore.h"
#include "ServiceRegistry.h"
#include "TokenStore.h"

#include <QAbstractSocket>
#include <QDateTime>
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
//  test_api_macros — T-24 : macros.
//  Couvre CM-12 (deux étapes, attente de 2 s, ordre respecté), CM-13
//  (échec à l'étape 1 avec stopOnError: true -> arrêt visible dans
//  results) et la continuation avec stopOnError: false.
//  - CRUD /api/v1/macros, rôles lecture/pilotage/administration,
//    validation, persistance config/api/macros.json, idempotence,
//    événement macros.updated.
//  - POST /api/v1/macros/{macroId}/run : X-Confirm si la macro est à
//    risque, résultat par étape.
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

int macroEventCount(ApiModule &module, const QString &macroId = QString())
{
    int count = 0;
    for (const EventBus::Event &event : module.eventBus()->bufferedEvents()) {
        if (event.topic != QLatin1String("macros")
            || event.type != QLatin1String("macros.updated")) {
            continue;
        }
        if (macroId.isEmpty()
            || event.data.value(QStringLiteral("macroId")).toString() == macroId) {
            ++count;
        }
    }
    return count;
}

struct CommandEntry {
    QString deviceId;
    QString action;
    qint64 timeMs = 0;
};

struct FakeHomeGraph {
    QWebSocketServer server{ QStringLiteral("fake-homegraph-macros"),
                             QWebSocketServer::NonSecureMode };
    QList<QWebSocket *> sockets;
    QJsonArray rooms;
    QJsonArray devices;
    QUrl url;
    int applyCommandRequests = 0;
    int applyCommandDelayMs = 60;
    QList<CommandEntry> commandLog;

    FakeHomeGraph()
    {
        rooms = QJsonArray{
            QJsonObject{ { QStringLiteral("id"), QStringLiteral("salon") },
                         { QStringLiteral("name"), QStringLiteral("Salon") },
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
                           QJsonObject{ { QStringLiteral("on"), true },
                                        { QStringLiteral("level"), 40 } } },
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
            QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("entree-serrure-01") },
                         { QStringLiteral("name"), QStringLiteral("Serrure entrée") },
                         { QStringLiteral("type"), QStringLiteral("lock") },
                         { QStringLiteral("room_id"), QStringLiteral("entree") },
                         { QStringLiteral("capabilities"),
                           QJsonArray{ QStringLiteral("lock"),
                                       QStringLiteral("unlock") } },
                         { QStringLiteral("state"),
                           QJsonObject{ { QStringLiteral("locked"), false } } },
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
        } else if (action == QLatin1String("lock")) {
            state->insert(QStringLiteral("locked"), true);
        } else if (action == QLatin1String("unlock")) {
            state->insert(QStringLiteral("locked"), false);
        }
    }

    void handleApplyCommand(QWebSocket *ws, const QJsonObject &params)
    {
        ++applyCommandRequests;
        const QString deviceId = params.value(QStringLiteral("id_exo")).toString();
        const QString action = params.value(QStringLiteral("command")).toString();
        const QJsonObject actionParams = params.value(QStringLiteral("params")).toObject();
        commandLog.append(CommandEntry{ deviceId, action,
                                        QDateTime::currentMSecsSinceEpoch() });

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

struct MacroServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString lectureToken;
    QString pilotageToken;
    QString adminToken;

    ~MacroServer() { module.stop(); }

    QString macrosFile() const
    {
        return temp.filePath(QStringLiteral("macros.json"));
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
        storage.insert(QStringLiteral("groupsFile"), temp.filePath(QStringLiteral("groups.json")));
        storage.insert(QStringLiteral("macrosFile"), macrosFile());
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
            QStringLiteral("Platine macros"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("macros-lecture"));
        const TokenStore::IssueResult pilotage = store->issueToken(
            QStringLiteral("Smartphone macros"), QStringLiteral("mobile"),
            QStringLiteral("pilotage"), QStringLiteral("macros-pilotage"));
        const TokenStore::IssueResult admin = store->issueToken(
            QStringLiteral("Poste macros"), QStringLiteral("desktop"),
            QStringLiteral("administration"), QStringLiteral("macros-admin"));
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

    HttpResult createMacro(const QJsonObject &body,
                           const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/macros"),
                           jsonBody(body), headers);
    }

    HttpResult getMacro(const QString &macroId) const
    {
        return httpRequest(port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/macros/") + macroId,
                           QByteArray(), lectureHeaders());
    }

    HttpResult listMacros() const
    {
        return httpRequest(port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/macros"),
                           QByteArray(), lectureHeaders());
    }

    HttpResult updateMacro(const QString &macroId,
                           const QJsonObject &body,
                           const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("PATCH"),
                           QStringLiteral("/api/v1/macros/") + macroId,
                           jsonBody(body), headers);
    }

    HttpResult deleteMacro(const QString &macroId, const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("DELETE"),
                           QStringLiteral("/api/v1/macros/") + macroId,
                           QByteArray(), headers);
    }

    HttpResult runMacro(const QString &macroId,
                        const QByteArray &body = QByteArray(),
                        const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"),
                           QStringLiteral("/api/v1/macros/") + macroId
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

QJsonObject cm12MacroBody()
{
    return QJsonObject{
        { QStringLiteral("name"), QStringLiteral("Nuit") },
        { QStringLiteral("description"),
          QStringLiteral("Éteint le salon et verrouille l'entrée") },
        { QStringLiteral("icon"), QStringLiteral("moon") },
        { QStringLiteral("steps"),
          QJsonArray{
              QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                           { QStringLiteral("action"), QStringLiteral("off") },
                           { QStringLiteral("delayMs"), 0 },
                           { QStringLiteral("waitForCompletion"), true } },
              QJsonObject{ { QStringLiteral("deviceId"),
                             QStringLiteral("entree-serrure-01") },
                           { QStringLiteral("action"), QStringLiteral("lock") },
                           { QStringLiteral("delayMs"), 2000 },
                           { QStringLiteral("waitForCompletion"), true } },
          } },
        { QStringLiteral("requiresConfirmation"), true },
        { QStringLiteral("stopOnError"), true },
    };
}

} // namespace

class TestApiMacros : public QObject
{
    Q_OBJECT

private slots:
    void testCm12MacroAvecDelai();
    void testCm13ArretSurErreur();
    void testCrudRolesValidationEtPersistance();
};

// CM-12 : créer une macro de deux étapes séparées par 2 s, puis l'exécuter.
// L'ordre et le délai sont respectés ; l'événement macros.updated est publié.
void TestApiMacros::testCm12MacroAvecDelai()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    MacroServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());
    server.module.houseAdapter()->setPollIntervalMs(40);

    // CM-12 : création avec Idempotency-Key.
    const HttpResult created = server.createMacro(
        cm12MacroBody(), server.adminHeaders(QStringLiteral("mac-cle-0001")));
    QCOMPARE(created.status, 201);
    const QString macroId = created.json.value(QStringLiteral("macroId")).toString();
    QCOMPARE(macroId, QStringLiteral("mac_nuit"));
    QCOMPARE(created.json.value(QStringLiteral("name")).toString(),
             QStringLiteral("Nuit"));
    QCOMPARE(created.json.value(QStringLiteral("description")).toString(),
             QStringLiteral("Éteint le salon et verrouille l'entrée"));
    QCOMPARE(created.json.value(QStringLiteral("icon")).toString(),
             QStringLiteral("moon"));
    QCOMPARE(created.json.value(QStringLiteral("requiresConfirmation")).toBool(), true);
    QCOMPARE(created.json.value(QStringLiteral("stopOnError")).toBool(), true);
    QCOMPARE(created.json.value(QStringLiteral("steps")).toArray().size(), 2);
    QCOMPARE(created.json.value(QStringLiteral("steps")).toArray().at(0).toObject()
                 .value(QStringLiteral("delayMs")).toInt(), 0);
    QCOMPARE(created.json.value(QStringLiteral("steps")).toArray().at(1).toObject()
                 .value(QStringLiteral("delayMs")).toInt(), 2000);
    QCOMPARE(created.json.value(QStringLiteral("steps")).toArray().at(1).toObject()
                 .value(QStringLiteral("waitForCompletion")).toBool(), true);
    QVERIFY(isIsoDate(created.json.value(QStringLiteral("createdAt")).toString()));
    QVERIFY(isIsoDate(created.json.value(QStringLiteral("updatedAt")).toString()));
    QVERIFY(macroEventCount(server.module, macroId) >= 1);

    // Rejeu de la création : même réponse brute, aucun doublon.
    const HttpResult createReplay = server.createMacro(
        cm12MacroBody(), server.adminHeaders(QStringLiteral("mac-cle-0001")));
    QCOMPARE(createReplay.status, 201);
    QCOMPARE(createReplay.raw, created.raw);
    QCOMPARE(server.listMacros().json.value(QStringLiteral("items")).toArray().size(), 1);
    // Même clé avec un autre corps -> 409 idempotency_conflict.
    QJsonObject otherBody = cm12MacroBody();
    otherBody.insert(QStringLiteral("name"), QStringLiteral("Autre macro"));
    const HttpResult createConflict = server.createMacro(
        otherBody, server.adminHeaders(QStringLiteral("mac-cle-0001")));
    QCOMPARE(createConflict.status, 409);
    QCOMPARE(errorCode(createConflict.json), QStringLiteral("idempotency_conflict"));

    // Sans X-Confirm -> 422, aucune commande.
    const HttpResult refused = server.runMacro(
        macroId, QByteArray(), server.pilotageHeaders(QStringLiteral("mac-run-0001")));
    QCOMPARE(refused.status, 422);
    QCOMPARE(errorCode(refused.json), QStringLiteral("confirmation_required"));
    QCOMPARE(errorMessage(refused.json),
             QStringLiteral("En-tête X-Confirm: true obligatoire pour cette macro"));
    QCOMPARE(server.module.commandManager()->commandCount(), 0);
    QCOMPARE(fake.applyCommandRequests, 0);

    // CM-13 / CM-12 : exécution avec X-Confirm: true.
    const HttpResult run = server.runMacro(
        macroId, QByteArray(),
        server.pilotageHeaders(QStringLiteral("mac-run-0001"), QStringLiteral("true")));
    QCOMPARE(run.status, 202);
    const QString commandId = run.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(commandId.startsWith(QStringLiteral("cmd_")));
    QCOMPARE(run.json.value(QStringLiteral("status")).toString(), QStringLiteral("pending"));
    QCOMPARE(run.json.value(QStringLiteral("target")).toString(),
             QStringLiteral("macro:") + macroId);
    QCOMPARE(run.json.value(QStringLiteral("action")).toString(), QStringLiteral("run"));
    QVERIFY(isIsoDate(run.json.value(QStringLiteral("createdAt")).toString()));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Rejeu de l'exécution : même réponse, une seule commande.
    const HttpResult runReplay = server.runMacro(
        macroId, QByteArray(),
        server.pilotageHeaders(QStringLiteral("mac-run-0001"), QStringLiteral("true")));
    QCOMPARE(runReplay.status, 202);
    QCOMPARE(runReplay.raw, run.raw);
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    // Attente du résultat global done (étape 2 après 2 s).
    HttpResult command;
    QVERIFY(waitFor([&]() {
        command = server.getCommand(commandId);
        return command.status == 200
            && command.json.value(QStringLiteral("status")).toString()
                == QLatin1String("done");
    }, 8000));
    QCOMPARE(command.json.value(QStringLiteral("target")).toString(),
             QStringLiteral("macro:") + macroId);
    QCOMPARE(command.json.value(QStringLiteral("action")).toString(), QStringLiteral("run"));
    QVERIFY(isIsoDate(command.json.value(QStringLiteral("startedAt")).toString()));
    QVERIFY(isIsoDate(command.json.value(QStringLiteral("finishedAt")).toString()));

    const QJsonArray results = command.json.value(QStringLiteral("results")).toArray();
    QCOMPARE(results.size(), 2);
    QCOMPARE(results.at(0).toObject().value(QStringLiteral("target")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(results.at(0).toObject().value(QStringLiteral("action")).toString(),
             QStringLiteral("off"));
    QCOMPARE(results.at(0).toObject().value(QStringLiteral("status")).toString(),
             QStringLiteral("done"));
    QCOMPARE(results.at(1).toObject().value(QStringLiteral("target")).toString(),
             QStringLiteral("device:entree-serrure-01"));
    QCOMPARE(results.at(1).toObject().value(QStringLiteral("action")).toString(),
             QStringLiteral("lock"));
    QCOMPARE(results.at(1).toObject().value(QStringLiteral("status")).toString(),
             QStringLiteral("done"));

    // Ordre respecté : étape 1 puis étape 2, avec environ 2 s d'écart.
    QCOMPARE(fake.commandLog.size(), 2);
    QCOMPARE(fake.commandLog.at(0).deviceId, QStringLiteral("salon-lampe-01"));
    QCOMPARE(fake.commandLog.at(0).action, QStringLiteral("off"));
    QCOMPARE(fake.commandLog.at(1).deviceId, QStringLiteral("entree-serrure-01"));
    QCOMPARE(fake.commandLog.at(1).action, QStringLiteral("lock"));
    const qint64 gapMs = fake.commandLog.at(1).timeMs - fake.commandLog.at(0).timeMs;
    QVERIFY2(gapMs >= 1800, qPrintable(QStringLiteral("Écart trop court : %1 ms").arg(gapMs)));

    // Les états des appareils simulés sont modifiés.
    QVERIFY(waitFor([&]() {
        const HttpResult lamp = server.getDevice(QStringLiteral("salon-lampe-01"));
        const HttpResult lock = server.getDevice(QStringLiteral("entree-serrure-01"));
        return lamp.status == 200 && lock.status == 200
            && !lamp.json.value(QStringLiteral("state")).toObject()
                    .value(QStringLiteral("on")).toBool(true)
            && lock.json.value(QStringLiteral("state")).toObject()
                   .value(QStringLiteral("locked")).toBool();
    }));

    // Rejeu sans confirmation : X-Confirm reste obligatoire, aucune exécution.
    const HttpResult replayRefused = server.runMacro(
        macroId, QByteArray(), server.pilotageHeaders(QStringLiteral("mac-run-0001")));
    QCOMPARE(replayRefused.status, 422);
    QCOMPARE(errorCode(replayRefused.json), QStringLiteral("confirmation_required"));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);
    QCOMPARE(fake.applyCommandRequests, 2);
}

// CM-13 : échec à l'étape 1 avec stopOnError: true -> arrêt après l'étape 1,
// visible dans results. Avec stopOnError: false, l'étape 2 s'exécute et le
// statut global est partial.
void TestApiMacros::testCm13ArretSurErreur()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    MacroServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());
    server.module.houseAdapter()->setPollIntervalMs(40);

    const QJsonArray steps{
        QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("entree-capteur-01") },
                     { QStringLiteral("action"), QStringLiteral("read") },
                     { QStringLiteral("delayMs"), 0 },
                     { QStringLiteral("waitForCompletion"), true } },
        QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                     { QStringLiteral("action"), QStringLiteral("on") },
                     { QStringLiteral("delayMs"), 0 },
                     { QStringLiteral("waitForCompletion"), true } },
    };

    // Macro qui s'arrête au premier échec.
    const QJsonObject stopBody{
        { QStringLiteral("name"), QStringLiteral("Échec") },
        { QStringLiteral("steps"), steps },
        { QStringLiteral("stopOnError"), true },
    };
    const HttpResult createdStop =
        server.createMacro(stopBody, server.adminHeaders(QStringLiteral("mac-err-create")));
    QCOMPARE(createdStop.status, 201);
    const QString stopId = createdStop.json.value(QStringLiteral("macroId")).toString();
    QVERIFY(!stopId.isEmpty());

    const HttpResult stopRun = server.runMacro(
        stopId, QByteArray(), server.pilotageHeaders(QStringLiteral("mac-err-run")));
    QCOMPARE(stopRun.status, 202);
    const QString stopCommandId = stopRun.json.value(QStringLiteral("commandId")).toString();
    QCOMPARE(stopRun.json.value(QStringLiteral("target")).toString(),
             QStringLiteral("macro:") + stopId);

    HttpResult stopCommand;
    QVERIFY(waitFor([&]() {
        stopCommand = server.getCommand(stopCommandId);
        return stopCommand.status == 200
            && stopCommand.json.value(QStringLiteral("status")).toString()
                == QLatin1String("failed");
    }));
    const QJsonArray stopResults =
        stopCommand.json.value(QStringLiteral("results")).toArray();
    QCOMPARE(stopResults.size(), 1);
    const QJsonObject failedStep = stopResults.at(0).toObject();
    QCOMPARE(failedStep.value(QStringLiteral("target")).toString(),
             QStringLiteral("device:entree-capteur-01"));
    QCOMPARE(failedStep.value(QStringLiteral("action")).toString(), QStringLiteral("read"));
    QCOMPARE(failedStep.value(QStringLiteral("status")).toString(), QStringLiteral("failed"));
    const QJsonObject failedError = failedStep.value(QStringLiteral("error")).toObject();
    QCOMPARE(failedError.value(QStringLiteral("code")).toString(),
             QStringLiteral("device_offline"));
    QCOMPARE(failedError.value(QStringLiteral("message")).toString(),
             QStringLiteral("Appareil hors ligne"));
    // L'étape 2 n'a pas été envoyée.
    QCOMPARE(fake.applyCommandRequests, 0);
    QTest::qWait(120);
    QCOMPARE(fake.applyCommandRequests, 0);

    // Macro qui continue malgré l'échec.
    const QJsonObject continueBody{
        { QStringLiteral("name"), QStringLiteral("Continuer") },
        { QStringLiteral("steps"), steps },
        { QStringLiteral("stopOnError"), false },
    };
    const HttpResult createdContinue = server.createMacro(
        continueBody, server.adminHeaders(QStringLiteral("mac-cont-create")));
    QCOMPARE(createdContinue.status, 201);
    QCOMPARE(createdContinue.json.value(QStringLiteral("stopOnError")).toBool(), false);
    const QString continueId =
        createdContinue.json.value(QStringLiteral("macroId")).toString();

    const HttpResult continueRun = server.runMacro(
        continueId, QByteArray(), server.pilotageHeaders(QStringLiteral("mac-cont-run")));
    QCOMPARE(continueRun.status, 202);
    const QString continueCommandId =
        continueRun.json.value(QStringLiteral("commandId")).toString();

    HttpResult continueCommand;
    QVERIFY(waitFor([&]() {
        continueCommand = server.getCommand(continueCommandId);
        return continueCommand.status == 200
            && continueCommand.json.value(QStringLiteral("status")).toString()
                == QLatin1String("partial");
    }));
    const QJsonArray continueResults =
        continueCommand.json.value(QStringLiteral("results")).toArray();
    QCOMPARE(continueResults.size(), 2);
    QCOMPARE(continueResults.at(0).toObject().value(QStringLiteral("status")).toString(),
             QStringLiteral("failed"));
    QCOMPARE(continueResults.at(0).toObject().value(QStringLiteral("target")).toString(),
             QStringLiteral("device:entree-capteur-01"));
    QCOMPARE(continueResults.at(1).toObject().value(QStringLiteral("target")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(continueResults.at(1).toObject().value(QStringLiteral("action")).toString(),
             QStringLiteral("on"));
    QCOMPARE(continueResults.at(1).toObject().value(QStringLiteral("status")).toString(),
             QStringLiteral("done"));
    QCOMPARE(fake.applyCommandRequests, 1);
    QCOMPARE(fake.commandLog.at(0).deviceId, QStringLiteral("salon-lampe-01"));
    QCOMPARE(fake.commandLog.at(0).action, QStringLiteral("on"));

    QVERIFY(waitFor([&]() {
        const HttpResult lamp = server.getDevice(QStringLiteral("salon-lampe-01"));
        return lamp.status == 200
            && lamp.json.value(QStringLiteral("state")).toObject()
                   .value(QStringLiteral("on")).toBool();
    }));
}

// CRUD, rôles, validation, valeurs par défaut, horodatage et persistance.
void TestApiMacros::testCrudRolesValidationEtPersistance()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    MacroServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    QDateTime current =
        QDateTime::fromString(QStringLiteral("2026-12-21T08:25:00Z"), Qt::ISODate);
    server.module.macroStore()->setClock([&current]() { return current; });

    const QJsonObject validBody{
        { QStringLiteral("name"), QStringLiteral("Nuit") },
        { QStringLiteral("description"), QStringLiteral("Éteint le salon") },
        { QStringLiteral("steps"),
          QJsonArray{ QJsonObject{
              { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
              { QStringLiteral("action"), QStringLiteral("off") } } } },
    };

    // Rôles : lecture et pilotage ne créent pas de macro.
    const HttpResult lectureCreate =
        server.createMacro(validBody, server.lectureHeaders());
    QCOMPARE(lectureCreate.status, 403);
    QCOMPARE(errorCode(lectureCreate.json), QStringLiteral("forbidden"));
    const HttpResult pilotageCreate =
        server.createMacro(validBody, server.pilotageHeaders());
    QCOMPARE(pilotageCreate.status, 403);
    QCOMPARE(errorCode(pilotageCreate.json), QStringLiteral("forbidden"));
    QCOMPARE(server.module.macroStore()->macros().size(), 0);

    // Validation : champs manquants.
    const HttpResult emptyCreate =
        server.createMacro(QJsonObject(), server.adminHeaders());
    QCOMPARE(emptyCreate.status, 422);
    QCOMPARE(errorCode(emptyCreate.json), QStringLiteral("validation_failed"));
    const QJsonObject emptyDetails = errorDetails(emptyCreate.json);
    QVERIFY(emptyDetails.contains(QStringLiteral("name")));
    QVERIFY(emptyDetails.contains(QStringLiteral("steps")));

    // Validation : étape sans action.
    QJsonObject badStepBody = validBody;
    badStepBody.insert(QStringLiteral("steps"),
                       QJsonArray{ QJsonObject{
                           { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                           { QStringLiteral("action"), QString() } } });
    const HttpResult badStep = server.createMacro(badStepBody, server.adminHeaders());
    QCOMPARE(badStep.status, 422);
    QCOMPARE(errorCode(badStep.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(badStep.json).contains(QStringLiteral("steps[0].action")));

    // Validation : délai hors plage, booléen invalide, cible absente.
    QJsonObject badDelayBody = validBody;
    badDelayBody.insert(QStringLiteral("steps"),
                        QJsonArray{ QJsonObject{
                            { QStringLiteral("deviceId"),
                              QStringLiteral("salon-lampe-01") },
                            { QStringLiteral("action"), QStringLiteral("off") },
                            { QStringLiteral("delayMs"), -1 } } });
    const HttpResult badDelay = server.createMacro(badDelayBody, server.adminHeaders());
    QCOMPARE(badDelay.status, 422);
    QVERIFY(errorDetails(badDelay.json).contains(QStringLiteral("steps[0].delayMs")));

    QJsonObject badWaitBody = validBody;
    badWaitBody.insert(QStringLiteral("steps"),
                       QJsonArray{ QJsonObject{
                           { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                           { QStringLiteral("action"), QStringLiteral("off") },
                           { QStringLiteral("waitForCompletion"), QStringLiteral("oui") } } });
    const HttpResult badWait = server.createMacro(badWaitBody, server.adminHeaders());
    QCOMPARE(badWait.status, 422);
    QVERIFY(errorDetails(badWait.json).contains(QStringLiteral("steps[0].waitForCompletion")));

    QJsonObject badTargetBody = validBody;
    badTargetBody.insert(QStringLiteral("steps"),
                         QJsonArray{ QJsonObject{
                             { QStringLiteral("action"), QStringLiteral("off") } } });
    const HttpResult badTarget = server.createMacro(badTargetBody, server.adminHeaders());
    QCOMPARE(badTarget.status, 422);
    QVERIFY(errorDetails(badTarget.json).contains(QStringLiteral("steps[0].deviceId")));

    QJsonObject badStopBody = validBody;
    badStopBody.insert(QStringLiteral("stopOnError"), QStringLiteral("vrai"));
    const HttpResult badStop = server.createMacro(badStopBody, server.adminHeaders());
    QCOMPARE(badStop.status, 422);
    QVERIFY(errorDetails(badStop.json).contains(QStringLiteral("stopOnError")));

    // Création administration : valeurs par défaut normalisées.
    const HttpResult created = server.createMacro(
        validBody, server.adminHeaders(QStringLiteral("mac-crud-create")));
    QCOMPARE(created.status, 201);
    const QString macroId = created.json.value(QStringLiteral("macroId")).toString();
    QCOMPARE(macroId, QStringLiteral("mac_nuit"));
    QCOMPARE(created.json.value(QStringLiteral("createdAt")).toString(),
             QStringLiteral("2026-12-21T08:25:00Z"));
    QCOMPARE(created.json.value(QStringLiteral("updatedAt")).toString(),
             QStringLiteral("2026-12-21T08:25:00Z"));
    QCOMPARE(created.json.value(QStringLiteral("requiresConfirmation")).toBool(), false);
    QCOMPARE(created.json.value(QStringLiteral("stopOnError")).toBool(), true);
    const QJsonObject firstStep =
        created.json.value(QStringLiteral("steps")).toArray().at(0).toObject();
    QCOMPARE(firstStep.value(QStringLiteral("delayMs")).toInt(), 0);
    QCOMPARE(firstStep.value(QStringLiteral("waitForCompletion")).toBool(), true);

    const HttpResult list = server.listMacros();
    QCOMPARE(list.status, 200);
    QCOMPARE(list.json.value(QStringLiteral("items")).toArray().size(), 1);

    const HttpResult got = server.getMacro(macroId);
    QCOMPARE(got.status, 200);
    QCOMPARE(got.json, created.json);

    const HttpResult unknown = server.getMacro(QStringLiteral("mac_inconnu"));
    QCOMPARE(unknown.status, 404);
    QCOMPARE(errorCode(unknown.json), QStringLiteral("not_found"));

    // Modification : updatedAt change, createdAt reste.
    current = QDateTime::fromString(QStringLiteral("2026-12-21T08:26:00Z"), Qt::ISODate);
    const QJsonObject patchBody{
        { QStringLiteral("name"), QStringLiteral("Nuit") },
        { QStringLiteral("description"), QStringLiteral("Éteint le salon et le garage") },
        { QStringLiteral("icon"), QStringLiteral("moon") },
        { QStringLiteral("requiresConfirmation"), true },
        { QStringLiteral("stopOnError"), true },
        { QStringLiteral("steps"),
          QJsonArray{
              QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                           { QStringLiteral("action"), QStringLiteral("off") },
                           { QStringLiteral("delayMs"), 0 },
                           { QStringLiteral("waitForCompletion"), true } },
              QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-02") },
                           { QStringLiteral("action"), QStringLiteral("off") },
                           { QStringLiteral("delayMs"), 500 },
                           { QStringLiteral("waitForCompletion"), true } },
          } },
    };
    const HttpResult forbiddenPatch =
        server.updateMacro(macroId, patchBody, server.pilotageHeaders());
    QCOMPARE(forbiddenPatch.status, 403);

    const HttpResult updated = server.updateMacro(
        macroId, patchBody, server.adminHeaders(QStringLiteral("mac-crud-patch")));
    QCOMPARE(updated.status, 200);
    QCOMPARE(updated.json.value(QStringLiteral("macroId")).toString(), macroId);
    QCOMPARE(updated.json.value(QStringLiteral("description")).toString(),
             QStringLiteral("Éteint le salon et le garage"));
    QCOMPARE(updated.json.value(QStringLiteral("requiresConfirmation")).toBool(), true);
    QCOMPARE(updated.json.value(QStringLiteral("steps")).toArray().size(), 2);
    QCOMPARE(updated.json.value(QStringLiteral("createdAt")).toString(),
             QStringLiteral("2026-12-21T08:25:00Z"));
    QCOMPARE(updated.json.value(QStringLiteral("updatedAt")).toString(),
             QStringLiteral("2026-12-21T08:26:00Z"));

    const HttpResult gotUpdated = server.getMacro(macroId);
    QCOMPARE(gotUpdated.status, 200);
    QCOMPARE(gotUpdated.json.value(QStringLiteral("description")).toString(),
             QStringLiteral("Éteint le salon et le garage"));
    QCOMPARE(gotUpdated.json.value(QStringLiteral("steps")).toArray().size(), 2);

    // Suppression : rôle, 204, puis 404.
    const HttpResult forbiddenDelete =
        server.deleteMacro(macroId, server.pilotageHeaders());
    QCOMPARE(forbiddenDelete.status, 403);
    const HttpResult deleted =
        server.deleteMacro(macroId, server.adminHeaders(QStringLiteral("mac-crud-delete")));
    QCOMPARE(deleted.status, 204);
    QVERIFY(deleted.raw.isEmpty());
    const HttpResult gone = server.getMacro(macroId);
    QCOMPARE(gone.status, 404);
    const HttpResult goneDelete = server.deleteMacro(macroId, server.adminHeaders());
    QCOMPARE(goneDelete.status, 404);
    QVERIFY(macroEventCount(server.module, macroId) >= 3);

    // Exécution d'une macro inconnue -> 404.
    const HttpResult unknownRun = server.runMacro(
        QStringLiteral("mac_inconnu"), QByteArray(), server.pilotageHeaders());
    QCOMPARE(unknownRun.status, 404);
    QCOMPARE(errorCode(unknownRun.json), QStringLiteral("not_found"));

    // Persistance : le fichier macros.json existe et se recharge.
    current = QDateTime::fromString(QStringLiteral("2026-12-21T08:27:00Z"), Qt::ISODate);
    const HttpResult persisted = server.createMacro(
        QJsonObject{ { QStringLiteral("name"), QStringLiteral("Persistance") },
                     { QStringLiteral("steps"),
                       QJsonArray{ QJsonObject{
                           { QStringLiteral("deviceId"),
                             QStringLiteral("salon-lampe-01") },
                           { QStringLiteral("action"), QStringLiteral("on") } } } } },
        server.adminHeaders());
    QCOMPARE(persisted.status, 201);
    QVERIFY(QFileInfo::exists(server.macrosFile()));

    MacroStore reloaded(server.macrosFile());
    QString loadError;
    QVERIFY2(reloaded.load(&loadError), qPrintable(loadError));
    QCOMPARE(reloaded.macros().size(), 1);
    const QJsonObject reloadedMacro = reloaded.macro(QStringLiteral("mac_persistance"));
    QCOMPARE(reloadedMacro.value(QStringLiteral("name")).toString(),
             QStringLiteral("Persistance"));
    QCOMPARE(reloadedMacro.value(QStringLiteral("steps")).toArray().size(), 1);
    QCOMPARE(reloadedMacro.value(QStringLiteral("stopOnError")).toBool(), true);
    QCOMPARE(reloadedMacro.value(QStringLiteral("createdAt")).toString(),
             QStringLiteral("2026-12-21T08:27:00Z"));
}

QTEST_MAIN(TestApiMacros)
#include "test_api_macros.moc"
