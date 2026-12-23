#include "ApiModule.h"
#include "AssistantController.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "SpeechBridge.h"
#include "TokenStore.h"
#include "VoiceAudioStore.h"
#include "VoiceSessionManager.h"
#include "VoiceSpeechBackend.h"
#include "VoiceWsHandler.h"
#include "WsHub.h"
#include "WsTicketStore.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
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
#include <QWebSocketProtocol>
#include <QWebSocketServer>
#include <QtTest/QtTest>

#include <functional>

// ═══════════════════════════════════════════════════════
//  test_api_voice_ws — T-33 : WebSocket voix.
//  Couvre VX-02, VX-03, VX-04, VX-05, VX-06, VX-08,
//  VX-09, VX-11, VX-12, voice.cancel, la réponse audio
//  (GET /api/v1/voice/audio/{audioId}, propriétaire et
//  expiration 60 s), le backend de parole absent, et un
//  flux STT/TTS simulé de bout en bout avec reconnexion,
//  expiration de la session voix et reconnexion avec une
//  nouvelle session et un nouveau ticket.
// ═══════════════════════════════════════════════════════

namespace {

struct HttpResult {
    int status = 0;
    QByteArray raw;
    QJsonObject json;
    QByteArray contentType;
};

using Headers = QList<QPair<QByteArray, QByteArray>>;

Headers bearerHeaders(const QString &token, bool json = false)
{
    Headers headers = { { QByteArrayLiteral("Authorization"),
                          QByteArrayLiteral("Bearer ") + token.toLatin1() } };
    if (json)
        headers.append({ QByteArrayLiteral("Content-Type"),
                         QByteArrayLiteral("application/json") });
    return headers;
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
        result.status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        result.contentType = reply->rawHeader("Content-Type");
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

QByteArray jsonBody(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

bool waitFor(const std::function<bool()> &predicate, int timeoutMs = 3000)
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

QJsonObject validVoiceBody()
{
    return QJsonObject{ { QStringLiteral("deviceName"), QStringLiteral("Platine entrée") },
                        { QStringLiteral("language"), QStringLiteral("fr-FR") },
                        { QStringLiteral("mode"), QStringLiteral("push_to_talk") } };
}

QVector<QByteArray> realOpusPackets()
{
    static const char *const kHexPackets[] = {
        "788288a6f3b171bd0000025c80df247e1ba99dd7f00f28b755523c6039587cef4c90e75632e781f095cea267b327dd51d98acb6e7ee67376d1f622f8c55e9dfe8c3ffd6f9a1db80c4766531cd3d038eda11bf1a4fb6bb732c154dd41e49b910f9e8cbeb45320b6df7ea8cfe7a35e346e89b8",
        "78a5d0e1e7fc954d4aa08be50939fbb56959eb74f2774003518267b8cc14ab08c7f892e07cb0eb059d54670710462bccb22defaf1fc18d51f5e369410672778d649745a5747d5e25",
        "789c93df732dd233551bf7b2515b705d45ac1c175c63468b99218771f538e0df7f29e58365bc242e3062ce20c86995eeade53a15a129febf363e068bea62156ec15d60d480ec37f5b28da6c3e398a9c4",
        "789c93df732dd22dedd744ef146fc9f2f4f4469fd6606de0b5761bf4d5b82fe2392f8a429eea7ac91a05cf1c0e3a6c645642f139c2c6435d053d3573ea89e692b72b570a0e14a15f4f7d24bb",
        "789c93df759cfc4933bfa5f4c373ca08c70ddad5230d028414d94b999b88ffedaba68293f93ef355354b7a6a10f53bfe18163be925abe091c0703ec4d7c54f6d0a4eb4d2fd6685a94cba2f4916aebb",
        "789c93df75984a8304534fdcf852cda10821d847d7585c4f590168d56336ad24c33408270ee8473865ac4400ad75397badff687b8faf4682cd06e7ce1046f1cb72bb283221b5eebc",
        "78066ec760a9644d7724d02e28722fc938ff734291a3377ea67da43c35e56a9c71eacc2ab3c3f4aa845acae5914836269d688a801373b87ce2cdc2",
    };
    QVector<QByteArray> packets;
    for (const char *hex : kHexPackets)
        packets.append(QByteArray::fromHex(hex));
    return packets;
}

// Client WebSocket voix : collecte les messages JSON et la fermeture.
struct WsClient {
    QWebSocket socket;
    QList<QJsonObject> messages;
    bool connected = false;
    bool disconnected = false;
    int closeCode = 0;
    QString closeReason;
    QString lastError;

    WsClient()
    {
        QObject::connect(&socket, &QWebSocket::connected, &socket,
                         [this]() { connected = true; });
        QObject::connect(&socket, &QWebSocket::disconnected, &socket, [this]() {
            disconnected = true;
            closeCode = static_cast<int>(socket.closeCode());
            closeReason = socket.closeReason();
        });
        QObject::connect(&socket, &QWebSocket::errorOccurred, &socket,
                         [this](QAbstractSocket::SocketError) { lastError = socket.errorString(); });
        QObject::connect(&socket, &QWebSocket::textMessageReceived, &socket,
                         [this](const QString &text) {
                             const QJsonDocument document =
                                 QJsonDocument::fromJson(text.toUtf8());
                             if (document.isObject())
                                 messages.append(document.object());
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

    void sendText(const QString &text)
    {
        socket.sendTextMessage(text);
    }

    void sendJson(const QJsonObject &object)
    {
        socket.sendTextMessage(
            QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    }

    void sendBinary(const QByteArray &frame)
    {
        socket.sendBinaryMessage(frame);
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

    QList<QJsonObject> allOfType(const QString &type) const
    {
        QList<QJsonObject> result;
        for (const QJsonObject &message : messages) {
            if (message.value(QStringLiteral("type")).toString() == type)
                result.append(message);
        }
        return result;
    }

    QJsonObject messageOfType(const QString &type, int index = 0) const
    {
        const QList<QJsonObject> list = allOfType(type);
        return index >= 0 && index < list.size() ? list.at(index) : QJsonObject();
    }

    int indexOfType(const QString &type) const
    {
        for (int index = 0; index < messages.size(); ++index) {
            if (messages.at(index).value(QStringLiteral("type")).toString() == type)
                return index;
        }
        return -1;
    }
};

struct FakeSpeech {
    int startCalls = 0;
    int stopCalls = 0;
    int cancelCalls = 0;
    QList<QByteArray> pushed;
    QStringList asked;
    QStringList synthesized;

    SpeechBridge::Backend backend()
    {
        SpeechBridge::Backend b;
        b.startListening = [this](const QString &) {
            ++startCalls;
            return true;
        };
        b.pushAudio = [this](const QString &, const QByteArray &frame) {
            pushed.append(frame);
            return true;
        };
        b.stopListening = [this](const QString &) {
            ++stopCalls;
            return true;
        };
        b.cancelListening = [this](const QString &) {
            ++cancelCalls;
            return true;
        };
        b.askAssistant = [this](const QString &, const QString &text) {
            asked.append(text);
            return true;
        };
        b.synthesize = [this](const QString &, const QString &text) {
            synthesized.append(text);
            return true;
        };
        return b;
    }
};

QByteArray simulatedWav(const QString &text)
{
    QByteArray wav;
    wav.append(QByteArrayLiteral("RIFF"));
    wav.append(QByteArray(4, '\0'));
    wav.append(QByteArrayLiteral("WAVEfmt "));
    wav.append(text.toUtf8());
    return wav;
}

// Faux pipeline STT, assistant et TTS asynchrone : le résultat de chaque
// étape arrive par un signal du SpeechBridge, comme un vrai service.
struct SimulatedSpeech {
    enum class FailureMode {
        None,
        UnavailableOnStart,
        CutDuringCapture,
    };

    SpeechBridge *bridge = nullptr;
    FailureMode failureMode = FailureMode::None;
    QString failureMessage = QStringLiteral("Service de reconnaissance vocale indisponible");
    bool failureScheduled = false;
    int startCalls = 0;
    int stopCalls = 0;
    int cancelCalls = 0;
    int askCalls = 0;
    int synthCalls = 0;
    QList<QByteArray> frames;
    QStringList asked;
    QStringList synthesized;
    QString transcript = QStringLiteral("allume la lumière du salon");
    QString replyText = QStringLiteral("C'est fait.");
    QString conversationId = QStringLiteral("conv_sim_01");

    explicit SimulatedSpeech(SpeechBridge *speechBridge)
        : bridge(speechBridge)
    {
    }

    void scheduleFailure(const QString &voiceSessionId)
    {
        if (failureScheduled || failureMode == FailureMode::None)
            return;
        failureScheduled = true;
        QTimer::singleShot(10, bridge, [this, voiceSessionId]() {
            emit bridge->errorOccurred(voiceSessionId,
                                       QStringLiteral("subsystem_unavailable"),
                                       failureMessage);
        });
    }

    SpeechBridge::Backend backend()
    {
        SpeechBridge::Backend b;
        b.startListening = [this](const QString &voiceSessionId) {
            ++startCalls;
            frames.clear();
            failureScheduled = false;
            if (failureMode == FailureMode::UnavailableOnStart)
                scheduleFailure(voiceSessionId);
            return true;
        };
        b.pushAudio = [this](const QString &voiceSessionId, const QByteArray &frame) {
            frames.append(frame);
            if (failureMode == FailureMode::CutDuringCapture)
                scheduleFailure(voiceSessionId);
            if (frames.size() == 2) {
                const QString partial = transcript.left(12) + QStringLiteral("...");
                QTimer::singleShot(10, bridge,
                                   [bridge = bridge, voiceSessionId, partial]() {
                                       bridge->partial(voiceSessionId, partial);
                                   });
            }
            return true;
        };
        b.stopListening = [this](const QString &voiceSessionId) {
            ++stopCalls;
            QTimer::singleShot(15, bridge,
                               [bridge = bridge, voiceSessionId, text = transcript]() {
                                   bridge->finalText(voiceSessionId, text);
                               });
            return true;
        };
        b.cancelListening = [this](const QString &) {
            ++cancelCalls;
            frames.clear();
            return true;
        };
        b.askAssistant = [this](const QString &voiceSessionId, const QString &text) {
            ++askCalls;
            asked.append(text);
            QTimer::singleShot(15, bridge,
                               [bridge = bridge, voiceSessionId,
                                reply = replyText, conversation = conversationId]() {
                                   bridge->replyReceived(voiceSessionId, reply, conversation);
                               });
            return true;
        };
        b.synthesize = [this](const QString &voiceSessionId, const QString &text) {
            ++synthCalls;
            synthesized.append(text);
            const QByteArray wav = simulatedWav(text);
            QTimer::singleShot(15, bridge,
                               [bridge = bridge, voiceSessionId, wav]() {
                                   bridge->audioReady(voiceSessionId, wav);
                               });
            return true;
        };
        return b;
    }
};

// Faux serveur STT : ferme la première capture après "start", puis renvoie
// un final aux captures suivantes.
class FakeSttServer : public QObject
{
public:
    explicit FakeSttServer(QObject *parent = nullptr)
        : QObject(parent)
    {
        m_server = new QWebSocketServer(QStringLiteral("fake-stt"),
                                        QWebSocketServer::NonSecureMode, this);
        connect(m_server, &QWebSocketServer::newConnection, this, [this]() {
            while (QWebSocket *socket = m_server->nextPendingConnection()) {
                connect(socket, &QWebSocket::textMessageReceived, this,
                        [this, socket](const QString &message) {
                            const QJsonDocument document =
                                QJsonDocument::fromJson(message.toUtf8());
                            if (!document.isObject())
                                return;
                            const QJsonObject object = document.object();
                            const QString type = object.value(QStringLiteral("type")).toString();
                            if (type == QLatin1String("start")) {
                                ++startCount;
                                if (startCount == 1) {
                                    QTimer::singleShot(10, socket, [socket]() {
                                        socket->close(QWebSocketProtocol::CloseCodeGoingAway,
                                                      QStringLiteral("panne test"));
                                    });
                                }
                            } else if (type == QLatin1String("end")) {
                                ++endCount;
                                sendJson(socket, QJsonObject{
                                    { QStringLiteral("type"), QStringLiteral("final") },
                                    { QStringLiteral("text"), finalText },
                                });
                            }
                        });
            }
        });
    }

    bool listen()
    {
        return m_server->listen(QHostAddress::LocalHost, 0);
    }

    QUrl url() const
    {
        return QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(m_server->serverPort()));
    }

    int startCount = 0;
    int endCount = 0;
    QString finalText = QStringLiteral("allume la lumière du salon");

private:
    static void sendJson(QWebSocket *socket, const QJsonObject &object)
    {
        socket->sendTextMessage(
            QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    }

    QWebSocketServer *m_server = nullptr;
};

// Faux serveur TTS : protocole minimal de services/xtts/server_ws.py.
class FakeTtsServer : public QObject
{
public:
    explicit FakeTtsServer(QObject *parent = nullptr)
        : QObject(parent)
    {
        m_server = new QWebSocketServer(QStringLiteral("fake-tts"),
                                        QWebSocketServer::NonSecureMode, this);
        connect(m_server, &QWebSocketServer::newConnection, this, [this]() {
            while (QWebSocket *socket = m_server->nextPendingConnection()) {
                sendJson(socket, QJsonObject{
                    { QStringLiteral("type"), QStringLiteral("ready") },
                    { QStringLiteral("sample_rate"), 24000 },
                    { QStringLiteral("backend"), QStringLiteral("fake-xtts") },
                });
                connect(socket, &QWebSocket::textMessageReceived, this,
                        [this, socket](const QString &message) {
                            const QJsonDocument document =
                                QJsonDocument::fromJson(message.toUtf8());
                            if (!document.isObject())
                                return;
                            const QJsonObject object = document.object();
                            if (object.value(QStringLiteral("type")).toString()
                                != QLatin1String("synthesize")) {
                                return;
                            }
                            ++synthCount;
                            sendJson(socket, QJsonObject{
                                { QStringLiteral("type"), QStringLiteral("start") },
                                { QStringLiteral("text"),
                                  object.value(QStringLiteral("text")).toString() },
                            });
                            socket->sendBinaryMessage(pcm.left(pcm.size() / 2));
                            socket->sendBinaryMessage(pcm.mid(pcm.size() / 2));
                            sendJson(socket, QJsonObject{
                                { QStringLiteral("type"), QStringLiteral("end") },
                                { QStringLiteral("duration"), 0.02 },
                                { QStringLiteral("total_ms"), 5 },
                            });
                        });
            }
        });
    }

    bool listen()
    {
        return m_server->listen(QHostAddress::LocalHost, 0);
    }

    QUrl url() const
    {
        return QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(m_server->serverPort()));
    }

    int synthCount = 0;
    QByteArray pcm = QByteArray(960, '\0');

private:
    static void sendJson(QWebSocket *socket, const QJsonObject &object)
    {
        socket->sendTextMessage(
            QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    }

    QWebSocketServer *m_server = nullptr;
};

struct FakeVoiceAssistant {
    AssistantBackend backend;
    QString answer = QStringLiteral("C'est fait.");

    FakeVoiceAssistant()
    {
        backend.sendWithOptions = [this](const QString &, bool) {
            QTimer::singleShot(5, &backend, [this]() {
                emit backend.responseReceived(answer);
            });
            return true;
        };
    }
};

struct VoiceServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString configPath;

    QString panelToken;
    QString panelTokenId;
    QString otherPanelToken;
    QString panelLectureToken;
    QString adminToken;

    ~VoiceServer() { module.stop(); }

    bool issue(const QString &name,
               const QString &type,
               const QString &role,
               const QString &deviceId,
               QString *token,
               QString *tokenId)
    {
        const TokenStore::IssueResult issued = module.tokenStore()->issueToken(
            name, type, role, deviceId);
        if (!issued.ok)
            return false;
        *token = issued.plainToken;
        if (tokenId)
            *tokenId = issued.token.tokenId;
        return true;
    }

    bool start()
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
        storage.insert(QStringLiteral("layoutsFile"),
                       temp.filePath(QStringLiteral("layouts.json")));
        storage.insert(QStringLiteral("groupsFile"),
                       temp.filePath(QStringLiteral("groups.json")));
        storage.insert(QStringLiteral("macrosFile"),
                       temp.filePath(QStringLiteral("macros.json")));
        storage.insert(QStringLiteral("tokensFile"),
                       temp.filePath(QStringLiteral("tokens.json")));
        root.insert(QStringLiteral("storage"), storage);
        configPath = temp.filePath(QStringLiteral("api.json"));
        if (!JsonFileStore::writeObject(configPath, root, &error))
            return false;

        module.setServiceRegistry(&registry);
        if (!module.start(configPath) || module.port() != port)
            return false;

        return issue(QStringLiteral("Platine entrée"), QStringLiteral("panel"),
                     QStringLiteral("pilotage"), QStringLiteral("voice-ws-panel-01"),
                     &panelToken, &panelTokenId)
            && issue(QStringLiteral("Platine salon"), QStringLiteral("panel"),
                     QStringLiteral("pilotage"), QStringLiteral("voice-ws-panel-02"),
                     &otherPanelToken, nullptr)
            && issue(QStringLiteral("Platine lecture"), QStringLiteral("panel"),
                     QStringLiteral("lecture"), QStringLiteral("voice-ws-panel-03"),
                     &panelLectureToken, nullptr)
            && issue(QStringLiteral("PC admin"), QStringLiteral("desktop"),
                     QStringLiteral("administration"), QStringLiteral("voice-ws-admin-01"),
                     &adminToken, nullptr);
    }

    HttpResult post(const QString &path,
                    const QString &token,
                    const QJsonObject &body)
    {
        return httpRequest(port, QByteArrayLiteral("POST"), path,
                           jsonBody(body), bearerHeaders(token, true));
    }

    HttpResult get(const QString &path, const QString &token)
    {
        return httpRequest(port, QByteArrayLiteral("GET"), path, QByteArray(),
                           bearerHeaders(token));
    }

    HttpResult del(const QString &path, const QString &token)
    {
        return httpRequest(port, QByteArrayLiteral("DELETE"), path, QByteArray(),
                           bearerHeaders(token));
    }
};

struct SessionInfo {
    QString voiceSessionId;
    QString ticket;
};

struct VoiceEnv {
    QDateTime clock = QDateTime::fromString(
        QStringLiteral("2026-12-23T11:00:00Z"), Qt::ISODate).toUTC();
    FakeSpeech speech;
    VoiceServer server;

    bool start(bool withBackend = true)
    {
        if (!server.start())
            return false;
        server.module.voiceSessionManager()->setClock([this]() { return clock; });
        server.module.wsHub()->setClock([this]() { return clock; });
        server.module.voiceWsHandler()->setClock([this]() { return clock; });
        server.module.voiceAudioStore()->setClock([this]() { return clock; });
        if (withBackend)
            server.module.speechBridge()->setBackend(speech.backend());
        return true;
    }

    bool openSession(SessionInfo *info, const QString &token)
    {
        const HttpResult created = server.post(
            QStringLiteral("/api/v1/voice/sessions"), token, validVoiceBody());
        if (created.status != 201)
            return false;
        info->voiceSessionId =
            created.json.value(QStringLiteral("voiceSessionId")).toString();
        const QUrl wsUrl(created.json.value(QStringLiteral("wsUrl")).toString());
        const QUrlQuery query(wsUrl);
        info->ticket = query.queryItemValue(QStringLiteral("ticket"),
                                             QUrl::FullyDecoded);
        return !info->voiceSessionId.isEmpty() && !info->ticket.isEmpty();
    }

    bool openVoice(const SessionInfo &info, WsClient &client)
    {
        client.open(server.port, QStringLiteral("/api/v1/voice/ws"), info.ticket);
        return client.waitConnected();
    }

    QString sessionPath(const QString &voiceSessionId) const
    {
        return QStringLiteral("/api/v1/voice/sessions/") + voiceSessionId;
    }
};

void startVoice(WsClient &client)
{
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("voice.start") } });
}

// Joue un tour complet (voice.start, deux trames, voice.stop) et attend
// voice.ended.
bool runSimulatedTurn(WsClient &client)
{
    const int startedBefore = client.countOfType(QStringLiteral("voice.started"));
    const int partialBefore = client.countOfType(QStringLiteral("voice.partial"));
    const int endedBefore = client.countOfType(QStringLiteral("voice.ended"));
    startVoice(client);
    if (!waitFor([&client, startedBefore]() {
            return client.countOfType(QStringLiteral("voice.started")) > startedBefore;
        })) {
        return false;
    }
    client.sendBinary(QByteArrayLiteral("opus-1"));
    client.sendBinary(QByteArrayLiteral("opus-2"));
    if (!waitFor([&client, partialBefore]() {
            return client.countOfType(QStringLiteral("voice.partial")) > partialBefore;
        })) {
        return false;
    }
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("voice.stop") } });
    return waitFor([&client, endedBefore]() {
        return client.countOfType(QStringLiteral("voice.ended")) > endedBefore;
    });
}

} // namespace

class TestApiVoiceWs : public QObject
{
    Q_OBJECT

private slots:
    void testVX02BinaryWithoutStartAndPing();
    void testVX03StartStopFullPipeline();
    void testVX04MicroCutAfterStop();
    void testVX05MaxDuration30s();
    void testVX06DeleteSessionDuringListening();
    void testVX08OversizedFrame();
    void testVX09SilenceAndEmptyFinal();
    void testVoiceCancel();
    void testVX11ExpiredTicket();
    void testVX12TokenRevokedDuringVoice();
    void testBackendUnavailable();
    void testRealVoiceBackendSttCutEndsSession();
    void testSttFailureEndsSessionCleanly();
    void testEndToEndSpeechReconnectAndExpiry();
    void testReconnectWithNewSessionAfterExpiry();
    void testTwoPanelsSimultaneousCapture();
};

void TestApiVoiceWs::testVX02BinaryWithoutStartAndPing()
{
    VoiceEnv env;
    QVERIFY(env.start());
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));

    WsClient client;
    QVERIFY(env.openVoice(session, client));

    // Ping client -> pong enveloppe {ts, type, data}.
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("ping") },
                                 { QStringLiteral("id"), 3 } });
    QVERIFY(waitFor([&client]() { return client.countOfType(QStringLiteral("pong")) == 1; }));
    const QJsonObject pong = client.messageOfType(QStringLiteral("pong"));
    QVERIFY(isIsoDate(pong.value(QStringLiteral("ts")).toString()));
    QCOMPARE(pong.value(QStringLiteral("type")).toString(), QStringLiteral("pong"));
    QCOMPARE(pong.value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("id")).toInt(), 3);

    // VX-02 : trame binaire sans voice.start -> refus, aucun envoi au STT.
    client.sendBinary(QByteArrayLiteral("opus-frame"));
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 1;
    }));
    const QJsonObject error = client.messageOfType(QStringLiteral("voice.error"));
    QVERIFY(isIsoDate(error.value(QStringLiteral("ts")).toString()));
    QCOMPARE(error.value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("validation_failed"));
    QCOMPARE(env.speech.startCalls, 0);
    QCOMPARE(env.speech.pushed.size(), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.started")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.ended")), 0);
}

void TestApiVoiceWs::testVX03StartStopFullPipeline()
{
    VoiceEnv env;
    QVERIFY(env.start());
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));

    WsClient client;
    QVERIFY(env.openVoice(session, client));

    startVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1;
    }));
    const QJsonObject started = client.messageOfType(QStringLiteral("voice.started"));
    QVERIFY(isIsoDate(started.value(QStringLiteral("ts")).toString()));
    QCOMPARE(started.value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("voiceSessionId")).toString(),
             session.voiceSessionId);
    QVERIFY(isIsoDate(started.value(QStringLiteral("data")).toObject()
                        .value(QStringLiteral("ts")).toString()));
    QCOMPARE(env.speech.startCalls, 1);

    const QByteArray frame1 = QByteArrayLiteral("opus-paquet-1");
    const QByteArray frame2 = QByteArrayLiteral("opus-paquet-2");
    client.sendBinary(frame1);
    client.sendBinary(frame2);
    QVERIFY(waitFor([&env]() { return env.speech.pushed.size() == 2; }));
    QCOMPARE(env.speech.pushed.at(0), frame1);
    QCOMPARE(env.speech.pushed.at(1), frame2);

    env.server.module.speechBridge()->partial(session.voiceSessionId,
                                              QStringLiteral("allume la lu..."));
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.partial")) == 1;
    }));
    QCOMPARE(client.messageOfType(QStringLiteral("voice.partial"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("text")).toString(),
             QStringLiteral("allume la lu..."));

    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("voice.stop") } });
    QVERIFY(waitFor([&env]() { return env.speech.stopCalls == 1; }));

    env.server.module.speechBridge()->finalText(
        session.voiceSessionId, QStringLiteral("allume la lumière du salon"));
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.final")) == 1;
    }));
    QCOMPARE(client.messageOfType(QStringLiteral("voice.final"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("text")).toString(),
             QStringLiteral("allume la lumière du salon"));
    QCOMPARE(env.speech.asked, QStringList{ QStringLiteral("allume la lumière du salon") });

    env.server.module.speechBridge()->replyReceived(
        session.voiceSessionId, QStringLiteral("C'est fait."),
        QStringLiteral("conv_01J9Z8V2"));
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.reply")) == 1;
    }));
    const QJsonObject replyData = client.messageOfType(QStringLiteral("voice.reply"))
                                      .value(QStringLiteral("data")).toObject();
    QCOMPARE(replyData.value(QStringLiteral("text")).toString(),
             QStringLiteral("C'est fait."));
    QCOMPARE(replyData.value(QStringLiteral("conversationId")).toString(),
             QStringLiteral("conv_01J9Z8V2"));
    QCOMPARE(env.speech.synthesized, QStringList{ QStringLiteral("C'est fait.") });

    const QByteArray wav = QByteArrayLiteral("RIFF\x24\x00\x00\x00WAVEfmt ");
    env.server.module.speechBridge()->audioReady(session.voiceSessionId, wav);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.audio")) == 1
            && client.countOfType(QStringLiteral("voice.ended")) == 1;
    }));

    const QJsonObject audioData = client.messageOfType(QStringLiteral("voice.audio"))
                                      .value(QStringLiteral("data")).toObject();
    const QString audioId = audioData.value(QStringLiteral("audioId")).toString();
    QVERIFY(audioId.startsWith(QStringLiteral("audio_")));
    QCOMPARE(audioData.value(QStringLiteral("url")).toString(),
             QStringLiteral("/api/v1/voice/audio/") + audioId);
    QVERIFY(isIsoDate(audioData.value(QStringLiteral("expiresAt")).toString()));
    QCOMPARE(client.messageOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("released"));

    // Ordre des événements.
    QVERIFY(client.indexOfType(QStringLiteral("voice.started"))
            < client.indexOfType(QStringLiteral("voice.partial")));
    QVERIFY(client.indexOfType(QStringLiteral("voice.partial"))
            < client.indexOfType(QStringLiteral("voice.final")));
    QVERIFY(client.indexOfType(QStringLiteral("voice.final"))
            < client.indexOfType(QStringLiteral("voice.reply")));
    QVERIFY(client.indexOfType(QStringLiteral("voice.reply"))
            < client.indexOfType(QStringLiteral("voice.audio")));
    QVERIFY(client.indexOfType(QStringLiteral("voice.audio"))
            < client.indexOfType(QStringLiteral("voice.ended")));
    QCOMPARE(client.countOfType(QStringLiteral("voice.error")), 0);

    // GET /api/v1/voice/audio/{audioId} : jeton propriétaire, audio/wav.
    const QString audioPath = QStringLiteral("/api/v1/voice/audio/") + audioId;
    const HttpResult audio = env.server.get(audioPath, env.server.panelToken);
    QCOMPARE(audio.status, 200);
    QVERIFY(audio.contentType.contains("audio/wav"));
    QCOMPARE(audio.raw, wav);

    // Un autre jeton de platine (pilotage) n'a pas accès au fichier.
    const HttpResult foreign = env.server.get(audioPath, env.server.otherPanelToken);
    QCOMPARE(foreign.status, 404);
    QCOMPARE(errorCode(foreign.json), QStringLiteral("not_found"));

    // Un jeton lecture est refusé par le routeur.
    const HttpResult lecture = env.server.get(audioPath, env.server.panelLectureToken);
    QCOMPARE(lecture.status, 403);
    QCOMPARE(errorCode(lecture.json), QStringLiteral("forbidden"));

    // Inconnu.
    QCOMPARE(env.server.get(QStringLiteral("/api/v1/voice/audio/audio_inconnu"),
                            env.server.panelToken).status,
             404);

    // La session est revenue à l'état idle.
    const HttpResult state = env.server.get(
        env.sessionPath(session.voiceSessionId), env.server.panelToken);
    QCOMPARE(state.status, 200);
    QCOMPARE(state.json.value(QStringLiteral("state")).toString(),
             QStringLiteral("idle"));

    // VX-13 : le fichier est supprimé au plus 60 s après la session.
    env.clock = env.clock.addSecs(61);
    const HttpResult expired = env.server.get(audioPath, env.server.panelToken);
    QCOMPARE(expired.status, 404);
    QCOMPARE(errorCode(expired.json), QStringLiteral("not_found"));
}

void TestApiVoiceWs::testVX04MicroCutAfterStop()
{
    VoiceEnv env;
    QVERIFY(env.start());
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));

    WsClient client;
    QVERIFY(env.openVoice(session, client));
    startVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1;
    }));
    client.sendBinary(QByteArrayLiteral("opus-1"));
    QVERIFY(waitFor([&env]() { return env.speech.pushed.size() == 1; }));

    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("voice.stop") } });
    QVERIFY(waitFor([&env]() { return env.speech.stopCalls == 1; }));

    // Final vide : silence reconnu, aucune commande.
    env.server.module.speechBridge()->finalText(session.voiceSessionId, QString());
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.ended")) == 1;
    }));
    QCOMPARE(client.messageOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("no_speech"));
    QVERIFY(env.speech.asked.isEmpty());

    // VX-04 : plus aucune trame acceptée avant un nouveau voice.start.
    client.sendBinary(QByteArrayLiteral("opus-apres-stop"));
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 1;
    }));
    QCOMPARE(client.messageOfType(QStringLiteral("voice.error"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("validation_failed"));
    QCOMPARE(env.speech.pushed.size(), 1);

    // Un nouveau voice.start réouvre la capture.
    startVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.started")) == 2;
    }));
    client.sendBinary(QByteArrayLiteral("opus-2"));
    QVERIFY(waitFor([&env]() { return env.speech.pushed.size() == 2; }));
    QCOMPARE(env.speech.pushed.at(1), QByteArrayLiteral("opus-2"));
}

void TestApiVoiceWs::testVX05MaxDuration30s()
{
    VoiceEnv env;
    QVERIFY(env.start());
    env.server.module.voiceWsHandler()->setMaxUtteranceMs(80);
    QCOMPARE(env.server.module.voiceWsHandler()->maxUtteranceMs(), 80);
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));

    WsClient client;
    QVERIFY(env.openVoice(session, client));
    startVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1;
    }));
    client.sendBinary(QByteArrayLiteral("opus-long"));
    QVERIFY(waitFor([&env]() { return env.speech.pushed.size() == 1; }));

    // VX-05 : coupure automatique, voice.ended max_duration, aucune commande.
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.ended")) == 1;
    }, 2000));
    QCOMPARE(client.messageOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("max_duration"));
    QVERIFY(env.speech.cancelCalls >= 1);
    QVERIFY(env.speech.asked.isEmpty());
    QCOMPARE(env.speech.synthesized.size(), 0);
    QCOMPARE(env.speech.pushed.size(), 1);

    // Plus aucune trame après la coupure automatique.
    client.sendBinary(QByteArrayLiteral("opus-apres-coupure"));
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 1;
    }));
    QCOMPARE(env.speech.pushed.size(), 1);
}

void TestApiVoiceWs::testVX06DeleteSessionDuringListening()
{
    VoiceEnv env;
    QVERIFY(env.start());
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));

    WsClient client;
    QVERIFY(env.openVoice(session, client));
    startVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1;
    }));
    client.sendBinary(QByteArrayLiteral("opus-1"));
    QVERIFY(waitFor([&env]() { return env.speech.pushed.size() == 1; }));

    // VX-06 : DELETE pendant l'écoute -> session arrêtée, micro libéré,
    // aucune commande exécutée.
    const HttpResult deleted =
        env.server.del(env.sessionPath(session.voiceSessionId), env.server.panelToken);
    QCOMPARE(deleted.status, 204);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.ended")) == 1;
    }));
    QCOMPARE(client.messageOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("cancelled"));
    QVERIFY(env.speech.cancelCalls >= 1);
    QVERIFY(env.speech.asked.isEmpty());
    QCOMPARE(env.speech.stopCalls, 0);

    // La session n'existe plus et le micro n'accepte plus de trame.
    QCOMPARE(env.server.get(env.sessionPath(session.voiceSessionId),
                            env.server.panelToken).status,
             404);
    client.sendBinary(QByteArrayLiteral("opus-2"));
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 1;
    }));
    QCOMPARE(env.speech.pushed.size(), 1);
}

void TestApiVoiceWs::testVX08OversizedFrame()
{
    VoiceEnv env;
    QVERIFY(env.start());
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));

    WsClient client;
    QVERIFY(env.openVoice(session, client));
    startVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1;
    }));

    // VX-08 : trame de plus de 64 Ko -> refus propre, pas de crash.
    QByteArray oversized(64 * 1024 + 1, 'x');
    client.sendBinary(oversized);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 1;
    }));
    QCOMPARE(client.messageOfType(QStringLiteral("voice.error"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("validation_failed"));
    QCOMPARE(env.speech.pushed.size(), 0);
    QVERIFY(!client.disconnected);

    // La connexion reste utilisable pour une trame valide.
    client.sendBinary(QByteArrayLiteral("opus-valide"));
    QVERIFY(waitFor([&env]() { return env.speech.pushed.size() == 1; }));
    QCOMPARE(env.speech.pushed.at(0), QByteArrayLiteral("opus-valide"));
    QVERIFY(!client.disconnected);
}

void TestApiVoiceWs::testVX09SilenceAndEmptyFinal()
{
    VoiceEnv env;
    QVERIFY(env.start());
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));

    WsClient client;
    QVERIFY(env.openVoice(session, client));

    // Aucune trame : voice.stop -> no_speech, aucune commande.
    startVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1;
    }));
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("voice.stop") } });
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.ended")) == 1;
    }));
    QCOMPARE(client.messageOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("no_speech"));
    QVERIFY(env.speech.cancelCalls >= 1);
    QCOMPARE(env.speech.stopCalls, 0);
    QVERIFY(env.speech.asked.isEmpty());

    // Final vide après des trames : no_speech, aucune commande.
    startVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.started")) == 2;
    }));
    client.sendBinary(QByteArrayLiteral("opus-1"));
    QVERIFY(waitFor([&env]() { return env.speech.pushed.size() == 1; }));
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("voice.stop") } });
    QVERIFY(waitFor([&env]() { return env.speech.stopCalls == 1; }));
    env.server.module.speechBridge()->finalText(session.voiceSessionId, QString());
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.ended")) == 2;
    }));
    QCOMPARE(client.messageOfType(QStringLiteral("voice.ended"), 1)
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("no_speech"));
    QVERIFY(env.speech.asked.isEmpty());
    QCOMPARE(env.speech.synthesized.size(), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.final")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.reply")), 0);
}

void TestApiVoiceWs::testVoiceCancel()
{
    VoiceEnv env;
    QVERIFY(env.start());
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));

    WsClient client;
    QVERIFY(env.openVoice(session, client));
    startVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1;
    }));
    client.sendBinary(QByteArrayLiteral("opus-1"));
    QVERIFY(waitFor([&env]() { return env.speech.pushed.size() == 1; }));

    // voice.cancel : annulation, micro libéré, aucune commande.
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("voice.cancel") } });
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.ended")) == 1;
    }));
    QCOMPARE(client.messageOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("cancelled"));
    QVERIFY(env.speech.cancelCalls >= 1);
    QVERIFY(env.speech.asked.isEmpty());
    QCOMPARE(env.speech.stopCalls, 0);

    // Plus aucune trame avant un nouveau voice.start.
    client.sendBinary(QByteArrayLiteral("opus-2"));
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 1;
    }));
    QCOMPARE(env.speech.pushed.size(), 1);
}

void TestApiVoiceWs::testVX11ExpiredTicket()
{
    VoiceEnv env;
    QVERIFY(env.start());
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));

    // VX-11 : ticket voix expiré avant la connexion -> fermeture 4401.
    env.clock = env.clock.addSecs(61);
    WsClient client;
    client.open(env.server.port, QStringLiteral("/api/v1/voice/ws"), session.ticket);
    QVERIFY2(client.waitDisconnected(), qPrintable(client.lastError));
    QCOMPARE(client.closeCode, 4401);
    QVERIFY(client.messages.isEmpty());
}

void TestApiVoiceWs::testVX12TokenRevokedDuringVoice()
{
    VoiceEnv env;
    QVERIFY(env.start());
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));

    WsClient client;
    QVERIFY(env.openVoice(session, client));
    startVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1;
    }));
    client.sendBinary(QByteArrayLiteral("opus-1"));
    QVERIFY(waitFor([&env]() { return env.speech.pushed.size() == 1; }));

    // VX-12 : révocation du jeton pendant l'écoute -> 4401, micro coupé.
    const HttpResult revoked = env.server.del(
        QStringLiteral("/api/v1/tokens/") + env.server.panelTokenId,
        env.server.adminToken);
    QCOMPARE(revoked.status, 204);
    QVERIFY2(client.waitDisconnected(), qPrintable(client.lastError));
    QCOMPARE(client.closeCode, 4401);
    QVERIFY(env.speech.cancelCalls >= 1);
    QVERIFY(env.speech.asked.isEmpty());
}

void TestApiVoiceWs::testBackendUnavailable()
{
    VoiceEnv env;
    QVERIFY(env.start(false));
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));

    WsClient client;
    QVERIFY(env.openVoice(session, client));
    startVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 1
            && client.countOfType(QStringLiteral("voice.ended")) == 1;
    }));
    const QJsonObject errorData = client.messageOfType(QStringLiteral("voice.error"))
                                      .value(QStringLiteral("data")).toObject();
    QCOMPARE(errorData.value(QStringLiteral("code")).toString(),
             QStringLiteral("subsystem_unavailable"));
    QVERIFY(!errorData.value(QStringLiteral("message")).toString().isEmpty());
    QCOMPARE(client.messageOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("error"));
    QCOMPARE(client.countOfType(QStringLiteral("voice.started")), 0);
}

// Le vrai VoiceSpeechBackend est branché sur le WebSocket voix ; le faux
// serveur STT ferme la première socket après "start", la session revient en
// idle, puis une seconde capture refait un tour complet.
void TestApiVoiceWs::testRealVoiceBackendSttCutEndsSession()
{
    VoiceEnv env;
    QVERIFY(env.start(false));
    FakeSttServer stt;
    FakeTtsServer tts;
    QVERIFY(stt.listen());
    QVERIFY(tts.listen());
    FakeVoiceAssistant assistant;
    VoiceSpeechBackend voiceBackend(&assistant.backend,
                                    env.server.module.speechBridge());
    voiceBackend.setSttUrl(stt.url());
    voiceBackend.setTtsUrl(tts.url());
    voiceBackend.start();

    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));
    WsClient client;
    QVERIFY(env.openVoice(session, client));
    startVoice(client);
    QVERIFY(waitFor([&stt]() { return stt.startCount == 1; }));
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 1
            && client.countOfType(QStringLiteral("voice.ended")) == 1;
    }));

    QCOMPARE(client.countOfType(QStringLiteral("voice.started")), 1);
    QCOMPARE(client.countOfType(QStringLiteral("voice.partial")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.final")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.reply")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.audio")), 0);
    const QJsonObject errorData = client.messageOfType(QStringLiteral("voice.error"))
                                      .value(QStringLiteral("data")).toObject();
    QCOMPARE(errorData.value(QStringLiteral("code")).toString(),
             QStringLiteral("subsystem_unavailable"));
    QCOMPARE(errorData.value(QStringLiteral("message")).toString(),
             QStringLiteral("Service de reconnaissance vocale indisponible"));
    QCOMPARE(client.messageOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("error"));
    QVERIFY(client.indexOfType(QStringLiteral("voice.started"))
            < client.indexOfType(QStringLiteral("voice.error")));

    // Le backend a supprimé la capture et la session est revenue en idle.
    QVERIFY(!env.server.module.speechBridge()->pushAudio(
        session.voiceSessionId, QByteArrayLiteral("opus-apres-coupure")));
    QVERIFY(!env.server.module.speechBridge()->stopListening(session.voiceSessionId));
    const HttpResult state =
        env.server.get(env.sessionPath(session.voiceSessionId), env.server.panelToken);
    QCOMPARE(state.status, 200);
    QCOMPARE(state.json.value(QStringLiteral("state")).toString(),
             QStringLiteral("idle"));
    QVERIFY(!client.disconnected);

    // Seconde capture après la coupure : le tour complet réussit.
    startVoice(client);
    QVERIFY(waitFor([&]() {
        return client.countOfType(QStringLiteral("voice.started")) == 2
            && stt.startCount == 2;
    }));
    const QVector<QByteArray> packets = realOpusPackets();
    for (const QByteArray &packet : packets)
        client.sendBinary(packet);
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("voice.stop") } });
    QVERIFY(waitFor([&]() {
        return client.countOfType(QStringLiteral("voice.final")) == 1
            && client.countOfType(QStringLiteral("voice.reply")) == 1
            && client.countOfType(QStringLiteral("voice.audio")) == 1
            && client.countOfType(QStringLiteral("voice.ended")) == 2;
    }, 8000));

    QCOMPARE(client.countOfType(QStringLiteral("voice.error")), 1);
    QCOMPARE(client.messageOfType(QStringLiteral("voice.final"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("text")).toString(),
             stt.finalText);
    QCOMPARE(client.messageOfType(QStringLiteral("voice.reply"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("text")).toString(),
             assistant.answer);
    QCOMPARE(client.messageOfType(QStringLiteral("voice.ended"), 1)
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("released"));
    QCOMPARE(stt.endCount, 1);
    QCOMPARE(tts.synthCount, 1);
    const HttpResult finalState =
        env.server.get(env.sessionPath(session.voiceSessionId), env.server.panelToken);
    QCOMPARE(finalState.status, 200);
    QCOMPARE(finalState.json.value(QStringLiteral("state")).toString(),
             QStringLiteral("idle"));
    QVERIFY(!client.disconnected);
}

// STT indisponible au démarrage puis coupé pendant une capture : la session
// reçoit subsystem_unavailable, se termine proprement et peut être réutilisée.
void TestApiVoiceWs::testSttFailureEndsSessionCleanly()
{
    VoiceEnv env;
    QVERIFY(env.start(false));
    SimulatedSpeech sim(env.server.module.speechBridge());
    env.server.module.speechBridge()->setBackend(sim.backend());

    auto sessionState = [&env](const SessionInfo &session, const QString &token) {
        const HttpResult result =
            env.server.get(env.sessionPath(session.voiceSessionId), token);
        return result.status == 200
            ? result.json.value(QStringLiteral("state")).toString()
            : QString();
    };
    auto checkFailedTurn = [&](WsClient &client, const SessionInfo &session,
                               const QString &token) {
        QVERIFY(waitFor([&client]() {
            return client.countOfType(QStringLiteral("voice.error")) == 1
                && client.countOfType(QStringLiteral("voice.ended")) == 1;
        }));
        QCOMPARE(client.countOfType(QStringLiteral("voice.started")), 1);
        QCOMPARE(client.countOfType(QStringLiteral("voice.partial")), 0);
        QCOMPARE(client.countOfType(QStringLiteral("voice.final")), 0);
        QCOMPARE(client.countOfType(QStringLiteral("voice.reply")), 0);
        QCOMPARE(client.countOfType(QStringLiteral("voice.audio")), 0);
        const QJsonObject error = client.messageOfType(QStringLiteral("voice.error"))
                                      .value(QStringLiteral("data")).toObject();
        QCOMPARE(error.value(QStringLiteral("code")).toString(),
                 QStringLiteral("subsystem_unavailable"));
        QCOMPARE(error.value(QStringLiteral("message")).toString(),
                 sim.failureMessage);
        QCOMPARE(client.messageOfType(QStringLiteral("voice.ended"))
                     .value(QStringLiteral("data")).toObject()
                     .value(QStringLiteral("reason")).toString(),
                 QStringLiteral("error"));
        QCOMPARE(sessionState(session, token), QStringLiteral("idle"));
        QVERIFY(!client.disconnected);
    };

    // 1. STT indisponible au démarrage de la capture.
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));
    WsClient client;
    QVERIFY(env.openVoice(session, client));
    const int cancelBeforeStart = sim.cancelCalls;
    sim.failureMode = SimulatedSpeech::FailureMode::UnavailableOnStart;
    startVoice(client);
    checkFailedTurn(client, session, env.server.panelToken);
    QCOMPARE(sim.cancelCalls, cancelBeforeStart + 1);
    QCOMPARE(sim.askCalls, 0);
    QCOMPARE(sim.synthCalls, 0);

    // Après l'erreur, la session et le WebSocket restent utilisables.
    sim.failureMode = SimulatedSpeech::FailureMode::None;
    QVERIFY(runSimulatedTurn(client));
    QCOMPARE(client.countOfType(QStringLiteral("voice.final")), 1);
    QCOMPARE(client.countOfType(QStringLiteral("voice.reply")), 1);
    QCOMPARE(client.countOfType(QStringLiteral("voice.audio")), 1);
    QCOMPARE(sim.askCalls, 1);
    QCOMPARE(sim.synthCalls, 1);

    // 2. STT coupé pendant la capture, avant voice.stop.
    SessionInfo cutSession;
    QVERIFY(env.openSession(&cutSession, env.server.otherPanelToken));
    WsClient cutClient;
    QVERIFY(env.openVoice(cutSession, cutClient));
    const int cancelBeforeCut = sim.cancelCalls;
    const int stopBeforeCut = sim.stopCalls;
    const int askBeforeCut = sim.askCalls;
    const int synthBeforeCut = sim.synthCalls;
    sim.failureMode = SimulatedSpeech::FailureMode::CutDuringCapture;
    startVoice(cutClient);
    QVERIFY(waitFor([&cutClient]() {
        return cutClient.countOfType(QStringLiteral("voice.started")) == 1;
    }));
    cutClient.sendBinary(QByteArrayLiteral("opus-cut"));
    checkFailedTurn(cutClient, cutSession, env.server.otherPanelToken);
    QCOMPARE(sim.cancelCalls, cancelBeforeCut + 1);
    QCOMPARE(sim.stopCalls, stopBeforeCut);
    QCOMPARE(sim.askCalls, askBeforeCut);
    QCOMPARE(sim.synthCalls, synthBeforeCut);
}

void TestApiVoiceWs::testEndToEndSpeechReconnectAndExpiry()
{
    VoiceEnv env;
    QVERIFY(env.start(false));
    SimulatedSpeech sim(env.server.module.speechBridge());
    env.server.module.speechBridge()->setBackend(sim.backend());

    // 1. Flux complet : voix -> STT -> assistant -> TTS -> audio HTTP.
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));
    WsClient client;
    QVERIFY(env.openVoice(session, client));
    QVERIFY(runSimulatedTurn(client));

    QCOMPARE(client.messageOfType(QStringLiteral("voice.partial"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("text")).toString(),
             QStringLiteral("allume la lu..."));
    QCOMPARE(client.messageOfType(QStringLiteral("voice.final"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("text")).toString(),
             sim.transcript);
    QCOMPARE(client.messageOfType(QStringLiteral("voice.reply"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("text")).toString(),
             sim.replyText);
    QCOMPARE(client.messageOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("released"));
    QCOMPARE(sim.startCalls, 1);
    QCOMPARE(sim.stopCalls, 1);
    QCOMPARE(sim.askCalls, 1);
    QCOMPARE(sim.synthCalls, 1);
    QCOMPARE(sim.cancelCalls, 0);

    const QString audioPath = client.messageOfType(QStringLiteral("voice.audio"))
                                  .value(QStringLiteral("data")).toObject()
                                  .value(QStringLiteral("url")).toString();
    const HttpResult firstAudio = env.server.get(audioPath, env.server.panelToken);
    QCOMPARE(firstAudio.status, 200);
    QCOMPARE(firstAudio.raw, simulatedWav(sim.replyText));

    // 2. Reconnexion : la fermeture du WebSocket libère le micro, l'ancien
    // ticket est consommé, puis une nouvelle session refait un tour complet.
    const int startedBefore = client.countOfType(QStringLiteral("voice.started"));
    startVoice(client);
    QVERIFY(waitFor([&client, startedBefore]() {
        return client.countOfType(QStringLiteral("voice.started")) > startedBefore;
    }));
    client.sendBinary(QByteArrayLiteral("opus-3"));
    QVERIFY(waitFor([&sim]() { return sim.frames.size() == 1; }));
    client.socket.close();
    QVERIFY(client.waitDisconnected());
    QVERIFY(waitFor([&sim]() { return sim.cancelCalls >= 1; }));

    const HttpResult afterClose =
        env.server.get(env.sessionPath(session.voiceSessionId), env.server.panelToken);
    QCOMPARE(afterClose.status, 200);
    QCOMPARE(afterClose.json.value(QStringLiteral("state")).toString(),
             QStringLiteral("idle"));

    WsClient reused;
    reused.open(env.server.port, QStringLiteral("/api/v1/voice/ws"), session.ticket);
    QVERIFY2(reused.waitDisconnected(), qPrintable(reused.lastError));
    QCOMPARE(reused.closeCode, 4401);
    QVERIFY(reused.messages.isEmpty());
    QCOMPARE(env.server.del(env.sessionPath(session.voiceSessionId),
                            env.server.panelToken).status,
             204);

    SessionInfo session2;
    QVERIFY(env.openSession(&session2, env.server.panelToken));
    WsClient client2;
    QVERIFY(env.openVoice(session2, client2));
    QVERIFY(runSimulatedTurn(client2));
    QCOMPARE(client2.countOfType(QStringLiteral("voice.final")), 1);
    QCOMPARE(client2.countOfType(QStringLiteral("voice.reply")), 1);
    QCOMPARE(client2.messageOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("released"));
    // Deux captures ouvertes : celle coupée puis celle de session2.
    QCOMPARE(sim.startCalls, 3);
    QCOMPARE(sim.askCalls, 2);

    // 3. Expiration à 60 s : session supprimée, ancien WebSocket refusé,
    // nouvelle session possible sans DELETE.
    env.clock = env.clock.addSecs(61);
    QCOMPARE(env.server.get(env.sessionPath(session2.voiceSessionId),
                            env.server.panelToken).status,
             404);

    startVoice(client2);
    QVERIFY(waitFor([&client2]() {
        return client2.countOfType(QStringLiteral("voice.error")) == 1;
    }));
    QCOMPARE(client2.messageOfType(QStringLiteral("voice.error"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("validation_failed"));
    QCOMPARE(sim.startCalls, 3);

    SessionInfo session3;
    QVERIFY(env.openSession(&session3, env.server.panelToken));
    WsClient client3;
    QVERIFY(env.openVoice(session3, client3));
}

void TestApiVoiceWs::testReconnectWithNewSessionAfterExpiry()
{
    VoiceEnv env;
    QVERIFY(env.start(false));
    SimulatedSpeech sim(env.server.module.speechBridge());
    env.server.module.speechBridge()->setBackend(sim.backend());

    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));
    WsClient first;
    QVERIFY(env.openVoice(session, first));
    QVERIFY(runSimulatedTurn(first));
    QCOMPARE(first.messageOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("released"));

    // Expiration : la session n'existe plus et le WebSocket ouvert ne peut
    // plus demarrer de capture.
    env.clock = env.clock.addSecs(61);
    QCOMPARE(env.server.get(env.sessionPath(session.voiceSessionId),
                            env.server.panelToken).status,
             404);
    startVoice(first);
    QVERIFY(waitFor([&first]() {
        return first.countOfType(QStringLiteral("voice.error")) == 1;
    }));
    QCOMPARE(first.messageOfType(QStringLiteral("voice.error"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("validation_failed"));
    QCOMPARE(first.countOfType(QStringLiteral("voice.started")), 1);
    first.socket.close();
    QVERIFY(first.waitDisconnected());

    // Ancien ticket sur la session expirée : reconnexion refusée 4401.
    WsClient oldReconnect;
    oldReconnect.open(env.server.port, QStringLiteral("/api/v1/voice/ws"),
                      session.ticket);
    QVERIFY2(oldReconnect.waitDisconnected(), qPrintable(oldReconnect.lastError));
    QCOMPARE(oldReconnect.closeCode, 4401);
    QVERIFY(oldReconnect.messages.isEmpty());

    // Nouvelle session, nouveau ticket, nouvelle connexion WebSocket.
    SessionInfo next;
    QVERIFY(env.openSession(&next, env.server.panelToken));
    QVERIFY(next.voiceSessionId != session.voiceSessionId);
    QVERIFY(next.ticket != session.ticket);
    WsClient reconnected;
    QVERIFY(env.openVoice(next, reconnected));
    const HttpResult state = env.server.get(env.sessionPath(next.voiceSessionId),
                                            env.server.panelToken);
    QCOMPARE(state.status, 200);
    QCOMPARE(state.json.value(QStringLiteral("state")).toString(),
             QStringLiteral("idle"));

    // La nouvelle connexion refait un tour complet.
    QVERIFY(runSimulatedTurn(reconnected));
    QCOMPARE(reconnected.countOfType(QStringLiteral("voice.final")), 1);
    QCOMPARE(reconnected.countOfType(QStringLiteral("voice.reply")), 1);
    QCOMPARE(reconnected.messageOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("released"));
    QCOMPARE(sim.startCalls, 2);
    QCOMPARE(sim.askCalls, 2);
    QCOMPARE(sim.synthCalls, 2);

    // L'ancien ticket reste refusé après la reconnexion.
    WsClient oldAgain;
    oldAgain.open(env.server.port, QStringLiteral("/api/v1/voice/ws"),
                  session.ticket);
    QVERIFY2(oldAgain.waitDisconnected(), qPrintable(oldAgain.lastError));
    QCOMPARE(oldAgain.closeCode, 4401);
    QVERIFY(oldAgain.messages.isEmpty());
}

// Deux platines capturent en même temps : chaque session reçoit son
// voice.started, voice.final, voice.reply et voice.audio, avec son propre audio.
void TestApiVoiceWs::testTwoPanelsSimultaneousCapture()
{
    VoiceEnv env;
    QVERIFY(env.start(false));
    SimulatedSpeech sim(env.server.module.speechBridge());
    env.server.module.speechBridge()->setBackend(sim.backend());

    SessionInfo sessionA;
    SessionInfo sessionB;
    QVERIFY(env.openSession(&sessionA, env.server.panelToken));
    QVERIFY(env.openSession(&sessionB, env.server.otherPanelToken));
    QVERIFY(sessionA.voiceSessionId != sessionB.voiceSessionId);

    WsClient clientA;
    WsClient clientB;
    QVERIFY(env.openVoice(sessionA, clientA));
    QVERIFY(env.openVoice(sessionB, clientB));

    startVoice(clientA);
    startVoice(clientB);
    QVERIFY(waitFor([&]() {
        return clientA.countOfType(QStringLiteral("voice.started")) == 1
            && clientB.countOfType(QStringLiteral("voice.started")) == 1;
    }));
    QCOMPARE(clientA.messageOfType(QStringLiteral("voice.started"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("voiceSessionId")).toString(),
             sessionA.voiceSessionId);
    QCOMPARE(clientB.messageOfType(QStringLiteral("voice.started"))
                 .value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("voiceSessionId")).toString(),
             sessionB.voiceSessionId);
    QVERIFY(waitFor([&sim]() { return sim.startCalls == 2; }));

    const QByteArray frameA1 = QByteArrayLiteral("opus-a-1");
    const QByteArray frameB1 = QByteArrayLiteral("opus-b-1");
    const QByteArray frameA2 = QByteArrayLiteral("opus-a-2");
    const QByteArray frameB2 = QByteArrayLiteral("opus-b-2");
    clientA.sendBinary(frameA1);
    clientB.sendBinary(frameB1);
    clientA.sendBinary(frameA2);
    clientB.sendBinary(frameB2);
    QVERIFY(waitFor([&sim]() { return sim.frames.size() == 4; }));
    QVERIFY(sim.frames.contains(frameA1));
    QVERIFY(sim.frames.contains(frameB1));
    QVERIFY(sim.frames.contains(frameA2));
    QVERIFY(sim.frames.contains(frameB2));

    clientA.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("voice.stop") } });
    clientB.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("voice.stop") } });
    QVERIFY(waitFor([&]() {
        return clientA.countOfType(QStringLiteral("voice.final")) == 1
            && clientB.countOfType(QStringLiteral("voice.final")) == 1
            && clientA.countOfType(QStringLiteral("voice.reply")) == 1
            && clientB.countOfType(QStringLiteral("voice.reply")) == 1
            && clientA.countOfType(QStringLiteral("voice.audio")) == 1
            && clientB.countOfType(QStringLiteral("voice.audio")) == 1
            && clientA.countOfType(QStringLiteral("voice.ended")) == 1
            && clientB.countOfType(QStringLiteral("voice.ended")) == 1;
    }, 8000));

    auto checkTurnEvents = [&sim](WsClient &client) {
        QCOMPARE(client.countOfType(QStringLiteral("voice.error")), 0);
        QCOMPARE(client.messageOfType(QStringLiteral("voice.final"))
                     .value(QStringLiteral("data")).toObject()
                     .value(QStringLiteral("text")).toString(),
                 sim.transcript);
        const QJsonObject replyData = client.messageOfType(QStringLiteral("voice.reply"))
                                          .value(QStringLiteral("data")).toObject();
        QCOMPARE(replyData.value(QStringLiteral("text")).toString(), sim.replyText);
        QCOMPARE(replyData.value(QStringLiteral("conversationId")).toString(),
                 sim.conversationId);
        const QJsonObject audioData = client.messageOfType(QStringLiteral("voice.audio"))
                                          .value(QStringLiteral("data")).toObject();
        const QString audioId = audioData.value(QStringLiteral("audioId")).toString();
        QVERIFY(audioId.startsWith(QStringLiteral("audio_")));
        QCOMPARE(audioData.value(QStringLiteral("url")).toString(),
                 QStringLiteral("/api/v1/voice/audio/") + audioId);
        QVERIFY(isIsoDate(audioData.value(QStringLiteral("expiresAt")).toString()));
        QCOMPARE(client.messageOfType(QStringLiteral("voice.ended"))
                     .value(QStringLiteral("data")).toObject()
                     .value(QStringLiteral("reason")).toString(),
                 QStringLiteral("released"));
        QVERIFY(client.indexOfType(QStringLiteral("voice.started"))
                < client.indexOfType(QStringLiteral("voice.final")));
        QVERIFY(client.indexOfType(QStringLiteral("voice.final"))
                < client.indexOfType(QStringLiteral("voice.reply")));
        QVERIFY(client.indexOfType(QStringLiteral("voice.reply"))
                < client.indexOfType(QStringLiteral("voice.audio")));
        QVERIFY(client.indexOfType(QStringLiteral("voice.audio"))
                < client.indexOfType(QStringLiteral("voice.ended")));
    };
    checkTurnEvents(clientA);
    checkTurnEvents(clientB);
    const QString audioIdA = clientA.messageOfType(QStringLiteral("voice.audio"))
                                 .value(QStringLiteral("data")).toObject()
                                 .value(QStringLiteral("audioId")).toString();
    const QString audioIdB = clientB.messageOfType(QStringLiteral("voice.audio"))
                                 .value(QStringLiteral("data")).toObject()
                                 .value(QStringLiteral("audioId")).toString();
    QVERIFY(audioIdA != audioIdB);

    QCOMPARE(sim.startCalls, 2);
    QCOMPARE(sim.stopCalls, 2);
    QCOMPARE(sim.askCalls, 2);
    QCOMPARE(sim.synthCalls, 2);
    QCOMPARE(sim.asked.size(), 2);
    QCOMPARE(sim.synthesized.size(), 2);
    for (const QString &text : sim.asked)
        QCOMPARE(text, sim.transcript);
    for (const QString &text : sim.synthesized)
        QCOMPARE(text, sim.replyText);

    const HttpResult audioA = env.server.get(
        QStringLiteral("/api/v1/voice/audio/") + audioIdA, env.server.panelToken);
    QCOMPARE(audioA.status, 200);
    QCOMPARE(audioA.raw, simulatedWav(sim.replyText));
    const HttpResult audioB = env.server.get(
        QStringLiteral("/api/v1/voice/audio/") + audioIdB, env.server.otherPanelToken);
    QCOMPARE(audioB.status, 200);
    QCOMPARE(audioB.raw, simulatedWav(sim.replyText));

    // Chaque audio reste réservé à la platine propriétaire de la session.
    QCOMPARE(env.server.get(QStringLiteral("/api/v1/voice/audio/") + audioIdA,
                            env.server.otherPanelToken).status,
             404);
    QCOMPARE(env.server.get(QStringLiteral("/api/v1/voice/audio/") + audioIdB,
                            env.server.panelToken).status,
             404);
}

QTEST_MAIN(TestApiVoiceWs)
#include "test_api_voice_ws.moc"
