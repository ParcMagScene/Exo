#include "ApiModule.h"
#include "AuditLog.h"
#include "CameraAdapter.h"
#include "EventBus.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "StreamSessionManager.h"
#include "TokenStore.h"

#include <QAbstractSocket>
#include <QBuffer>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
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
//  test_api_video — T-30 : capture JPEG et événements caméra.
//  Couvre VD-11, VD-12 (capture), VD-05, VD-06, RL-07, RL-08
//  et l'événement camera.session.ending.
// ═══════════════════════════════════════════════════════

namespace {

struct HttpResult {
    int status = 0;
    QByteArray raw;
    QJsonObject json;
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

QByteArray makeJpeg(const QColor &color)
{
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(color);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly))
        return QByteArray();
    if (!image.save(&buffer, "JPEG", 90))
        return QByteArray();
    buffer.close();
    return bytes;
}

bool isValidJpeg(const QByteArray &data)
{
    if (data.size() < 4
        || !data.startsWith(QByteArrayLiteral("\xFF\xD8\xFF"))
        || !data.endsWith(QByteArrayLiteral("\xFF\xD9"))) {
        return false;
    }
    return !QImage::fromData(data, "JPEG").isNull();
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

bool logsClean(const QString &sessionId = QString())
{
    static const QStringList forbidden = {
        QStringLiteral("cam-salon-01"),
        QStringLiteral("SIM-SALON-01"),
        QStringLiteral("9000"),
        QStringLiteral("rtsp://"),
        QStringLiteral("data:image"),
    };
    for (const QString &message : g_logMessages) {
        for (const QString &token : forbidden) {
            if (message.contains(token))
                return false;
        }
        if (!sessionId.isEmpty() && message.contains(sessionId))
            return false;
    }
    return true;
}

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

        const QByteArray body = QByteArrayLiteral("{}");
        QByteArray response =
            "HTTP/1.1 200 OK\r\n";
        response += "Content-Type: application/json\r\n";
        response += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        response += "Connection: close\r\n\r\n";
        response += body;
        socket->write(response);
        socket->flush();
        socket->disconnectFromHost();
    }
};

// Faux service caméra WebSocket : list_cameras, get_stream_url et get_snapshot.
struct FakeCameraService {
    QWebSocketServer server{ QStringLiteral("fake-camera"),
                             QWebSocketServer::NonSecureMode };
    QList<QWebSocket *> sockets;
    QJsonArray devices;
    QHash<QString, QString> sourceUrls;
    QHash<QString, QByteArray> snapshotJpegs;
    QUrl url;
    int listRequests = 0;
    int streamUrlRequests = 0;
    int snapshotRequests = 0;
    QString lastSnapshotSerial;
    int lastSnapshotChannel = 0;
    bool snapshotError = false;
    bool snapshotInvalid = false;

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
                    const QJsonObject params =
                        request.value(QStringLiteral("params")).toObject();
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
                    } else if (action == QLatin1String("get_snapshot")) {
                        ++snapshotRequests;
                        lastSnapshotSerial =
                            params.value(QStringLiteral("serial")).toString();
                        lastSnapshotChannel =
                            params.value(QStringLiteral("channel")).toInt(1);
                        const QByteArray jpeg = snapshotInvalid
                            ? QByteArrayLiteral("pas un jpeg")
                            : snapshotJpegs.value(lastSnapshotSerial);
                        if (!snapshotError && !lastSnapshotSerial.isEmpty()
                            && !jpeg.isEmpty()) {
                            QJsonObject data;
                            data.insert(QStringLiteral("serial"), lastSnapshotSerial);
                            data.insert(QStringLiteral("channel"), lastSnapshotChannel);
                            data.insert(QStringLiteral("image"),
                                        QStringLiteral("data:image/jpeg;base64,")
                                            + QString::fromLatin1(jpeg.toBase64()));
                            data.insert(QStringLiteral("at"), 1700000000);
                            response.insert(QStringLiteral("ok"), true);
                            response.insert(QStringLiteral("data"), data);
                        } else {
                            response.insert(QStringLiteral("ok"), false);
                            response.insert(QStringLiteral("error"),
                                            QStringLiteral("Instantane indisponible"));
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

struct VideoServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString configPath;
    QString lectureToken;
    QString adminToken;

    ~VideoServer() { module.stop(); }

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
            QStringLiteral("lecture"), QStringLiteral("video-pc-01"));
        const TokenStore::IssueResult admin = store->issueToken(
            QStringLiteral("PC admin"), QStringLiteral("desktop"),
            QStringLiteral("administration"), QStringLiteral("video-admin-01"));
        if (!lecture.ok || !admin.ok)
            return false;
        lectureToken = lecture.plainToken;
        adminToken = admin.plainToken;
        return true;
    }

    HttpResult post(const QString &path, const QString &token)
    {
        return httpRequest(port, QByteArrayLiteral("POST"), path, QByteArray(),
                           bearerHeaders(token));
    }

    QString issueTicket()
    {
        const HttpResult result = httpRequest(port, QByteArrayLiteral("POST"),
                                              QStringLiteral("/api/v1/ws-tickets"),
                                              QByteArray(), bearerHeaders(lectureToken));
        if (result.status != 201)
            return QString();
        return result.json.value(QStringLiteral("ticket")).toString();
    }
};

struct VideoTestEnv {
    FakeGateway gateway;
    FakeCameraService camera;
    QDateTime clockTime = QDateTime::fromString(
        QStringLiteral("2026-12-21T08:40:00Z"), Qt::ISODate).toUTC();
    VideoServer server;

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
        camera.snapshotJpegs.insert(QStringLiteral("SIM-SALON-01"), makeJpeg(Qt::red));
        camera.snapshotJpegs.insert(QStringLiteral("SIM-ENTREE-01"), makeJpeg(Qt::blue));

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

    QByteArray salonJpeg() const
    {
        return camera.snapshotJpegs.value(QStringLiteral("SIM-SALON-01"));
    }

    QByteArray entreeJpeg() const
    {
        return camera.snapshotJpegs.value(QStringLiteral("SIM-ENTREE-01"));
    }
};

} // namespace

class TestApiVideo : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();
    void testVD11CaptureJpeg();
    void testVD05VD06RL07RL08CapturePrivee();
    void testVD12CaptureHorsLigne();
    void testCaptureErreurService();
    void testEvenementCameraSessionEnding();
};

void TestApiVideo::initTestCase()
{
}

void TestApiVideo::cleanupTestCase()
{
}

// VD-11 : capture unique d'une caméra publique, réponse JPEG valide.
void TestApiVideo::testVD11CaptureJpeg()
{
    LogCaptureGuard logs;
    VideoTestEnv env;
    QVERIFY(env.start());
    const HttpResult result = env.server.post(
        QStringLiteral("/api/v1/cameras/cam-salon-01/snapshot"), env.server.lectureToken);
    QCOMPARE(result.status, 200);
    QVERIFY(result.contentType.startsWith("image/jpeg"));
    QVERIFY(isValidJpeg(result.raw));
    QCOMPARE(result.raw, env.salonJpeg());
    QCOMPARE(env.camera.snapshotRequests, 1);
    QCOMPARE(env.camera.lastSnapshotSerial, QStringLiteral("SIM-SALON-01"));
    QCOMPARE(env.camera.lastSnapshotChannel, 1);
    QVERIFY(!result.raw.contains("SIM-SALON-01"));
    QVERIFY(!result.raw.contains("9000"));
    QVERIFY(logsClean());
}

// VD-05, VD-06, RL-07, RL-08 : capture d'une caméra privée.
void TestApiVideo::testVD05VD06RL07RL08CapturePrivee()
{
    VideoTestEnv env;
    QVERIFY(env.start());
    const QString path = QStringLiteral("/api/v1/cameras/cam-entree-01/snapshot");

    const HttpResult lecture = env.server.post(path, env.server.lectureToken);
    QCOMPARE(lecture.status, 403);
    QCOMPARE(errorCode(lecture.json), QStringLiteral("camera_private"));
    QCOMPARE(errorMessage(lecture.json),
             QStringLiteral("Caméra privée : rôle administration exigé"));
    QCOMPARE(env.camera.snapshotRequests, 0);

    const HttpResult admin = env.server.post(path, env.server.adminToken);
    QCOMPARE(admin.status, 200);
    QVERIFY(admin.contentType.startsWith("image/jpeg"));
    QVERIFY(isValidJpeg(admin.raw));
    QCOMPARE(admin.raw, env.entreeJpeg());
    QCOMPARE(env.camera.snapshotRequests, 1);
    QCOMPARE(env.camera.lastSnapshotSerial, QStringLiteral("SIM-ENTREE-01"));
}

// VD-12 : caméra hors ligne ou inconnue.
void TestApiVideo::testVD12CaptureHorsLigne()
{
    VideoTestEnv env;
    QVERIFY(env.start());

    const HttpResult offline = env.server.post(
        QStringLiteral("/api/v1/cameras/cam-garage-01/snapshot"), env.server.lectureToken);
    QCOMPARE(offline.status, 503);
    QCOMPARE(errorCode(offline.json), QStringLiteral("device_offline"));
    QCOMPARE(errorMessage(offline.json), QStringLiteral("Appareil hors ligne"));
    QCOMPARE(env.camera.snapshotRequests, 0);

    const HttpResult unknown = env.server.post(
        QStringLiteral("/api/v1/cameras/cam-inconnue/snapshot"), env.server.lectureToken);
    QCOMPARE(unknown.status, 404);
    QCOMPARE(errorCode(unknown.json), QStringLiteral("not_found"));
    QCOMPARE(env.camera.snapshotRequests, 0);
}

// Service caméra en erreur ou image non JPEG : 503, aucune fuite, puis reprise.
void TestApiVideo::testCaptureErreurService()
{
    LogCaptureGuard logs;
    VideoTestEnv env;
    QVERIFY(env.start());
    const QString path = QStringLiteral("/api/v1/cameras/cam-salon-01/snapshot");

    env.camera.snapshotError = true;
    const HttpResult failed = env.server.post(path, env.server.lectureToken);
    QCOMPARE(failed.status, 503);
    QCOMPARE(errorCode(failed.json), QStringLiteral("subsystem_unavailable"));
    QCOMPARE(errorMessage(failed.json), QStringLiteral("Capture indisponible"));
    QVERIFY(!failed.raw.contains("cam-salon-01"));
    QVERIFY(!failed.raw.contains("SIM-SALON-01"));
    QVERIFY(!failed.raw.contains("9000"));
    QVERIFY(!failed.raw.contains("rtsp://"));
    QVERIFY(!failed.raw.contains("data:image/jpeg"));

    env.camera.snapshotError = false;
    env.camera.snapshotInvalid = true;
    const HttpResult invalid = env.server.post(path, env.server.lectureToken);
    QCOMPARE(invalid.status, 503);
    QCOMPARE(errorCode(invalid.json), QStringLiteral("subsystem_unavailable"));
    QVERIFY(!invalid.raw.contains("cam-salon-01"));
    QVERIFY(!invalid.raw.contains("SIM-SALON-01"));
    QVERIFY(!invalid.raw.contains("9000"));
    QVERIFY(!invalid.raw.contains("data:image/jpeg"));
    QVERIFY(logsClean());

    env.camera.snapshotInvalid = false;
    const HttpResult recovered = env.server.post(path, env.server.lectureToken);
    QCOMPARE(recovered.status, 200);
    QVERIFY(isValidJpeg(recovered.raw));
    QCOMPARE(env.camera.snapshotRequests, 3);
}

// Événement camera.session.ending : une fois, 5 s avant l'expiration, sans secret.
void TestApiVideo::testEvenementCameraSessionEnding()
{
    LogCaptureGuard logs;
    VideoTestEnv env;
    QVERIFY(env.start());
    const QString ticket = env.server.issueTicket();
    QVERIFY(!ticket.isEmpty());
    WsClient client;
    client.open(env.server.port, QStringLiteral("/api/v1/ws"), ticket);
    QVERIFY(client.waitConnected());
    client.sendHello(QJsonArray{ QStringLiteral("camera:cam-salon-01") });
    QVERIFY(client.waitSnapshot());

    const HttpResult created = env.server.post(
        QStringLiteral("/api/v1/cameras/cam-salon-01/stream"), env.server.lectureToken);
    QCOMPARE(created.status, 201);
    const QString sessionId =
        created.json.value(QStringLiteral("sessionId")).toString();
    QVERIFY(sessionId.startsWith(QStringLiteral("stream_")));
    const QDateTime createdAt = QDateTime::fromString(
        created.json.value(QStringLiteral("createdAt")).toString(), Qt::ISODate).toUTC();
    const QDateTime expiresAt = QDateTime::fromString(
        created.json.value(QStringLiteral("expiresAt")).toString(), Qt::ISODate).toUTC();
    QCOMPARE(createdAt.secsTo(expiresAt), qint64(60));
    QCOMPARE(client.countOfType(QStringLiteral("camera.session.ending")), 0);

    // À 55 s (5 s avant l'expiration), le nettoyage périodique publie l'événement.
    env.clockTime = createdAt.addSecs(55);
    QVERIFY(client.waitEvent(QStringLiteral("camera.session.ending"), 1, 4000));
    const QJsonObject event = client.firstOfType(QStringLiteral("camera.session.ending"));
    QCOMPARE(event.value(QStringLiteral("topic")).toString(),
             QStringLiteral("camera:cam-salon-01"));
    const QJsonObject data = event.value(QStringLiteral("data")).toObject();
    QCOMPARE(data.size(), 2);
    QCOMPARE(data.value(QStringLiteral("sessionId")).toString(), sessionId);
    QCOMPARE(QDateTime::fromString(
                 data.value(QStringLiteral("expiresAt")).toString(), Qt::ISODate).toUTC(),
             expiresAt);
    QVERIFY(!data.contains(QStringLiteral("cameraId")));
    QVERIFY(!data.contains(QStringLiteral("playUrl")));
    QVERIFY(!data.contains(QStringLiteral("sourceUrl")));
    QVERIFY(!data.contains(QStringLiteral("serial")));
    const QString eventRaw =
        QString::fromUtf8(QJsonDocument(event).toJson(QJsonDocument::Compact));
    QVERIFY(!eventRaw.contains(QStringLiteral("SIM-SALON-01")));
    QVERIFY(!eventRaw.contains(QStringLiteral("rtsp://")));
    QVERIFY(!eventRaw.contains(QStringLiteral("9000")));

    // À l'expiration : flux retiré, aucun second événement.
    env.clockTime = expiresAt.addSecs(1);
    QVERIFY(waitFor([&env]() {
        return env.gateway.countMethod(QByteArrayLiteral("DELETE")) == 1;
    }, 4000));
    QCOMPARE(env.gateway.lastStreamName(QByteArrayLiteral("DELETE")), sessionId);
    QTest::qWait(1200);
    QCOMPARE(client.countOfType(QStringLiteral("camera.session.ending")), 1);
    QCOMPARE(env.gateway.countMethod(QByteArrayLiteral("DELETE")), 1);

    AuditLog *audit = env.server.module.auditLog();
    QVERIFY(audit != nullptr);
    QFile auditFile(audit->currentFilePath());
    QVERIFY(auditFile.open(QIODevice::ReadOnly));
    const QByteArray auditRaw = auditFile.readAll();
    QVERIFY(auditRaw.contains("camera:cam-salon-01"));
    QVERIFY(!auditRaw.contains(sessionId.toUtf8()));
    QVERIFY(!auditRaw.contains("SIM-SALON-01"));
    QVERIFY(!auditRaw.contains("9000"));
    QVERIFY(!auditRaw.contains("rtsp://"));
    QVERIFY(!auditRaw.contains("playUrl"));
    QVERIFY(logsClean(sessionId));

    client.socket.close();
    QVERIFY(client.waitDisconnected(2000));
}

QTEST_MAIN(TestApiVideo)
#include "test_api_video.moc"
