#include "MediaGatewayClient.h"

#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QHostAddress>
#include <QPointer>
#include <QtGlobal>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QXmlStreamReader>
#include <QtTest/QtTest>

// ═══════════════════════════════════════════════════════
//  test_api_media_gateway — T-28 : modeles go2rtc et
//  client de la passerelle locale, sans fuite d'identifiants.
// ═══════════════════════════════════════════════════════

namespace {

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

bool leaksSecret(const QString &text)
{
    return text.contains(QStringLiteral("secret"))
        || text.contains(QStringLiteral("admin"))
        || text.contains(QStringLiteral("rtsp://"));
}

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
    int apiStatus = 200;
    QByteArray apiBody = QByteArrayLiteral(
        "{\"version\":\"1.9.13\",\"config_path\":\"D:/secret/go2rtc.yaml\"}");
    int putStatus = 200;
    QByteArray putBody;
    QByteArray putLocation;
    int deleteStatus = 200;
    int delayMs = 0;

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
        record.src = query.queryItemValue(QStringLiteral("src"),
                                          QUrl::FullyDecoded);
        record.name = query.queryItemValue(QStringLiteral("name"),
                                           QUrl::FullyDecoded);
        requests.append(record);

        int status = 404;
        QByteArray body;
        QByteArray location;

        if (record.path == QLatin1String("/api")) {
            status = apiStatus;
            body = apiBody;
        } else if (record.path == QLatin1String("/api/streams")
                   && method == QByteArrayLiteral("PUT")) {
            status = putStatus;
            body = putBody;
            location = putLocation;
        } else if (record.path == QLatin1String("/api/streams")
                   && method == QByteArrayLiteral("DELETE")) {
            status = deleteStatus;
        }

        sendResponse(socket, status, body, location);
    }

    void sendResponse(QTcpSocket *socket,
                      int status,
                      const QByteArray &body,
                      const QByteArray &location)
    {
        QByteArray statusText = "Status";
        if (status == 200)
            statusText = "OK";
        else if (status == 302)
            statusText = "Found";
        else if (status == 400)
            statusText = "Bad Request";
        else if (status == 404)
            statusText = "Not Found";
        else if (status == 500)
            statusText = "Internal Server Error";
        else if (status == 503)
            statusText = "Service Unavailable";

        QByteArray response =
            "HTTP/1.1 " + QByteArray::number(status) + " " + statusText + "\r\n";
        response += "Content-Type: application/json\r\n";
        response += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        if (!location.isEmpty())
            response += "Location: " + location + "\r\n";
        response += "Connection: close\r\n\r\n";
        response += body;

        const QPointer<QTcpSocket> guard(socket);
        const auto writeResponse = [guard, response]() {
            if (!guard
                || guard->state() != QAbstractSocket::ConnectedState)
                return;
            guard->write(response);
            guard->flush();
            guard->disconnectFromHost();
        };
        if (delayMs > 0)
            QTimer::singleShot(delayMs, this, writeResponse);
        else
            writeResponse();
    }
};

quint16 freePort()
{
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost, 0))
        return 0;
    const quint16 port = server.serverPort();
    server.close();
    return port;
}

QString readTextFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return QString();
    return QString::fromUtf8(file.readAll());
}

} // namespace

class TestApiMediaGateway : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() {}
    void cleanupTestCase() {}

    void fichiersDeploiementValides();
    void cycleFluxEtWebRtcSansFuite();
    void erreursHttpEtValidationSansFuite();
    void passerelleInjoignableEtDelaiDepasse();
};

void TestApiMediaGateway::fichiersDeploiementValides()
{
    const QString root = QStringLiteral(EXO_SOURCE_DIR);

    const QString yaml =
        readTextFile(root + QStringLiteral("/deploy/hal9000/go2rtc.yaml"));
    QVERIFY2(!yaml.isEmpty(), "deploy/hal9000/go2rtc.yaml introuvable");
    QVERIFY(yaml.contains(QStringLiteral("listen: \"127.0.0.1:1984\"")));
    QVERIFY(yaml.contains(QStringLiteral("listen: \"127.0.0.1:8554\"")));
    QVERIFY(yaml.contains(QStringLiteral("listen: \":8555\"")));
    QVERIFY(yaml.contains(QStringLiteral("ice_servers: []")));
    QVERIFY(!yaml.contains(QStringLiteral("stun:")));
    QVERIFY(yaml.trimmed().endsWith(QStringLiteral("streams:")));
    QVERIFY(!yaml.contains(QStringLiteral("streams: {}")));
    QVERIFY(!yaml.contains(QStringLiteral("rtsp://")));
    QVERIFY(!yaml.contains(QStringLiteral("password")));

    QFile taskFile(root + QStringLiteral("/deploy/hal9000/go2rtc.task.xml"));
    QVERIFY2(taskFile.open(QIODevice::ReadOnly),
             "deploy/hal9000/go2rtc.task.xml introuvable");
    const QByteArray taskBytes = taskFile.readAll();
    QXmlStreamReader xml(taskBytes);
    while (!xml.atEnd())
        xml.readNext();
    QVERIFY2(!xml.hasError(), qPrintable(xml.errorString()));

    const QString task = QString::fromUtf8(taskBytes);
    QVERIFY(task.contains(QStringLiteral("<URI>\\go2rtc</URI>")));
    QVERIFY(task.contains(QStringLiteral("__EXO_USER__")));
    QVERIFY(task.contains(QStringLiteral("__GO2RTC_EXE__")));
    QVERIFY(task.contains(QStringLiteral("__GO2RTC_CONFIG__")));
    QVERIFY(task.contains(QStringLiteral(
        "-config &quot;__GO2RTC_CONFIG__&quot;")));
}

void TestApiMediaGateway::cycleFluxEtWebRtcSansFuite()
{
    FakeGateway gateway;
    QVERIFY(gateway.start());
    MediaGatewayClient client(
        QUrl(QStringLiteral("http://127.0.0.1:%1/").arg(gateway.port())));
    QCOMPARE(client.baseUrl(),
             QUrl(QStringLiteral("http://127.0.0.1:%1").arg(gateway.port())));
    QCOMPARE(client.requestTimeoutMs(), MediaGatewayClient::kDefaultTimeoutMs);

    LogCaptureGuard capture;
    const QString source = QStringLiteral(
        "rtsp://admin:secret@192.168.1.50:554/stream1?channel=1");
    QString version;
    QString error = QStringLiteral("a effacer");
    QVERIFY(client.probe(&version, &error));
    QCOMPARE(version, QStringLiteral("1.9.13"));
    QVERIFY(error.isEmpty());
    QCOMPARE(gateway.requests.last().method, QByteArrayLiteral("GET"));
    QCOMPARE(gateway.requests.last().path, QStringLiteral("/api"));

    // Le corps de succes contient une URL source : il doit etre ignore.
    gateway.putBody = QByteArrayLiteral(
        "{\"url\":\"rtsp://admin:secret@192.168.1.50:554/stream1\"}");
    QVERIFY(client.createStream(QStringLiteral("cam-salon"), source, &error));
    QVERIFY(error.isEmpty());
    QCOMPARE(gateway.requests.last().method, QByteArrayLiteral("PUT"));
    QCOMPARE(gateway.requests.last().path, QStringLiteral("/api/streams"));
    QCOMPARE(gateway.requests.last().src, source);
    QCOMPARE(gateway.requests.last().name, QStringLiteral("cam-salon"));

    const QUrl webrtc = client.webRtcUrl(QStringLiteral("cam-salon"));
    QVERIFY(webrtc.isValid());
    QCOMPARE(webrtc.path(), QStringLiteral("/api/webrtc"));
    QCOMPARE(QUrlQuery(webrtc).queryItemValue(QStringLiteral("src")),
             QStringLiteral("cam-salon"));
    QVERIFY(!leaksSecret(webrtc.toString()));
    QVERIFY(!client.webRtcUrl(QStringLiteral("bad name")).isValid());

    QVERIFY(client.deleteStream(QStringLiteral("cam-salon"), &error));
    QVERIFY(error.isEmpty());
    QCOMPARE(gateway.requests.last().method, QByteArrayLiteral("DELETE"));
    QCOMPARE(gateway.requests.last().path, QStringLiteral("/api/streams"));
    QCOMPARE(gateway.requests.last().src, QStringLiteral("cam-salon"));

    for (const QString &message : g_logMessages)
        QVERIFY2(!leaksSecret(message), qPrintable(message));
}

void TestApiMediaGateway::erreursHttpEtValidationSansFuite()
{
    FakeGateway gateway;
    QVERIFY(gateway.start());
    MediaGatewayClient client(
        QUrl(QStringLiteral("http://127.0.0.1:%1").arg(gateway.port())));

    LogCaptureGuard capture;
    const QString source =
        QStringLiteral("rtsp://admin:secret@192.168.1.50:554/stream1");
    QString error;

    gateway.putStatus = 400;
    gateway.putBody =
        QByteArrayLiteral("{\"error\":\"rtsp://admin:secret@192.168.1.50\"}");
    QVERIFY(!client.createStream(QStringLiteral("cam-salon"), source, &error));
    QVERIFY(error.contains(QStringLiteral("HTTP 400")));
    QVERIFY(!leaksSecret(error));

    const int requestCount = gateway.requests.size();
    QVERIFY(!client.createStream(QStringLiteral("bad name"), source, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!leaksSecret(error));
    QCOMPARE(gateway.requests.size(), requestCount);

    QVERIFY(!client.createStream(QStringLiteral("cam-salon"),
                                 QStringLiteral("  "), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!leaksSecret(error));
    QCOMPARE(gateway.requests.size(), requestCount);

    QVERIFY(!client.deleteStream(QStringLiteral("bad/name"), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!leaksSecret(error));
    QCOMPARE(gateway.requests.size(), requestCount);

    // Une redirection ne doit pas etre suivie avec la query sourceUrl.
    gateway.putStatus = 302;
    gateway.putBody =
        QByteArrayLiteral("{\"error\":\"rtsp://admin:secret@host\"}");
    gateway.putLocation = QByteArrayLiteral("http://127.0.0.1:") +
        QByteArray::number(gateway.port()) + QByteArrayLiteral("/redirected");
    const int beforeRedirect = gateway.requests.size();
    QVERIFY(!client.createStream(QStringLiteral("cam-salon"), source, &error));
    QVERIFY(error.contains(QStringLiteral("HTTP 302")));
    QVERIFY(!leaksSecret(error));
    QCOMPARE(gateway.requests.size(), beforeRedirect + 1);

    gateway.apiStatus = 500;
    gateway.apiBody = QByteArrayLiteral("rtsp://admin:secret@host");
    QString version;
    QVERIFY(!client.probe(&version, &error));
    QVERIFY(error.contains(QStringLiteral("HTTP 500")));
    QVERIFY(!leaksSecret(error));

    gateway.apiStatus = 200;
    gateway.apiBody = QByteArrayLiteral("{\"x\":\"rtsp://admin:secret@host\"}");
    QVERIFY(!client.probe(&version, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!leaksSecret(error));

    for (const QString &message : g_logMessages)
        QVERIFY2(!leaksSecret(message), qPrintable(message));
}

void TestApiMediaGateway::passerelleInjoignableEtDelaiDepasse()
{
    const quint16 closedPort = freePort();
    QVERIFY(closedPort != 0);
    MediaGatewayClient unavailable(
        QUrl(QStringLiteral("http://127.0.0.1:%1").arg(closedPort)));
    unavailable.setRequestTimeoutMs(500);

    QString error;
    QVERIFY(!unavailable.probe(nullptr, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!error.contains(QStringLiteral("127.0.0.1")));

    FakeGateway gateway;
    QVERIFY(gateway.start());
    gateway.delayMs = 1500;
    MediaGatewayClient slow(
        QUrl(QStringLiteral("http://127.0.0.1:%1").arg(gateway.port())));
    slow.setRequestTimeoutMs(80);
    QElapsedTimer timer;
    timer.start();
    QVERIFY(!slow.probe(nullptr, &error));
    QVERIFY(timer.elapsed() < 1000);
    QVERIFY(error.contains(QStringLiteral("délai")));
    QVERIFY(!error.contains(QStringLiteral("127.0.0.1")));
}

QTEST_MAIN(TestApiMediaGateway)
#include "test_api_media_gateway.moc"
