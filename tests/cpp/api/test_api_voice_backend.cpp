#include "AssistantController.h"
#include "SpeechBridge.h"
#include "VoiceSpeechBackend.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHash>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTest>
#include <QTimer>
#include <QUrl>
#include <QVector>
#include <QWebSocket>
#include <QWebSocketProtocol>
#include <QWebSocketServer>

// ═══════════════════════════════════════════════════════
//  test_api_voice_backend — T-33 : backend voix de production.
//  Faux serveurs WebSocket STT et TTS locaux, faux AssistantBackend.
//  Vérifie le décodage Opus -> PCM16 16 kHz, la réponse TTS en WAV
//  et les erreurs sans les vrais services.
// ═══════════════════════════════════════════════════════

namespace {

template <typename Predicate>
bool waitFor(Predicate predicate, int timeoutMs = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (predicate())
            return true;
        QTest::qWait(5);
    }
    return predicate();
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

quint16 le16(const QByteArray &bytes, int offset)
{
    return quint16(quint8(bytes.at(offset)))
        | (quint16(quint8(bytes.at(offset + 1))) << 8);
}

quint32 le32(const QByteArray &bytes, int offset)
{
    return quint32(quint8(bytes.at(offset)))
        | (quint32(quint8(bytes.at(offset + 1))) << 8)
        | (quint32(quint8(bytes.at(offset + 2))) << 16)
        | (quint32(quint8(bytes.at(offset + 3))) << 24);
}

// Faux serveur STT : protocole de stt_server.py. Reçoit le PCM16 16 kHz
// précédé du numéro de séquence de StreamingSTT et renvoie partial puis final.
class FakeSttServer : public QObject
{
    Q_OBJECT

public:
    explicit FakeSttServer(QObject *parent = nullptr)
        : QObject(parent)
    {
        m_server = new QWebSocketServer(QStringLiteral("fake-stt"),
                                        QWebSocketServer::NonSecureMode, this);
        connect(m_server, &QWebSocketServer::newConnection, this, [this]() {
            while (QWebSocket *socket = m_server->nextPendingConnection()) {
                m_connectionIndex.insert(socket, ++connectionCount);
                sendJson(socket, QJsonObject{
                    { QStringLiteral("type"), QStringLiteral("ready") },
                    { QStringLiteral("model"), QStringLiteral("fake") },
                    { QStringLiteral("device"), QStringLiteral("cpu") },
                });
                connect(socket, &QWebSocket::textMessageReceived, this,
                        [this, socket](const QString &message) {
                            onText(socket, message);
                        });
                connect(socket, &QWebSocket::binaryMessageReceived, this,
                        [this, socket](const QByteArray &message) {
                            onBinary(socket, message);
                        });
                connect(socket, &QWebSocket::disconnected, this, [this, socket]() {
                    m_pcmBySocket.remove(socket);
                    m_connectionIndex.remove(socket);
                });
            }
        });
    }

    bool listen() { return m_server->listen(QHostAddress::LocalHost, 0); }

    QUrl url() const
    {
        return QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(m_server->serverPort()));
    }

    void closeClients()
    {
        const QList<QWebSocket *> sockets = m_connectionIndex.keys();
        for (QWebSocket *socket : sockets) {
            socket->close(QWebSocketProtocol::CloseCodeGoingAway,
                          QStringLiteral("coupure test"));
        }
    }

    int connectionCount = 0;
    int startCount = 0;
    int endCount = 0;
    int binaryCount = 0;
    QByteArray receivedPcm;
    QVector<int> endedPcmSizes;
    QString finalText = QStringLiteral("allume la lumière du salon");
    bool errorOnEnd = false;
    int failOnConnection = -1;
    QString errorMessage = QStringLiteral("STT en panne");

private:
    static void sendJson(QWebSocket *socket, const QJsonObject &object)
    {
        socket->sendTextMessage(
            QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    }

    void onText(QWebSocket *socket, const QString &message)
    {
        const QJsonDocument document = QJsonDocument::fromJson(message.toUtf8());
        if (!document.isObject())
            return;
        const QString type = document.object().value(QStringLiteral("type")).toString();
        if (type == QLatin1String("start")) {
            ++startCount;
            m_pcmBySocket[socket].clear();
        } else if (type == QLatin1String("end")) {
            ++endCount;
            endedPcmSizes.append(m_pcmBySocket.value(socket).size());
            const bool failThis = errorOnEnd
                || (failOnConnection > 0
                    && m_connectionIndex.value(socket) == failOnConnection);
            if (failThis) {
                sendJson(socket, QJsonObject{
                    { QStringLiteral("type"), QStringLiteral("error") },
                    { QStringLiteral("message"), errorMessage },
                });
                return;
            }
            sendJson(socket, QJsonObject{
                { QStringLiteral("type"), QStringLiteral("final") },
                { QStringLiteral("text"), finalText },
            });
        }
        // "config", "cancel" : ignorés par le faux serveur.
    }

    void onBinary(QWebSocket *socket, const QByteArray &message)
    {
        ++binaryCount;
        if (message.size() <= 4)
            return;
        // Les 4 premiers octets sont la séquence LE ajoutée par StreamingSTT.
        const QByteArray pcm(message.constData() + 4, message.size() - 4);
        receivedPcm.append(pcm);
        m_pcmBySocket[socket].append(pcm);
    }

    QWebSocketServer *m_server = nullptr;
    QHash<QWebSocket *, QByteArray> m_pcmBySocket;
    QHash<QWebSocket *, int> m_connectionIndex;
};

// Faux serveur TTS : protocole de services/xtts/server_ws.py.
class FakeTtsServer : public QObject
{
    Q_OBJECT

public:
    explicit FakeTtsServer(QObject *parent = nullptr)
        : QObject(parent)
    {
        for (int index = 0; index < 480; ++index) {
            const qint16 sample = qint16((index % 50) * 120 - 3000);
            pcm.append(char(sample & 0xFF));
            pcm.append(char((sample >> 8) & 0xFF));
        }

        m_server = new QWebSocketServer(QStringLiteral("fake-tts"),
                                        QWebSocketServer::NonSecureMode, this);
        connect(m_server, &QWebSocketServer::newConnection, this, [this]() {
            while (QWebSocket *socket = m_server->nextPendingConnection()) {
                ++connectionCount;
                sendJson(socket, QJsonObject{
                    { QStringLiteral("type"), QStringLiteral("ready") },
                    { QStringLiteral("sample_rate"), 24000 },
                    { QStringLiteral("backend"), QStringLiteral("fake-xtts") },
                });
                connect(socket, &QWebSocket::textMessageReceived, this,
                        [this, socket](const QString &message) {
                            onText(socket, message);
                        });
            }
        });
    }

    bool listen() { return m_server->listen(QHostAddress::LocalHost, 0); }

    QUrl url() const
    {
        return QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(m_server->serverPort()));
    }

    QByteArray pcm;
    bool errorMode = false;
    QString errorMessage = QStringLiteral("TTS en panne");
    int connectionCount = 0;
    int synthCount = 0;
    QString lastText;

private:
    static void sendJson(QWebSocket *socket, const QJsonObject &object)
    {
        socket->sendTextMessage(
            QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    }

    void onText(QWebSocket *socket, const QString &message)
    {
        const QJsonDocument document = QJsonDocument::fromJson(message.toUtf8());
        if (!document.isObject())
            return;
        const QJsonObject object = document.object();
        const QString type = object.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("ping")) {
            sendJson(socket, QJsonObject{ { QStringLiteral("type"), QStringLiteral("pong") } });
            return;
        }
        if (type != QLatin1String("synthesize"))
            return;
        ++synthCount;
        lastText = object.value(QStringLiteral("text")).toString();
        if (errorMode) {
            sendJson(socket, QJsonObject{
                { QStringLiteral("type"), QStringLiteral("error") },
                { QStringLiteral("message"), errorMessage },
            });
            return;
        }
        sendJson(socket, QJsonObject{
            { QStringLiteral("type"), QStringLiteral("start") },
            { QStringLiteral("text"), lastText },
        });
        const int split = pcm.size() / 2;
        socket->sendBinaryMessage(pcm.left(split));
        socket->sendBinaryMessage(pcm.mid(split));
        sendJson(socket, QJsonObject{
            { QStringLiteral("type"), QStringLiteral("end") },
            { QStringLiteral("duration"), 0.02 },
            { QStringLiteral("total_ms"), 5 },
        });
    }

    QWebSocketServer *m_server = nullptr;
};

// Faux AssistantBackend : répond ou échoue comme l'AssistantManager réel.
struct FakeAssistant {
    AssistantBackend backend;
    QStringList messages;
    QVector<bool> localVoiceFlags;
    QString answer = QStringLiteral("C'est fait.");
    QString errorMessage = QStringLiteral("Assistant en panne");
    bool errorMode = false;
    bool reject = false;

    FakeAssistant()
    {
        backend.sendWithOptions = [this](const QString &text, bool localVoice) {
            messages.append(text);
            localVoiceFlags.append(localVoice);
            if (reject)
                return false;
            QTimer::singleShot(5, &backend, [this]() {
                if (errorMode)
                    emit backend.errorOccurred(errorMessage);
                else
                    emit backend.responseReceived(answer);
            });
            return true;
        };
    }
};

struct VoiceBackendEnv {
    FakeSttServer stt;
    FakeTtsServer tts;
    FakeAssistant assistant;
    SpeechBridge bridge;
    VoiceSpeechBackend backend;

    VoiceBackendEnv()
        : backend(&assistant.backend, &bridge)
    {
    }

    ~VoiceBackendEnv()
    {
        backend.stop();
    }

    bool start(const QUrl &sttUrlOverride = QUrl())
    {
        const bool overrideStt = sttUrlOverride.isValid() && !sttUrlOverride.isEmpty();
        if (!tts.listen() || (!overrideStt && !stt.listen()))
            return false;
        backend.setSttUrl(overrideStt ? sttUrlOverride : stt.url());
        backend.setTtsUrl(tts.url());
        backend.setLanguage(QStringLiteral("fr"));
        backend.setVoice(QStringLiteral("xtts"));
        backend.start();
        QTest::qWait(50);
        return true;
    }
};

} // namespace

class TestApiVoiceBackend : public QObject
{
    Q_OBJECT

private slots:
    void testOpusDecodeAssistantAndTtsWav();
    void testAssistantError();
    void testTtsError();
    void testSttError();
    void testInvalidOpusError();
    void testVoiceAskDisablesLocalPipelineVoice();
    void testMultipleSimultaneousCaptures();
    void testSttErrorIsolatedToCapture();
    void testSttUnavailableError();
    void testSttDisconnectedDuringCapture();
};

void TestApiVoiceBackend::testOpusDecodeAssistantAndTtsWav()
{
    VoiceBackendEnv env;
    QVERIFY(env.start());

    QSignalSpy finalSpy(&env.bridge, &SpeechBridge::finalText);
    QSignalSpy replySpy(&env.bridge, &SpeechBridge::replyReceived);
    QSignalSpy audioSpy(&env.bridge, &SpeechBridge::audioReady);
    QSignalSpy errorSpy(&env.bridge, &SpeechBridge::errorOccurred);

    const QVector<QByteArray> packets = realOpusPackets();
    QCOMPARE(packets.size(), 7);
    QVERIFY(waitFor([&]() { return env.bridge.startListening(QStringLiteral("vs-1")); }, 3000));
    for (const QByteArray &packet : packets)
        QVERIFY(env.bridge.pushAudio(QStringLiteral("vs-1"), packet));
    QVERIFY(env.bridge.stopListening(QStringLiteral("vs-1")));

    QVERIFY(waitFor([&]() { return finalSpy.count() == 1; }));
    QCOMPARE(env.stt.startCount, 1);
    QCOMPARE(env.stt.endCount, 1);
    QVERIFY(env.stt.binaryCount >= 1);
    QCOMPARE(finalSpy.at(0).at(0).toString(), QStringLiteral("vs-1"));
    QCOMPARE(finalSpy.at(0).at(1).toString(), env.stt.finalText);

    // Opus 48 kHz décodé en PCM16 16 kHz : 7 paquets de 20 ms donnent
    // environ 4,2 Ko (et non 13,4 Ko en 48 kHz).
    QCOMPARE(env.stt.receivedPcm.size() % 2, 0);
    QVERIFY2(env.stt.receivedPcm.size() >= 3500 && env.stt.receivedPcm.size() <= 5000,
             qPrintable(QStringLiteral("taille PCM reçue : %1 octets")
                            .arg(env.stt.receivedPcm.size())));
    int loudSamples = 0;
    for (int offset = 0; offset + 1 < env.stt.receivedPcm.size(); offset += 2) {
        const qint16 sample = qint16(le16(env.stt.receivedPcm, offset));
        if (qAbs(int(sample)) > 100)
            ++loudSamples;
    }
    QVERIFY(loudSamples > 100);

    QVERIFY(env.bridge.askAssistant(QStringLiteral("vs-1"), env.stt.finalText));
    QVERIFY(waitFor([&]() { return replySpy.count() == 1; }));
    QCOMPARE(env.assistant.messages, QStringList{ env.stt.finalText });
    QCOMPARE(replySpy.at(0).at(0).toString(), QStringLiteral("vs-1"));
    QCOMPARE(replySpy.at(0).at(1).toString(), env.assistant.answer);
    const QString conversationId = replySpy.at(0).at(2).toString();
    QVERIFY(conversationId.startsWith(QStringLiteral("conv_")));

    QVERIFY(env.bridge.synthesize(QStringLiteral("vs-1"), env.assistant.answer));
    QVERIFY(waitFor([&]() { return audioSpy.count() == 1; }, 8000));
    QCOMPARE(env.tts.synthCount, 1);
    QCOMPARE(env.tts.lastText, env.assistant.answer);
    QVERIFY(errorSpy.isEmpty());

    const QByteArray wav = audioSpy.at(0).at(1).toByteArray();
    QCOMPARE(audioSpy.at(0).at(0).toString(), QStringLiteral("vs-1"));
    QVERIFY(wav.size() == 44 + env.tts.pcm.size());
    QCOMPARE(wav.mid(0, 4), QByteArrayLiteral("RIFF"));
    QCOMPARE(le32(wav, 4), quint32(36 + env.tts.pcm.size()));
    QCOMPARE(wav.mid(8, 4), QByteArrayLiteral("WAVE"));
    QCOMPARE(wav.mid(12, 4), QByteArrayLiteral("fmt "));
    QCOMPARE(le32(wav, 16), quint32(16));
    QCOMPARE(le16(wav, 20), quint16(1));       // PCM
    QCOMPARE(le16(wav, 22), quint16(1));       // mono
    QCOMPARE(le32(wav, 24), quint32(24000));   // 24 kHz
    QCOMPARE(le32(wav, 28), quint32(48000));   // octets par seconde
    QCOMPARE(le16(wav, 32), quint16(2));       // alignement de bloc
    QCOMPARE(le16(wav, 34), quint16(16));      // 16 bits
    QCOMPARE(wav.mid(36, 4), QByteArrayLiteral("data"));
    QCOMPARE(le32(wav, 40), quint32(env.tts.pcm.size()));
    QCOMPARE(wav.mid(44), env.tts.pcm);
}

void TestApiVoiceBackend::testAssistantError()
{
    VoiceBackendEnv env;
    env.assistant.errorMode = true;
    QVERIFY(env.start());

    QSignalSpy replySpy(&env.bridge, &SpeechBridge::replyReceived);
    QSignalSpy errorSpy(&env.bridge, &SpeechBridge::errorOccurred);
    QVERIFY(env.bridge.askAssistant(QStringLiteral("vs-err"), QStringLiteral("bonjour")));
    QVERIFY(waitFor([&]() { return errorSpy.count() == 1; }));
    QCOMPARE(errorSpy.at(0).at(0).toString(), QStringLiteral("vs-err"));
    QCOMPARE(errorSpy.at(0).at(1).toString(), QStringLiteral("internal_error"));
    QCOMPARE(errorSpy.at(0).at(2).toString(), env.assistant.errorMessage);
    QVERIFY(replySpy.isEmpty());
}

void TestApiVoiceBackend::testTtsError()
{
    VoiceBackendEnv env;
    env.tts.errorMode = true;
    QVERIFY(env.start());

    QSignalSpy audioSpy(&env.bridge, &SpeechBridge::audioReady);
    QSignalSpy errorSpy(&env.bridge, &SpeechBridge::errorOccurred);
    QVERIFY(env.bridge.synthesize(QStringLiteral("vs-tts"), QStringLiteral("bonjour")));
    QVERIFY(waitFor([&]() { return errorSpy.count() == 1; }, 8000));
    QCOMPARE(errorSpy.at(0).at(0).toString(), QStringLiteral("vs-tts"));
    QCOMPARE(errorSpy.at(0).at(1).toString(), QStringLiteral("subsystem_unavailable"));
    QVERIFY(!errorSpy.at(0).at(2).toString().isEmpty());
    QVERIFY(audioSpy.isEmpty());
}

void TestApiVoiceBackend::testSttError()
{
    VoiceBackendEnv env;
    env.stt.errorOnEnd = true;
    QVERIFY(env.start());

    QSignalSpy finalSpy(&env.bridge, &SpeechBridge::finalText);
    QSignalSpy errorSpy(&env.bridge, &SpeechBridge::errorOccurred);
    const QVector<QByteArray> packets = realOpusPackets();
    QVERIFY(waitFor([&]() { return env.bridge.startListening(QStringLiteral("vs-stt")); }, 3000));
    QVERIFY(env.bridge.pushAudio(QStringLiteral("vs-stt"), packets.first()));
    QVERIFY(env.bridge.stopListening(QStringLiteral("vs-stt")));

    QVERIFY(waitFor([&]() { return errorSpy.count() == 1; }));
    QCOMPARE(errorSpy.at(0).at(0).toString(), QStringLiteral("vs-stt"));
    QCOMPARE(errorSpy.at(0).at(1).toString(), QStringLiteral("subsystem_unavailable"));
    QCOMPARE(errorSpy.at(0).at(2).toString(), env.stt.errorMessage);
    QVERIFY(finalSpy.isEmpty());
}

void TestApiVoiceBackend::testInvalidOpusError()
{
    VoiceBackendEnv env;
    QVERIFY(env.start());

    QSignalSpy finalSpy(&env.bridge, &SpeechBridge::finalText);
    QSignalSpy errorSpy(&env.bridge, &SpeechBridge::errorOccurred);
    QVERIFY(waitFor([&]() { return env.bridge.startListening(QStringLiteral("vs-bad")); }, 3000));
    QVERIFY(env.bridge.pushAudio(QStringLiteral("vs-bad"),
                                 QByteArrayLiteral("not-an-opus-packet")));
    QVERIFY(env.bridge.stopListening(QStringLiteral("vs-bad")));

    QVERIFY(waitFor([&]() { return errorSpy.count() == 1; }, 8000));
    QCOMPARE(errorSpy.at(0).at(0).toString(), QStringLiteral("vs-bad"));
    QCOMPARE(errorSpy.at(0).at(1).toString(), QStringLiteral("internal_error"));
    QVERIFY(!errorSpy.at(0).at(2).toString().isEmpty());
    QVERIFY(finalSpy.isEmpty());
}

// Une demande du WebSocket voix indique localVoice=false à l'assistant ;
// une demande texte normale garde la voix locale (localVoice=true).
void TestApiVoiceBackend::testVoiceAskDisablesLocalPipelineVoice()
{
    VoiceBackendEnv env;
    QVERIFY(env.start());

    QSignalSpy replySpy(&env.bridge, &SpeechBridge::replyReceived);
    QVERIFY(env.bridge.askAssistant(QStringLiteral("vs-voice"),
                                    QStringLiteral("Bonjour")));
    QVERIFY(waitFor([&]() { return replySpy.count() == 1; }));
    QCOMPARE(env.assistant.localVoiceFlags.size(), 1);
    QCOMPARE(env.assistant.localVoiceFlags.at(0), false);

    QSignalSpy apiSpy(&env.assistant.backend, &AssistantBackend::requestAnswered);
    QVERIFY(env.assistant.backend.request(QStringLiteral("api-1"),
                                          QStringLiteral("Question API")));
    QVERIFY(waitFor([&]() { return apiSpy.count() == 1; }));
    QCOMPARE(env.assistant.localVoiceFlags.size(), 2);
    QCOMPARE(env.assistant.localVoiceFlags.at(0), false);
    QCOMPARE(env.assistant.localVoiceFlags.at(1), true);
}

// Deux platines différentes capturent en même temps : les deux captures sont
// acceptées, gardent leur propre flux STT et produisent chacune leur réponse.
void TestApiVoiceBackend::testMultipleSimultaneousCaptures()
{
    VoiceBackendEnv env;
    QVERIFY(env.start());

    QSignalSpy finalSpy(&env.bridge, &SpeechBridge::finalText);
    QSignalSpy replySpy(&env.bridge, &SpeechBridge::replyReceived);
    QSignalSpy audioSpy(&env.bridge, &SpeechBridge::audioReady);
    QSignalSpy errorSpy(&env.bridge, &SpeechBridge::errorOccurred);

    const QVector<QByteArray> packets = realOpusPackets();
    QCOMPARE(packets.size(), 7);
    QVERIFY(env.bridge.startListening(QStringLiteral("vs-platine-1")));
    QVERIFY(env.bridge.startListening(QStringLiteral("vs-platine-2")));
    QVERIFY(!env.bridge.startListening(QStringLiteral("vs-platine-1")));

    for (int index = 0; index < packets.size(); ++index) {
        QVERIFY(env.bridge.pushAudio(QStringLiteral("vs-platine-1"),
                                     packets.at(index)));
        if (index < 4) {
            QVERIFY(env.bridge.pushAudio(QStringLiteral("vs-platine-2"),
                                         packets.at(index)));
        }
    }
    QVERIFY(env.bridge.stopListening(QStringLiteral("vs-platine-1")));
    QVERIFY(env.bridge.stopListening(QStringLiteral("vs-platine-2")));

    QVERIFY(waitFor([&]() { return finalSpy.count() == 2; }, 8000));
    QVERIFY(errorSpy.isEmpty());
    QCOMPARE(env.stt.connectionCount, 2);
    QCOMPARE(env.stt.endCount, 2);

    QStringList finalSessions;
    for (int index = 0; index < finalSpy.count(); ++index) {
        finalSessions.append(finalSpy.at(index).at(0).toString());
        QCOMPARE(finalSpy.at(index).at(1).toString(), env.stt.finalText);
    }
    finalSessions.sort();
    QCOMPARE(finalSessions, QStringList({ QStringLiteral("vs-platine-1"),
                                          QStringLiteral("vs-platine-2") }));

    // Chaque capture a envoyé son propre PCM : 4 paquets ~2,3 Ko et
    // 7 paquets ~4,2 Ko en PCM16 16 kHz.
    QCOMPARE(env.stt.endedPcmSizes.size(), 2);
    const int small = qMin(env.stt.endedPcmSizes.at(0), env.stt.endedPcmSizes.at(1));
    const int large = qMax(env.stt.endedPcmSizes.at(0), env.stt.endedPcmSizes.at(1));
    QVERIFY2(small >= 1800 && small <= 3000,
             qPrintable(QStringLiteral("petit flux PCM : %1 octets").arg(small)));
    QVERIFY2(large >= 3500 && large <= 5000,
             qPrintable(QStringLiteral("grand flux PCM : %1 octets").arg(large)));

    QVERIFY(env.bridge.askAssistant(QStringLiteral("vs-platine-1"),
                                    env.stt.finalText));
    QVERIFY(env.bridge.askAssistant(QStringLiteral("vs-platine-2"),
                                    env.stt.finalText));
    QVERIFY(waitFor([&]() { return replySpy.count() == 2; }, 5000));
    QStringList replySessions;
    for (int index = 0; index < replySpy.count(); ++index)
        replySessions.append(replySpy.at(index).at(0).toString());
    replySessions.sort();
    QCOMPARE(replySessions, QStringList({ QStringLiteral("vs-platine-1"),
                                         QStringLiteral("vs-platine-2") }));

    QVERIFY(env.bridge.synthesize(QStringLiteral("vs-platine-1"),
                                  env.assistant.answer));
    QVERIFY(env.bridge.synthesize(QStringLiteral("vs-platine-2"),
                                  env.assistant.answer));
    QVERIFY(waitFor([&]() { return audioSpy.count() == 2; }, 8000));
    QStringList audioSessions;
    for (int index = 0; index < audioSpy.count(); ++index)
        audioSessions.append(audioSpy.at(index).at(0).toString());
    audioSessions.sort();
    QCOMPARE(audioSessions, QStringList({ QStringLiteral("vs-platine-1"),
                                         QStringLiteral("vs-platine-2") }));
    QVERIFY(errorSpy.isEmpty());
}

// Une erreur STT sur une capture ne coupe pas l'autre capture simultanée.
void TestApiVoiceBackend::testSttErrorIsolatedToCapture()
{
    VoiceBackendEnv env;
    env.stt.failOnConnection = 2;
    QVERIFY(env.start());

    QSignalSpy finalSpy(&env.bridge, &SpeechBridge::finalText);
    QSignalSpy errorSpy(&env.bridge, &SpeechBridge::errorOccurred);
    const QVector<QByteArray> packets = realOpusPackets();
    QVERIFY(env.bridge.startListening(QStringLiteral("vs-a")));
    QVERIFY(env.bridge.startListening(QStringLiteral("vs-b")));
    QVERIFY(env.bridge.pushAudio(QStringLiteral("vs-a"), packets.first()));
    QVERIFY(env.bridge.pushAudio(QStringLiteral("vs-b"), packets.first()));
    QVERIFY(env.bridge.stopListening(QStringLiteral("vs-a")));
    QVERIFY(env.bridge.stopListening(QStringLiteral("vs-b")));

    QVERIFY(waitFor([&]() {
        return finalSpy.count() == 1 && errorSpy.count() == 1;
    }, 8000));
    const QString finalSession = finalSpy.at(0).at(0).toString();
    const QString errorSession = errorSpy.at(0).at(0).toString();
    QVERIFY(finalSession != errorSession);
    QCOMPARE(finalSpy.at(0).at(1).toString(), env.stt.finalText);
    QCOMPARE(errorSpy.at(0).at(1).toString(), QStringLiteral("subsystem_unavailable"));
    QCOMPARE(errorSpy.at(0).at(2).toString(), env.stt.errorMessage);
    QCOMPARE(env.stt.connectionCount, 2);
    QCOMPARE(env.stt.endCount, 2);
}

// Serveur STT injoignable : la capture échoue en subsystem_unavailable.
void TestApiVoiceBackend::testSttUnavailableError()
{
    QTcpServer probe;
    QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
    const quint16 closedPort = probe.serverPort();
    probe.close();

    VoiceBackendEnv env;
    QVERIFY(env.start(QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(closedPort))));
    QSignalSpy finalSpy(&env.bridge, &SpeechBridge::finalText);
    QSignalSpy errorSpy(&env.bridge, &SpeechBridge::errorOccurred);
    QVERIFY(env.bridge.startListening(QStringLiteral("vs-down")));
    QVERIFY(env.bridge.pushAudio(QStringLiteral("vs-down"),
                                 realOpusPackets().first()));
    QVERIFY(env.bridge.stopListening(QStringLiteral("vs-down")));

    QVERIFY(waitFor([&]() { return errorSpy.count() == 1; }, 5000));
    QCOMPARE(errorSpy.at(0).at(0).toString(), QStringLiteral("vs-down"));
    QCOMPARE(errorSpy.at(0).at(1).toString(), QStringLiteral("subsystem_unavailable"));
    QCOMPARE(errorSpy.at(0).at(2).toString(),
             QStringLiteral("Service de reconnaissance vocale indisponible"));
    QVERIFY(finalSpy.isEmpty());
}

// Le faux serveur STT ferme réellement la connexion pendant une capture
// active : erreur subsystem_unavailable, capture supprimée, puis nouvelle
// capture réussie.
void TestApiVoiceBackend::testSttDisconnectedDuringCapture()
{
    VoiceBackendEnv env;
    QVERIFY(env.start());

    QSignalSpy finalSpy(&env.bridge, &SpeechBridge::finalText);
    QSignalSpy errorSpy(&env.bridge, &SpeechBridge::errorOccurred);
    const QVector<QByteArray> packets = realOpusPackets();
    QVERIFY(env.bridge.startListening(QStringLiteral("vs-cut")));
    QVERIFY(env.bridge.pushAudio(QStringLiteral("vs-cut"), packets.first()));
    QVERIFY(waitFor([&]() {
        return env.stt.connectionCount == 1 && env.stt.startCount == 1;
    }));

    env.stt.closeClients();
    QVERIFY(waitFor([&]() { return errorSpy.count() == 1; }));
    QCOMPARE(errorSpy.at(0).at(0).toString(), QStringLiteral("vs-cut"));
    QCOMPARE(errorSpy.at(0).at(1).toString(), QStringLiteral("subsystem_unavailable"));
    QCOMPARE(errorSpy.at(0).at(2).toString(),
             QStringLiteral("Service de reconnaissance vocale indisponible"));
    QVERIFY(finalSpy.isEmpty());

    // La capture est supprimée : aucune trame ni fin acceptée après l'erreur.
    QVERIFY(!env.bridge.pushAudio(QStringLiteral("vs-cut"), packets.at(1)));
    QVERIFY(!env.bridge.stopListening(QStringLiteral("vs-cut")));
    QCOMPARE(env.stt.endCount, 0);

    // Une nouvelle capture se connecte et réussit après la coupure.
    QVERIFY(env.bridge.startListening(QStringLiteral("vs-after-cut")));
    for (const QByteArray &packet : packets)
        QVERIFY(env.bridge.pushAudio(QStringLiteral("vs-after-cut"), packet));
    QVERIFY(env.bridge.stopListening(QStringLiteral("vs-after-cut")));
    QVERIFY(waitFor([&]() { return finalSpy.count() == 1; }, 8000));
    QCOMPARE(finalSpy.at(0).at(0).toString(), QStringLiteral("vs-after-cut"));
    QCOMPARE(finalSpy.at(0).at(1).toString(), env.stt.finalText);
    QCOMPARE(errorSpy.count(), 1);
    QCOMPARE(env.stt.connectionCount, 2);
    QCOMPARE(env.stt.endCount, 1);
}

QTEST_MAIN(TestApiVoiceBackend)
#include "test_api_voice_backend.moc"
