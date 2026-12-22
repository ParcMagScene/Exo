#include "ApiConfig.h"
#include "ApiModule.h"
#include "CommandController.h"
#include "CommandManager.h"
#include "HouseAdapter.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "TokenStore.h"

#include <QAbstractSocket>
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

#include <functional>

// ═══════════════════════════════════════════════════════
//  test_api_commands — T-20 : gestionnaire de commandes.
//  Couvre CM-01 à CM-08 et WS-03.
//  - Envoi via l'action apply_command du service domotique existant
//    (faux serveur WebSocket avec appareils simulés, appareil lent à 8 s
//    et appareil hors ligne).
//  - Cycle pending -> running -> done / timeout, événements
//    command.updated sur command:<id> routés vers commands.
//  - Contrôles : capacité (RL-11), valeurs, hors ligne, occupé, inconnu.
//  - Lots parallel/sequential avec results par élément et statut partial.
//  - WS-03 : un changement d'état simulé produit state.changed routé vers
//    house, avec le bon sujet et un seq croissant.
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

bool isIsoDate(const QString &text)
{
    return QDateTime::fromString(text, Qt::ISODate).isValid();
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
        QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("entree-capteur-01") },
                     { QStringLiteral("name"), QStringLiteral("Capteur entrée") },
                     { QStringLiteral("type"), QStringLiteral("sensor") },
                     { QStringLiteral("room_id"), QStringLiteral("entree") },
                     { QStringLiteral("capabilities"), QJsonArray{ QStringLiteral("read") } },
                     { QStringLiteral("state"), QJsonObject() },
                     { QStringLiteral("online"), false },
                     { QStringLiteral("last_seen"), 1766304000.0 } },
    };
}

// Faux service HomeGraph : plusieurs connexions simultanées (HouseAdapter
// pour la lecture et CommandManager pour apply_command).
struct FakeHomeGraph {
    QWebSocketServer server{ QStringLiteral("fake-homegraph"),
                             QWebSocketServer::NonSecureMode };
    QList<QWebSocket *> sockets;
    QJsonArray devices = initialDevices();
    QUrl url;
    int normalDelayMs = 200;
    int slowDelayMs = 60000;
    QString slowDeviceId = QStringLiteral("salon-volet-01");
    int applyCommandRequests = 0;
    bool holdApply = false;
    QList<std::function<void()>> heldReplies;

    void releaseHeld()
    {
        const QList<std::function<void()>> pending = heldReplies;
        heldReplies.clear();
        for (const auto &reply : pending)
            reply();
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
        } else if (action == QLatin1String("setPosition")) {
            state->insert(QStringLiteral("position"),
                          params.value(QStringLiteral("position")).toInt());
        } else if (action == QLatin1String("setColor")) {
            state->insert(QStringLiteral("color"),
                          params.value(QStringLiteral("color")).toString());
        } else if (action == QLatin1String("setVolume")) {
            state->insert(QStringLiteral("volume"),
                          params.value(QStringLiteral("volume")).toInt());
        } else if (action == QLatin1String("setTemperature")) {
            state->insert(QStringLiteral("temperature"),
                          params.value(QStringLiteral("temperature")).toDouble());
        } else if (action == QLatin1String("setMode")) {
            state->insert(QStringLiteral("mode"),
                          params.value(QStringLiteral("mode")).toString());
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
        auto complete = [this, ws, index, action, actionParams]() {
            if (index >= devices.size())
                return;
            QJsonObject device = devices.at(index).toObject();
            QJsonObject state = device.value(QStringLiteral("state")).toObject();
            applyCommandToState(action, actionParams, &state);
            device.insert(QStringLiteral("state"), state);
            devices.replace(index, device);
            send(ws, QJsonObject{ { QStringLiteral("ok"), true },
                                  { QStringLiteral("state"), state } });
        };
        if (holdApply) {
            holdApply = false;
            heldReplies.append(complete);
            return;
        }
        QTimer::singleShot(delay, &server, complete);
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
                             const QJsonDocument document =
                                 QJsonDocument::fromJson(text.toUtf8());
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
                                 socket.sendTextMessage(QString::fromUtf8(
                                     QJsonDocument(pong).toJson(QJsonDocument::Compact)));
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

    void sendHello(const QJsonArray &topics)
    {
        QJsonObject message;
        message.insert(QStringLiteral("type"), QStringLiteral("hello"));
        message.insert(QStringLiteral("topics"), topics);
        socket.sendTextMessage(
            QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact)));
    }

    QJsonObject snapshot() const
    {
        for (const QJsonObject &message : messages) {
            if (message.value(QStringLiteral("type")).toString()
                == QLatin1String("snapshot")) {
                return message;
            }
        }
        return QJsonObject();
    }

    bool waitSnapshot(int timeoutMs = 3000)
    {
        return waitFor([this]() { return !snapshot().isEmpty(); }, timeoutMs);
    }

    QList<QJsonObject> commandEvents(const QString &commandId) const
    {
        QList<QJsonObject> result;
        for (const QJsonObject &message : messages) {
            if (message.value(QStringLiteral("type")).toString()
                    != QLatin1String("command.updated")) {
                continue;
            }
            if (message.value(QStringLiteral("data"))
                    .toObject()
                    .value(QStringLiteral("commandId"))
                    .toString()
                == commandId) {
                result.append(message);
            }
        }
        return result;
    }

    bool hasCommandStatus(const QString &commandId, const QString &status) const
    {
        for (const QJsonObject &event : commandEvents(commandId)) {
            if (event.value(QStringLiteral("data"))
                    .toObject()
                    .value(QStringLiteral("status"))
                    .toString()
                == status) {
                return true;
            }
        }
        return false;
    }

    QJsonObject commandStatusEvent(const QString &commandId, const QString &status) const
    {
        for (const QJsonObject &event : commandEvents(commandId)) {
            if (event.value(QStringLiteral("data"))
                    .toObject()
                    .value(QStringLiteral("status"))
                    .toString()
                == status) {
                return event;
            }
        }
        return QJsonObject();
    }
};

struct CommandServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString configPath;
    QString lectureToken;
    QString pilotageToken;

    ~CommandServer() { module.stop(); }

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
            QStringLiteral("Platine commandes"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("cmd-lecture"));
        const TokenStore::IssueResult pilotage = store->issueToken(
            QStringLiteral("Smartphone commandes"), QStringLiteral("mobile"),
            QStringLiteral("pilotage"), QStringLiteral("cmd-pilotage"));
        if (!lecture.ok || !pilotage.ok)
            return false;
        lectureToken = lecture.plainToken;
        pilotageToken = pilotage.plainToken;
        return true;
    }

    Headers lectureHeaders() const { return bearerHeaders(lectureToken); }
    Headers pilotageHeaders() const { return bearerHeaders(pilotageToken); }

    QString issueTicket()
    {
        const HttpResult result = httpRequest(port, QByteArrayLiteral("POST"),
                                              QStringLiteral("/api/v1/ws-tickets"),
                                              QByteArray(), lectureHeaders());
        if (result.status != 201)
            return QString();
        return result.json.value(QStringLiteral("ticket")).toString();
    }

    bool waitReady()
    {
        return waitFor([this]() {
            HouseAdapter *adapter = module.houseAdapter();
            return adapter && adapter->isConnected() && adapter->hasData();
        });
    }

    HttpResult getDevice(const QString &deviceId) const
    {
        return httpRequest(port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/devices/") + deviceId, QByteArray(),
                           lectureHeaders());
    }

    HttpResult getCommand(const QString &commandId) const
    {
        return httpRequest(port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/commands/") + commandId, QByteArray(),
                           pilotageHeaders());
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

} // namespace

class TestApiCommands : public QObject
{
    Q_OBJECT

private slots:
    void testCm01Cm02EtWs03CommandeSetLevel();
    void testCm03HorsLigneCm07InconnuEtRl11();
    void testCm04Timeout();
    void testCm05AppareilOccupe();
    void testCm06Validation();
    void testCm08LotPartiel();
};

// CM-01 : setLevel 40 -> 202 pending, événements command.updated, done et
// état réel à 40. CM-02 : l'état ne montre pas 40 avant l'événement done.
// WS-03 : le changement simulé produit state.changed routé vers house, avec
// le bon sujet et un seq croissant.
void TestApiCommands::testCm01Cm02EtWs03CommandeSetLevel()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    CommandServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());
    server.module.houseAdapter()->setPollIntervalMs(40);

    const QString ticket = server.issueTicket();
    QVERIFY(!ticket.isEmpty());
    WsClient client;
    client.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
    QVERIFY(client.waitConnected());
    client.sendHello(QJsonArray{ QStringLiteral("house"), QStringLiteral("status"),
                                 QStringLiteral("commands") });
    QVERIFY(client.waitSnapshot());
    const qint64 snapshotSeq =
        client.snapshot().value(QStringLiteral("seq")).toVariant().toLongLong();

    const HttpResult before =
        server.getDevice(QStringLiteral("salon-lampe-01"));
    QCOMPARE(before.status, 200);
    QCOMPARE(before.json.value(QStringLiteral("state"))
                 .toObject()
                 .value(QStringLiteral("level"))
                 .toInt(),
             10);

    // CM-01 : commande setLevel 40. La réponse de l'appareil est retenue
    // jusqu'à la vérification CM-02, pour ne dépendre d'aucun délai.
    fake.holdApply = true;
    const HttpResult post = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands"),
        jsonBody(commandBody(QStringLiteral("salon-lampe-01"), QStringLiteral("setLevel"),
                             QJsonObject{ { QStringLiteral("level"), 40 } }, 1000)),
        server.pilotageHeaders());
    QCOMPARE(post.status, 202);
    const QString commandId = post.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(commandId.startsWith(QStringLiteral("cmd_")));
    QCOMPARE(post.json.value(QStringLiteral("status")).toString(),
             QStringLiteral("pending"));
    QCOMPARE(post.json.value(QStringLiteral("target")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(post.json.value(QStringLiteral("action")).toString(),
             QStringLiteral("setLevel"));
    QCOMPARE(post.json.value(QStringLiteral("params"))
                 .toObject()
                 .value(QStringLiteral("level"))
                 .toInt(),
             40);
    QVERIFY(isIsoDate(post.json.value(QStringLiteral("createdAt")).toString()));
    QVERIFY(!post.json.contains(QStringLiteral("startedAt")));

    // CM-02 : avant la confirmation, la lecture de l'appareil ne montre pas 40.
    const HttpResult during = server.getDevice(QStringLiteral("salon-lampe-01"));
    QCOMPARE(during.status, 200);
    QCOMPARE(during.json.value(QStringLiteral("state"))
                 .toObject()
                 .value(QStringLiteral("level"))
                 .toInt(),
             10);
    QVERIFY(waitFor([&fake]() { return !fake.heldReplies.isEmpty(); }));
    fake.releaseHeld();

    // Cycle pending -> running -> done par command.updated.
    QVERIFY(waitFor([&client, &commandId]() {
        return client.hasCommandStatus(commandId, QStringLiteral("done"));
    }));
    const QList<QJsonObject> events = client.commandEvents(commandId);
    bool sawPending = false;
    bool sawRunning = false;
    bool sawDone = false;
    qint64 previousSeq = 0;
    qint64 doneSeq = 0;
    for (const QJsonObject &event : events) {
        QCOMPARE(event.value(QStringLiteral("topic")).toString(),
                 QStringLiteral("command:") + commandId);
        const QJsonObject data = event.value(QStringLiteral("data")).toObject();
        const QString status = data.value(QStringLiteral("status")).toString();
        if (status == QLatin1String("pending"))
            sawPending = true;
        else if (status == QLatin1String("running"))
            sawRunning = true;
        else if (status == QLatin1String("done")) {
            sawDone = true;
            doneSeq = event.value(QStringLiteral("seq")).toVariant().toLongLong();
        }
        const qint64 seq = event.value(QStringLiteral("seq")).toVariant().toLongLong();
        QVERIFY(seq > previousSeq);
        previousSeq = seq;
    }
    QVERIFY(sawPending);
    QVERIFY(sawRunning);
    QVERIFY(sawDone);

    // CM-01-DONE : la commande lue confirme le niveau 40.
    const HttpResult command = server.getCommand(commandId);
    QCOMPARE(command.status, 200);
    QCOMPARE(command.json.value(QStringLiteral("status")).toString(),
             QStringLiteral("done"));
    QCOMPARE(command.json.value(QStringLiteral("result"))
                 .toObject()
                 .value(QStringLiteral("level"))
                 .toInt(),
             40);
    QVERIFY(isIsoDate(command.json.value(QStringLiteral("startedAt")).toString()));
    QVERIFY(isIsoDate(command.json.value(QStringLiteral("finishedAt")).toString()));

    // État réel de l'appareil mis à jour après confirmation.
    QVERIFY(waitFor([&server]() {
        const HttpResult device = server.getDevice(QStringLiteral("salon-lampe-01"));
        return device.status == 200
            && device.json.value(QStringLiteral("state"))
                   .toObject()
                   .value(QStringLiteral("level"))
                   .toInt()
               == 40;
    }));

    // WS-03 : state.changed reçu sur house, bon sujet, seq croissant, et
    // seulement après l'événement done (CM-02).
    QVERIFY(waitFor([&client]() {
        for (const QJsonObject &message : client.messages) {
            if (message.value(QStringLiteral("type")).toString()
                    == QLatin1String("state.changed")
                && message.value(QStringLiteral("topic")).toString()
                    == QLatin1String("device:salon-lampe-01")
                && message.value(QStringLiteral("data"))
                           .toObject()
                           .value(QStringLiteral("level"))
                           .toInt()
                    == 40) {
                return true;
            }
        }
        return false;
    }));
    QJsonObject stateEvent;
    for (const QJsonObject &message : client.messages) {
        if (message.value(QStringLiteral("type")).toString()
                == QLatin1String("state.changed")
            && message.value(QStringLiteral("topic")).toString()
                == QLatin1String("device:salon-lampe-01")) {
            stateEvent = message;
            break;
        }
    }
    QVERIFY(!stateEvent.isEmpty());
    const qint64 stateSeq = stateEvent.value(QStringLiteral("seq")).toVariant().toLongLong();
    QVERIFY(stateSeq > snapshotSeq);
    QVERIFY(stateSeq > doneSeq);
    QCOMPARE(stateEvent.value(QStringLiteral("topic")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(stateEvent.value(QStringLiteral("data"))
                 .toObject()
                 .value(QStringLiteral("level"))
                 .toInt(),
             40);
}

// CM-03 : appareil hors ligne -> 503 device_offline, aucune commande créée.
// CM-07 : appareil inconnu -> 404 not_found.
// RL-11 : action absente des capacités -> 422 capability_not_supported.
void TestApiCommands::testCm03HorsLigneCm07InconnuEtRl11()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    CommandServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const int initialCount = server.module.commandManager()->commandCount();

    const HttpResult offline = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands"),
        jsonBody(commandBody(QStringLiteral("entree-capteur-01"), QStringLiteral("read"))),
        server.pilotageHeaders());
    QCOMPARE(offline.status, 503);
    QCOMPARE(errorCode(offline.json), QStringLiteral("device_offline"));
    QCOMPARE(errorMessage(offline.json), QStringLiteral("Appareil hors ligne"));
    QCOMPARE(server.module.commandManager()->commandCount(), initialCount);

    const HttpResult unknown = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands"),
        jsonBody(commandBody(QStringLiteral("appareil-inconnu"), QStringLiteral("on"))),
        server.pilotageHeaders());
    QCOMPARE(unknown.status, 404);
    QCOMPARE(errorCode(unknown.json), QStringLiteral("not_found"));
    QCOMPARE(errorMessage(unknown.json), QStringLiteral("Appareil inconnu"));
    QCOMPARE(server.module.commandManager()->commandCount(), initialCount);

    const HttpResult unsupported = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands"),
        jsonBody(commandBody(QStringLiteral("salon-lampe-01"), QStringLiteral("unlock"))),
        server.pilotageHeaders());
    QCOMPARE(unsupported.status, 422);
    QCOMPARE(errorCode(unsupported.json), QStringLiteral("capability_not_supported"));
    QCOMPARE(errorMessage(unsupported.json),
             QStringLiteral("Action non supportée par cet appareil"));
    QCOMPARE(server.module.commandManager()->commandCount(), initialCount);

    // RL-02 : le rôle lecture ne peut pas envoyer de commande.
    const HttpResult forbidden = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands"),
        jsonBody(commandBody(QStringLiteral("salon-lampe-01"), QStringLiteral("on"))),
        server.lectureHeaders());
    QCOMPARE(forbidden.status, 403);
    QCOMPARE(errorCode(forbidden.json), QStringLiteral("forbidden"));
    QCOMPARE(server.module.commandManager()->commandCount(), initialCount);
}

// CM-04 : appareil lent (8 s) avec timeoutMs 5000 -> statut timeout et
// erreur command_timeout, aucune fausse confirmation.
void TestApiCommands::testCm04Timeout()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    CommandServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());
    server.module.houseAdapter()->setPollIntervalMs(40);

    const HttpResult post = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands"),
        jsonBody(commandBody(QStringLiteral("salon-volet-01"),
                             QStringLiteral("setPosition"),
                             QJsonObject{ { QStringLiteral("position"), 30 } }, 5000)),
        server.pilotageHeaders());
    QCOMPARE(post.status, 202);
    QCOMPARE(post.json.value(QStringLiteral("status")).toString(),
             QStringLiteral("pending"));
    const QString commandId = post.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(!commandId.isEmpty());

    HttpResult command;
    QVERIFY(waitFor([&server, &commandId, &command]() {
        command = server.getCommand(commandId);
        return command.status == 200
            && command.json.value(QStringLiteral("status")).toString()
                == QLatin1String("timeout");
    }, 8000));
    QCOMPARE(command.json.value(QStringLiteral("error"))
                 .toObject()
                 .value(QStringLiteral("code"))
                 .toString(),
             QStringLiteral("command_timeout"));
    QCOMPARE(command.json.value(QStringLiteral("error"))
                 .toObject()
                 .value(QStringLiteral("message"))
                 .toString(),
             QStringLiteral("L'appareil n'a pas répondu dans le délai"));
    QVERIFY(!command.json.contains(QStringLiteral("result")));
    QVERIFY(isIsoDate(command.json.value(QStringLiteral("finishedAt")).toString()));

    // Aucune fausse confirmation : l'appareil n'a pas changé d'état.
    const HttpResult device = server.getDevice(QStringLiteral("salon-volet-01"));
    QCOMPARE(device.status, 200);
    QCOMPARE(device.json.value(QStringLiteral("state"))
                 .toObject()
                 .value(QStringLiteral("position"))
                 .toInt(),
             60);
    QVERIFY(!server.module.commandManager()->isDeviceBusy(
        QStringLiteral("salon-volet-01")));
}

// CM-05 : deuxième commande sur le même appareil pendant running ->
// 409 device_busy. Après le délai dépassé, l'appareil est de nouveau libre.
void TestApiCommands::testCm05AppareilOccupe()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    CommandServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const HttpResult first = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands"),
        jsonBody(commandBody(QStringLiteral("salon-volet-01"),
                             QStringLiteral("setPosition"),
                             QJsonObject{ { QStringLiteral("position"), 30 } }, 2000)),
        server.pilotageHeaders());
    QCOMPARE(first.status, 202);
    const QString firstId = first.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(!firstId.isEmpty());

    const HttpResult second = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands"),
        jsonBody(commandBody(QStringLiteral("salon-volet-01"),
                             QStringLiteral("setPosition"),
                             QJsonObject{ { QStringLiteral("position"), 20 } }, 2000)),
        server.pilotageHeaders());
    QCOMPARE(second.status, 409);
    QCOMPARE(errorCode(second.json), QStringLiteral("device_busy"));
    QCOMPARE(errorMessage(second.json),
             QStringLiteral("Appareil occupé par une commande en cours"));
    QCOMPARE(server.module.commandManager()->commandCount(), 1);

    QVERIFY(waitFor([&server, &firstId]() {
        const HttpResult command = server.getCommand(firstId);
        return command.status == 200
            && command.json.value(QStringLiteral("status")).toString()
                == QLatin1String("timeout");
    }, 4000));
    QVERIFY(!server.module.commandManager()->isDeviceBusy(
        QStringLiteral("salon-volet-01")));
}

// CM-06 : valeur hors plage -> 422 validation_failed avec détail par champ.
void TestApiCommands::testCm06Validation()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    CommandServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const HttpResult outOfRange = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands"),
        jsonBody(commandBody(QStringLiteral("salon-lampe-01"), QStringLiteral("setLevel"),
                             QJsonObject{ { QStringLiteral("level"), 150 } })),
        server.pilotageHeaders());
    QCOMPARE(outOfRange.status, 422);
    QCOMPARE(errorCode(outOfRange.json), QStringLiteral("validation_failed"));
    QCOMPARE(errorMessage(outOfRange.json), QStringLiteral("Requête invalide"));
    QCOMPARE(outOfRange.json.value(QStringLiteral("error"))
                 .toObject()
                 .value(QStringLiteral("details"))
                 .toObject()
                 .value(QStringLiteral("level"))
                 .toString(),
             QStringLiteral("Valeur hors plage 0-100"));
    QCOMPARE(server.module.commandManager()->commandCount(), 0);

    const HttpResult badTimeout = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands"),
        jsonBody(commandBody(QStringLiteral("salon-lampe-01"), QStringLiteral("on"),
                             QJsonObject(), 10)),
        server.pilotageHeaders());
    QCOMPARE(badTimeout.status, 422);
    QCOMPARE(errorCode(badTimeout.json), QStringLiteral("validation_failed"));
    QVERIFY(badTimeout.json.value(QStringLiteral("error"))
                .toObject()
                .value(QStringLiteral("details"))
                .toObject()
                .contains(QStringLiteral("timeoutMs")));

    const HttpResult missingDevice = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands"),
        jsonBody(QJsonObject{ { QStringLiteral("action"), QStringLiteral("on") } }),
        server.pilotageHeaders());
    QCOMPARE(missingDevice.status, 422);
    QCOMPARE(errorCode(missingDevice.json), QStringLiteral("validation_failed"));
    QVERIFY(missingDevice.json.value(QStringLiteral("error"))
                .toObject()
                .value(QStringLiteral("details"))
                .toObject()
                .contains(QStringLiteral("deviceId")));
    QCOMPARE(server.module.commandManager()->commandCount(), 0);
}

// CM-08 : lot de 3 commandes, une échoue -> partial avec results par
// élément ; l'échec est visible. L'événement command.updated est livré sur
// commands.
void TestApiCommands::testCm08LotPartiel()
{
    FakeHomeGraph fake;
    QVERIFY(fake.start());
    CommandServer server;
    QVERIFY(server.start(fake.url));
    QVERIFY(server.waitReady());

    const QString ticket = server.issueTicket();
    QVERIFY(!ticket.isEmpty());
    WsClient client;
    client.open(server.port, QStringLiteral("/api/v1/ws"), ticket);
    QVERIFY(client.waitConnected());
    client.sendHello(QJsonArray{ QStringLiteral("commands") });
    QVERIFY(client.waitSnapshot());

    QJsonObject body;
    body.insert(QStringLiteral("items"), QJsonArray{
        QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                     { QStringLiteral("action"), QStringLiteral("on") } },
        QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-02") },
                     { QStringLiteral("action"), QStringLiteral("on") } },
        QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("entree-capteur-01") },
                     { QStringLiteral("action"), QStringLiteral("read") } } });
    body.insert(QStringLiteral("mode"), QStringLiteral("parallel"));

    const HttpResult post = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands/batch"),
        jsonBody(body), server.pilotageHeaders());
    QCOMPARE(post.status, 202);
    QCOMPARE(post.json.value(QStringLiteral("status")).toString(),
             QStringLiteral("pending"));
    QCOMPARE(post.json.value(QStringLiteral("target")).toString(),
             QStringLiteral("batch"));
    QCOMPARE(post.json.value(QStringLiteral("action")).toString(),
             QStringLiteral("batch"));
    const QString commandId = post.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(commandId.startsWith(QStringLiteral("cmd_")));

    QVERIFY(waitFor([&client, &commandId]() {
        return client.hasCommandStatus(commandId, QStringLiteral("partial"));
    }, 5000));

    const QJsonObject partialEvent =
        client.commandStatusEvent(commandId, QStringLiteral("partial"));
    QVERIFY(!partialEvent.isEmpty());
    QCOMPARE(partialEvent.value(QStringLiteral("topic")).toString(),
             QStringLiteral("command:") + commandId);
    const QJsonObject eventData = partialEvent.value(QStringLiteral("data")).toObject();
    QCOMPARE(eventData.value(QStringLiteral("status")).toString(),
             QStringLiteral("partial"));

    const HttpResult command = server.getCommand(commandId);
    QCOMPARE(command.status, 200);
    QCOMPARE(command.json.value(QStringLiteral("status")).toString(),
             QStringLiteral("partial"));
    QVERIFY(isIsoDate(command.json.value(QStringLiteral("startedAt")).toString()));
    QVERIFY(isIsoDate(command.json.value(QStringLiteral("finishedAt")).toString()));
    const QJsonArray results = command.json.value(QStringLiteral("results")).toArray();
    QCOMPARE(results.size(), 3);

    const QJsonObject first = results.at(0).toObject();
    QCOMPARE(first.value(QStringLiteral("target")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(first.value(QStringLiteral("action")).toString(), QStringLiteral("on"));
    QCOMPARE(first.value(QStringLiteral("status")).toString(), QStringLiteral("done"));

    const QJsonObject second = results.at(1).toObject();
    QCOMPARE(second.value(QStringLiteral("target")).toString(),
             QStringLiteral("device:salon-lampe-02"));
    QCOMPARE(second.value(QStringLiteral("action")).toString(), QStringLiteral("on"));
    QCOMPARE(second.value(QStringLiteral("status")).toString(), QStringLiteral("done"));

    const QJsonObject third = results.at(2).toObject();
    QCOMPARE(third.value(QStringLiteral("target")).toString(),
             QStringLiteral("device:entree-capteur-01"));
    QCOMPARE(third.value(QStringLiteral("action")).toString(), QStringLiteral("read"));
    QCOMPARE(third.value(QStringLiteral("status")).toString(), QStringLiteral("failed"));
    QCOMPARE(third.value(QStringLiteral("error"))
                 .toObject()
                 .value(QStringLiteral("code"))
                 .toString(),
             QStringLiteral("device_offline"));
    QCOMPARE(third.value(QStringLiteral("error"))
                 .toObject()
                 .value(QStringLiteral("message"))
                 .toString(),
             QStringLiteral("Appareil hors ligne"));

    // Le même résultat est présent dans l'événement command.updated.
    QCOMPARE(eventData.value(QStringLiteral("results")).toArray().size(), 3);
    QVERIFY(!server.module.commandManager()->isDeviceBusy(
        QStringLiteral("salon-lampe-01")));
    QVERIFY(!server.module.commandManager()->isDeviceBusy(
        QStringLiteral("salon-lampe-02")));

    // Lot séquentiel de deux commandes valides : ordre des résultats et
    // statut done.
    QJsonObject sequentialBody;
    sequentialBody.insert(QStringLiteral("items"), QJsonArray{
        QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                     { QStringLiteral("action"), QStringLiteral("off") } },
        QJsonObject{ { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-02") },
                     { QStringLiteral("action"), QStringLiteral("on") } } });
    sequentialBody.insert(QStringLiteral("mode"), QStringLiteral("sequential"));
    const HttpResult sequentialPost = httpRequest(
        server.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/commands/batch"),
        jsonBody(sequentialBody), server.pilotageHeaders());
    QCOMPARE(sequentialPost.status, 202);
    const QString sequentialId =
        sequentialPost.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(!sequentialId.isEmpty());

    QJsonObject sequentialDone;
    QVERIFY(waitFor([&server, &sequentialId, &sequentialDone]() {
        const HttpResult command = server.getCommand(sequentialId);
        if (command.status == 200
            && command.json.value(QStringLiteral("status")).toString()
                == QLatin1String("done")) {
            sequentialDone = command.json;
            return true;
        }
        return false;
    }, 5000));
    const QJsonArray sequentialResults =
        sequentialDone.value(QStringLiteral("results")).toArray();
    QCOMPARE(sequentialResults.size(), 2);
    QCOMPARE(sequentialResults.at(0).toObject().value(QStringLiteral("target")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(sequentialResults.at(0).toObject().value(QStringLiteral("status")).toString(),
             QStringLiteral("done"));
    QCOMPARE(sequentialResults.at(1).toObject().value(QStringLiteral("target")).toString(),
             QStringLiteral("device:salon-lampe-02"));
    QCOMPARE(sequentialResults.at(1).toObject().value(QStringLiteral("status")).toString(),
             QStringLiteral("done"));
}

QTEST_MAIN(TestApiCommands)
#include "test_api_commands.moc"
