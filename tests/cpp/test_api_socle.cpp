#include "ApiConfig.h"
#include "ApiModule.h"
#include "AuditLog.h"
#include "JsonFileStore.h"
#include "ServiceDescriptor.h"
#include "ServiceRegistry.h"
#include "ServiceState.h"
#include "TokenController.h"
#include "TokenStore.h"
#include "api_fakes.h"

#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QtTest/QtTest>

// ═══════════════════════════════════════════════════════
//  test_api_socle — T-12 : tests d'intégration de l'étape 1
//  (« Socle API »). Chaque cas du cahier api-v1-tests.md §4
//  est exécuté sur un vrai module API (ApiModule) qui écoute
//  sur 127.0.0.1 et répond en HTTP :
//    SA-01 à SA-05, SA-07, JT-01 à JT-07, JT-14,
//    RL-04, SC-01, SC-02, SC-03, SC-06.
//  SA-06 (relance de la tâche Windows EXO) et la redirection
//  Caddy (SC-01 côté proxy) sont vérifiés sur HAL9000 en T-11.
//  Le test couvre ici l'équivalent côté processus : arrêt
//  propre, redémarrage et état non prêt tant que le cœur ne
//  l'est pas, plus la redirection HTTP→HTTPS du profil de test.
// ═══════════════════════════════════════════════════════

namespace {

struct HttpResult {
    int status = 0;
    QByteArray contentType;
    QByteArray requestIdHeader;
    int retryAfter = -1;
    QByteArray raw;
    QJsonObject json;
};

using Headers = QList<QPair<QByteArray, QByteArray>>;

QStringList *gCaptured = nullptr;

void captureMessage(QtMsgType, const QMessageLogContext &, const QString &message)
{
    if (gCaptured)
        gCaptured->append(message);
}

struct MessageCapture {
    QStringList messages;
    QtMessageHandler previous = nullptr;

    MessageCapture()
    {
        gCaptured = &messages;
        previous = qInstallMessageHandler(captureMessage);
    }

    ~MessageCapture()
    {
        qInstallMessageHandler(previous);
        gCaptured = nullptr;
    }
};

Headers bearerHeaders(const QString &token)
{
    return { { QByteArrayLiteral("Authorization"),
               QByteArrayLiteral("Bearer ") + token.toLatin1() } };
}

Headers withRequestId(const Headers &base, const QByteArray &requestId)
{
    Headers headers = base;
    headers.append({ QByteArrayLiteral("X-Request-Id"), requestId });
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

    QNetworkRequest request(QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(port).arg(path)));
    request.setTransferTimeout(15000);
    for (const auto &header : headers)
        request.setRawHeader(header.first, header.second);

    QNetworkReply *reply = nullptr;
    if (method == QByteArrayLiteral("GET"))
        reply = manager.get(request);
    else
        reply = manager.sendCustomRequest(request, method, body);

    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(15000);
    loop.exec();

    if (reply->isFinished()) {
        result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        result.contentType = reply->rawHeader("Content-Type");
        result.requestIdHeader = reply->rawHeader("X-Request-Id");
        const QByteArray retryAfter = reply->rawHeader("Retry-After");
        if (!retryAfter.isEmpty())
            result.retryAfter = retryAfter.toInt();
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
    return json.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toString();
}

QString errorMessage(const QJsonObject &json)
{
    return json.value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString();
}

QJsonObject errorDetails(const QJsonObject &json)
{
    return json.value(QStringLiteral("error")).toObject().value(QStringLiteral("details")).toObject();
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

QString isoTime(const QDateTime &value)
{
    return value.toUTC().toString(Qt::ISODate);
}

bool isValidDateTime(const QJsonValue &value)
{
    if (!value.isString())
        return false;
    return QDateTime::fromString(value.toString(), Qt::ISODate).isValid();
}

bool isSixDigits(const QString &code)
{
    static const QRegularExpression pattern(QStringLiteral("^[0-9]{6}$"));
    return pattern.match(code).hasMatch();
}

QByteArray jsonBody(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QStringList subsystemNames()
{
    return { QStringLiteral("assistant"), QStringLiteral("domotique"),
             QStringLiteral("network"),   QStringLiteral("cameras"),
             QStringLiteral("tts"),       QStringLiteral("stt"),
             QStringLiteral("floorplan"), QStringLiteral("media"),
             QStringLiteral("voice"),     QStringLiteral("ha") };
}

QStringList coreServiceNames()
{
    return { QStringLiteral("orchestrator"), QStringLiteral("stt"),
             QStringLiteral("tts"),          QStringLiteral("vad"),
             QStringLiteral("wakeword"),     QStringLiteral("memory"),
             QStringLiteral("nlu"),          QStringLiteral("websearch"),
             QStringLiteral("news"),         QStringLiteral("knowledge"),
             QStringLiteral("tools"),        QStringLiteral("context"),
             QStringLiteral("planner"),      QStringLiteral("executor"),
             QStringLiteral("verifier"),     QStringLiteral("system") };
}

QStringList externalServiceNames()
{
    return { QStringLiteral("domotique"), QStringLiteral("network"),
             QStringLiteral("camera"),    QStringLiteral("media"),
             QStringLiteral("ha") };
}

void addService(ServiceRegistry &registry, const QString &name, Exo::ServiceState state)
{
    Exo::ServiceDescriptor descriptor;
    descriptor.name = name;
    registry.registerService(descriptor);
    registry.setState(name, state);
}

void setAllServices(ServiceRegistry &registry, Exo::ServiceState state)
{
    const QStringList names = coreServiceNames() + externalServiceNames();
    for (const QString &name : names)
        registry.setState(name, state);
}

void addAllServicesReady(ServiceRegistry &registry)
{
    const QStringList names = coreServiceNames() + externalServiceNames();
    for (const QString &name : names)
        addService(registry, name, Exo::ServiceState::Ready);
}

QJsonObject findSubsystem(const QJsonObject &body, const QString &name)
{
    const QJsonArray subsystems = body.value(QStringLiteral("subsystems")).toArray();
    for (const QJsonValue &value : subsystems) {
        const QJsonObject subsystem = value.toObject();
        if (subsystem.value(QStringLiteral("name")).toString() == name)
            return subsystem;
    }
    return QJsonObject();
}

bool isRequiredAuditEntry(const QJsonObject &entry)
{
    static const QStringList required = {
        QStringLiteral("auditId"),  QStringLiteral("ts"),    QStringLiteral("tokenId"),
        QStringLiteral("deviceName"), QStringLiteral("role"), QStringLiteral("action"),
        QStringLiteral("target"),   QStringLiteral("result"),
    };
    for (const QString &key : required) {
        if (!entry.contains(key) || !entry.value(key).isString())
            return false;
    }
    return entry.value(QStringLiteral("auditId")).toString().startsWith(QStringLiteral("aud_"))
        && isValidDateTime(entry.value(QStringLiteral("ts")))
        && !entry.value(QStringLiteral("requestId")).toString().isEmpty();
}

QJsonObject findAuditEntry(const QJsonArray &items, const QString &requestId)
{
    for (const QJsonValue &value : items) {
        const QJsonObject item = value.toObject();
        if (item.value(QStringLiteral("requestId")).toString() == requestId)
            return item;
    }
    return QJsonObject();
}

void checkError(const HttpResult &result, int expectedStatus, const QString &expectedCode)
{
    QCOMPARE(result.status, expectedStatus);
    QVERIFY(result.contentType.startsWith("application/json"));
    QCOMPARE(errorCode(result.json), expectedCode);
    QVERIFY(!errorMessage(result.json).isEmpty());
    QVERIFY(!result.json.value(QStringLiteral("requestId")).toString().isEmpty());
}

// Serveur d'intégration : module API réel sur un port libre, profil de test
// (config/api/api.test.json) recopié dans un dossier temporaire.
struct SocleServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString configPath;
    QString adminToken;
    QString adminTokenId;
    QString lectureToken;
    QString lectureTokenId;
    QString pilotageToken;
    QString pilotageTokenId;

    ~SocleServer()
    {
        module.stop();
    }

    QString tokensFilePath() const { return temp.filePath(QStringLiteral("tokens.json")); }
    QString auditDir() const { return temp.filePath(QStringLiteral("audit")); }

    Headers adminHeaders() const { return bearerHeaders(adminToken); }
    Headers lectureHeaders() const { return bearerHeaders(lectureToken); }
    Headers pilotageHeaders() const { return bearerHeaders(pilotageToken); }

    HttpResult createCode(const QByteArray &body, const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"),
                           QStringLiteral("/api/v1/pairing-codes"), body, headers);
    }

    HttpResult pairCode(const QByteArray &body) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/pair"),
                           body);
    }

    HttpResult listTokens(const QString &query = QString(),
                          const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/tokens") + query, QByteArray(), headers);
    }

    HttpResult patchToken(const QString &tokenId, const QByteArray &body,
                          const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("PATCH"),
                           QStringLiteral("/api/v1/tokens/") + tokenId, body, headers);
    }

    HttpResult deleteToken(const QString &tokenId, const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("DELETE"),
                           QStringLiteral("/api/v1/tokens/") + tokenId, QByteArray(), headers);
    }

    HttpResult listAudit(const QString &query = QString(),
                         const Headers &headers = Headers()) const
    {
        return httpRequest(port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/audit") + query, QByteArray(), headers);
    }

    bool writeConfig()
    {
        if (!temp.isValid())
            return false;
        port = freePort();
        if (port == 0)
            return false;

        const QString baseConfigPath =
            QDir(QStringLiteral(EXO_SOURCE_DIR))
                .filePath(QStringLiteral("config/api/api.test.json"));
        QJsonObject root;
        QString error;
        if (!JsonFileStore::readObject(baseConfigPath, &root, &error))
            return false;
        QJsonObject api = root.value(QStringLiteral("api")).toObject();
        api.insert(QStringLiteral("port"), static_cast<int>(port));
        root.insert(QStringLiteral("api"), api);
        QJsonObject storage = root.value(QStringLiteral("storage")).toObject();
        storage.insert(QStringLiteral("dataDir"), temp.filePath(QStringLiteral("data")));
        storage.insert(QStringLiteral("auditDir"), auditDir());
        storage.insert(QStringLiteral("layoutsFile"), temp.filePath(QStringLiteral("layouts.json")));
        storage.insert(QStringLiteral("groupsFile"), temp.filePath(QStringLiteral("groups.json")));
        storage.insert(QStringLiteral("macrosFile"), temp.filePath(QStringLiteral("macros.json")));
        storage.insert(QStringLiteral("tokensFile"), tokensFilePath());
        root.insert(QStringLiteral("storage"), storage);
        configPath = temp.filePath(QStringLiteral("api.json"));
        return JsonFileStore::writeObject(configPath, root, &error);
    }

    // useEnv=true vérifie le choix de configuration par EXO_API_CONFIG.
    bool start(bool useEnv = false)
    {
        if (!writeConfig())
            return false;

        addAllServicesReady(registry);
        module.setServiceRegistry(&registry);
        bool started = false;
        if (useEnv) {
            qputenv("EXO_API_CONFIG", configPath.toUtf8());
            started = module.start();
        } else {
            started = module.start(configPath);
        }
        if (!started || module.port() != port)
            return false;

        TokenStore *store = module.tokenStore();
        const TokenStore::IssueResult admin = store->issueToken(
            QStringLiteral("PC admin"), QStringLiteral("desktop"),
            QStringLiteral("administration"), QStringLiteral("socle-desktop-admin"));
        const TokenStore::IssueResult lecture = store->issueToken(
            QStringLiteral("Platine entrée"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("socle-platine"));
        const TokenStore::IssueResult pilotage = store->issueToken(
            QStringLiteral("Smartphone"), QStringLiteral("mobile"),
            QStringLiteral("pilotage"), QStringLiteral("socle-mobile"));
        if (!admin.ok || !lecture.ok || !pilotage.ok)
            return false;
        adminToken = admin.plainToken;
        adminTokenId = admin.token.tokenId;
        lectureToken = lecture.plainToken;
        lectureTokenId = lecture.token.tokenId;
        pilotageToken = pilotage.plainToken;
        pilotageTokenId = pilotage.token.tokenId;
        return true;
    }
};

} // namespace

class TestApiSocle : public QObject
{
    Q_OBJECT

private slots:
    void testStep1EnvironmentProfile();
    void testStep1HealthAndStatus();
    void testStep1PairingNominal();
    void testStep1PairingRejections();
    void testStep1AccessAndLimits();
    void testStep1AuditAndSC06();
    void testStep1Lifecycle();
};

// Environnement de l'étape 1 : profil de test et jeu de données simulées.
void TestApiSocle::testStep1EnvironmentProfile()
{
    ApiConfig config;
    QString error;
    const QString path =
        QDir(QStringLiteral(EXO_SOURCE_DIR))
            .filePath(QStringLiteral("config/api/api.test.json"));
    QVERIFY2(config.load(path, &error), qPrintable(error));
    QCOMPARE(config.profile(), QStringLiteral("test"));
    QCOMPARE(config.host(), QStringLiteral("127.0.0.1"));
    QCOMPARE(config.port(), static_cast<quint16>(8652));
    QCOMPARE(config.proxyPort(), 4443);
    QCOMPARE(config.publicUrl(), QStringLiteral("https://exo.hal9000.local:4443"));
    QCOMPARE(config.go2rtcApiPort(), 1994);
    QCOMPARE(config.go2rtcWebrtcPort(), 8565);
    QCOMPARE(config.maxBodyBytes(), static_cast<qint64>(1048576));
    QCOMPARE(config.pairingFailuresPerFiveMinutes(), 5);
    QCOMPARE(config.pilotageActionsPerMinutePerDevice(), 60);

    const ApiFakes::Dataset dataset = ApiFakes::makeDefaultDataset();
    QVERIFY(dataset.devices.size() >= ApiFakes::kMinSimulatedDevices);
    QVERIFY(dataset.deviceCountOfType(QStringLiteral("light")) >= 1);
    QVERIFY(dataset.deviceCountOfType(QStringLiteral("plug")) >= 1);
    QVERIFY(dataset.deviceCountOfType(QStringLiteral("shutter")) >= 1);
    QVERIFY(dataset.deviceCountOfType(QStringLiteral("thermostat")) >= 1);
    QVERIFY(dataset.deviceCountOfType(QStringLiteral("lock")) >= 1);
    QVERIFY(dataset.deviceCountOfType(QStringLiteral("sensor")) >= 1);
    QVERIFY(dataset.deviceCountOfType(QStringLiteral("media")) >= 1);
    QCOMPARE(dataset.faults.slowDelayMs, ApiFakes::kSlowDelayMs);
    const ApiFakes::Device *offline = dataset.findDevice(dataset.faults.offlineDeviceId);
    QVERIFY(offline != nullptr);
    QVERIFY(!offline->online);
    const ApiFakes::Device *slow = dataset.findDevice(dataset.faults.slowDeviceId);
    QVERIFY(slow != nullptr);
    QVERIFY(slow->online);
    QCOMPARE(dataset.cameras.size(), 3);
    const ApiFakes::Camera *privateCamera = dataset.findCamera(dataset.faults.privateCameraId);
    QVERIFY(privateCamera != nullptr);
    QVERIFY(privateCamera->isPrivate);
    const ApiFakes::Camera *offlineCamera = dataset.findCamera(dataset.faults.offlineCameraId);
    QVERIFY(offlineCamera != nullptr);
    QVERIFY(!offlineCamera->online);
}

// SA-01 à SA-05 et SA-07 : santé, état, information, aucune fuite.
void TestApiSocle::testStep1HealthAndStatus()
{
    SocleServer server;
    QVERIFY(server.start());

    // SA-01 : /health/live sans jeton, réponse minimale.
    HttpResult live = httpRequest(server.port, QByteArrayLiteral("GET"),
                                  QStringLiteral("/health/live"));
    QCOMPARE(live.status, 200);
    QVERIFY(live.contentType.startsWith("application/json"));
    QCOMPARE(live.json.keys(), QStringList({ QStringLiteral("status") }));
    QCOMPARE(live.json.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
    const Headers badAuth = {
        { QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer jeton_invalide") },
    };
    live = httpRequest(server.port, QByteArrayLiteral("GET"),
                       QStringLiteral("/health/live"), QByteArray(), badAuth);
    QCOMPARE(live.status, 200);
    QCOMPARE(live.json.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));

    // SA-02 : /health/ready quand tous les sous-systèmes sont prêts.
    HttpResult ready = httpRequest(server.port, QByteArrayLiteral("GET"),
                                   QStringLiteral("/health/ready"));
    QCOMPARE(ready.status, 200);
    QVERIFY(ready.contentType.startsWith("application/json"));
    QCOMPARE(ready.json.value(QStringLiteral("ready")).toBool(), true);
    QVERIFY(isValidDateTime(ready.json.value(QStringLiteral("checkedAt"))));
    const QJsonArray subsystems = ready.json.value(QStringLiteral("subsystems")).toArray();
    const QStringList expectedNames = subsystemNames();
    QCOMPARE(subsystems.size(), expectedNames.size());
    for (int i = 0; i < subsystems.size(); ++i) {
        const QJsonObject subsystem = subsystems.at(i).toObject();
        QCOMPARE(subsystem.value(QStringLiteral("name")).toString(), expectedNames.at(i));
        QCOMPARE(subsystem.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
        QVERIFY(isValidDateTime(subsystem.value(QStringLiteral("lastCheck"))));
    }

    // SA-03 : arrêter la domotique -> ready false, domotique down.
    server.registry.setState(QStringLiteral("domotique"), Exo::ServiceState::Stopped);
    ready = httpRequest(server.port, QByteArrayLiteral("GET"),
                        QStringLiteral("/health/ready"));
    QCOMPARE(ready.status, 200);
    QCOMPARE(ready.json.value(QStringLiteral("ready")).toBool(), false);
    const QJsonObject domotique = findSubsystem(ready.json, QStringLiteral("domotique"));
    QVERIFY(!domotique.isEmpty());
    const QString domotiqueStatus = domotique.value(QStringLiteral("status")).toString();
    QVERIFY(domotiqueStatus == QStringLiteral("down")
            || domotiqueStatus == QStringLiteral("degraded"));

    // SA-04 : /api/v1/status sans jeton puis avec jeton lecture.
    HttpResult status = httpRequest(server.port, QByteArrayLiteral("GET"),
                                    QStringLiteral("/api/v1/status"));
    checkError(status, 401, QStringLiteral("unauthorized"));
    status = httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/status"), QByteArray(), badAuth);
    checkError(status, 401, QStringLiteral("unauthorized"));
    status = httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/status"), QByteArray(),
                         server.lectureHeaders());
    QCOMPARE(status.status, 200);
    QCOMPARE(status.json.value(QStringLiteral("ready")).toBool(), false);
    QCOMPARE(status.json.value(QStringLiteral("subsystems")).toArray().size(),
             expectedNames.size());
    QCOMPARE(findSubsystem(status.json, QStringLiteral("domotique"))
                 .value(QStringLiteral("status"))
                 .toString(),
             QStringLiteral("down"));
    server.registry.setState(QStringLiteral("domotique"), Exo::ServiceState::Ready);
    status = httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/status"), QByteArray(),
                         server.lectureHeaders());
    QCOMPARE(status.status, 200);
    QCOMPARE(status.json.value(QStringLiteral("ready")).toBool(), true);

    // SA-05 : /api/v1/info avec jeton lecture.
    HttpResult info = httpRequest(server.port, QByteArrayLiteral("GET"),
                                  QStringLiteral("/api/v1/info"));
    checkError(info, 401, QStringLiteral("unauthorized"));
    info = httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/info"),
                       QByteArray(), server.lectureHeaders());
    QCOMPARE(info.status, 200);
    QVERIFY(info.contentType.startsWith("application/json"));
    QCOMPARE(info.json.value(QStringLiteral("apiVersion")).toString(),
             QStringLiteral("1.0.0"));
    QVERIFY(!info.json.value(QStringLiteral("coreVersion")).toString().isEmpty());
    QCOMPARE(info.json.value(QStringLiteral("hostName")).toString(),
             QHostInfo::localHostName());
    QVERIFY(isValidDateTime(info.json.value(QStringLiteral("startedAt"))));
    QCOMPARE(info.json.value(QStringLiteral("mode")).toString(), QStringLiteral("normal"));
    QCOMPARE(info.json.size(), 5);

    // SA-07 : ni jeton, ni version détaillée, ni chemin de fichier.
    server.registry.setState(QStringLiteral("domotique"), Exo::ServiceState::Stopped);
    live = httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/health/live"));
    ready = httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/health/ready"));
    QCOMPARE(live.status, 200);
    QCOMPARE(ready.status, 200);
    QCOMPARE(live.json.keys(), QStringList({ QStringLiteral("status") }));
    QCOMPARE(ready.json.keys().size(), 3);
    QVERIFY(ready.json.contains(QStringLiteral("ready")));
    QVERIFY(ready.json.contains(QStringLiteral("checkedAt")));
    QVERIFY(ready.json.contains(QStringLiteral("subsystems")));
    QVERIFY(!ready.json.contains(QStringLiteral("coreVersion")));
    QVERIFY(!ready.json.contains(QStringLiteral("apiVersion")));
    QVERIFY(!ready.json.contains(QStringLiteral("hostName")));
    const QString combined =
        (QString::fromUtf8(live.raw) + QLatin1Char('\n') + QString::fromUtf8(ready.raw))
            .toLower();
    const QStringList forbidden = {
        QStringLiteral("token"),  QStringLiteral("jeton"),
        QStringLiteral("authorization"), QStringLiteral("version"),
        QStringLiteral("1.0.0"),  QStringLiteral("30.3"),
        QStringLiteral("hostname"), QStringLiteral("d:/"),
        QStringLiteral("d:\\"),   QStringLiteral("config/"),
        QStringLiteral("api.json"), QStringLiteral("password"),
        QStringLiteral("secret"), server.adminToken.toLower(),
        server.lectureToken.toLower(), server.pilotageToken.toLower(),
    };
    for (const QString &needle : forbidden)
        QVERIFY2(!combined.contains(needle), qPrintable(needle));
}

// JT-01, JT-03, JT-07 et JT-14 : appairage nominal, liste des jetons,
// aucun secret dans les journaux ni sur disque.
void TestApiSocle::testStep1PairingNominal()
{
    SocleServer server;
    QVERIFY(server.start());
    QDateTime clockTime = QDateTime::currentDateTimeUtc();
    server.module.tokenController()->setClock([&clockTime]() { return clockTime; });
    TokenStore *store = server.module.tokenStore();

    MessageCapture capture;

    // JT-01 : création d'un code d'appairage par administration.
    const QJsonObject codeRequest{ { QStringLiteral("role"), QStringLiteral("pilotage") },
                                   { QStringLiteral("deviceNameHint"),
                                     QStringLiteral("Platine entrée") } };
    const HttpResult codeResult =
        server.createCode(jsonBody(codeRequest), server.adminHeaders());
    QCOMPARE(codeResult.status, 201);
    QVERIFY(codeResult.contentType.startsWith("application/json"));
    QCOMPARE(codeResult.json.keys().size(), 3);
    const QString code = codeResult.json.value(QStringLiteral("code")).toString();
    QVERIFY2(isSixDigits(code), qPrintable(code));
    QCOMPARE(codeResult.json.value(QStringLiteral("role")).toString(),
             QStringLiteral("pilotage"));
    QCOMPARE(codeResult.json.value(QStringLiteral("expiresAt")).toString(),
             isoTime(clockTime.addSecs(300)));

    // JT-03 : appairage d'un smartphone avec le code valide.
    const int sizeBefore = store->size();
    const QJsonObject pairRequest{ { QStringLiteral("code"), code },
                                   { QStringLiteral("deviceName"),
                                     QStringLiteral("Smartphone") },
                                   { QStringLiteral("deviceType"), QStringLiteral("mobile") },
                                   { QStringLiteral("deviceId"), QStringLiteral("tel-socle") } };
    const HttpResult paired = server.pairCode(jsonBody(pairRequest));
    QCOMPARE(paired.status, 201);
    QVERIFY(paired.contentType.startsWith("application/json"));
    QVERIFY(!paired.json.contains(QStringLiteral("tokenHash")));
    const QString pairedToken = paired.json.value(QStringLiteral("token")).toString();
    const QString pairedTokenId = paired.json.value(QStringLiteral("tokenId")).toString();
    QVERIFY(pairedToken.startsWith(QStringLiteral("exo_")));
    QVERIFY(pairedTokenId.startsWith(QStringLiteral("tok_")));
    QCOMPARE(paired.json.value(QStringLiteral("deviceName")).toString(),
             QStringLiteral("Smartphone"));
    QCOMPARE(paired.json.value(QStringLiteral("deviceType")).toString(),
             QStringLiteral("mobile"));
    QCOMPARE(paired.json.value(QStringLiteral("role")).toString(),
             QStringLiteral("pilotage"));
    QCOMPARE(paired.json.value(QStringLiteral("createdAt")).toString(), isoTime(clockTime));
    QCOMPARE(paired.json.value(QStringLiteral("expiresAt")).toString(),
             isoTime(clockTime.addYears(1)));
    QCOMPARE(store->size(), sizeBefore + 1);

    // Le jeton appairé fonctionne tout de suite.
    const HttpResult info = httpRequest(server.port, QByteArrayLiteral("GET"),
                                        QStringLiteral("/api/v1/info"), QByteArray(),
                                        bearerHeaders(pairedToken));
    QCOMPARE(info.status, 200);
    QCOMPARE(info.json.value(QStringLiteral("apiVersion")).toString(),
             QStringLiteral("1.0.0"));

    // JT-07 : liste des jetons sans valeur de jeton ni empreinte.
    const HttpResult list = server.listTokens(QString(), server.adminHeaders());
    QCOMPARE(list.status, 200);
    QVERIFY(list.contentType.startsWith("application/json"));
    QCOMPARE(list.json.value(QStringLiteral("page")).toInt(), 1);
    QCOMPARE(list.json.value(QStringLiteral("limit")).toInt(), 50);
    QCOMPARE(list.json.value(QStringLiteral("total")).toInt(), store->size());
    const QJsonArray items = list.json.value(QStringLiteral("items")).toArray();
    QCOMPARE(items.size(), store->size());
    for (const QJsonValue &value : items) {
        const QJsonObject item = value.toObject();
        QVERIFY(!item.value(QStringLiteral("tokenId")).toString().isEmpty());
        QVERIFY(!item.contains(QStringLiteral("token")));
        QVERIFY(!item.contains(QStringLiteral("tokenHash")));
        QVERIFY(!item.contains(QStringLiteral("hash")));
        QVERIFY(!item.contains(QStringLiteral("plainToken")));
        for (const QString &key : item.keys()) {
            QVERIFY2(key == QLatin1String("tokenId") || key == QLatin1String("deviceName")
                         || key == QLatin1String("deviceType") || key == QLatin1String("role")
                         || key == QLatin1String("createdAt")
                         || key == QLatin1String("lastUsedAt")
                         || key == QLatin1String("expiresAt")
                         || key == QLatin1String("enabled"),
                     qPrintable(key));
        }
    }
    QVERIFY(!list.raw.contains(pairedToken.toUtf8()));
    QVERIFY(!list.raw.contains(server.adminToken.toUtf8()));
    QVERIFY(!list.raw.contains(server.lectureToken.toUtf8()));
    QVERIFY(!list.raw.contains(server.pilotageToken.toUtf8()));
    QVERIFY(!list.raw.contains(TokenStore::hashToken(pairedToken).toUtf8()));
    QVERIFY(list.raw.contains(pairedTokenId.toUtf8()));

    // JT-14 : un échec d'appairage ne laisse aucun secret dans les journaux.
    const QString wrongCode = code == QLatin1String("999999") ? QStringLiteral("999998")
                                                              : QStringLiteral("999999");
    const HttpResult failed = server.pairCode(jsonBody(QJsonObject{
        { QStringLiteral("code"), wrongCode },
        { QStringLiteral("deviceName"), QStringLiteral("Intrus") },
        { QStringLiteral("deviceType"), QStringLiteral("mobile") } }));
    checkError(failed, 401, QStringLiteral("pairing_failed"));
    QVERIFY(!failed.raw.contains("exo_"));

    const QString logs = capture.messages.join(QLatin1Char('\n'));
    const QStringList forbiddenSecrets = {
        code, wrongCode, pairedToken, server.adminToken, server.lectureToken,
        server.pilotageToken,
    };
    for (const QString &secret : forbiddenSecrets) {
        QVERIFY(!secret.isEmpty());
        QVERIFY2(!logs.contains(secret), "Secret trouvé dans les journaux");
    }

    // Fichier des jetons : empreinte seulement.
    QFile file(server.tokensFilePath());
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray disk = file.readAll();
    file.close();
    QVERIFY(!disk.isEmpty());
    QVERIFY(!disk.contains(pairedToken.toUtf8()));
    QVERIFY(!disk.contains(code.toUtf8()));
    QVERIFY(!disk.contains("\"token\""));
    QVERIFY(disk.contains("\"tokenHash\""));
    QVERIFY(disk.contains(TokenStore::hashToken(pairedToken).toUtf8()));
}

// JT-02, JT-04, JT-05 et JT-06 : refus et limites d'appairage.
void TestApiSocle::testStep1PairingRejections()
{
    // JT-02 : création de code réservée à administration.
    {
        SocleServer server;
        QVERIFY(server.start());
        const QJsonObject request{ { QStringLiteral("role"), QStringLiteral("lecture") } };
        const HttpResult admin = server.createCode(jsonBody(request), server.adminHeaders());
        QCOMPARE(admin.status, 201);
        checkError(server.createCode(jsonBody(request), server.lectureHeaders()), 403,
                   QStringLiteral("forbidden"));
        checkError(server.createCode(jsonBody(request), server.pilotageHeaders()), 403,
                   QStringLiteral("forbidden"));
        checkError(server.createCode(jsonBody(request), Headers()), 401,
                   QStringLiteral("unauthorized"));
    }

    // JT-04 et JT-05 : rejeu d'un code consommé, code expiré après 5 min.
    {
        SocleServer server;
        QVERIFY(server.start());
        QDateTime clockTime = QDateTime::currentDateTimeUtc();
        server.module.tokenController()->setClock([&clockTime]() { return clockTime; });
        TokenStore *store = server.module.tokenStore();

        const HttpResult firstCode = server.createCode(
            jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("lecture") } }),
            server.adminHeaders());
        QCOMPARE(firstCode.status, 201);
        const QString code = firstCode.json.value(QStringLiteral("code")).toString();
        const QByteArray pairBody = jsonBody(QJsonObject{
            { QStringLiteral("code"), code },
            { QStringLiteral("deviceName"), QStringLiteral("Platine entrée") },
            { QStringLiteral("deviceType"), QStringLiteral("panel") },
            { QStringLiteral("deviceId"), QStringLiteral("platine-socle") } });
        const HttpResult firstPair = server.pairCode(pairBody);
        QCOMPARE(firstPair.status, 201);
        const int sizeAfterFirst = store->size();

        // JT-04 : rejouer le même code -> 401, aucun second jeton.
        const HttpResult replay = server.pairCode(pairBody);
        checkError(replay, 401, QStringLiteral("pairing_failed"));
        QVERIFY(errorMessage(replay.json).contains(QStringLiteral("inconnu"),
                                                   Qt::CaseInsensitive));
        QVERIFY(!replay.json.contains(QStringLiteral("token")));
        QVERIFY(!replay.raw.contains("exo_"));
        QCOMPARE(store->size(), sizeAfterFirst);

        // JT-05 : code expiré (après 5 min) -> 401, message clair.
        const HttpResult expiredCode = server.createCode(
            jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("pilotage") } }),
            server.adminHeaders());
        QCOMPARE(expiredCode.status, 201);
        const QString expiringCode =
            expiredCode.json.value(QStringLiteral("code")).toString();
        clockTime = clockTime.addSecs(301);
        const QByteArray expiredBody = jsonBody(QJsonObject{
            { QStringLiteral("code"), expiringCode },
            { QStringLiteral("deviceName"), QStringLiteral("Smartphone") },
            { QStringLiteral("deviceType"), QStringLiteral("mobile") } });
        const HttpResult expired = server.pairCode(expiredBody);
        checkError(expired, 401, QStringLiteral("pairing_failed"));
        QVERIFY2(errorMessage(expired.json).contains(QStringLiteral("expir"),
                                                     Qt::CaseInsensitive),
                 qPrintable(errorMessage(expired.json)));
        QVERIFY(!expired.raw.contains("exo_"));
        QCOMPARE(store->size(), sizeAfterFirst);
        const HttpResult again = server.pairCode(expiredBody);
        checkError(again, 401, QStringLiteral("pairing_failed"));
        QVERIFY(errorMessage(again.json).contains(QStringLiteral("inconnu"),
                                                  Qt::CaseInsensitive));
    }

    // JT-06 : 5 échecs en moins de 5 min, puis 6e essai -> 429 avec Retry-After.
    {
        SocleServer server;
        QVERIFY(server.start());
        QDateTime clockTime = QDateTime::currentDateTimeUtc();
        server.module.tokenController()->setClock([&clockTime]() { return clockTime; });
        TokenStore *store = server.module.tokenStore();

        const HttpResult codeResult = server.createCode(
            jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("lecture") } }),
            server.adminHeaders());
        QCOMPARE(codeResult.status, 201);
        const QString validCode = codeResult.json.value(QStringLiteral("code")).toString();
        const QString wrongCode = validCode == QLatin1String("000000")
            ? QStringLiteral("000001")
            : QStringLiteral("000000");
        const int sizeBefore = store->size();
        for (int attempt = 1; attempt <= 5; ++attempt) {
            const HttpResult failed = server.pairCode(jsonBody(QJsonObject{
                { QStringLiteral("code"), wrongCode },
                { QStringLiteral("deviceName"), QStringLiteral("Intrus") },
                { QStringLiteral("deviceType"), QStringLiteral("mobile") } }));
            checkError(failed, 401, QStringLiteral("pairing_failed"));
        }
        QCOMPARE(store->size(), sizeBefore);

        const HttpResult blocked = server.pairCode(jsonBody(QJsonObject{
            { QStringLiteral("code"), validCode },
            { QStringLiteral("deviceName"), QStringLiteral("Smartphone") },
            { QStringLiteral("deviceType"), QStringLiteral("mobile") } }));
        checkError(blocked, 429, QStringLiteral("rate_limited"));
        QVERIFY(blocked.retryAfter >= 1 && blocked.retryAfter <= 300);
        QVERIFY(!blocked.raw.contains("exo_"));
        QCOMPARE(store->size(), sizeBefore);
    }
}

// RL-04, SC-01, SC-02 et SC-03 : rôles, écoute locale, révocation, taille.
void TestApiSocle::testStep1AccessAndLimits()
{
    SocleServer server;
    QVERIFY(server.start());
    TokenStore *store = server.module.tokenStore();

    // RL-04 : lecture et pilotage refusés sur l'audit et les jetons.
    for (const QString &path :
         { QStringLiteral("/api/v1/audit"), QStringLiteral("/api/v1/tokens") }) {
        const HttpResult lecture = httpRequest(server.port, QByteArrayLiteral("GET"), path,
                                               QByteArray(), server.lectureHeaders());
        checkError(lecture, 403, QStringLiteral("forbidden"));
        QCOMPARE(errorMessage(lecture.json),
                 QStringLiteral("Rôle insuffisant pour cette action"));
        const HttpResult pilotage = httpRequest(server.port, QByteArrayLiteral("GET"), path,
                                                QByteArray(), server.pilotageHeaders());
        checkError(pilotage, 403, QStringLiteral("forbidden"));
        const HttpResult anonymous = httpRequest(server.port, QByteArrayLiteral("GET"), path);
        checkError(anonymous, 401, QStringLiteral("unauthorized"));
        const HttpResult admin = httpRequest(server.port, QByteArrayLiteral("GET"), path,
                                             QByteArray(), server.adminHeaders());
        QCOMPARE(admin.status, 200);
        QVERIFY(admin.json.value(QStringLiteral("items")).isArray());
    }
    const HttpResult deleteByLecture = server.deleteToken(server.lectureTokenId,
                                                          server.lectureHeaders());
    checkError(deleteByLecture, 403, QStringLiteral("forbidden"));
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/info"),
                         QByteArray(), server.lectureHeaders())
                 .status,
             200);

    // SC-01 : API locale seulement et URL publique HTTPS.
    QVERIFY(server.module.config().publicUrl().startsWith(QStringLiteral("https://")));
    QHostAddress nonLoopback;
    const QList<QHostAddress> addresses = QNetworkInterface::allAddresses();
    for (const QHostAddress &address : addresses) {
        if (address.protocol() == QAbstractSocket::IPv4Protocol && !address.isLoopback()) {
            nonLoopback = address;
            break;
        }
    }
    if (!nonLoopback.isNull()) {
        QTcpSocket socket;
        socket.connectToHost(nonLoopback, server.port);
        const bool connected = socket.waitForConnected(1500);
        if (connected)
            socket.abort();
        QVERIFY2(!connected, "L'API ne doit pas écouter sur une adresse non loopback");
    }

    // SC-02 : jeton révoqué refusé en moins de 5 s, jeton expiré ou désactivé refusé.
    const TokenStore::IssueResult deviceB = store->issueToken(
        QStringLiteral("Tablette"), QStringLiteral("mobile"), QStringLiteral("pilotage"),
        QStringLiteral("tablette-socle"));
    QVERIFY(deviceB.ok);
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/info"), QByteArray(),
                         bearerHeaders(deviceB.plainToken))
                 .status,
             200);
    const HttpResult revoked = server.deleteToken(deviceB.token.tokenId, server.adminHeaders());
    QCOMPARE(revoked.status, 204);
    QElapsedTimer revokeTimer;
    revokeTimer.start();
    const HttpResult afterRevoke = httpRequest(
        server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/info"), QByteArray(),
        bearerHeaders(deviceB.plainToken));
    const qint64 revokeMs = revokeTimer.elapsed();
    checkError(afterRevoke, 401, QStringLiteral("unauthorized"));
    QVERIFY2(revokeMs < 5000, qPrintable(QStringLiteral("Délai de révocation : %1 ms")
                                             .arg(revokeMs)));

    const QDateTime now = QDateTime::currentDateTimeUtc();
    const TokenStore::IssueResult expiredToken = store->issueToken(
        QStringLiteral("Platine expirée"), QStringLiteral("panel"), QStringLiteral("lecture"),
        QStringLiteral("panel-expiree"), now.addSecs(-10), now.addSecs(-5));
    QVERIFY(expiredToken.ok);
    checkError(httpRequest(server.port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/info"), QByteArray(),
                           bearerHeaders(expiredToken.plainToken)),
               401, QStringLiteral("unauthorized"));

    const TokenStore::IssueResult deviceC = store->issueToken(
        QStringLiteral("Platine désactivée"), QStringLiteral("panel"),
        QStringLiteral("lecture"), QStringLiteral("panel-desactivee"));
    QVERIFY(deviceC.ok);
    const HttpResult disabledPatch = server.patchToken(
        deviceC.token.tokenId,
        jsonBody(QJsonObject{ { QStringLiteral("enabled"), false } }),
        server.adminHeaders());
    QCOMPARE(disabledPatch.status, 200);
    QCOMPARE(disabledPatch.json.value(QStringLiteral("enabled")).toBool(), false);
    checkError(httpRequest(server.port, QByteArrayLiteral("GET"),
                           QStringLiteral("/api/v1/info"), QByteArray(),
                           bearerHeaders(deviceC.plainToken)),
               401, QStringLiteral("unauthorized"));
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"), QStringLiteral("/api/v1/info"),
                         QByteArray(), server.pilotageHeaders())
                 .status,
             200);

    // SC-03 : corps de plus de 1 Mo -> 413 payload_too_large, sans crash.
    const QByteArray atLimit(1048576, 'a');
    const HttpResult boundary = server.createCode(atLimit, server.adminHeaders());
    QCOMPARE(boundary.status, 422);
    QVERIFY(boundary.contentType.startsWith("application/json"));
    QCOMPARE(errorCode(boundary.json), QStringLiteral("validation_failed"));

    const QByteArray tooLarge(1048576 + 1, 'b');
    const HttpResult refused = server.createCode(tooLarge, server.adminHeaders());
    QCOMPARE(refused.status, 413);
    QVERIFY(refused.contentType.startsWith("application/json"));
    QCOMPARE(errorCode(refused.json), QStringLiteral("payload_too_large"));
    QCOMPARE(errorMessage(refused.json), QStringLiteral("Corps HTTP de plus de 1 Mo"));
    QVERIFY(!refused.json.value(QStringLiteral("requestId")).toString().isEmpty());
    const HttpResult alive = httpRequest(server.port, QByteArrayLiteral("GET"),
                                        QStringLiteral("/api/v1/info"), QByteArray(),
                                        server.lectureHeaders());
    QCOMPARE(alive.status, 200);
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/health/live"))
                 .status,
             200);
}

// SC-06 et journal d'audit : une entrée par action, aucun secret.
void TestApiSocle::testStep1AuditAndSC06()
{
    SocleServer auditServer;
    QVERIFY(auditServer.start());
    QDateTime auditClock = QDateTime::currentDateTimeUtc();
    auditServer.module.tokenController()->setClock([&auditClock]() { return auditClock; });

    MessageCapture capture;

    const HttpResult createResult = auditServer.createCode(
        jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("pilotage") },
                              { QStringLiteral("deviceNameHint"),
                                QStringLiteral("Platine entrée") } }),
        withRequestId(auditServer.adminHeaders(), "req_socle_0001"));
    QCOMPARE(createResult.status, 201);
    const QString auditCode = createResult.json.value(QStringLiteral("code")).toString();

    const HttpResult pairResult = httpRequest(
        auditServer.port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/pair"),
        jsonBody(QJsonObject{ { QStringLiteral("code"), auditCode },
                              { QStringLiteral("deviceName"),
                                QStringLiteral("Smartphone audit") },
                              { QStringLiteral("deviceType"), QStringLiteral("mobile") },
                              { QStringLiteral("deviceId"),
                                QStringLiteral("audit-mobile") } }),
        withRequestId(Headers(), "req_socle_0002"));
    QVERIFY(pairResult.status == 201);
    const QString auditToken = pairResult.json.value(QStringLiteral("token")).toString();
    const QString auditTokenId = pairResult.json.value(QStringLiteral("tokenId")).toString();
    QVERIFY(!auditToken.isEmpty());
    QVERIFY(!auditTokenId.isEmpty());

    const HttpResult patchResult = auditServer.patchToken(
        auditTokenId,
        jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("lecture") },
                              { QStringLiteral("deviceName"),
                                QStringLiteral("Smartphone audit 2") } }),
        withRequestId(auditServer.adminHeaders(), "req_socle_0003"));
    QCOMPARE(patchResult.status, 200);

    const HttpResult deleteResult = auditServer.deleteToken(
        auditTokenId, withRequestId(auditServer.adminHeaders(), "req_socle_0004"));
    QCOMPARE(deleteResult.status, 204);

    const HttpResult notFoundResult = auditServer.patchToken(
        QStringLiteral("tok_inconnu"),
        jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("lecture") } }),
        withRequestId(auditServer.adminHeaders(), "req_socle_0005"));
    QCOMPARE(notFoundResult.status, 404);

    // Consultation réservée à administration.
    QCOMPARE(auditServer.listAudit(QString(), Headers()).status, 401);
    QCOMPARE(auditServer.listAudit(QString(), auditServer.lectureHeaders()).status, 403);
    QCOMPARE(auditServer.listAudit(QString(), auditServer.pilotageHeaders()).status, 403);

    const HttpResult listResult = auditServer.listAudit(QString(), auditServer.adminHeaders());
    QCOMPARE(listResult.status, 200);
    const QJsonArray items = listResult.json.value(QStringLiteral("items")).toArray();
    QCOMPARE(items.size(), 5);
    QCOMPARE(listResult.json.value(QStringLiteral("total")).toInt(), 5);
    QCOMPARE(listResult.json.value(QStringLiteral("page")).toInt(), 1);
    QCOMPARE(listResult.json.value(QStringLiteral("limit")).toInt(), 50);
    for (const QJsonValue &value : items)
        QVERIFY(isRequiredAuditEntry(value.toObject()));

    const QJsonObject createEntry = findAuditEntry(items, QStringLiteral("req_socle_0001"));
    QVERIFY(!createEntry.isEmpty());
    QCOMPARE(createEntry.value(QStringLiteral("action")).toString(),
             QStringLiteral("pairing.code.create"));
    QCOMPARE(createEntry.value(QStringLiteral("target")).toString(),
             QStringLiteral("pairing:code"));
    QCOMPARE(createEntry.value(QStringLiteral("result")).toString(), QStringLiteral("ok"));
    QCOMPARE(createEntry.value(QStringLiteral("tokenId")).toString(),
             auditServer.adminTokenId);
    QCOMPARE(createEntry.value(QStringLiteral("role")).toString(),
             QStringLiteral("administration"));

    const QJsonObject pairEntry = findAuditEntry(items, QStringLiteral("req_socle_0002"));
    QVERIFY(!pairEntry.isEmpty());
    QCOMPARE(pairEntry.value(QStringLiteral("action")).toString(),
             QStringLiteral("device.pair"));
    QCOMPARE(pairEntry.value(QStringLiteral("target")).toString(),
             QStringLiteral("token:") + auditTokenId);
    QCOMPARE(pairEntry.value(QStringLiteral("result")).toString(), QStringLiteral("ok"));
    QCOMPARE(pairEntry.value(QStringLiteral("tokenId")).toString(), auditTokenId);
    QCOMPARE(pairEntry.value(QStringLiteral("deviceName")).toString(),
             QStringLiteral("Smartphone audit"));
    QCOMPARE(pairEntry.value(QStringLiteral("role")).toString(), QStringLiteral("pilotage"));

    const QJsonObject patchEntry = findAuditEntry(items, QStringLiteral("req_socle_0003"));
    QVERIFY(!patchEntry.isEmpty());
    QCOMPARE(patchEntry.value(QStringLiteral("action")).toString(),
             QStringLiteral("token.update"));
    QCOMPARE(patchEntry.value(QStringLiteral("target")).toString(),
             QStringLiteral("token:") + auditTokenId);
    QCOMPARE(patchEntry.value(QStringLiteral("result")).toString(), QStringLiteral("ok"));

    const QJsonObject deleteEntry = findAuditEntry(items, QStringLiteral("req_socle_0004"));
    QVERIFY(!deleteEntry.isEmpty());
    QCOMPARE(deleteEntry.value(QStringLiteral("action")).toString(),
             QStringLiteral("token.revoke"));
    QCOMPARE(deleteEntry.value(QStringLiteral("target")).toString(),
             QStringLiteral("token:") + auditTokenId);
    QCOMPARE(deleteEntry.value(QStringLiteral("result")).toString(), QStringLiteral("ok"));

    const QJsonObject notFoundEntry = findAuditEntry(items, QStringLiteral("req_socle_0005"));
    QVERIFY(!notFoundEntry.isEmpty());
    QCOMPARE(notFoundEntry.value(QStringLiteral("action")).toString(),
             QStringLiteral("token.update"));
    QCOMPARE(notFoundEntry.value(QStringLiteral("target")).toString(),
             QStringLiteral("token:tok_inconnu"));
    QCOMPARE(notFoundEntry.value(QStringLiteral("result")).toString(),
             QStringLiteral("failed"));
    QCOMPARE(notFoundEntry.value(QStringLiteral("errorCode")).toString(),
             QStringLiteral("not_found"));

    // Auto-contrôle SC-06 : un secret injecté est masqué par l'audit.
    AuditLog::Entry injected;
    injected.tokenId = QStringLiteral("tok_x");
    injected.deviceName = QStringLiteral("Caméra");
    injected.role = QStringLiteral("administration");
    injected.action = QStringLiteral("test.secret");
    injected.target = QStringLiteral("wst_ticket123456 password=cameraSecret99");
    injected.result = QStringLiteral("ok");
    injected.requestId = QStringLiteral("req_secret_test");
    QVERIFY(auditServer.module.auditLog()->record(injected));

    // SC-06 : aucun jeton, ticket, mot de passe ni secret dans les fichiers
    // d'audit, le fichier des jetons et les journaux applicatifs.
    const QDir auditDir(auditServer.auditDir());
    const QStringList auditFiles = auditDir.entryList(QDir::Files);
    QVERIFY(auditFiles.contains(QStringLiteral("audit.jsonl")));
    QString allAuditRaw;
    for (const QString &name : auditFiles) {
        QFile auditFile(auditDir.filePath(name));
        QVERIFY(auditFile.open(QIODevice::ReadOnly));
        allAuditRaw += QString::fromUtf8(auditFile.readAll());
        auditFile.close();
    }
    QVERIFY(!allAuditRaw.isEmpty());

    QFile tokensFile(auditServer.tokensFilePath());
    QVERIFY(tokensFile.open(QIODevice::ReadOnly));
    const QString tokensDisk = QString::fromUtf8(tokensFile.readAll());
    tokensFile.close();
    QVERIFY(!tokensDisk.isEmpty());
    QVERIFY(!tokensDisk.contains(auditToken));
    QVERIFY(!tokensDisk.contains(auditCode));
    QVERIFY(tokensDisk.contains("\"tokenHash\""));
    QVERIFY(tokensDisk.contains(TokenStore::hashToken(auditServer.adminToken)));

    const QString logsText = capture.messages.join(QLatin1Char('\n'));
    const QStringList forbiddenSecrets = {
        auditServer.adminToken, auditServer.lectureToken, auditServer.pilotageToken,
        auditToken, auditCode, QStringLiteral("wst_ticket123456"),
        QStringLiteral("cameraSecret99"),
    };
    for (const QString &secret : forbiddenSecrets) {
        QVERIFY(!secret.isEmpty());
        QVERIFY2(!allAuditRaw.contains(secret), "Secret trouvé dans le journal d'audit");
        QVERIFY2(!tokensDisk.contains(secret), "Secret trouvé dans le fichier des jetons");
        QVERIFY2(!logsText.contains(secret), "Secret trouvé dans les journaux");
    }

    static const QRegularExpression tokenPattern(QStringLiteral("exo_[A-Za-z0-9_-]{8,}"));
    static const QRegularExpression ticketPattern(QStringLiteral("wst_[A-Za-z0-9_-]{8,}"));
    static const QRegularExpression passwordPattern(
        QStringLiteral("(?i)(?:password|passwd|pwd|mot de passe|secret)\\s*[:=]\\s*\\S+"));
    for (const QString &text : { allAuditRaw, tokensDisk, logsText }) {
        QVERIFY(!tokenPattern.match(text).hasMatch());
        QVERIFY(!ticketPattern.match(text).hasMatch());
        QVERIFY(!passwordPattern.match(text).hasMatch());
    }
}

// SA-06 côté processus : démarrage après le cœur, arrêt propre, redémarrage
// et ready faux tant que le cœur n'est pas prêt.
void TestApiSocle::testStep1Lifecycle()
{
    const QByteArray previousConfig = qgetenv("EXO_API_CONFIG");

    SocleServer server;
    QVERIFY(server.start(true));
    QCOMPARE(server.module.configPath(), server.configPath);
    QCOMPARE(server.module.port(), server.port);
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/health/live"))
                 .status,
             200);
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/info"), QByteArray(),
                         server.lectureHeaders())
                 .status,
             200);
    const QString persistedToken = server.lectureToken;

    // Arrêt propre : le port est libéré.
    server.module.stop();
    QVERIFY(!server.module.isRunning());
    {
        QTcpSocket socket;
        socket.connectToHost(QHostAddress::LocalHost, server.port);
        const bool connected = socket.waitForConnected(1000);
        if (connected)
            socket.abort();
        QVERIFY2(!connected, "Le port doit être fermé après stop()");
    }

    // Redémarrage avec le cœur non prêt : ready reste false.
    setAllServices(server.registry, Exo::ServiceState::Stopped);
    QVERIFY(server.module.start());
    QCOMPARE(server.module.port(), server.port);
    HttpResult ready = httpRequest(server.port, QByteArrayLiteral("GET"),
                                   QStringLiteral("/health/ready"));
    QCOMPARE(ready.status, 200);
    QCOMPARE(ready.json.value(QStringLiteral("ready")).toBool(), false);
    QCOMPARE(findSubsystem(ready.json, QStringLiteral("domotique"))
                 .value(QStringLiteral("status"))
                 .toString(),
             QStringLiteral("down"));

    // Le jeton créé avant le redémarrage reste valide (fichier persistant).
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/info"), QByteArray(),
                         bearerHeaders(persistedToken))
                 .status,
             200);

    // Le cœur devient prêt : ready passe à true.
    setAllServices(server.registry, Exo::ServiceState::Ready);
    ready = httpRequest(server.port, QByteArrayLiteral("GET"),
                        QStringLiteral("/health/ready"));
    QCOMPARE(ready.status, 200);
    QCOMPARE(ready.json.value(QStringLiteral("ready")).toBool(), true);

    server.module.stop();
    QVERIFY(!server.module.isRunning());
    if (previousConfig.isNull())
        qunsetenv("EXO_API_CONFIG");
    else
        qputenv("EXO_API_CONFIG", previousConfig);
}

QTEST_GUILESS_MAIN(TestApiSocle)
#include "test_api_socle.moc"
