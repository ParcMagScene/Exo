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
#include "voice_test_support.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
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
#include <QtTest/QtTest>

#include <functional>

// ═══════════════════════════════════════════════════════
//  test_api_voice — T-35 : tests automatiques de l'étape 5
//  (« Voix sur Pi »). Un vrai ApiModule (HTTP + WebSocket)
//  et le vrai VoiceSpeechBackend (faux serveurs STT/TTS et
//  faux assistant) sont utilisés.
//  Cas couverts : VX-01 à VX-09, VX-11 à VX-13, RL-09,
//  RL-10, et les critères de l'étape 5 : une seule session
//  par platine, micro coupé au relâchement ou à l'erreur,
//  réponse servie par GET /voice/audio/{audioId} puis
//  supprimée au plus 60 s après la session (VX-13), sans
//  aucun fichier audio sur disque.
//  Cas manuels hors cible : VX-10, VX-14, VX-15.
// ═══════════════════════════════════════════════════════

namespace {

using namespace VoiceTestSupport;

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

// Fichiers audio laissés sur disque (VX-13) : aucun fichier WAV, PCM, Opus
// ni fichier nommé audio_* ne doit exister dans le dossier de travail.
QStringList audioArtifacts(const QString &rootPath)
{
    QStringList found;
    QDirIterator it(rootPath, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QString name = it.fileName();
        QFile file(path);
        QByteArray head;
        if (file.open(QIODevice::ReadOnly))
            head = file.read(64);
        if (name.contains(QStringLiteral("audio"), Qt::CaseInsensitive)
            || path.endsWith(QStringLiteral(".wav"), Qt::CaseInsensitive)
            || path.endsWith(QStringLiteral(".pcm"), Qt::CaseInsensitive)
            || path.endsWith(QStringLiteral(".opus"), Qt::CaseInsensitive)
            || head.startsWith(QByteArrayLiteral("RIFF"))) {
            found.append(path);
        }
    }
    return found;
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
                         [this](QAbstractSocket::SocketError) {
                             lastError = socket.errorString();
                         });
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

    void sendText(const QString &text) { socket.sendTextMessage(text); }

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

    QJsonObject messageOfType(const QString &type, int index = 0) const
    {
        int current = 0;
        for (const QJsonObject &message : messages) {
            if (message.value(QStringLiteral("type")).toString() != type)
                continue;
            if (current == index)
                return message;
            ++current;
        }
        return QJsonObject();
    }

    QJsonObject dataOfType(const QString &type, int index = 0) const
    {
        return messageOfType(type, index).value(QStringLiteral("data")).toObject();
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
    QString mobileToken;
    QString adminToken;

    ~VoiceServer() { module.stop(); }

    bool issue(const QString &name,
               const QString &type,
               const QString &role,
               const QString &deviceId,
               QString *token,
               QString *tokenId = nullptr)
    {
        const TokenStore::IssueResult issued =
            module.tokenStore()->issueToken(name, type, role, deviceId);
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
                     QStringLiteral("pilotage"), QStringLiteral("voice-panel-01"),
                     &panelToken, &panelTokenId)
            && issue(QStringLiteral("Platine salon"), QStringLiteral("panel"),
                     QStringLiteral("pilotage"), QStringLiteral("voice-panel-02"),
                     &otherPanelToken)
            && issue(QStringLiteral("Platine lecture"), QStringLiteral("panel"),
                     QStringLiteral("lecture"), QStringLiteral("voice-panel-03"),
                     &panelLectureToken)
            && issue(QStringLiteral("Smartphone pilotage"), QStringLiteral("mobile"),
                     QStringLiteral("pilotage"), QStringLiteral("voice-mobile-01"),
                     &mobileToken)
            && issue(QStringLiteral("PC admin"), QStringLiteral("desktop"),
                     QStringLiteral("administration"), QStringLiteral("voice-admin-01"),
                     &adminToken);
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
    VoiceServer server;

    bool start()
    {
        if (!server.start())
            return false;
        server.module.voiceSessionManager()->setClock([this]() { return clock; });
        server.module.wsHub()->setClock([this]() { return clock; });
        server.module.voiceWsHandler()->setClock([this]() { return clock; });
        server.module.voiceAudioStore()->setClock([this]() { return clock; });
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

    QString sessionState(const SessionInfo &session, const QString &token)
    {
        const HttpResult result = server.get(sessionPath(session.voiceSessionId), token);
        return result.status == 200
            ? result.json.value(QStringLiteral("state")).toString()
            : QString();
    }
};

// Vrai VoiceSpeechBackend branché sur des faux serveurs STT/TTS locaux et
// un faux assistant : couvre tout le chemin de production de la voix.
struct RealVoiceBackend {
    FakeSttServer stt;
    FakeTtsServer tts;
    FakeAssistant assistant;
    VoiceSpeechBackend backend;

    explicit RealVoiceBackend(SpeechBridge *bridge)
        : backend(&assistant.backend, bridge)
    {
        stt.partialText = QStringLiteral("allume la lu...");
    }

    ~RealVoiceBackend() { backend.stop(); }

    bool start()
    {
        if (!stt.listen() || !tts.listen())
            return false;
        backend.setSttUrl(stt.url());
        backend.setTtsUrl(tts.url());
        backend.setLanguage(QStringLiteral("fr"));
        backend.setVoice(QStringLiteral("xtts"));
        backend.start();
        return true;
    }
};

void startVoice(WsClient &client)
{
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("voice.start") } });
}

void stopVoice(WsClient &client)
{
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("voice.stop") } });
}

void sendOpusPackets(WsClient &client)
{
    const QVector<QByteArray> packets = realOpusPackets();
    for (const QByteArray &packet : packets)
        client.sendBinary(packet);
}

} // namespace

class TestApiVoice : public QObject
{
    Q_OBJECT

private slots:
    void testVX01VX07RL09RL10SessionsEtAcces();
    void testVX02VX08TramesInvalides();
    void testVX03VX13TourCompletAudioEtSuppression();
    void testVX04VX09RelachementEtSilence();
    void testVX05DureeMax();
    void testVX06SuppressionPendantEcoute();
    void testVX11VX12TicketExpireEtRevocation();
    void testErreurCoupeMicroEtSessionReutilisable();
};

// VX-01, VX-07, RL-09, RL-10 : ouverture de session avec ticket court,
// contrôles d'accès et une seule session active par platine.
void TestApiVoice::testVX01VX07RL09RL10SessionsEtAcces()
{
    VoiceEnv env;
    QVERIFY(env.start());
    const QString sessionsPath = QStringLiteral("/api/v1/voice/sessions");

    // RL-09 : jeton mobile en pilotage -> 403 panel_required.
    const HttpResult mobile =
        env.server.post(sessionsPath, env.server.mobileToken, validVoiceBody());
    QCOMPARE(mobile.status, 403);
    QCOMPARE(errorCode(mobile.json), QStringLiteral("panel_required"));

    // RL-10 : jeton panel en lecture -> 403 forbidden.
    const HttpResult lecture =
        env.server.post(sessionsPath, env.server.panelLectureToken, validVoiceBody());
    QCOMPARE(lecture.status, 403);
    QCOMPARE(errorCode(lecture.json), QStringLiteral("forbidden"));
    QCOMPARE(env.server.module.voiceSessionManager()->activeSessionCount(), 0);

    // VX-01 : jeton panel pilotage -> 201, voiceSessionId, wsUrl avec ticket.
    const HttpResult created =
        env.server.post(sessionsPath, env.server.panelToken, validVoiceBody());
    QCOMPARE(created.status, 201);
    const QString voiceSessionId =
        created.json.value(QStringLiteral("voiceSessionId")).toString();
    QVERIFY(voiceSessionId.startsWith(QStringLiteral("voice_")));
    QCOMPARE(created.json.value(QStringLiteral("expiresIn")).toInt(), 60);
    QCOMPARE(created.json.value(QStringLiteral("state")).toString(),
             QStringLiteral("idle"));
    const QUrl wsUrl(created.json.value(QStringLiteral("wsUrl")).toString());
    QCOMPARE(wsUrl.scheme(), QStringLiteral("wss"));
    QCOMPARE(wsUrl.host(), QStringLiteral("exo.hal9000.local"));
    QCOMPARE(wsUrl.path(), QStringLiteral("/api/v1/voice/ws"));
    const QUrlQuery query(wsUrl);
    const QString ticket =
        query.queryItemValue(QStringLiteral("ticket"), QUrl::FullyDecoded);
    QVERIFY(ticket.startsWith(QStringLiteral("vct_")));

    // VX-07 : une seule session active par platine -> 409 conflict.
    const HttpResult second =
        env.server.post(sessionsPath, env.server.panelToken, validVoiceBody());
    QCOMPARE(second.status, 409);
    QCOMPARE(errorCode(second.json), QStringLiteral("conflict"));
    QCOMPARE(env.server.module.voiceSessionManager()->activeSessionCount(), 1);

    // Une autre platine peut ouvrir sa propre session.
    const HttpResult other =
        env.server.post(sessionsPath, env.server.otherPanelToken, validVoiceBody());
    QCOMPARE(other.status, 201);
    QVERIFY(other.json.value(QStringLiteral("voiceSessionId")).toString()
            != voiceSessionId);
    QCOMPARE(env.server.module.voiceSessionManager()->activeSessionCount(), 2);
}

// VX-02 et VX-08 : aucune trame acceptée avant voice.start, trame de plus de
// 64 Ko refusée proprement, la connexion reste utilisable.
void TestApiVoice::testVX02VX08TramesInvalides()
{
    VoiceEnv env;
    QVERIFY(env.start());
    RealVoiceBackend voice(env.server.module.speechBridge());
    QVERIFY(voice.start());

    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));
    WsClient client;
    QVERIFY(env.openVoice(session, client));

    // VX-02 : message binaire sans voice.start -> refus, aucun envoi au STT.
    const QVector<QByteArray> packets = realOpusPackets();
    client.sendBinary(packets.first());
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 1;
    }));
    QVERIFY(isIsoDate(client.messageOfType(QStringLiteral("voice.error"))
                          .value(QStringLiteral("ts")).toString()));
    QCOMPARE(client.dataOfType(QStringLiteral("voice.error"))
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("validation_failed"));
    QCOMPARE(voice.stt.startCount, 0);
    QCOMPARE(voice.stt.binaryCount, 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.started")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.ended")), 0);

    // VX-08 : trame de plus de 64 Ko -> refus propre, pas de crash.
    startVoice(client);
    QVERIFY(waitFor([&]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1
            && voice.stt.startCount == 1;
    }));
    QByteArray oversized(64 * 1024 + 1, 'x');
    client.sendBinary(oversized);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 2;
    }));
    QCOMPARE(client.dataOfType(QStringLiteral("voice.error"), 1)
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("validation_failed"));
    QCOMPARE(voice.stt.binaryCount, 0);
    QVERIFY(!client.disconnected);

    // La connexion reste utilisable : un paquet Opus valide est transmis au STT.
    client.sendBinary(packets.first());
    QVERIFY(waitFor([&voice]() { return voice.stt.binaryCount >= 1; }, 5000));
    QVERIFY(!client.disconnected);
    QCOMPARE(client.countOfType(QStringLiteral("voice.error")), 2);

    client.sendJson(QJsonObject{ { QStringLiteral("type"),
                                   QStringLiteral("voice.cancel") } });
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.ended")) == 1;
    }));
    QCOMPARE(client.dataOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("cancelled"));
    QVERIFY(voice.assistant.messages.isEmpty());
}

// VX-03 et VX-13 : tour complet avec le vrai backend, réponse audio servie
// par GET /voice/audio/{audioId}, puis supprimée au plus 60 s après.
void TestApiVoice::testVX03VX13TourCompletAudioEtSuppression()
{
    VoiceEnv env;
    QVERIFY(env.start());
    RealVoiceBackend voice(env.server.module.speechBridge());
    QVERIFY(voice.start());

    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));
    WsClient client;
    QVERIFY(env.openVoice(session, client));

    startVoice(client);
    QVERIFY(waitFor([&]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1
            && voice.stt.startCount == 1;
    }));
    QCOMPARE(client.dataOfType(QStringLiteral("voice.started"))
                 .value(QStringLiteral("voiceSessionId")).toString(),
             session.voiceSessionId);

    const QVector<QByteArray> packets = realOpusPackets();
    QCOMPARE(packets.size(), 7);
    for (const QByteArray &packet : packets)
        client.sendBinary(packet);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.partial")) >= 1;
    }));
    QCOMPARE(client.dataOfType(QStringLiteral("voice.partial"))
                 .value(QStringLiteral("text")).toString(),
             voice.stt.partialText);

    stopVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.final")) == 1
            && client.countOfType(QStringLiteral("voice.reply")) == 1
            && client.countOfType(QStringLiteral("voice.audio")) == 1
            && client.countOfType(QStringLiteral("voice.ended")) == 1;
    }, 10000));

    QCOMPARE(client.countOfType(QStringLiteral("voice.error")), 0);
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

    QCOMPARE(client.dataOfType(QStringLiteral("voice.final"))
                 .value(QStringLiteral("text")).toString(),
             voice.stt.finalText);
    const QJsonObject replyData = client.dataOfType(QStringLiteral("voice.reply"));
    QCOMPARE(replyData.value(QStringLiteral("text")).toString(),
             voice.assistant.answer);
    QVERIFY(replyData.value(QStringLiteral("conversationId")).toString()
                .startsWith(QStringLiteral("conv_")));
    QCOMPARE(client.dataOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("released"));
    QCOMPARE(voice.stt.endCount, 1);
    QCOMPARE(voice.assistant.messages, QStringList{ voice.stt.finalText });
    QCOMPARE(voice.tts.synthCount, 1);
    QCOMPARE(voice.tts.lastText, voice.assistant.answer);

    const QJsonObject audioData = client.dataOfType(QStringLiteral("voice.audio"));
    const QString audioId = audioData.value(QStringLiteral("audioId")).toString();
    QVERIFY(audioId.startsWith(QStringLiteral("audio_")));
    const QString audioPath = audioData.value(QStringLiteral("url")).toString();
    QCOMPARE(audioPath, QStringLiteral("/api/v1/voice/audio/") + audioId);
    const QDateTime expiresAt =
        QDateTime::fromString(audioData.value(QStringLiteral("expiresAt")).toString(),
                              Qt::ISODate)
            .toUTC();
    QVERIFY(expiresAt.isValid());
    QVERIFY(expiresAt > env.clock);
    QVERIFY(expiresAt <= env.clock.addSecs(60));

    // GET /api/v1/voice/audio/{audioId} : jeton propriétaire, audio/wav.
    const HttpResult audio = env.server.get(audioPath, env.server.panelToken);
    QCOMPARE(audio.status, 200);
    QVERIFY(audio.contentType.contains("audio/wav"));
    QCOMPARE(audio.raw.size(), 44 + voice.tts.pcm.size());
    QCOMPARE(audio.raw.mid(0, 4), QByteArrayLiteral("RIFF"));
    QCOMPARE(audio.raw.mid(8, 4), QByteArrayLiteral("WAVE"));
    QCOMPARE(audio.raw.mid(44), voice.tts.pcm);

    // Un autre jeton de platine n'a pas accès au fichier ; lecture est refusé.
    QCOMPARE(env.server.get(audioPath, env.server.otherPanelToken).status, 404);
    QCOMPARE(env.server.get(audioPath, env.server.panelLectureToken).status, 403);

    // Session revenue en idle, aucun fichier audio créé sur disque (VX-13).
    QCOMPARE(env.sessionState(session, env.server.panelToken),
             QStringLiteral("idle"));
    QVERIFY2(audioArtifacts(env.server.temp.path()).isEmpty(),
             qPrintable(audioArtifacts(env.server.temp.path()).join(QLatin1Char('\n'))));

    // VX-13 : le fichier de réponse est supprimé au plus 60 s après la fin.
    env.clock = env.clock.addSecs(61);
    const HttpResult expired = env.server.get(audioPath, env.server.panelToken);
    QCOMPARE(expired.status, 404);
    QCOMPARE(errorCode(expired.json), QStringLiteral("not_found"));
    QVERIFY(!env.server.module.voiceAudioStore()->get(audioId, env.server.panelTokenId));
    QVERIFY(audioArtifacts(env.server.temp.path()).isEmpty());
}

// VX-09 (silence -> no_speech) et VX-04 (micro coupé après le relâchement).
void TestApiVoice::testVX04VX09RelachementEtSilence()
{
    VoiceEnv env;
    QVERIFY(env.start());
    RealVoiceBackend voice(env.server.module.speechBridge());
    QVERIFY(voice.start());

    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));
    WsClient client;
    QVERIFY(env.openVoice(session, client));

    // VX-09 : aucune trame -> voice.ended no_speech, aucune commande.
    startVoice(client);
    QVERIFY(waitFor([&]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1
            && voice.stt.startCount == 1;
    }));
    stopVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.ended")) == 1;
    }));
    QCOMPARE(client.dataOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("no_speech"));
    QCOMPARE(client.countOfType(QStringLiteral("voice.final")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.reply")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.audio")), 0);
    QVERIFY(voice.assistant.messages.isEmpty());
    QCOMPARE(voice.tts.synthCount, 0);
    QVERIFY(audioArtifacts(env.server.temp.path()).isEmpty());

    // Un tour complet réussi.
    startVoice(client);
    QVERIFY(waitFor([&]() {
        return client.countOfType(QStringLiteral("voice.started")) == 2
            && voice.stt.startCount == 2;
    }));
    sendOpusPackets(client);
    stopVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.final")) == 1
            && client.countOfType(QStringLiteral("voice.reply")) == 1
            && client.countOfType(QStringLiteral("voice.audio")) == 1
            && client.countOfType(QStringLiteral("voice.ended")) == 2;
    }, 10000));
    QCOMPARE(client.countOfType(QStringLiteral("voice.error")), 0);
    QCOMPARE(client.dataOfType(QStringLiteral("voice.ended"), 1)
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("released"));
    QCOMPARE(voice.stt.endCount, 1);
    QCOMPARE(voice.assistant.messages.size(), 1);
    QCOMPARE(voice.tts.synthCount, 1);

    // VX-04 : plus aucune trame acceptée avant un nouveau voice.start.
    client.sendBinary(realOpusPackets().first());
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 1;
    }));
    QCOMPARE(client.dataOfType(QStringLiteral("voice.error"))
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("validation_failed"));
    QCOMPARE(client.countOfType(QStringLiteral("voice.started")), 2);
    QCOMPARE(voice.stt.startCount, 2);
    QCOMPARE(voice.stt.endCount, 1);
    QCOMPARE(voice.assistant.messages.size(), 1);
}

// VX-05 : appui maintenu au-delà de la durée maximale -> coupure automatique
// voice.ended max_duration, aucune commande, plus aucune trame acceptée.
void TestApiVoice::testVX05DureeMax()
{
    VoiceEnv env;
    QVERIFY(env.start());
    env.server.module.voiceWsHandler()->setMaxUtteranceMs(80);
    RealVoiceBackend voice(env.server.module.speechBridge());
    QVERIFY(voice.start());

    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));
    WsClient client;
    QVERIFY(env.openVoice(session, client));

    startVoice(client);
    QVERIFY(waitFor([&]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1
            && voice.stt.startCount == 1;
    }));
    client.sendBinary(realOpusPackets().first());

    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.ended")) == 1;
    }, 3000));
    QCOMPARE(client.dataOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("max_duration"));
    QCOMPARE(client.countOfType(QStringLiteral("voice.final")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.reply")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.audio")), 0);
    QVERIFY(voice.assistant.messages.isEmpty());
    QCOMPARE(voice.tts.synthCount, 0);
    QCOMPARE(env.sessionState(session, env.server.panelToken),
             QStringLiteral("idle"));

    // Plus aucune trame après la coupure automatique.
    client.sendBinary(realOpusPackets().first());
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 1;
    }));
    QCOMPARE(client.dataOfType(QStringLiteral("voice.error"))
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("validation_failed"));
    QCOMPARE(voice.stt.startCount, 1);
}

// VX-06 : DELETE /voice/sessions/{id} pendant l'écoute -> session arrêtée,
// micro libéré, aucune commande exécutée.
void TestApiVoice::testVX06SuppressionPendantEcoute()
{
    VoiceEnv env;
    QVERIFY(env.start());
    RealVoiceBackend voice(env.server.module.speechBridge());
    QVERIFY(voice.start());

    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));
    WsClient client;
    QVERIFY(env.openVoice(session, client));

    startVoice(client);
    QVERIFY(waitFor([&]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1
            && voice.stt.startCount == 1;
    }));
    const QVector<QByteArray> packets = realOpusPackets();
    client.sendBinary(packets.first());
    // Barrière WebSocket : le serveur a traité la trame avant de répondre.
    client.sendJson(QJsonObject{ { QStringLiteral("type"), QStringLiteral("ping") },
                                 { QStringLiteral("id"), 7 } });
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("pong")) == 1;
    }));

    const HttpResult deleted =
        env.server.del(env.sessionPath(session.voiceSessionId), env.server.panelToken);
    QCOMPARE(deleted.status, 204);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.ended")) == 1;
    }));
    QCOMPARE(client.dataOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("cancelled"));
    QCOMPARE(client.countOfType(QStringLiteral("voice.final")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.reply")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.audio")), 0);
    QVERIFY(voice.assistant.messages.isEmpty());
    QCOMPARE(voice.tts.synthCount, 0);

    // La session n'existe plus et la capture micro est libérée.
    QCOMPARE(env.server.get(env.sessionPath(session.voiceSessionId),
                            env.server.panelToken).status,
             404);
    QVERIFY(waitFor([&]() {
        return !env.server.module.speechBridge()->pushAudio(session.voiceSessionId,
                                                            packets.first());
    }));
    client.sendBinary(packets.first());
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 1;
    }));
    QCOMPARE(voice.stt.startCount, 1);
}

// VX-12 (révocation du jeton pendant une capture -> 4401, micro coupé) et
// VX-11 (ticket expiré avant connexion -> 4401).
void TestApiVoice::testVX11VX12TicketExpireEtRevocation()
{
    VoiceEnv env;
    QVERIFY(env.start());
    RealVoiceBackend voice(env.server.module.speechBridge());
    QVERIFY(voice.start());

    // VX-12 : révocation du jeton pendant l'écoute.
    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));
    {
        WsClient client;
        QVERIFY(env.openVoice(session, client));
        startVoice(client);
        QVERIFY(waitFor([&]() {
            return client.countOfType(QStringLiteral("voice.started")) == 1
                && voice.stt.startCount == 1;
        }));
        client.sendBinary(realOpusPackets().first());
        const HttpResult revoked = env.server.del(
            QStringLiteral("/api/v1/tokens/") + env.server.panelTokenId,
            env.server.adminToken);
        QCOMPARE(revoked.status, 204);
        QVERIFY2(client.waitDisconnected(), qPrintable(client.lastError));
        QCOMPARE(client.closeCode, 4401);
        QVERIFY(waitFor([&]() {
            return !env.server.module.speechBridge()->pushAudio(
                session.voiceSessionId, realOpusPackets().first());
        }));
        QCOMPARE(client.countOfType(QStringLiteral("voice.final")), 0);
        QCOMPARE(client.countOfType(QStringLiteral("voice.reply")), 0);
        QVERIFY(voice.assistant.messages.isEmpty());
        QCOMPARE(voice.tts.synthCount, 0);
    }

    // VX-11 : ticket voix expiré avant la connexion -> fermeture 4401.
    SessionInfo expired;
    QVERIFY(env.openSession(&expired, env.server.otherPanelToken));
    env.clock = env.clock.addSecs(61);
    WsClient late;
    late.open(env.server.port, QStringLiteral("/api/v1/voice/ws"), expired.ticket);
    QVERIFY2(late.waitDisconnected(), qPrintable(late.lastError));
    QCOMPARE(late.closeCode, 4401);
    QVERIFY(late.messages.isEmpty());
}

// Critère de l'étape 5 : une erreur coupe toujours le micro et la session
// reste utilisable pour un tour complet.
void TestApiVoice::testErreurCoupeMicroEtSessionReutilisable()
{
    VoiceEnv env;
    QVERIFY(env.start());
    RealVoiceBackend voice(env.server.module.speechBridge());
    QVERIFY(voice.start());
    voice.stt.errorOnEnd = true;

    SessionInfo session;
    QVERIFY(env.openSession(&session, env.server.panelToken));
    WsClient client;
    QVERIFY(env.openVoice(session, client));

    startVoice(client);
    QVERIFY(waitFor([&]() {
        return client.countOfType(QStringLiteral("voice.started")) == 1
            && voice.stt.startCount == 1;
    }));
    sendOpusPackets(client);
    stopVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.error")) == 1
            && client.countOfType(QStringLiteral("voice.ended")) == 1;
    }, 10000));
    QCOMPARE(client.dataOfType(QStringLiteral("voice.error"))
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("subsystem_unavailable"));
    QCOMPARE(client.dataOfType(QStringLiteral("voice.error"))
                 .value(QStringLiteral("message")).toString(),
             voice.stt.errorMessage);
    QCOMPARE(client.dataOfType(QStringLiteral("voice.ended"))
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("error"));
    QCOMPARE(client.countOfType(QStringLiteral("voice.final")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.reply")), 0);
    QCOMPARE(client.countOfType(QStringLiteral("voice.audio")), 0);
    QVERIFY(voice.assistant.messages.isEmpty());
    QCOMPARE(voice.tts.synthCount, 0);
    QCOMPARE(env.sessionState(session, env.server.panelToken),
             QStringLiteral("idle"));
    QVERIFY(waitFor([&]() {
        return !env.server.module.speechBridge()->pushAudio(
            session.voiceSessionId, realOpusPackets().first());
    }));

    // Après l'erreur, une nouvelle capture refait un tour complet.
    voice.stt.errorOnEnd = false;
    startVoice(client);
    QVERIFY(waitFor([&]() {
        return client.countOfType(QStringLiteral("voice.started")) == 2
            && voice.stt.startCount == 2;
    }));
    sendOpusPackets(client);
    stopVoice(client);
    QVERIFY(waitFor([&client]() {
        return client.countOfType(QStringLiteral("voice.final")) == 1
            && client.countOfType(QStringLiteral("voice.reply")) == 1
            && client.countOfType(QStringLiteral("voice.audio")) == 1
            && client.countOfType(QStringLiteral("voice.ended")) == 2;
    }, 10000));
    QCOMPARE(client.countOfType(QStringLiteral("voice.error")), 1);
    QCOMPARE(client.dataOfType(QStringLiteral("voice.ended"), 1)
                 .value(QStringLiteral("reason")).toString(),
             QStringLiteral("released"));
    QCOMPARE(voice.stt.endCount, 2);
    QCOMPARE(voice.assistant.messages.size(), 1);
    QCOMPARE(voice.tts.synthCount, 1);
    QCOMPARE(env.sessionState(session, env.server.panelToken),
             QStringLiteral("idle"));
    QVERIFY(audioArtifacts(env.server.temp.path()).isEmpty());
}

QTEST_MAIN(TestApiVoice)
#include "test_api_voice.moc"
