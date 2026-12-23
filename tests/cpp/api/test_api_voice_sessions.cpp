#include "ApiModule.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "TokenStore.h"
#include "VoiceSessionManager.h"
#include "WsTicketStore.h"

#include <QDateTime>
#include <QDir>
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
#include <QtTest/QtTest>

// ═══════════════════════════════════════════════════════
//  test_api_voice_sessions — T-32 : sessions micro.
//  Couvre VX-01, VX-06, VX-07, RL-09 et RL-10.
//  Une seule session active par platine ; seuls les
//  appareils "panel" avec le rôle "pilotage" ouvrent une
//  session ; le jeton créateur est le seul à lire ou
//  arrêter sa session.
// ═══════════════════════════════════════════════════════

namespace {

struct HttpResult {
    int status = 0;
    QByteArray raw;
    QJsonObject json;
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

QJsonObject errorDetails(const QJsonObject &json)
{
    return json.value(QStringLiteral("error"))
        .toObject()
        .value(QStringLiteral("details"))
        .toObject();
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

QJsonObject validVoiceBody()
{
    return QJsonObject{ { QStringLiteral("deviceName"), QStringLiteral("Platine entrée") },
                        { QStringLiteral("language"), QStringLiteral("fr-FR") },
                        { QStringLiteral("mode"), QStringLiteral("push_to_talk") } };
}

struct VoiceServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString configPath;

    QString panelToken;
    QString panelTokenId;
    QString samePanelToken;
    QString samePanelTokenId;
    QString otherPanelToken;
    QString otherPanelTokenId;
    QString panelLectureToken;
    QString panelLectureTokenId;
    QString mobilePilotageToken;
    QString mobilePilotageTokenId;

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
            && issue(QStringLiteral("Platine entrée 2"), QStringLiteral("panel"),
                     QStringLiteral("pilotage"), QStringLiteral("voice-panel-01"),
                     &samePanelToken, &samePanelTokenId)
            && issue(QStringLiteral("Platine salon"), QStringLiteral("panel"),
                     QStringLiteral("pilotage"), QStringLiteral("voice-panel-02"),
                     &otherPanelToken, &otherPanelTokenId)
            && issue(QStringLiteral("Platine lecture"), QStringLiteral("panel"),
                     QStringLiteral("lecture"), QStringLiteral("voice-panel-03"),
                     &panelLectureToken, &panelLectureTokenId)
            && issue(QStringLiteral("Smartphone pilotage"), QStringLiteral("mobile"),
                     QStringLiteral("pilotage"), QStringLiteral("voice-mobile-01"),
                     &mobilePilotageToken, &mobilePilotageTokenId);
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

QString sessionPath(const QString &voiceSessionId)
{
    return QStringLiteral("/api/v1/voice/sessions/") + voiceSessionId;
}

} // namespace

class TestApiVoiceSessions : public QObject
{
    Q_OBJECT

private slots:
    void testVX01OuvrirSessionEtTicketCourt();
    void testVX06ArreterSessionEtProprietaire();
    void testVX07UneSeuleSessionParPlatine();
    void testRL09RL10ControlesAcces();
    void testValidationEtExpiration();
};

void TestApiVoiceSessions::testVX01OuvrirSessionEtTicketCourt()
{
    QDateTime clock = QDateTime::fromString(
        QStringLiteral("2026-12-23T10:00:00Z"), Qt::ISODate).toUTC();
    VoiceServer server;
    QVERIFY(server.start());
    server.module.voiceSessionManager()->setClock([&clock]() { return clock; });

    const HttpResult created = server.post(
        QStringLiteral("/api/v1/voice/sessions"), server.panelToken, validVoiceBody());
    QCOMPARE(created.status, 201);
    const QString voiceSessionId =
        created.json.value(QStringLiteral("voiceSessionId")).toString();
    const QString wsUrlText = created.json.value(QStringLiteral("wsUrl")).toString();
    QVERIFY(voiceSessionId.startsWith(QStringLiteral("voice_")));
    QCOMPARE(created.json.value(QStringLiteral("expiresIn")).toInt(), 60);
    QCOMPARE(created.json.value(QStringLiteral("state")).toString(),
             QStringLiteral("idle"));
    QVERIFY(!wsUrlText.isEmpty());

    const QUrl wsUrl(wsUrlText);
    QVERIFY(wsUrl.isValid());
    QCOMPARE(wsUrl.scheme(), QStringLiteral("wss"));
    QCOMPARE(wsUrl.host(), QStringLiteral("exo.hal9000.local"));
    QCOMPARE(wsUrl.port(), 4443);
    QCOMPARE(wsUrl.path(), QStringLiteral("/api/v1/voice/ws"));
    const QUrlQuery query(wsUrl);
    const QString ticket = query.queryItemValue(QStringLiteral("ticket"),
                                               QUrl::FullyDecoded);
    QVERIFY(ticket.startsWith(QStringLiteral("vct_")));

    // Ticket court : 60 s, usage unique, lié au jeton et à la session.
    WsTicketStore::Ticket ticketInfo;
    QVERIFY(server.module.wsTicketStore()->consume(ticket, &ticketInfo));
    QCOMPARE(ticketInfo.kind, WsTicketStore::Kind::Voice);
    QCOMPARE(ticketInfo.voiceSessionId, voiceSessionId);
    QCOMPARE(ticketInfo.tokenId, server.panelTokenId);
    QCOMPARE(ticketInfo.deviceType, QStringLiteral("panel"));
    QCOMPARE(ticketInfo.role, QStringLiteral("pilotage"));
    QVERIFY(ticketInfo.expiresAt.isValid());
    QVERIFY(ticketInfo.expiresAt > server.module.wsTicketStore()->now());
    QVERIFY(!server.module.wsTicketStore()->consume(ticket, &ticketInfo));

    const HttpResult state = server.get(sessionPath(voiceSessionId),
                                        server.panelToken);
    QCOMPARE(state.status, 200);
    QCOMPARE(state.json.value(QStringLiteral("voiceSessionId")).toString(),
             voiceSessionId);
    QCOMPARE(state.json.value(QStringLiteral("wsUrl")).toString(), wsUrlText);
    QCOMPARE(state.json.value(QStringLiteral("state")).toString(),
             QStringLiteral("idle"));
    const int expiresIn = state.json.value(QStringLiteral("expiresIn")).toInt();
    QVERIFY(expiresIn >= 1 && expiresIn <= 60);

    // La session n'est lisible que par le jeton qui l'a créée.
    QCOMPARE(server.get(sessionPath(voiceSessionId), server.samePanelToken).status,
             404);
    QCOMPARE(server.get(sessionPath(voiceSessionId), server.otherPanelToken).status,
             404);
    QCOMPARE(server.get(sessionPath(voiceSessionId),
                        server.mobilePilotageToken).status,
             403);

    // L'audit trace l'ouverture sans exposer le ticket, wsUrl ni le jeton.
    QFile auditFile(
        QDir(server.temp.filePath(QStringLiteral("audit")))
            .filePath(QStringLiteral("audit.jsonl")));
    QVERIFY(auditFile.open(QIODevice::ReadOnly));
    const QByteArray audit = auditFile.readAll();
    QVERIFY(audit.contains("voice.session.open"));
    QVERIFY(!audit.contains(ticket.toUtf8()));
    QVERIFY(!audit.contains(wsUrlText.toUtf8()));
    QVERIFY(!audit.contains(server.panelToken.toUtf8()));
}

void TestApiVoiceSessions::testVX06ArreterSessionEtProprietaire()
{
    QDateTime clock = QDateTime::fromString(
        QStringLiteral("2026-12-23T10:10:00Z"), Qt::ISODate).toUTC();
    VoiceServer server;
    QVERIFY(server.start());
    server.module.voiceSessionManager()->setClock([&clock]() { return clock; });

    const HttpResult created = server.post(
        QStringLiteral("/api/v1/voice/sessions"), server.panelToken, validVoiceBody());
    QCOMPARE(created.status, 201);
    const QString voiceSessionId =
        created.json.value(QStringLiteral("voiceSessionId")).toString();

    // Simulation d'une session en cours d'écoute avant l'arrêt.
    QVERIFY(server.module.voiceSessionManager()->setState(
        voiceSessionId, server.panelTokenId, QStringLiteral("listening")));
    const HttpResult listening = server.get(sessionPath(voiceSessionId),
                                            server.panelToken);
    QCOMPARE(listening.status, 200);
    QCOMPARE(listening.json.value(QStringLiteral("state")).toString(),
             QStringLiteral("listening"));

    bool stopped = false;
    QString stoppedId;
    QString stoppedToken;
    QString stoppedReason;
    QObject::connect(server.module.voiceSessionManager(),
                     &VoiceSessionManager::sessionStopped, &server.module,
                     [&](const QString &id, const QString &tokenId,
                         const QString &reason) {
                         stopped = true;
                         stoppedId = id;
                         stoppedToken = tokenId;
                         stoppedReason = reason;
                     });

    // Un autre jeton, même sur la même platine, ne peut pas arrêter la session.
    QCOMPARE(server.del(sessionPath(voiceSessionId), server.samePanelToken).status,
             404);
    QCOMPARE(server.del(sessionPath(voiceSessionId), server.otherPanelToken).status,
             404);
    QCOMPARE(server.get(sessionPath(voiceSessionId), server.panelToken).status,
             200);

    const HttpResult closed = server.del(sessionPath(voiceSessionId),
                                         server.panelToken);
    QCOMPARE(closed.status, 204);
    QVERIFY(closed.raw.isEmpty());
    QVERIFY(stopped);
    QCOMPARE(stoppedId, voiceSessionId);
    QCOMPARE(stoppedToken, server.panelTokenId);
    QCOMPARE(stoppedReason, QStringLiteral("cancelled"));

    // La session arrêtée n'existe plus et la place de la platine est libérée.
    QCOMPARE(server.get(sessionPath(voiceSessionId), server.panelToken).status,
             404);
    QCOMPARE(server.del(sessionPath(voiceSessionId), server.panelToken).status,
             404);
    QCOMPARE(server.module.voiceSessionManager()->activeSessionCount(), 0);
    const HttpResult reopened = server.post(
        QStringLiteral("/api/v1/voice/sessions"), server.panelToken, validVoiceBody());
    QCOMPARE(reopened.status, 201);
    QVERIFY(reopened.json.value(QStringLiteral("voiceSessionId")).toString()
            != voiceSessionId);
}

void TestApiVoiceSessions::testVX07UneSeuleSessionParPlatine()
{
    QDateTime clock = QDateTime::fromString(
        QStringLiteral("2026-12-23T10:20:00Z"), Qt::ISODate).toUTC();
    VoiceServer server;
    QVERIFY(server.start());
    server.module.voiceSessionManager()->setClock([&clock]() { return clock; });

    const HttpResult first = server.post(
        QStringLiteral("/api/v1/voice/sessions"), server.panelToken, validVoiceBody());
    QCOMPARE(first.status, 201);
    const QString firstId =
        first.json.value(QStringLiteral("voiceSessionId")).toString();
    QCOMPARE(server.module.wsTicketStore()->size(), 1);

    // Même jeton : refus.
    const HttpResult second = server.post(
        QStringLiteral("/api/v1/voice/sessions"), server.panelToken, validVoiceBody());
    QCOMPARE(second.status, 409);
    QCOMPARE(errorCode(second.json), QStringLiteral("conflict"));

    // Autre jeton de la même platine (même deviceId) : refus aussi.
    const HttpResult samePanel = server.post(
        QStringLiteral("/api/v1/voice/sessions"), server.samePanelToken,
        validVoiceBody());
    QCOMPARE(samePanel.status, 409);
    QCOMPARE(errorCode(samePanel.json), QStringLiteral("conflict"));
    QCOMPARE(server.module.wsTicketStore()->size(), 1);
    QCOMPARE(server.module.voiceSessionManager()->activeSessionCount(), 1);

    // Une autre platine peut ouvrir sa propre session.
    const HttpResult other = server.post(
        QStringLiteral("/api/v1/voice/sessions"), server.otherPanelToken,
        validVoiceBody());
    QCOMPARE(other.status, 201);
    const QString otherId =
        other.json.value(QStringLiteral("voiceSessionId")).toString();
    QVERIFY(otherId != firstId);
    QCOMPARE(server.module.voiceSessionManager()->activeSessionCount(), 2);
    QCOMPARE(server.module.wsTicketStore()->size(), 2);
    QCOMPARE(server.get(sessionPath(otherId), server.panelToken).status, 404);
    QCOMPARE(server.get(sessionPath(firstId), server.otherPanelToken).status, 404);

    // Fermer la première session libère uniquement sa platine.
    QCOMPARE(server.del(sessionPath(firstId), server.panelToken).status, 204);
    const HttpResult reopened = server.post(
        QStringLiteral("/api/v1/voice/sessions"), server.panelToken, validVoiceBody());
    QCOMPARE(reopened.status, 201);
    QCOMPARE(server.module.voiceSessionManager()->activeSessionCount(), 2);
}

void TestApiVoiceSessions::testRL09RL10ControlesAcces()
{
    VoiceServer server;
    QVERIFY(server.start());

    // RL-09 : jeton mobile en pilotage -> 403 panel_required.
    const HttpResult mobile = server.post(
        QStringLiteral("/api/v1/voice/sessions"), server.mobilePilotageToken,
        validVoiceBody());
    QCOMPARE(mobile.status, 403);
    QCOMPARE(errorCode(mobile.json), QStringLiteral("panel_required"));

    // RL-10 : jeton panel en lecture -> 403 forbidden.
    const HttpResult lecture = server.post(
        QStringLiteral("/api/v1/voice/sessions"), server.panelLectureToken,
        validVoiceBody());
    QCOMPARE(lecture.status, 403);
    QCOMPARE(errorCode(lecture.json), QStringLiteral("forbidden"));

    QCOMPARE(server.module.voiceSessionManager()->activeSessionCount(), 0);
    QCOMPARE(server.module.wsTicketStore()->size(), 0);

    const QString path = sessionPath(QStringLiteral("voice_inexistante"));
    QCOMPARE(server.get(path, server.mobilePilotageToken).status, 403);
    QCOMPARE(errorCode(server.get(path, server.mobilePilotageToken).json),
             QStringLiteral("panel_required"));
    QCOMPARE(server.del(path, server.panelLectureToken).status, 403);
    QCOMPARE(errorCode(server.del(path, server.panelLectureToken).json),
             QStringLiteral("forbidden"));
}

void TestApiVoiceSessions::testValidationEtExpiration()
{
    QDateTime clock = QDateTime::fromString(
        QStringLiteral("2026-12-23T10:30:00Z"), Qt::ISODate).toUTC();
    VoiceServer server;
    QVERIFY(server.start());
    server.module.voiceSessionManager()->setClock([&clock]() { return clock; });

    const QString sessionsPath = QStringLiteral("/api/v1/voice/sessions");

    // Corps invalide ou non JSON.
    const HttpResult emptyBody = httpRequest(
        server.port, QByteArrayLiteral("POST"), sessionsPath, QByteArray(),
        bearerHeaders(server.panelToken, true));
    QCOMPARE(emptyBody.status, 422);
    QCOMPARE(errorCode(emptyBody.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(emptyBody.json).contains(QStringLiteral("body")));

    // deviceName obligatoire.
    const HttpResult missingName = server.post(
        sessionsPath, server.panelToken,
        QJsonObject{ { QStringLiteral("language"), QStringLiteral("fr-FR") } });
    QCOMPARE(missingName.status, 422);
    QCOMPARE(errorCode(missingName.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(missingName.json).contains(QStringLiteral("deviceName")));

    // Mode inconnu refusé.
    const HttpResult badMode = server.post(
        sessionsPath, server.panelToken,
        QJsonObject{ { QStringLiteral("deviceName"), QStringLiteral("Platine") },
                     { QStringLiteral("mode"), QStringLiteral("continuous") } });
    QCOMPARE(badMode.status, 422);
    QCOMPARE(errorCode(badMode.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(badMode.json).contains(QStringLiteral("mode")));

    // Langue non textuelle refusée (le contrat n'impose ni taille ni contenu).
    const HttpResult badLanguage = server.post(
        sessionsPath, server.panelToken,
        QJsonObject{ { QStringLiteral("deviceName"), QStringLiteral("Platine") },
                     { QStringLiteral("language"), 42 } });
    QCOMPARE(badLanguage.status, 422);
    QCOMPARE(errorCode(badLanguage.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(badLanguage.json).contains(QStringLiteral("language")));
    QCOMPARE(server.module.voiceSessionManager()->activeSessionCount(), 0);

    // Valeurs par défaut : deviceName suffit.
    const HttpResult created = server.post(
        sessionsPath, server.panelToken,
        QJsonObject{ { QStringLiteral("deviceName"), QStringLiteral("Platine entrée") } });
    QCOMPARE(created.status, 201);
    const QString sessionId =
        created.json.value(QStringLiteral("voiceSessionId")).toString();
    QCOMPARE(created.json.value(QStringLiteral("state")).toString(),
             QStringLiteral("idle"));

    // À 59,5 s, la session existe encore avec expiresIn = 1.
    clock = clock.addMSecs(59500);
    const HttpResult almost = server.get(sessionPath(sessionId), server.panelToken);
    QCOMPARE(almost.status, 200);
    QCOMPARE(almost.json.value(QStringLiteral("expiresIn")).toInt(), 1);

    // À 60 s, la session est expirée et la place est libérée.
    clock = clock.addMSecs(500);
    const HttpResult expired = server.get(sessionPath(sessionId), server.panelToken);
    QCOMPARE(expired.status, 404);
    QCOMPARE(errorCode(expired.json), QStringLiteral("not_found"));
    QCOMPARE(server.module.voiceSessionManager()->activeSessionCount(), 0);
    const HttpResult reopened = server.post(
        sessionsPath, server.panelToken,
        QJsonObject{ { QStringLiteral("deviceName"), QStringLiteral("Platine entrée") } });
    QCOMPARE(reopened.status, 201);
}

QTEST_MAIN(TestApiVoiceSessions)
#include "test_api_voice_sessions.moc"
