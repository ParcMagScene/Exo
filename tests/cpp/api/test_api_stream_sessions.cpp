#include "ApiConfig.h"
#include "ApiModule.h"
#include "AuditLog.h"
#include "CameraAdapter.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "StreamSessionManager.h"
#include "TokenStore.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QtTest/QtTest>

#include <functional>

// ═══════════════════════════════════════════════════════
//  test_api_stream_sessions — T-29 : sessions de flux vidéo.
//  Couvre VD-01 à VD-03, VD-05 à VD-10, VD-12, VD-13,
//  RL-07 et RL-08. Aucune URL source ni identifiant durable
//  de caméra ne sort de l'API.
// ═══════════════════════════════════════════════════════

namespace {

struct HttpResult {
    int status = 0;
    QByteArray raw;
    QJsonObject json;
    QByteArray retryAfter;
    QByteArray contentType;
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
        result.retryAfter = reply->rawHeader("Retry-After");
        result.contentType = reply->rawHeader("Content-Type");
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

QJsonObject findCamera(const QJsonArray &items, const QString &cameraId)
{
    for (const QJsonValue &value : items) {
        const QJsonObject camera = value.toObject();
        if (camera.value(QStringLiteral("cameraId")).toString() == cameraId)
            return camera;
    }
    return QJsonObject();
}

bool isIsoDate(const QString &text)
{
    return QDateTime::fromString(text, Qt::ISODate).isValid();
}

bool containsSessionId(const QString &text)
{
    static const QRegularExpression pattern(
        QStringLiteral("stream_[A-Za-z0-9_-]{20,}"));
    return pattern.match(text).hasMatch();
}

QStringList g_logMessages;
QtMessageHandler g_previousHandler = nullptr;

void captureMessage(QtMsgType type,
                    const QMessageLogContext &context,
                    const QString &message)
{
    g_logMessages.append(message);
    if (g_previousHandler)
        g_previousHandler(type, context, message);
}

struct LogCaptureGuard {
    LogCaptureGuard()
    {
        g_logMessages.clear();
        g_previousHandler = qInstallMessageHandler(captureMessage);
    }
    ~LogCaptureGuard()
    {
        qInstallMessageHandler(g_previousHandler);
        g_previousHandler = nullptr;
    }
};

// Fausse passerelle go2rtc locale (API HTTP seulement).
class FakeGateway : public QObject
{
public:
    struct Request {
        QByteArray method;
        QString path;
        QString src;
        QString name;
    };

    explicit FakeGateway(QObject *parent = nullptr)
        : QObject(parent)
    {
        connect(&m_server, &QTcpServer::newConnection, this,
                [this]() { onNewConnection(); });
    }

    ~FakeGateway() override { m_server.close(); }

    bool start() { return m_server.listen(QHostAddress::LocalHost, 0); }
    quint16 port() const { return m_server.serverPort(); }

    QList<Request> requests;
    int putStatus = 200;
    int deleteStatus = 200;
    QByteArray putBody;

    int countMethod(const QByteArray &method) const
    {
        int count = 0;
        for (const Request &request : requests) {
            if (request.method == method)
                ++count;
        }
        return count;
    }

    QString lastStreamName(const QByteArray &method) const
    {
        for (int index = requests.size() - 1; index >= 0; --index) {
            if (requests.at(index).method == method)
                return requests.at(index).name.isEmpty()
                    ? requests.at(index).src
                    : requests.at(index).name;
        }
        return QString();
    }

private:
    QTcpServer m_server;
    QHash<QTcpSocket *, QByteArray> m_buffers;

    void onNewConnection()
    {
        while (QTcpSocket *socket = m_server.nextPendingConnection()) {
            m_buffers.insert(socket, QByteArray());
            connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
                if (!m_buffers.contains(socket))
                    return;
                QByteArray &buffer = m_buffers[socket];
                buffer.append(socket->readAll());
                const int headerEnd = buffer.indexOf("\r\n\r\n");
                if (headerEnd < 0)
                    return;
                const QByteArray head = buffer.left(headerEnd);
                m_buffers.remove(socket);
                handleRequest(socket, head);
            });
            connect(socket, &QTcpSocket::disconnected, this, [this, socket]() {
                m_buffers.remove(socket);
                socket->deleteLater();
            });
        }
    }

    void handleRequest(QTcpSocket *socket, const QByteArray &head)
    {
        const QList<QByteArray> parts =
            head.split('\n').value(0).trimmed().split(' ');
        const QByteArray method = parts.value(0);
        const QUrl targetUrl(QString::fromLatin1(parts.value(1)));
        const QUrlQuery query(targetUrl);

        Request record;
        record.method = method;
        record.path = targetUrl.path();
        record.src = query.queryItemValue(QStringLiteral("src"), QUrl::FullyDecoded);
        record.name = query.queryItemValue(QStringLiteral("name"), QUrl::FullyDecoded);
        requests.append(record);

        int status = 404;
        if (record.path == QLatin1String("/api"))
            status = 200;
        else if (record.path == QLatin1String("/api/streams")
                 && method == QByteArrayLiteral("PUT"))
            status = putStatus;
        else if (record.path == QLatin1String("/api/streams")
                 && method == QByteArrayLiteral("DELETE"))
            status = deleteStatus;

        QByteArray body;
        if (record.path == QLatin1String("/api"))
            body = QByteArrayLiteral("{\"version\":\"1.9.13\"}");
        else if (record.path == QLatin1String("/api/streams")
                 && method == QByteArrayLiteral("PUT"))
            body = putBody;
        QByteArray response =
            "HTTP/1.1 " + QByteArray::number(status) + " OK\r\n";
        response += "Content-Type: application/json\r\n";
        response += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        response += "Connection: close\r\n\r\n";
        response += body;
        socket->write(response);
        socket->flush();
        socket->disconnectFromHost();
    }
};

// Faux service caméra WebSocket : list_cameras et get_stream_url.
struct FakeCameraService {
    QWebSocketServer server{ QStringLiteral("fake-camera"),
                             QWebSocketServer::NonSecureMode };
    QList<QWebSocket *> sockets;
    QJsonArray devices;
    QHash<QString, QString> sourceUrls;
    QUrl url;
    int listRequests = 0;
    int streamUrlRequests = 0;

    ~FakeCameraService() { server.close(); }

    bool start()
    {
        if (!server.listen(QHostAddress::LocalHost, 0))
            return false;
        url = QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(server.serverPort()));
        QObject::connect(&server, &QWebSocketServer::newConnection, &server,
                         [this]() {
            while (server.hasPendingConnections()) {
                QWebSocket *ws = server.nextPendingConnection();
                ws->setParent(&server);
                sockets.append(ws);
                send(ws, QJsonObject{ { QStringLiteral("type"), QStringLiteral("ready") },
                                      { QStringLiteral("service"), QStringLiteral("camera") },
                                      { QStringLiteral("version"), QStringLiteral("v3") } });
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
                        send(ws, QJsonObject{ { QStringLiteral("type"), QStringLiteral("pong") },
                                              { QStringLiteral("ok"), true } });
                        return;
                    }
                    QJsonObject response;
                    if (action == QLatin1String("list_cameras")) {
                        ++listRequests;
                        QJsonObject data;
                        data.insert(QStringLiteral("devices"), devices);
                        data.insert(QStringLiteral("error"), QString());
                        response.insert(QStringLiteral("ok"), true);
                        response.insert(QStringLiteral("data"), data);
                    } else if (action == QLatin1String("get_stream_url")) {
                        ++streamUrlRequests;
                        const QJsonObject params =
                            request.value(QStringLiteral("params")).toObject();
                        const QString serial =
                            params.value(QStringLiteral("serial")).toString();
                        if (sourceUrls.contains(serial)) {
                            QJsonObject data;
                            data.insert(QStringLiteral("serial"), serial);
                            data.insert(QStringLiteral("channel"),
                                        params.value(QStringLiteral("channel")).toInt(1));
                            data.insert(QStringLiteral("url"), sourceUrls.value(serial));
                            data.insert(QStringLiteral("protocol"),
                                        QStringLiteral("mpegts"));
                            response.insert(QStringLiteral("ok"), true);
                            response.insert(QStringLiteral("data"), data);
                        } else {
                            response.insert(QStringLiteral("ok"), false);
                            response.insert(QStringLiteral("error"),
                                            QStringLiteral("Caméra inconnue"));
                        }
                    } else {
                        response.insert(QStringLiteral("ok"), false);
                        response.insert(QStringLiteral("error"),
                                        QStringLiteral("Action inconnue"));
                    }
                    if (request.contains(QStringLiteral("id")))
                        response.insert(QStringLiteral("id"),
                                        request.value(QStringLiteral("id")));
                    send(ws, response);
                });
            }
        });
        return true;
    }

    void send(QWebSocket *ws, const QJsonObject &object)
    {
        if (!ws || ws->state() != QAbstractSocket::ConnectedState)
            return;
        ws->sendTextMessage(
            QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    }
};

struct StreamServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString configPath;
    QString lectureToken;
    QString pilotageToken;
    QString adminToken;
    QString panelToken;
    QString otherToken;

    ~StreamServer() { module.stop(); }

    bool start(const QUrl &cameraUrl, quint16 gatewayPort)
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
        QJsonObject media = root.value(QStringLiteral("media")).toObject();
        QJsonObject go2rtc = media.value(QStringLiteral("go2rtc")).toObject();
        go2rtc.insert(QStringLiteral("apiPort"), static_cast<int>(gatewayPort));
        media.insert(QStringLiteral("go2rtc"), go2rtc);
        media.insert(QStringLiteral("streamSessionTtlSeconds"), 60);
        root.insert(QStringLiteral("media"), media);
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
        module.setCameraServiceUrl(cameraUrl);
        if (!module.start(configPath) || module.port() != port)
            return false;

        TokenStore *store = module.tokenStore();
        const TokenStore::IssueResult lecture = store->issueToken(
            QStringLiteral("PC lecture"), QStringLiteral("desktop"),
            QStringLiteral("lecture"), QStringLiteral("stream-pc-01"));
        const TokenStore::IssueResult pilotage = store->issueToken(
            QStringLiteral("Mobile pilotage"), QStringLiteral("mobile"),
            QStringLiteral("pilotage"), QStringLiteral("stream-mobile-01"));
        const TokenStore::IssueResult admin = store->issueToken(
            QStringLiteral("PC admin"), QStringLiteral("desktop"),
            QStringLiteral("administration"), QStringLiteral("stream-admin-01"));
        const TokenStore::IssueResult panel = store->issueToken(
            QStringLiteral("Platine salon"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("stream-panel-01"));
        const TokenStore::IssueResult other = store->issueToken(
            QStringLiteral("Smartphone 2"), QStringLiteral("mobile"),
            QStringLiteral("lecture"), QStringLiteral("stream-other-01"));
        if (!lecture.ok || !pilotage.ok || !admin.ok || !panel.ok || !other.ok)
            return false;
        lectureToken = lecture.plainToken;
        pilotageToken = pilotage.plainToken;
        adminToken = admin.plainToken;
        panelToken = panel.plainToken;
        otherToken = other.plainToken;
        return true;
    }

    HttpResult get(const QString &path, const QString &token)
    {
        return httpRequest(port, QByteArrayLiteral("GET"), path, QByteArray(),
                           bearerHeaders(token));
    }

    HttpResult post(const QString &path, const QString &token)
    {
        return httpRequest(port, QByteArrayLiteral("POST"), path, QByteArray(),
                           bearerHeaders(token));
    }

    HttpResult del(const QString &path, const QString &token)
    {
        return httpRequest(port, QByteArrayLiteral("DELETE"), path, QByteArray(),
                           bearerHeaders(token));
    }
};

struct TestEnv {
    FakeGateway gateway;
    FakeCameraService camera;
    QDateTime clockTime = QDateTime::fromString(
        QStringLiteral("2026-12-21T08:40:00Z"), Qt::ISODate).toUTC();
    StreamServer server;

    bool start()
    {
        camera.devices = QJsonArray{
            QJsonObject{ { QStringLiteral("id"), QStringLiteral("cam-salon-01") },
                         { QStringLiteral("serial"), QStringLiteral("SIM-SALON-01") },
                         { QStringLiteral("channel"), 1 },
                         { QStringLiteral("name"), QStringLiteral("Caméra salon") },
                         { QStringLiteral("roomId"), QStringLiteral("salon") },
                         { QStringLiteral("online"), true },
                         { QStringLiteral("private"), false } },
            QJsonObject{ { QStringLiteral("id"), QStringLiteral("cam-entree-01") },
                         { QStringLiteral("serial"), QStringLiteral("SIM-ENTREE-01") },
                         { QStringLiteral("channel"), 1 },
                         { QStringLiteral("name"), QStringLiteral("Caméra entrée") },
                         { QStringLiteral("roomId"), QStringLiteral("entree") },
                         { QStringLiteral("online"), true },
                         { QStringLiteral("private"), true } },
            QJsonObject{ { QStringLiteral("id"), QStringLiteral("cam-garage-01") },
                         { QStringLiteral("serial"), QStringLiteral("SIM-GARAGE-01") },
                         { QStringLiteral("channel"), 1 },
                         { QStringLiteral("name"), QStringLiteral("Caméra garage") },
                         { QStringLiteral("roomId"), QStringLiteral("garage") },
                         { QStringLiteral("online"), false },
                         { QStringLiteral("private"), false } }
        };
        camera.sourceUrls.insert(
            QStringLiteral("SIM-SALON-01"),
            QStringLiteral("http://127.0.0.1:9000/stream/SIM-SALON-01.ts?channel=1"));
        camera.sourceUrls.insert(
            QStringLiteral("SIM-ENTREE-01"),
            QStringLiteral("http://127.0.0.1:9000/stream/SIM-ENTREE-01.ts?channel=1"));
        camera.sourceUrls.insert(
            QStringLiteral("SIM-GARAGE-01"),
            QStringLiteral("http://127.0.0.1:9000/stream/SIM-GARAGE-01.ts?channel=1"));

        if (!gateway.start())
            return false;
        if (!camera.start())
            return false;
        if (!server.start(camera.url, gateway.port()))
            return false;
        server.module.streamSessionManager()->setClock(
            [this]() { return clockTime; });
        if (server.module.cameraAdapter())
            server.module.cameraAdapter()->setPollIntervalMs(10000);
        return waitFor([this]() {
            return server.module.cameraAdapter()
                && server.module.cameraAdapter()->hasData()
                && !server.module.cameraAdapter()
                        ->camera(QStringLiteral("cam-salon-01"))
                        .isEmpty();
        });
    }

    QString salonSource() const
    {
        return camera.sourceUrls.value(QStringLiteral("SIM-SALON-01"));
    }
};

} // namespace

class TestApiStreamSessions : public QObject
{
    Q_OBJECT

private slots:
    void testVD01ListerCameras();
    void testVD02VD03OuvrirSessionEtPlayUrl();
    void testVD05RL07CameraPriveeRefusee();
    void testVD06RL08CameraPriveeAdministration();
    void testVD07LimitesDeuxEtKiosque();
    void testVD08VD09FermetureEtRessources();
    void testVD10Expiration();
    void testVD12CameraHorsLigne();
    void testVD13AuditSansFuite();
    void testEchecPasserelleSansFuite();
};

void TestApiStreamSessions::testVD01ListerCameras()
{
    TestEnv env;
    QVERIFY(env.start());
    const HttpResult result = env.server.get(QStringLiteral("/api/v1/cameras"),
                                             env.server.lectureToken);
    QCOMPARE(result.status, 200);
    const QJsonArray items = result.json.value(QStringLiteral("items")).toArray();
    QCOMPARE(items.size(), 3);
    const QJsonObject salon =
        findCamera(items, QStringLiteral("cam-salon-01"));
    QVERIFY(!salon.isEmpty());
    QVERIFY(salon.value(QStringLiteral("online")).toBool());
    QVERIFY(!salon.value(QStringLiteral("private")).toBool());
    QVERIFY(salon.value(QStringLiteral("streamAvailable")).toBool());
    const QJsonObject entree =
        findCamera(items, QStringLiteral("cam-entree-01"));
    QVERIFY(entree.value(QStringLiteral("private")).toBool());
    QVERIFY(entree.value(QStringLiteral("online")).toBool());
    const QJsonObject garage =
        findCamera(items, QStringLiteral("cam-garage-01"));
    QVERIFY(!garage.value(QStringLiteral("online")).toBool());
    QVERIFY(!garage.value(QStringLiteral("streamAvailable")).toBool());
    const QByteArray serialized = QJsonDocument(result.json).toJson(QJsonDocument::Compact);
    QVERIFY(!serialized.contains("SIM-SALON-01"));
    QVERIFY(!serialized.contains("9000"));
}

void TestApiStreamSessions::testVD02VD03OuvrirSessionEtPlayUrl()
{
    LogCaptureGuard logs;
    TestEnv env;
    QVERIFY(env.start());
    const HttpResult result = env.server.post(
        QStringLiteral("/api/v1/cameras/cam-salon-01/stream"), env.server.lectureToken);
    QCOMPARE(result.status, 201);
    const QString sessionId =
        result.json.value(QStringLiteral("sessionId")).toString();
    const QString playUrl =
        result.json.value(QStringLiteral("playUrl")).toString();
    QVERIFY(sessionId.startsWith(QStringLiteral("stream_")));
    QCOMPARE(result.json.value(QStringLiteral("cameraId")).toString(),
             QStringLiteral("cam-salon-01"));
    QCOMPARE(result.json.value(QStringLiteral("protocol")).toString(),
             QStringLiteral("webrtc"));
    const QString createdAt =
        result.json.value(QStringLiteral("createdAt")).toString();
    const QString expiresAt =
        result.json.value(QStringLiteral("expiresAt")).toString();
    QVERIFY(isIsoDate(createdAt));
    QVERIFY(isIsoDate(expiresAt));
    const QDateTime created = QDateTime::fromString(createdAt, Qt::ISODate).toUTC();
    const QDateTime expires = QDateTime::fromString(expiresAt, Qt::ISODate).toUTC();
    QCOMPARE(created.secsTo(expires), qint64(60));
    QVERIFY(playUrl.startsWith(
        env.server.module.config().publicUrl() + QStringLiteral("/webrtc/")));
    QVERIFY(playUrl.endsWith(sessionId));
    // VD-03 : aucun identifiant durable de caméra dans playUrl.
    QVERIFY(!playUrl.contains(QStringLiteral("cam-salon-01")));
    QVERIFY(!playUrl.contains(QStringLiteral("SIM-SALON-01")));
    QVERIFY(!playUrl.contains(QStringLiteral(":9000")));
    QVERIFY(!playUrl.contains(QStringLiteral("/stream/")));
    QVERIFY(!playUrl.contains(QStringLiteral("rtsp://")));
    QCOMPARE(playUrl.count(QStringLiteral("stream_")), 1);

    // La source reste côté serveur : go2rtc reçoit un flux opaque.
    const QList<FakeGateway::Request> puts = [&env]() {
        QList<FakeGateway::Request> result;
        for (const FakeGateway::Request &request : env.gateway.requests) {
            if (request.method == QByteArrayLiteral("PUT"))
                result.append(request);
        }
        return result;
    }();
    QCOMPARE(puts.size(), 1);
    QCOMPARE(puts.first().path, QStringLiteral("/api/streams"));
    QCOMPARE(puts.first().name, sessionId);
    QCOMPARE(puts.first().src, env.salonSource());
    QCOMPARE(env.camera.streamUrlRequests, 1);

    const QByteArray serialized =
        QJsonDocument(result.json).toJson(QJsonDocument::Compact);
    QVERIFY(!serialized.contains("SIM-SALON-01"));
    QVERIFY(!serialized.contains(":9000"));
    QVERIFY(!serialized.contains("127.0.0.1"));

    for (const QString &message : g_logMessages) {
        QVERIFY2(!message.contains(QStringLiteral("SIM-SALON-01")), qPrintable(message));
        QVERIFY2(!message.contains(QStringLiteral(":9000")), qPrintable(message));
        QVERIFY2(!message.contains(env.salonSource()), qPrintable(message));
        QVERIFY2(!message.contains(QStringLiteral("cam-salon-01")), qPrintable(message));
        QVERIFY2(!message.contains(sessionId), qPrintable(message));
        QVERIFY2(!message.contains(playUrl), qPrintable(message));
    }
}

void TestApiStreamSessions::testVD05RL07CameraPriveeRefusee()
{
    TestEnv env;
    QVERIFY(env.start());
    const HttpResult lecture = env.server.post(
        QStringLiteral("/api/v1/cameras/cam-entree-01/stream"), env.server.lectureToken);
    QCOMPARE(lecture.status, 403);
    QCOMPARE(errorCode(lecture.json), QStringLiteral("camera_private"));
    QCOMPARE(errorMessage(lecture.json),
             QStringLiteral("Caméra privée : rôle administration exigé"));
    // Le pilotage ne suffit pas non plus.
    const HttpResult pilotage = env.server.post(
        QStringLiteral("/api/v1/cameras/cam-entree-01/stream"), env.server.pilotageToken);
    QCOMPARE(pilotage.status, 403);
    QCOMPARE(errorCode(pilotage.json), QStringLiteral("camera_private"));
    QCOMPARE(env.gateway.countMethod(QByteArrayLiteral("PUT")), 0);
    QCOMPARE(env.camera.streamUrlRequests, 0);
}

void TestApiStreamSessions::testVD06RL08CameraPriveeAdministration()
{
    TestEnv env;
    QVERIFY(env.start());
    const HttpResult result = env.server.post(
        QStringLiteral("/api/v1/cameras/cam-entree-01/stream"), env.server.adminToken);
    QCOMPARE(result.status, 201);
    QCOMPARE(result.json.value(QStringLiteral("cameraId")).toString(),
             QStringLiteral("cam-entree-01"));
    QCOMPARE(result.json.value(QStringLiteral("protocol")).toString(),
             QStringLiteral("webrtc"));
    const QString sessionId =
        result.json.value(QStringLiteral("sessionId")).toString();
    QVERIFY(sessionId.startsWith(QStringLiteral("stream_")));
    QCOMPARE(env.gateway.countMethod(QByteArrayLiteral("PUT")), 1);
    QCOMPARE(env.gateway.lastStreamName(QByteArrayLiteral("PUT")), sessionId);
    QCOMPARE(env.camera.streamUrlRequests, 1);
}

void TestApiStreamSessions::testVD07LimitesDeuxEtKiosque()
{
    TestEnv env;
    QVERIFY(env.start());
    const QString path = QStringLiteral("/api/v1/cameras/cam-salon-01/stream");
    const HttpResult first = env.server.post(path, env.server.lectureToken);
    const HttpResult second = env.server.post(path, env.server.lectureToken);
    QCOMPARE(first.status, 201);
    QCOMPARE(second.status, 201);
    QVERIFY(first.json.value(QStringLiteral("sessionId")).toString()
            != second.json.value(QStringLiteral("sessionId")).toString());
    const HttpResult third = env.server.post(path, env.server.lectureToken);
    QCOMPARE(third.status, 429);
    QCOMPARE(errorCode(third.json), QStringLiteral("stream_limit_reached"));
    QCOMPARE(third.retryAfter, QByteArrayLiteral("60"));
    QCOMPARE(errorMessage(third.json),
             QStringLiteral("Limite de 2 flux simultanés atteinte pour cette caméra"));
    QCOMPARE(env.gateway.countMethod(QByteArrayLiteral("PUT")), 2);
    QCOMPARE(env.camera.streamUrlRequests, 2);

    // Un autre appareil n'est pas bloqué par la limite du premier.
    const HttpResult other = env.server.post(path, env.server.otherToken);
    QCOMPARE(other.status, 201);
    QCOMPARE(env.gateway.countMethod(QByteArrayLiteral("PUT")), 3);

    // Mode kiosque (panel) : une seule session active.
    const QString garagePath =
        QStringLiteral("/api/v1/cameras/cam-salon-01/stream");
    const HttpResult panelFirst = env.server.post(garagePath, env.server.panelToken);
    QCOMPARE(panelFirst.status, 201);
    const HttpResult panelSecond = env.server.post(garagePath, env.server.panelToken);
    QCOMPARE(panelSecond.status, 429);
    QCOMPARE(errorCode(panelSecond.json), QStringLiteral("stream_limit_reached"));
    QCOMPARE(panelSecond.retryAfter, QByteArrayLiteral("60"));
    QCOMPARE(errorMessage(panelSecond.json),
             QStringLiteral("Limite de 1 flux simultané atteinte pour cette caméra"));
    QCOMPARE(env.gateway.countMethod(QByteArrayLiteral("PUT")), 4);
}

void TestApiStreamSessions::testVD08VD09FermetureEtRessources()
{
    TestEnv env;
    QVERIFY(env.start());
    const QString path = QStringLiteral("/api/v1/cameras/cam-salon-01/stream");
    const HttpResult first = env.server.post(path, env.server.lectureToken);
    const HttpResult second = env.server.post(path, env.server.lectureToken);
    QCOMPARE(first.status, 201);
    QCOMPARE(second.status, 201);
    const QString session1 =
        first.json.value(QStringLiteral("sessionId")).toString();
    const QString session2 =
        second.json.value(QStringLiteral("sessionId")).toString();

    // VD-08 : fermeture de la tuile.
    const QString deletePath1 =
        QStringLiteral("/api/v1/cameras/cam-salon-01/stream/") + session1;
    const HttpResult closed = env.server.del(deletePath1, env.server.lectureToken);
    QCOMPARE(closed.status, 204);
    QVERIFY(closed.raw.isEmpty());
    QCOMPARE(env.gateway.countMethod(QByteArrayLiteral("DELETE")), 1);
    QCOMPARE(env.gateway.requests.last().src, session1);

    // Une session fermée n'existe plus.
    const HttpResult again = env.server.del(deletePath1, env.server.lectureToken);
    QCOMPARE(again.status, 404);
    QCOMPARE(errorCode(again.json), QStringLiteral("not_found"));

    // Un autre jeton ne peut pas fermer la session restante.
    const QString deletePath2 =
        QStringLiteral("/api/v1/cameras/cam-salon-01/stream/") + session2;
    const HttpResult foreign = env.server.del(deletePath2, env.server.otherToken);
    QCOMPARE(foreign.status, 404);
    const HttpResult wrongCamera = env.server.del(
        QStringLiteral("/api/v1/cameras/cam-entree-01/stream/") + session2,
        env.server.lectureToken);
    QCOMPARE(wrongCamera.status, 404);
    QCOMPARE(env.gateway.countMethod(QByteArrayLiteral("DELETE")), 1);

    // VD-09 : l'onglet en arrière-plan envoie DELETE ; la session est arrêtée
    // et le flux est retiré de la passerelle.
    const HttpResult stopped = env.server.del(deletePath2, env.server.lectureToken);
    QCOMPARE(stopped.status, 204);
    QCOMPARE(env.gateway.countMethod(QByteArrayLiteral("DELETE")), 2);
    QCOMPARE(env.gateway.requests.last().src, session2);

    // La place libérée permet une nouvelle session.
    const HttpResult renewed = env.server.post(path, env.server.lectureToken);
    QCOMPARE(renewed.status, 201);
}

void TestApiStreamSessions::testVD10Expiration()
{
    TestEnv env;
    QVERIFY(env.start());
    const QString path = QStringLiteral("/api/v1/cameras/cam-salon-01/stream");
    const HttpResult created = env.server.post(path, env.server.lectureToken);
    QCOMPARE(created.status, 201);
    const QString sessionId =
        created.json.value(QStringLiteral("sessionId")).toString();
    const QDateTime createdAt = QDateTime::fromString(
        created.json.value(QStringLiteral("createdAt")).toString(), Qt::ISODate).toUTC();
    const QDateTime expiresAt = QDateTime::fromString(
        created.json.value(QStringLiteral("expiresAt")).toString(), Qt::ISODate).toUTC();
    QCOMPARE(createdAt.secsTo(expiresAt), qint64(60));

    // À 60 s, la session expire : le flux est retiré et la session refusée.
    env.clockTime = createdAt.addSecs(60);
    const HttpResult expiredDelete = env.server.del(
        QStringLiteral("/api/v1/cameras/cam-salon-01/stream/") + sessionId,
        env.server.lectureToken);
    QCOMPARE(expiredDelete.status, 404);
    QCOMPARE(env.gateway.countMethod(QByteArrayLiteral("DELETE")), 1);
    QCOMPARE(env.gateway.requests.last().src, sessionId);

    // Le client peut renouveler avec une nouvelle session de 60 s.
    const HttpResult renewed = env.server.post(path, env.server.lectureToken);
    QCOMPARE(renewed.status, 201);
    const QString renewedId =
        renewed.json.value(QStringLiteral("sessionId")).toString();
    QVERIFY(renewedId != sessionId);
    const QDateTime renewedExpires = QDateTime::fromString(
        renewed.json.value(QStringLiteral("expiresAt")).toString(), Qt::ISODate).toUTC();
    QCOMPARE(env.clockTime.secsTo(renewedExpires), qint64(60));
}

void TestApiStreamSessions::testVD12CameraHorsLigne()
{
    TestEnv env;
    QVERIFY(env.start());
    const HttpResult offline = env.server.post(
        QStringLiteral("/api/v1/cameras/cam-garage-01/stream"), env.server.lectureToken);
    QCOMPARE(offline.status, 503);
    QCOMPARE(errorCode(offline.json), QStringLiteral("device_offline"));
    QCOMPARE(errorMessage(offline.json), QStringLiteral("Appareil hors ligne"));
    QCOMPARE(env.gateway.countMethod(QByteArrayLiteral("PUT")), 0);
    QCOMPARE(env.camera.streamUrlRequests, 0);

    const HttpResult unknown = env.server.post(
        QStringLiteral("/api/v1/cameras/cam-inconnue/stream"), env.server.lectureToken);
    QCOMPARE(unknown.status, 404);
    QCOMPARE(errorCode(unknown.json), QStringLiteral("not_found"));
}

void TestApiStreamSessions::testVD13AuditSansFuite()
{
    LogCaptureGuard logs;
    TestEnv env;
    QVERIFY(env.start());
    const HttpResult opened = env.server.post(
        QStringLiteral("/api/v1/cameras/cam-salon-01/stream"), env.server.lectureToken);
    QCOMPARE(opened.status, 201);
    const QString sessionId =
        opened.json.value(QStringLiteral("sessionId")).toString();
    const QString playUrl =
        opened.json.value(QStringLiteral("playUrl")).toString();

    AuditLog *audit = env.server.module.auditLog();
    QVERIFY(audit != nullptr);
    AuditLog::Filter filter;
    filter.target = QStringLiteral("camera:cam-salon-01");
    const AuditLog::QueryResult entries = audit->query(filter);
    QVERIFY(entries.total >= 1);
    AuditLog::Entry openEntry;
    bool foundOpen = false;
    for (const AuditLog::Entry &entry : entries.items) {
        if (entry.action == QLatin1String("camera.stream.open")
            && entry.result == QLatin1String("ok")) {
            openEntry = entry;
            foundOpen = true;
            break;
        }
    }
    QVERIFY(foundOpen);
    QCOMPARE(openEntry.target, QStringLiteral("camera:cam-salon-01"));
    QVERIFY(!openEntry.tokenId.isEmpty());
    QCOMPARE(openEntry.role, QStringLiteral("lecture"));
    QVERIFY(openEntry.errorCode.isEmpty());

    QFile file(audit->currentFilePath());
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray raw = file.readAll();
    QVERIFY(!raw.contains(sessionId.toUtf8()));
    QVERIFY(!raw.contains(playUrl.toUtf8()));
    QVERIFY(!raw.contains("SIM-SALON-01"));
    QVERIFY(!raw.contains(env.salonSource().toUtf8()));

    for (const QString &message : g_logMessages) {
        QVERIFY2(!message.contains(QStringLiteral("SIM-SALON-01")), qPrintable(message));
        QVERIFY2(!message.contains(QStringLiteral(":9000")), qPrintable(message));
        QVERIFY2(!message.contains(env.salonSource()), qPrintable(message));
        QVERIFY2(!message.contains(QStringLiteral("cam-salon-01")), qPrintable(message));
        QVERIFY2(!message.contains(sessionId), qPrintable(message));
        QVERIFY2(!message.contains(playUrl), qPrintable(message));
    }
}

void TestApiStreamSessions::testEchecPasserelleSansFuite()
{
    LogCaptureGuard logs;
    TestEnv env;
    QVERIFY(env.start());
    env.gateway.putStatus = 500;
    env.gateway.putBody = QByteArrayLiteral(
        "{\"error\":\"rtsp://admin:secret@192.168.1.50/stream\"}");
    const QString path = QStringLiteral("/api/v1/cameras/cam-salon-01/stream");
    const HttpResult failed = env.server.post(path, env.server.lectureToken);
    QCOMPARE(failed.status, 503);
    QCOMPARE(errorCode(failed.json), QStringLiteral("subsystem_unavailable"));
    QCOMPARE(errorMessage(failed.json),
             QStringLiteral("Passerelle vidéo indisponible"));
    QVERIFY(!failed.raw.contains("cam-salon-01"));
    QVERIFY(!failed.raw.contains("SIM-SALON-01"));
    QVERIFY(!failed.raw.contains(":9000"));
    QVERIFY(!failed.raw.contains("rtsp://"));
    QVERIFY(!failed.raw.contains("secret"));
    QVERIFY(!containsSessionId(QString::fromUtf8(failed.raw)));

    // L'échec est audité avec la cible camera:<id>, sans source ni session.
    AuditLog *audit = env.server.module.auditLog();
    QVERIFY(audit != nullptr);
    AuditLog::Filter filter;
    filter.target = QStringLiteral("camera:cam-salon-01");
    const AuditLog::QueryResult entries = audit->query(filter);
    AuditLog::Entry failedEntry;
    bool foundFailed = false;
    for (const AuditLog::Entry &entry : entries.items) {
        if (entry.action == QLatin1String("camera.stream.open")
            && entry.result == QLatin1String("failed")) {
            failedEntry = entry;
            foundFailed = true;
            break;
        }
    }
    QVERIFY(foundFailed);
    QCOMPARE(failedEntry.target, QStringLiteral("camera:cam-salon-01"));
    QCOMPARE(failedEntry.errorCode, QStringLiteral("subsystem_unavailable"));
    QFile auditFile(audit->currentFilePath());
    QVERIFY(auditFile.open(QIODevice::ReadOnly));
    const QByteArray auditRaw = auditFile.readAll();
    QVERIFY(!auditRaw.contains("SIM-SALON-01"));
    QVERIFY(!auditRaw.contains(":9000"));
    QVERIFY(!auditRaw.contains("rtsp://"));
    QVERIFY(!auditRaw.contains("secret"));
    QVERIFY(!containsSessionId(QString::fromUtf8(auditRaw)));

    for (const QString &message : g_logMessages) {
        QVERIFY2(!message.contains(QStringLiteral("SIM-SALON-01")), qPrintable(message));
        QVERIFY2(!message.contains(QStringLiteral(":9000")), qPrintable(message));
        QVERIFY2(!message.contains(env.salonSource()), qPrintable(message));
        QVERIFY2(!message.contains(QStringLiteral("cam-salon-01")), qPrintable(message));
        QVERIFY2(!message.contains(QStringLiteral("rtsp://")), qPrintable(message));
        QVERIFY2(!message.contains(QStringLiteral("secret")), qPrintable(message));
        QVERIFY2(!containsSessionId(message), qPrintable(message));
    }

    // Après rétablissement de la passerelle, aucune session bloquée ne reste.
    env.gateway.putStatus = 200;
    env.gateway.putBody.clear();
    const HttpResult recovered = env.server.post(path, env.server.lectureToken);
    QCOMPARE(recovered.status, 201);
    const QString sessionId =
        recovered.json.value(QStringLiteral("sessionId")).toString();
    QVERIFY(sessionId.startsWith(QStringLiteral("stream_")));
    QVERIFY(!recovered.raw.contains("SIM-SALON-01"));
    QVERIFY(!recovered.raw.contains(":9000"));
    for (const QString &message : g_logMessages) {
        QVERIFY2(!message.contains(QStringLiteral("SIM-SALON-01")), qPrintable(message));
        QVERIFY2(!message.contains(QStringLiteral(":9000")), qPrintable(message));
        QVERIFY2(!message.contains(env.salonSource()), qPrintable(message));
        QVERIFY2(!message.contains(QStringLiteral("cam-salon-01")), qPrintable(message));
        QVERIFY2(!message.contains(sessionId), qPrintable(message));
    }
}

QTEST_MAIN(TestApiStreamSessions)
#include "test_api_stream_sessions.moc"
