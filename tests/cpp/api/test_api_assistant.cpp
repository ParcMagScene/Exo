#include "ApiConfig.h"
#include "ApiModule.h"
#include "AssistantController.h"
#include "CommandManager.h"
#include "EventBus.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "TokenStore.h"

#include <QAbstractSocket>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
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
//  test_api_assistant — T-26 : assistant en texte.
//  Couvre CM-17 (question texte : 200 immédiat, ou 202 avec
//  conversationId puis assistant.final), CM-17-ASYNC, rôles,
//  validation, idempotence, erreurs orchestrateur et événements
//  assistant.started / assistant.final / assistant.error.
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

bool findAssistantEvent(ApiModule &module,
                        const QString &conversationId,
                        const QString &type,
                        QJsonObject *data = nullptr,
                        quint64 *seq = nullptr)
{
    bool found = false;
    for (const EventBus::Event &event : module.eventBus()->bufferedEvents()) {
        if (event.topic != QLatin1String("assistant:") + conversationId
            || event.type != type) {
            continue;
        }
        if (data)
            *data = event.data;
        if (seq)
            *seq = event.seq;
        found = true;
    }
    return found;
}

// Orchestrateur simulé : protocole existant agent_process -> agent_result.
struct FakeOrchestrator {
    QWebSocketServer server{ QStringLiteral("fake-orchestrator-assistant"),
                             QWebSocketServer::NonSecureMode };
    QUrl url;
    int delayMs = 0;
    bool failResult = false;
    bool closeOnConnect = false;
    bool realShape = false;
    QString answer = QStringLiteral("Le thermostat du salon indique 20,5 °C.");
    QString intent = QStringLiteral("query_temperature");
    QJsonObject realEntities;
    QJsonArray actions;
    QList<QJsonObject> requests;
    int agentProcessCount = 0;

    ~FakeOrchestrator() { server.close(); }

    static void send(QWebSocket *ws, const QJsonObject &object)
    {
        if (!ws || ws->state() != QAbstractSocket::ConnectedState)
            return;
        ws->sendTextMessage(
            QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    }

    void handleRequest(QWebSocket *ws, const QJsonObject &request)
    {
        if (request.value(QStringLiteral("type")).toString()
            != QLatin1String("agent_process")) {
            return;
        }
        ++agentProcessCount;
        requests.append(request);
        const QString text = request.value(QStringLiteral("text")).toString();
        QTimer::singleShot(delayMs, &server, [this, ws, text]() {
            if (!ws || ws->state() != QAbstractSocket::ConnectedState)
                return;
            if (realShape) {
                QJsonObject intentObject{
                    { QStringLiteral("text"), text },
                    { QStringLiteral("intent"), intent },
                    { QStringLiteral("intent_type"), QStringLiteral("action_simple") },
                    { QStringLiteral("confidence"), 0.95 },
                    { QStringLiteral("entities"), realEntities },
                    { QStringLiteral("goals"),
                      QJsonArray{ QJsonObject{
                          { QStringLiteral("type"), QStringLiteral("inferred") },
                          { QStringLiteral("text"), text } } } },
                    { QStringLiteral("constraints"), QJsonArray() },
                    { QStringLiteral("preferences"), QJsonArray() },
                    { QStringLiteral("dependencies"), QJsonArray() },
                    { QStringLiteral("implicit_intents"), QJsonArray() },
                    { QStringLiteral("use_claude"), false },
                    { QStringLiteral("engine"), QStringLiteral("regex") },
                };
                QJsonObject result;
                result.insert(QStringLiteral("type"), QStringLiteral("agent_result"));
                result.insert(QStringLiteral("input"), text);
                result.insert(QStringLiteral("stages"), QJsonObject{
                    { QStringLiteral("intent"), intentObject },
                    { QStringLiteral("context"),
                      QJsonObject{ { QStringLiteral("agent_state"),
                                     QStringLiteral("idle") } } },
                    { QStringLiteral("execution"),
                      QJsonObject{ { QStringLiteral("simple"), true },
                                   { QStringLiteral("status"),
                                     QStringLiteral("completed") } } },
                });
                result.insert(QStringLiteral("success"), true);
                result.insert(QStringLiteral("intent"), intentObject);
                result.insert(QStringLiteral("task_id"), QStringLiteral("task_001"));
                result.insert(QStringLiteral("elapsed_s"), 0.012);
                result.insert(QStringLiteral("final_state"), QStringLiteral("idle"));
                send(ws, result);
                return;
            }
            QJsonObject result;
            result.insert(QStringLiteral("type"), QStringLiteral("agent_result"));
            result.insert(QStringLiteral("input"), text);
            result.insert(QStringLiteral("success"), !failResult);
            result.insert(QStringLiteral("answer"), answer);
            result.insert(QStringLiteral("intent"), intent);
            result.insert(QStringLiteral("actions"), actions);
            if (failResult)
                result.insert(QStringLiteral("error"), QStringLiteral("Échec simulé"));
            send(ws, result);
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
                if (closeOnConnect) {
                    ws->close();
                    continue;
                }
                send(ws, QJsonObject{ { QStringLiteral("type"), QStringLiteral("ready") },
                                      { QStringLiteral("service"),
                                        QStringLiteral("orchestrator") } });
                QObject::connect(ws, &QWebSocket::textMessageReceived, ws,
                                 [this, ws](const QString &text) {
                                     const QJsonDocument document =
                                         QJsonDocument::fromJson(text.toUtf8());
                                     if (!document.isObject())
                                         return;
                                     handleRequest(ws, document.object());
                                 });
            }
        });
        return true;
    }
};

struct AssistantServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString lectureToken;
    QString pilotageToken;

    ~AssistantServer() { module.stop(); }

    bool start(const QUrl &orchestratorUrl, int immediateTimeoutMs)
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
        const QString configPath = temp.filePath(QStringLiteral("api.json"));
        if (!JsonFileStore::writeObject(configPath, root, &error))
            return false;

        module.setServiceRegistry(&registry);
        module.setOrchestratorUrl(orchestratorUrl);
        if (!module.start(configPath) || module.port() != port)
            return false;
        if (!module.assistantController())
            return false;
        module.assistantController()->setImmediateTimeoutMs(immediateTimeoutMs);

        TokenStore *store = module.tokenStore();
        const TokenStore::IssueResult lecture = store->issueToken(
            QStringLiteral("Platine assistant"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("assistant-lecture"));
        const TokenStore::IssueResult pilotage = store->issueToken(
            QStringLiteral("Smartphone assistant"), QStringLiteral("mobile"),
            QStringLiteral("pilotage"), QStringLiteral("assistant-pilotage"));
        if (!lecture.ok || !pilotage.ok)
            return false;
        lectureToken = lecture.plainToken;
        pilotageToken = pilotage.plainToken;
        return true;
    }

    Headers lectureHeaders() const { return bearerHeaders(lectureToken); }

    Headers pilotageHeaders(const QString &key = QString()) const
    {
        Headers headers = bearerHeaders(pilotageToken);
        if (!key.isEmpty())
            headers.append({ QByteArrayLiteral("Idempotency-Key"), key.toLatin1() });
        return headers;
    }

    HttpResult ask(const QJsonObject &body, const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"),
                           QStringLiteral("/api/v1/assistant/ask"),
                           jsonBody(body), headers);
    }

    HttpResult askRaw(const QByteArray &body, const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"),
                           QStringLiteral("/api/v1/assistant/ask"), body, headers);
    }

    HttpResult getCommand(const QString &commandId) const
    {
        return httpRequest(port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/commands/") + commandId,
                           QByteArray(), pilotageHeaders());
    }
};

} // namespace

class TestApiAssistant : public QObject
{
    Q_OBJECT

private slots:
    void testCm17ReponseImmediate();
    void testAgentResultReelSansAnswer();
    void testCm17ReponseDifferee();
    void testErreurDifferee();
    void testRolesValidationEtIndisponible();
    void testDelaiDepasse();
};

// CM-17 : question texte simple, réponse immédiate en 200 avec AssistantAnswer.
void TestApiAssistant::testCm17ReponseImmediate()
{
    FakeOrchestrator fake;
    QVERIFY(fake.start());
    AssistantServer server;
    QVERIFY(server.start(fake.url, 1000));

    const QJsonObject body{
        { QStringLiteral("text"), QStringLiteral("Quelle est la température du salon ?") },
        { QStringLiteral("conversationId"), QStringLiteral("conv_01J9Z6A1") },
    };
    const HttpResult first =
        server.ask(body, server.pilotageHeaders(QStringLiteral("ask-cle-0001")));
    QCOMPARE(first.status, 200);
    QCOMPARE(first.json.value(QStringLiteral("conversationId")).toString(),
             QStringLiteral("conv_01J9Z6A1"));
    QCOMPARE(first.json.value(QStringLiteral("answer")).toString(), fake.answer);
    QCOMPARE(first.json.value(QStringLiteral("intent")).toString(), fake.intent);
    QVERIFY(first.json.value(QStringLiteral("actions")).isArray());
    QCOMPARE(first.json.value(QStringLiteral("actions")).toArray().size(), 0);

    // Adaptation vers l'orchestrateur existant : message agent_process.
    QCOMPARE(fake.agentProcessCount, 1);
    QCOMPARE(fake.requests.size(), 1);
    QCOMPARE(fake.requests.at(0).value(QStringLiteral("type")).toString(),
             QStringLiteral("agent_process"));
    QCOMPARE(fake.requests.at(0).value(QStringLiteral("text")).toString(),
             body.value(QStringLiteral("text")).toString());

    // Rejeu idempotent : même réponse brute, aucun appel supplémentaire.
    const HttpResult replay =
        server.ask(body, server.pilotageHeaders(QStringLiteral("ask-cle-0001")));
    QCOMPARE(replay.status, 200);
    QCOMPARE(replay.raw, first.raw);
    QCOMPARE(fake.agentProcessCount, 1);

    // Même clé avec un autre corps -> 409 idempotency_conflict.
    QJsonObject other = body;
    other.insert(QStringLiteral("text"), QStringLiteral("Autre question"));
    const HttpResult conflict =
        server.ask(other, server.pilotageHeaders(QStringLiteral("ask-cle-0001")));
    QCOMPARE(conflict.status, 409);
    QCOMPARE(errorCode(conflict.json), QStringLiteral("idempotency_conflict"));
    QCOMPARE(fake.agentProcessCount, 1);

    // Sans conversationId : un identifiant de conversation est généré.
    const QJsonObject simple{ { QStringLiteral("text"), QStringLiteral("Bonjour") } };
    const HttpResult generated =
        server.ask(simple, server.pilotageHeaders(QStringLiteral("ask-cle-gen")));
    QCOMPARE(generated.status, 200);
    const QString conversationId =
        generated.json.value(QStringLiteral("conversationId")).toString();
    QVERIFY(conversationId.startsWith(QStringLiteral("conv_")));
    QVERIFY(conversationId.size() > 5);
    QCOMPARE(fake.agentProcessCount, 2);
}

// La vraie forme de agent_result de l'orchestrateur 8765 n'a pas de champ
// answer : le texte vient de l'objet intent, des entités et des goals.
void TestApiAssistant::testAgentResultReelSansAnswer()
{
    FakeOrchestrator fake;
    fake.realShape = true;
    fake.intent = QStringLiteral("home_control");
    fake.realEntities = QJsonObject{
        { QStringLiteral("action"), QStringLiteral("on") },
        { QStringLiteral("device"), QStringLiteral("lampe") },
        { QStringLiteral("room"), QStringLiteral("salon") },
    };
    QVERIFY(fake.start());
    AssistantServer server;
    QVERIFY(server.start(fake.url, 1000));

    const QJsonObject body{
        { QStringLiteral("text"), QStringLiteral("Allume la lampe du salon") },
        { QStringLiteral("conversationId"), QStringLiteral("conv_01J9Z6A5") },
    };
    const HttpResult result =
        server.ask(body, server.pilotageHeaders(QStringLiteral("ask-cle-reel")));
    QCOMPARE(result.status, 200);
    QCOMPARE(result.json.value(QStringLiteral("conversationId")).toString(),
             QStringLiteral("conv_01J9Z6A5"));
    QCOMPARE(result.json.value(QStringLiteral("answer")).toString(),
             QStringLiteral("J'ai compris : allumer lampe (salon)."));
    QCOMPARE(result.json.value(QStringLiteral("intent")).toString(),
             QStringLiteral("home_control"));
    QVERIFY(result.json.value(QStringLiteral("actions")).isArray());
    QCOMPARE(fake.agentProcessCount, 1);
    QCOMPARE(fake.requests.at(0).value(QStringLiteral("type")).toString(),
             QStringLiteral("agent_process"));
}

// CM-17 / CM-17-ASYNC : question longue, 202 avec conversationId dans la
// commande, puis assistant.started et assistant.final sur son sujet.
void TestApiAssistant::testCm17ReponseDifferee()
{
    FakeOrchestrator fake;
    fake.delayMs = 400;
    fake.answer = QStringLiteral("J'ai allumé la lampe du salon.");
    fake.intent = QStringLiteral("device_control");
    fake.actions = QJsonArray{
        QJsonObject{ { QStringLiteral("target"), QStringLiteral("device:salon-lampe-01") },
                     { QStringLiteral("action"), QStringLiteral("on") },
                     { QStringLiteral("status"), QStringLiteral("done") } },
    };
    QVERIFY(fake.start());
    AssistantServer server;
    QVERIFY(server.start(fake.url, 80));

    const QString conversationId = QStringLiteral("conv_01J9Z6A2");
    const QJsonObject body{
        { QStringLiteral("text"), QStringLiteral("Allume la lampe du salon.") },
        { QStringLiteral("conversationId"), conversationId },
    };
    const HttpResult first =
        server.ask(body, server.pilotageHeaders(QStringLiteral("ask-cle-0002")));
    QCOMPARE(first.status, 202);
    const QString commandId =
        first.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(commandId.startsWith(QStringLiteral("cmd_")));
    QCOMPARE(first.json.value(QStringLiteral("conversationId")).toString(),
             conversationId);
    QCOMPARE(first.json.value(QStringLiteral("status")).toString(),
             QStringLiteral("pending"));
    QCOMPARE(first.json.value(QStringLiteral("target")).toString(),
             QStringLiteral("assistant:") + conversationId);
    QCOMPARE(first.json.value(QStringLiteral("action")).toString(),
             QStringLiteral("assistant.ask"));
    QVERIFY(isIsoDate(first.json.value(QStringLiteral("createdAt")).toString()));

    // assistant.started est publié avant la réponse 202.
    QJsonObject startedData;
    quint64 startedSeq = 0;
    QVERIFY(findAssistantEvent(server.module, conversationId,
                               QStringLiteral("assistant.started"),
                               &startedData, &startedSeq));
    QCOMPARE(startedData.value(QStringLiteral("commandId")).toString(), commandId);

    // Rejeu de la demande : même réponse 202, une seule question envoyée.
    const HttpResult replay =
        server.ask(body, server.pilotageHeaders(QStringLiteral("ask-cle-0002")));
    QCOMPARE(replay.status, 202);
    QCOMPARE(replay.raw, first.raw);
    QCOMPARE(fake.agentProcessCount, 1);

    // Réponse différée : assistant.final sur assistant:<conversationId>.
    QJsonObject finalData;
    quint64 finalSeq = 0;
    QVERIFY(waitFor([&]() {
        return findAssistantEvent(server.module, conversationId,
                                  QStringLiteral("assistant.final"),
                                  &finalData, &finalSeq);
    }, 4000));
    QVERIFY(finalSeq > startedSeq);
    QCOMPARE(finalData.value(QStringLiteral("conversationId")).toString(),
             conversationId);
    QCOMPARE(finalData.value(QStringLiteral("answer")).toString(), fake.answer);
    QCOMPARE(finalData.value(QStringLiteral("intent")).toString(),
             QStringLiteral("device_control"));
    const QJsonArray actions = finalData.value(QStringLiteral("actions")).toArray();
    QCOMPARE(actions.size(), 1);
    QCOMPARE(actions.at(0).toObject().value(QStringLiteral("target")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(actions.at(0).toObject().value(QStringLiteral("action")).toString(),
             QStringLiteral("on"));
    QCOMPARE(actions.at(0).toObject().value(QStringLiteral("status")).toString(),
             QStringLiteral("done"));
    QCOMPARE(fake.agentProcessCount, 1);

    // La commande 202 se termine et reste lisible par son créateur.
    HttpResult command;
    QVERIFY(waitFor([&]() {
        command = server.getCommand(commandId);
        return command.status == 200
            && command.json.value(QStringLiteral("status")).toString()
                == QLatin1String("done");
    }));
    QCOMPARE(command.json.value(QStringLiteral("conversationId")).toString(),
             conversationId);
    QCOMPARE(command.json.value(QStringLiteral("target")).toString(),
             QStringLiteral("assistant:") + conversationId);
    QCOMPARE(command.json.value(QStringLiteral("action")).toString(),
             QStringLiteral("assistant.ask"));
    QVERIFY(isIsoDate(command.json.value(QStringLiteral("startedAt")).toString()));
    QVERIFY(isIsoDate(command.json.value(QStringLiteral("finishedAt")).toString()));
    const QJsonObject result = command.json.value(QStringLiteral("result")).toObject();
    QCOMPARE(result.value(QStringLiteral("answer")).toString(), fake.answer);
}

// Échec de l'orchestrateur après le 202 : assistant.error et commande failed.
void TestApiAssistant::testErreurDifferee()
{
    FakeOrchestrator fake;
    fake.delayMs = 300;
    fake.failResult = true;
    QVERIFY(fake.start());
    AssistantServer server;
    QVERIFY(server.start(fake.url, 80));

    const QString conversationId = QStringLiteral("conv_01J9Z6A3");
    const QJsonObject body{
        { QStringLiteral("text"), QStringLiteral("Fais une action impossible") },
        { QStringLiteral("conversationId"), conversationId },
    };
    const HttpResult first =
        server.ask(body, server.pilotageHeaders(QStringLiteral("ask-cle-0003")));
    QCOMPARE(first.status, 202);
    const QString commandId =
        first.json.value(QStringLiteral("commandId")).toString();
    QVERIFY(!commandId.isEmpty());

    QJsonObject errorData;
    QVERIFY(waitFor([&]() {
        return findAssistantEvent(server.module, conversationId,
                                  QStringLiteral("assistant.error"), &errorData);
    }, 4000));
    QCOMPARE(errorData.value(QStringLiteral("code")).toString(),
             QStringLiteral("internal_error"));
    QCOMPARE(errorData.value(QStringLiteral("message")).toString(),
             QStringLiteral("Échec simulé"));
    QVERIFY(!findAssistantEvent(server.module, conversationId,
                                QStringLiteral("assistant.final")));

    HttpResult command;
    QVERIFY(waitFor([&]() {
        command = server.getCommand(commandId);
        return command.status == 200
            && command.json.value(QStringLiteral("status")).toString()
                == QLatin1String("failed");
    }));
    const QJsonObject error = command.json.value(QStringLiteral("error")).toObject();
    QCOMPARE(error.value(QStringLiteral("code")).toString(),
             QStringLiteral("internal_error"));
    QCOMPARE(error.value(QStringLiteral("message")).toString(),
             QStringLiteral("Échec simulé"));
}

// Rôles, validation et orchestrateur indisponible (503).
void TestApiAssistant::testRolesValidationEtIndisponible()
{
    FakeOrchestrator fake;
    QVERIFY(fake.start());
    AssistantServer server;
    QVERIFY(server.start(fake.url, 1000));

    const QJsonObject valid{
        { QStringLiteral("text"), QStringLiteral("Quelle est la température du salon ?") },
    };

    // Rôles : sans jeton 401, jeton lecture 403.
    const HttpResult noAuth = server.ask(valid, Headers());
    QCOMPARE(noAuth.status, 401);
    QCOMPARE(errorCode(noAuth.json), QStringLiteral("unauthorized"));
    const HttpResult lecture = server.ask(valid, server.lectureHeaders());
    QCOMPARE(lecture.status, 403);
    QCOMPARE(errorCode(lecture.json), QStringLiteral("forbidden"));

    // Validation : corps non JSON.
    const HttpResult badJson = server.askRaw(
        QByteArrayLiteral("pas-json"),
        server.pilotageHeaders(QStringLiteral("ask-val-json")));
    QCOMPARE(badJson.status, 422);
    QCOMPARE(errorCode(badJson.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(badJson.json).contains(QStringLiteral("body")));

    // Validation : texte absent ou vide.
    const HttpResult emptyBody =
        server.ask(QJsonObject(), server.pilotageHeaders(QStringLiteral("ask-val-empty")));
    QCOMPARE(emptyBody.status, 422);
    QCOMPARE(errorCode(emptyBody.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(emptyBody.json).contains(QStringLiteral("text")));

    const HttpResult blank = server.ask(
        QJsonObject{ { QStringLiteral("text"), QStringLiteral("   ") } },
        server.pilotageHeaders(QStringLiteral("ask-val-blank")));
    QCOMPARE(blank.status, 422);
    QCOMPARE(errorCode(blank.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(blank.json).contains(QStringLiteral("text")));

    // Validation : texte trop long (2001 caractères).
    const HttpResult tooLong = server.ask(
        QJsonObject{ { QStringLiteral("text"), QString(2001, QLatin1Char('a')) } },
        server.pilotageHeaders(QStringLiteral("ask-val-long")));
    QCOMPARE(tooLong.status, 422);
    QCOMPARE(errorCode(tooLong.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(tooLong.json).contains(QStringLiteral("text")));

    // Validation : conversationId non chaîne.
    const HttpResult badConversation = server.ask(
        QJsonObject{ { QStringLiteral("text"), QStringLiteral("Bonjour") },
                     { QStringLiteral("conversationId"), 42 } },
        server.pilotageHeaders(QStringLiteral("ask-val-conv")));
    QCOMPARE(badConversation.status, 422);
    QCOMPARE(errorCode(badConversation.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(badConversation.json).contains(
        QStringLiteral("conversationId")));

    // Aucune question valide n'a été envoyée à l'orchestrateur.
    QCOMPARE(fake.agentProcessCount, 0);

    // Orchestrateur indisponible : fermeture immédiate -> 503.
    FakeOrchestrator closing;
    closing.closeOnConnect = true;
    QVERIFY(closing.start());
    AssistantServer offline;
    QVERIFY(offline.start(closing.url, 1000));
    const HttpResult unavailable = offline.ask(
        valid, offline.pilotageHeaders(QStringLiteral("ask-offline")));
    QCOMPARE(unavailable.status, 503);
    QCOMPARE(errorCode(unavailable.json), QStringLiteral("subsystem_unavailable"));
    QCOMPARE(errorMessage(unavailable.json), QStringLiteral("Assistant indisponible"));
}

// Délai maximal dépassé après le 202 : assistant.error et commande failed.
void TestApiAssistant::testDelaiDepasse()
{
    FakeOrchestrator fake;
    fake.delayMs = 700;
    QVERIFY(fake.start());
    AssistantServer server;
    QVERIFY(server.start(fake.url, 60));
    server.module.assistantController()->setRequestTimeoutMs(150);

    const QString conversationId = QStringLiteral("conv_01J9Z6A4");
    const QJsonObject body{
        { QStringLiteral("text"), QStringLiteral("Question lente") },
        { QStringLiteral("conversationId"), conversationId },
    };
    const HttpResult first =
        server.ask(body, server.pilotageHeaders(QStringLiteral("ask-cle-timeout")));
    QCOMPARE(first.status, 202);
    const QString commandId =
        first.json.value(QStringLiteral("commandId")).toString();

    QJsonObject errorData;
    QVERIFY(waitFor([&]() {
        return findAssistantEvent(server.module, conversationId,
                                  QStringLiteral("assistant.error"), &errorData);
    }, 3000));
    QCOMPARE(errorData.value(QStringLiteral("code")).toString(),
             QStringLiteral("subsystem_unavailable"));
    QCOMPARE(errorData.value(QStringLiteral("message")).toString(),
             QStringLiteral("Délai dépassé pour l'assistant"));

    HttpResult command;
    QVERIFY(waitFor([&]() {
        command = server.getCommand(commandId);
        return command.status == 200
            && command.json.value(QStringLiteral("status")).toString()
                == QLatin1String("failed");
    }));
    QCOMPARE(command.json.value(QStringLiteral("error")).toObject()
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("subsystem_unavailable"));
}

QTEST_MAIN(TestApiAssistant)
#include "test_api_assistant.moc"
