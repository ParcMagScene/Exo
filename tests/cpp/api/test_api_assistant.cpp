#include "ApiConfig.h"
#include "ApiModule.h"
#include "AssistantController.h"
#include "CommandManager.h"
#include "EventBus.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "TokenStore.h"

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
#include <QtTest/QtTest>

#include <functional>

// ═══════════════════════════════════════════════════════
//  test_api_assistant — T-26 : assistant en texte.
//  L'API passe par l'assistant existant (AssistantManager) :
//  la réponse texte réelle est renvoyée sans résumé d'intention.
//  Couvre CM-17 (200 immédiat, ou 202 avec conversationId puis
//  assistant.final), CM-17-ASYNC, rôles, validation, idempotence,
//  erreur de l'assistant et événements assistant.started /
//  assistant.final / assistant.error.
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

// Assistant simulé branché sur l'API comme l'AssistantManager réel :
// send() transmet le texte, puis responseReceived() ou errorOccurred()
// porte la réponse réelle ou l'erreur.
struct FakeAssistant {
    AssistantBackend backend;
    int delayMs = 0;
    bool fail = false;
    bool reject = false;
    int failOnAttempt = -1;
    QString answer = QStringLiteral("Le thermostat du salon indique 20,5 °C.");
    std::function<QString(const QString &)> answerFor;
    QString errorMessage = QStringLiteral("Échec simulé");
    QStringList messages;
    int sendAttempts = 0;
    int requestCount = 0;

    FakeAssistant()
    {
        backend.send = [this](const QString &text) {
            ++sendAttempts;
            if (reject || sendAttempts == failOnAttempt)
                return false;
            ++requestCount;
            messages.append(text);
            const auto finish = [this, text]() {
                if (fail) {
                    emit backend.errorOccurred(errorMessage);
                    return;
                }
                emit backend.responseReceived(
                    answerFor ? answerFor(text) : answer);
            };
            if (delayMs <= 0)
                finish();
            else
                QTimer::singleShot(delayMs, &backend, finish);
            return true;
        };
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

    bool start(AssistantBackend *backend, int immediateTimeoutMs)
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
        if (backend)
            module.setAssistantBackend(backend);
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
    void testReponseTexteSansResume();
    void testCm17ReponseDifferee();
    void testErreurDifferee();
    void testRolesValidationEtIndisponible();
    void testDelaiDepasse();
    void testFileContinueApresEchecEnvoi();
    void testTexteEtVoixEnAttenteRoutage();
};

// CM-17 : question texte simple, réponse immédiate en 200 avec AssistantAnswer.
// L'API transmet le texte à l'assistant et renvoie sa réponse telle quelle.
void TestApiAssistant::testCm17ReponseImmediate()
{
    FakeAssistant fake;
    AssistantServer server;
    QVERIFY(server.start(&fake.backend, 1000));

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
    QVERIFY(!first.json.contains(QStringLiteral("intent")));
    QVERIFY(first.json.value(QStringLiteral("actions")).isArray());
    QCOMPARE(first.json.value(QStringLiteral("actions")).toArray().size(), 0);

    // La question est partie vers l'assistant existant, sans transformation.
    QCOMPARE(fake.requestCount, 1);
    QCOMPARE(fake.messages.size(), 1);
    QCOMPARE(fake.messages.at(0), body.value(QStringLiteral("text")).toString());

    // Rejeu idempotent : même réponse brute, aucun appel supplémentaire.
    const HttpResult replay =
        server.ask(body, server.pilotageHeaders(QStringLiteral("ask-cle-0001")));
    QCOMPARE(replay.status, 200);
    QCOMPARE(replay.raw, first.raw);
    QCOMPARE(fake.requestCount, 1);

    // Même clé avec un autre corps -> 409 idempotency_conflict.
    QJsonObject other = body;
    other.insert(QStringLiteral("text"), QStringLiteral("Autre question"));
    const HttpResult conflict =
        server.ask(other, server.pilotageHeaders(QStringLiteral("ask-cle-0001")));
    QCOMPARE(conflict.status, 409);
    QCOMPARE(errorCode(conflict.json), QStringLiteral("idempotency_conflict"));
    QCOMPARE(fake.requestCount, 1);

    // Sans conversationId : un identifiant de conversation est généré.
    const QJsonObject simple{ { QStringLiteral("text"), QStringLiteral("Bonjour") } };
    const HttpResult generated =
        server.ask(simple, server.pilotageHeaders(QStringLiteral("ask-cle-gen")));
    QCOMPARE(generated.status, 200);
    const QString conversationId =
        generated.json.value(QStringLiteral("conversationId")).toString();
    QVERIFY(conversationId.startsWith(QStringLiteral("conv_")));
    QVERIFY(conversationId.size() > 5);
    QCOMPARE(fake.requestCount, 2);
}

// La réponse de l'assistant est renvoyée en entier, sans résumé d'intention.
void TestApiAssistant::testReponseTexteSansResume()
{
    FakeAssistant fake;
    fake.answer = QStringLiteral(
        "Il fait 21,2 °C dans le salon. La lampe du salon est allumée depuis 8 h 15.");
    AssistantServer server;
    QVERIFY(server.start(&fake.backend, 1000));

    const QJsonObject body{
        { QStringLiteral("text"), QStringLiteral("Quelle est la température du salon ?") },
        { QStringLiteral("conversationId"), QStringLiteral("conv_01J9Z6A5") },
    };
    const HttpResult result =
        server.ask(body, server.pilotageHeaders(QStringLiteral("ask-cle-reel")));
    QCOMPARE(result.status, 200);
    QCOMPARE(result.json.value(QStringLiteral("conversationId")).toString(),
             QStringLiteral("conv_01J9Z6A5"));
    QCOMPARE(result.json.value(QStringLiteral("answer")).toString(), fake.answer);
    QVERIFY(!result.json.value(QStringLiteral("answer")).toString().contains(
        QStringLiteral("J'ai compris")));
    QCOMPARE(fake.requestCount, 1);
    QCOMPARE(fake.messages.at(0), body.value(QStringLiteral("text")).toString());
}

// CM-17 / CM-17-ASYNC : question longue, 202 avec conversationId dans la
// commande, puis assistant.started et assistant.final sur son sujet.
void TestApiAssistant::testCm17ReponseDifferee()
{
    FakeAssistant fake;
    fake.delayMs = 400;
    fake.answer = QStringLiteral("J'ai allumé la lampe du salon.");
    AssistantServer server;
    QVERIFY(server.start(&fake.backend, 80));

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
    QCOMPARE(fake.requestCount, 1);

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
    QVERIFY(!finalData.contains(QStringLiteral("intent")));
    QCOMPARE(finalData.value(QStringLiteral("actions")).toArray().size(), 0);
    QCOMPARE(fake.requestCount, 1);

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

// Erreur de l'assistant après le 202 : assistant.error et commande failed.
void TestApiAssistant::testErreurDifferee()
{
    FakeAssistant fake;
    fake.delayMs = 300;
    fake.fail = true;
    AssistantServer server;
    QVERIFY(server.start(&fake.backend, 80));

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
    QCOMPARE(command.json.value(QStringLiteral("error")).toObject()
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("internal_error"));
    QCOMPARE(command.json.value(QStringLiteral("error")).toObject()
                 .value(QStringLiteral("message")).toString(),
             QStringLiteral("Échec simulé"));
    QCOMPARE(fake.requestCount, 1);
}

// Rôles, validation et assistant indisponible.
void TestApiAssistant::testRolesValidationEtIndisponible()
{
    FakeAssistant fake;
    AssistantServer server;
    QVERIFY(server.start(&fake.backend, 1000));

    const QJsonObject valid{
        { QStringLiteral("text"), QStringLiteral("Bonjour") },
        { QStringLiteral("conversationId"), QStringLiteral("conv_01J9Z6A6") },
    };

    const HttpResult noToken = server.ask(valid, Headers());
    QCOMPARE(noToken.status, 401);
    QCOMPARE(errorCode(noToken.json), QStringLiteral("unauthorized"));

    const HttpResult lecture = server.ask(valid, server.lectureHeaders());
    QCOMPARE(lecture.status, 403);
    QCOMPARE(errorCode(lecture.json), QStringLiteral("forbidden"));

    const HttpResult badBody = server.askRaw(
        QByteArrayLiteral("pas du json"), server.pilotageHeaders(QStringLiteral("ask-val-1")));
    QCOMPARE(badBody.status, 422);
    QCOMPARE(errorCode(badBody.json), QStringLiteral("validation_failed"));

    const HttpResult emptyText = server.ask(
        QJsonObject{ { QStringLiteral("text"), QStringLiteral("   ") } },
        server.pilotageHeaders(QStringLiteral("ask-val-2")));
    QCOMPARE(emptyText.status, 422);
    QCOMPARE(errorCode(emptyText.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(emptyText.json).contains(QStringLiteral("text")));

    const HttpResult missingText = server.ask(
        QJsonObject{ { QStringLiteral("conversationId"), QStringLiteral("conv_01") } },
        server.pilotageHeaders(QStringLiteral("ask-val-3")));
    QCOMPARE(missingText.status, 422);
    QCOMPARE(errorCode(missingText.json), QStringLiteral("validation_failed"));

    const HttpResult badType = server.ask(
        QJsonObject{ { QStringLiteral("text"), 123 } },
        server.pilotageHeaders(QStringLiteral("ask-val-4")));
    QCOMPARE(badType.status, 422);
    QCOMPARE(errorCode(badType.json), QStringLiteral("validation_failed"));

    const HttpResult tooLong = server.ask(
        QJsonObject{ { QStringLiteral("text"), QString(2001, QLatin1Char('a')) } },
        server.pilotageHeaders(QStringLiteral("ask-val-5")));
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

    // Aucune question valide n'a été envoyée à l'assistant.
    QCOMPARE(fake.requestCount, 0);

    // Assistant indisponible : send() refuse -> 503.
    FakeAssistant rejecting;
    rejecting.reject = true;
    AssistantServer offline;
    QVERIFY(offline.start(&rejecting.backend, 1000));
    const HttpResult unavailable = offline.ask(
        valid, offline.pilotageHeaders(QStringLiteral("ask-offline")));
    QCOMPARE(unavailable.status, 503);
    QCOMPARE(errorCode(unavailable.json), QStringLiteral("subsystem_unavailable"));
    QCOMPARE(errorMessage(unavailable.json), QStringLiteral("Assistant indisponible"));

    // Sans backend branché : 503 aussi.
    AssistantServer unbound;
    QVERIFY(unbound.start(nullptr, 1000));
    const HttpResult noBackend = unbound.ask(
        valid, unbound.pilotageHeaders(QStringLiteral("ask-unbound")));
    QCOMPARE(noBackend.status, 503);
    QCOMPARE(errorCode(noBackend.json), QStringLiteral("subsystem_unavailable"));
}

// Délai maximal dépassé après le 202 : assistant.error et commande failed.
void TestApiAssistant::testDelaiDepasse()
{
    FakeAssistant fake;
    fake.delayMs = 700;
    AssistantServer server;
    QVERIFY(server.start(&fake.backend, 60));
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

// Si l'envoi d'une demande en file échoue, sa commande échoue et la file
// continue avec la demande suivante.
void TestApiAssistant::testFileContinueApresEchecEnvoi()
{
    FakeAssistant fake;
    fake.delayMs = 200;
    fake.failOnAttempt = 2;
    AssistantServer server;
    QVERIFY(server.start(&fake.backend, 40));

    const auto ask = [&server](const QString &conversationId) {
        return server.ask(
            QJsonObject{ { QStringLiteral("text"),
                           QStringLiteral("Question ") + conversationId },
                         { QStringLiteral("conversationId"), conversationId } },
            server.pilotageHeaders(QStringLiteral("ask-") + conversationId));
    };
    const HttpResult first = ask(QStringLiteral("conv_file_1"));
    const HttpResult second = ask(QStringLiteral("conv_file_2"));
    const HttpResult third = ask(QStringLiteral("conv_file_3"));
    QCOMPARE(first.status, 202);
    QCOMPARE(second.status, 202);
    QCOMPARE(third.status, 202);
    const QString firstCommand =
        first.json.value(QStringLiteral("commandId")).toString();
    const QString secondCommand =
        second.json.value(QStringLiteral("commandId")).toString();
    const QString thirdCommand =
        third.json.value(QStringLiteral("commandId")).toString();

    QJsonObject firstFinal;
    QJsonObject secondError;
    QJsonObject thirdFinal;
    QVERIFY(waitFor([&]() {
        return findAssistantEvent(server.module, QStringLiteral("conv_file_1"),
                                  QStringLiteral("assistant.final"), &firstFinal)
            && findAssistantEvent(server.module, QStringLiteral("conv_file_2"),
                                  QStringLiteral("assistant.error"), &secondError)
            && findAssistantEvent(server.module, QStringLiteral("conv_file_3"),
                                  QStringLiteral("assistant.final"), &thirdFinal);
    }, 4000));
    QCOMPARE(firstFinal.value(QStringLiteral("answer")).toString(), fake.answer);
    QCOMPARE(secondError.value(QStringLiteral("code")).toString(),
             QStringLiteral("subsystem_unavailable"));
    QCOMPARE(secondError.value(QStringLiteral("message")).toString(),
             QStringLiteral("Assistant indisponible"));
    QCOMPARE(thirdFinal.value(QStringLiteral("answer")).toString(), fake.answer);
    QVERIFY(!findAssistantEvent(server.module, QStringLiteral("conv_file_3"),
                                QStringLiteral("assistant.error")));
    QCOMPARE(fake.sendAttempts, 3);
    QCOMPARE(fake.requestCount, 2);

    const HttpResult secondResult = server.getCommand(secondCommand);
    QCOMPARE(secondResult.status, 200);
    QCOMPARE(secondResult.json.value(QStringLiteral("status")).toString(),
             QStringLiteral("failed"));
    QCOMPARE(secondResult.json.value(QStringLiteral("error")).toObject()
                 .value(QStringLiteral("code")).toString(),
             QStringLiteral("subsystem_unavailable"));
    const HttpResult thirdResult = server.getCommand(thirdCommand);
    QCOMPARE(thirdResult.status, 200);
    QCOMPARE(thirdResult.json.value(QStringLiteral("status")).toString(),
             QStringLiteral("done"));
    QCOMPARE(thirdResult.json.value(QStringLiteral("result")).toObject()
                 .value(QStringLiteral("answer")).toString(),
             fake.answer);
}

// Une demande texte API et une demande voix en attente en même temps
// reçoivent chacune leur propre réponse, sans mélange ni annulation.
void TestApiAssistant::testTexteEtVoixEnAttenteRoutage()
{
    FakeAssistant fake;
    fake.delayMs = 150;
    fake.answerFor = [](const QString &text) {
        return QStringLiteral("Réponse pour ") + text;
    };
    AssistantServer server;
    QVERIFY(server.start(&fake.backend, 1000));

    const QString voiceRequestId = QStringLiteral("voice-1");
    const QString voiceText = QStringLiteral("Quelle heure est-il ?");
    const QString apiText = QStringLiteral("Quelle est la température ?");
    int voiceAnswers = 0;
    QString voiceAnswer;
    QString voiceError;
    QObject::connect(&fake.backend, &AssistantBackend::requestAnswered,
                     &fake.backend,
                     [&](const QString &requestId, const QString &answer) {
                         if (requestId != voiceRequestId)
                             return;
                         ++voiceAnswers;
                         voiceAnswer = answer;
                     });
    QObject::connect(&fake.backend, &AssistantBackend::requestFailed,
                     &fake.backend,
                     [&](const QString &requestId, const QString &,
                         const QString &message) {
                         if (requestId == voiceRequestId)
                             voiceError = message;
                     });

    // La voix soumet sa demande ; l'API texte arrive pendant qu'elle attend.
    QVERIFY(fake.backend.request(voiceRequestId, voiceText));
    const QJsonObject body{
        { QStringLiteral("text"), apiText },
        { QStringLiteral("conversationId"), QStringLiteral("conv_routage_1") },
    };
    const HttpResult apiResult = server.ask(
        body, server.pilotageHeaders(QStringLiteral("ask-routage-1")));
    QCOMPARE(apiResult.status, 200);
    QCOMPARE(apiResult.json.value(QStringLiteral("conversationId")).toString(),
             QStringLiteral("conv_routage_1"));
    QCOMPARE(apiResult.json.value(QStringLiteral("answer")).toString(),
             QStringLiteral("Réponse pour ") + apiText);

    QVERIFY(waitFor([&]() {
        return voiceAnswers == 1 || !voiceError.isEmpty();
    }, 3000));
    QVERIFY(voiceError.isEmpty());
    QCOMPARE(voiceAnswers, 1);
    QCOMPARE(voiceAnswer, QStringLiteral("Réponse pour ") + voiceText);
    QCOMPARE(fake.messages, QStringList({ voiceText, apiText }));
}

QTEST_MAIN(TestApiAssistant)
#include "test_api_assistant.moc"
