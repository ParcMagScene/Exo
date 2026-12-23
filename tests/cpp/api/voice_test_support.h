#pragma once

#include "AssistantController.h"

#include <QByteArray>
#include <QHash>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVector>
#include <QWebSocket>
#include <QWebSocketProtocol>
#include <QWebSocketServer>

namespace VoiceTestSupport {

// Paquets Opus réels (20 ms, 48 kHz, mono) pour tester le décodage.
inline QVector<QByteArray> realOpusPackets()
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

// Faux serveur STT : protocole de stt_server.py. Reçoit le PCM16 16 kHz
// précédé du numéro de séquence de StreamingSTT et renvoie final ou erreur.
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
    QString partialText;
    bool errorOnEnd = false;
    int failOnConnection = -1;
    int closeOnStartConnection = 0;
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
            m_partialSent[socket] = false;
            if (closeOnStartConnection > 0
                && m_connectionIndex.value(socket) == closeOnStartConnection) {
                QTimer::singleShot(10, socket, [socket]() {
                    socket->close(QWebSocketProtocol::CloseCodeGoingAway,
                                  QStringLiteral("coupure test"));
                });
            }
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
        if (!partialText.isEmpty() && !m_partialSent.value(socket)) {
            m_partialSent[socket] = true;
            sendJson(socket, QJsonObject{
                { QStringLiteral("type"), QStringLiteral("partial") },
                { QStringLiteral("text"), partialText },
            });
        }
    }

    QWebSocketServer *m_server = nullptr;
    QHash<QWebSocket *, QByteArray> m_pcmBySocket;
    QHash<QWebSocket *, int> m_connectionIndex;
    QHash<QWebSocket *, bool> m_partialSent;
};

// Faux serveur TTS : protocole de services/xtts/server_ws.py.
class FakeTtsServer : public QObject
{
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

} // namespace VoiceTestSupport
