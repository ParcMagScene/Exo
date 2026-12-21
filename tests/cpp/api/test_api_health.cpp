#include "ApiConfig.h"
#include "ApiModule.h"
#include "HealthAdapter.h"
#include "HealthController.h"
#include "JsonFileStore.h"
#include "ServiceDescriptor.h"
#include "ServiceRegistry.h"
#include "ServiceState.h"

#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
#include <QHostInfo>
#include <QHttpServerRequest>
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
#include <QtTest/QtTest>

#include <memory>

// ═══════════════════════════════════════════════════════
//  test_api_health — T-04, T-05, T-06 : module API, configuration,
//  stockage atomique, routes système et adaptateur.
//  Cas SA-01 à SA-05 et SA-07 du cahier de tests API v1.
// ═══════════════════════════════════════════════════════

namespace {

struct HttpResult {
    int status = 0;
    QString contentType;
    QByteArray raw;
    QJsonObject json;
};

using Headers = QList<QPair<QByteArray, QByteArray>>;

HttpResult httpGet(quint16 port, const QString &path, const Headers &headers = {})
{
    HttpResult result;
    QNetworkAccessManager manager;
    manager.setProxy(QNetworkProxy::NoProxy);

    QNetworkRequest request(QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(port).arg(path)));
    request.setTransferTimeout(5000);
    for (const auto &header : headers)
        request.setRawHeader(header.first, header.second);

    QNetworkReply *reply = manager.get(request);
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(5000);
    loop.exec();

    if (reply->isFinished()) {
        result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        result.contentType = reply->header(QNetworkRequest::ContentTypeHeader).toString();
        result.raw = reply->readAll();
        const QJsonDocument doc = QJsonDocument::fromJson(result.raw);
        if (doc.isObject())
            result.json = doc.object();
    }
    timeout.stop();
    reply->deleteLater();
    return result;
}

HealthController::AuthOutcome testAuthorizer(const QHttpServerRequest &request,
                                             const QString &requiredRole)
{
    const QByteArray header = request.value("Authorization").trimmed();
    if (!header.startsWith("Bearer "))
        return HealthController::AuthOutcome::Unauthorized;

    const QByteArray token = header.mid(7).trimmed();
    QString role;
    if (token == "jeton_lecture")
        role = QStringLiteral("lecture");
    else if (token == "jeton_pilotage")
        role = QStringLiteral("pilotage");
    else if (token == "jeton_administration")
        role = QStringLiteral("administration");
    else
        return HealthController::AuthOutcome::Unauthorized;

    if (requiredRole == QLatin1String("lecture")
        && (role == QLatin1String("lecture") || role == QLatin1String("pilotage")
            || role == QLatin1String("administration"))) {
        return HealthController::AuthOutcome::Allowed;
    }
    if (requiredRole == QLatin1String("pilotage")
        && (role == QLatin1String("pilotage") || role == QLatin1String("administration"))) {
        return HealthController::AuthOutcome::Allowed;
    }
    if (requiredRole == QLatin1String("administration")
        && role == QLatin1String("administration")) {
        return HealthController::AuthOutcome::Allowed;
    }
    return HealthController::AuthOutcome::Forbidden;
}

const Headers kNoHeaders;
const Headers kLectureHeaders = {
    { QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer jeton_lecture") },
};
const Headers kInvalidHeaders = {
    { QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer jeton_invalide") },
};

QStringList expectedSubsystemNames()
{
    return { QStringLiteral("assistant"), QStringLiteral("domotique"), QStringLiteral("network"),
             QStringLiteral("cameras"), QStringLiteral("tts"), QStringLiteral("stt"),
             QStringLiteral("floorplan"), QStringLiteral("media"), QStringLiteral("voice"),
             QStringLiteral("ha") };
}

bool isValidDateTime(const QJsonValue &value)
{
    if (!value.isString())
        return false;
    return QDateTime::fromString(value.toString(), Qt::ISODate).isValid();
}

void addService(ServiceRegistry &registry, const QString &name, Exo::ServiceState state)
{
    Exo::ServiceDescriptor descriptor;
    descriptor.name = name;
    registry.registerService(descriptor);
    registry.setState(name, state);
}

void addAllServicesReady(ServiceRegistry &registry)
{
    const QStringList coreServices = {
        QStringLiteral("orchestrator"), QStringLiteral("stt"), QStringLiteral("tts"),
        QStringLiteral("vad"), QStringLiteral("wakeword"), QStringLiteral("memory"),
        QStringLiteral("nlu"), QStringLiteral("websearch"), QStringLiteral("news"),
        QStringLiteral("knowledge"), QStringLiteral("tools"), QStringLiteral("context"),
        QStringLiteral("planner"), QStringLiteral("executor"), QStringLiteral("verifier"),
        QStringLiteral("system"),
    };
    for (const QString &name : coreServices)
        addService(registry, name, Exo::ServiceState::Ready);

    const QStringList externalServices = {
        QStringLiteral("domotique"), QStringLiteral("network"), QStringLiteral("camera"),
        QStringLiteral("media"), QStringLiteral("ha"),
    };
    for (const QString &name : externalServices)
        addService(registry, name, Exo::ServiceState::Ready);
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

QJsonObject baseApiConfig()
{
    QJsonObject root;
    QString error;
    const QString path =
        QDir(QStringLiteral(EXO_SOURCE_DIR)).filePath(QStringLiteral("config/api/api.json"));
    if (!JsonFileStore::readObject(path, &root, &error))
        return QJsonObject();
    return root;
}

bool writeConfigWithPort(const QString &path, int port)
{
    QJsonObject root = baseApiConfig();
    if (root.isEmpty())
        return false;
    QJsonObject api = root.value(QStringLiteral("api")).toObject();
    api.insert(QStringLiteral("port"), port);
    root.insert(QStringLiteral("api"), api);
    return JsonFileStore::writeObject(path, root);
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

struct TestServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;

    ~TestServer()
    {
        module.stop();
    }

    bool start(bool withAuthorizer)
    {
        port = freePort();
        if (port == 0 || !temp.isValid())
            return false;

        const QString baseConfigPath =
            QDir(QStringLiteral(EXO_SOURCE_DIR)).filePath(QStringLiteral("config/api/api.json"));
        QJsonObject root;
        QString error;
        if (!JsonFileStore::readObject(baseConfigPath, &root, &error))
            return false;
        QJsonObject api = root.value(QStringLiteral("api")).toObject();
        api.insert(QStringLiteral("port"), static_cast<int>(port));
        root.insert(QStringLiteral("api"), api);
        const QString configPath = temp.filePath(QStringLiteral("api.json"));
        if (!JsonFileStore::writeObject(configPath, root, &error))
            return false;

        addAllServicesReady(registry);
        module.setServiceRegistry(&registry);
        if (withAuthorizer)
            module.setAuthorizer(testAuthorizer);
        return module.start(configPath) && module.port() == port;
    }
};

} // namespace

class TestApiHealth : public QObject
{
    Q_OBJECT

private slots:
    void testHealthLive();
    void testHealthReadyAllOk();
    void testHealthReadyDomotiqueStopped();
    void testHealthReadyProbeDomotique();
    void testStatusAuth();
    void testInfoAuth();
    void testNoLeakInHealth();
    void testAdapterModes();
    void testConfigValidationAndReload();
    void testAtomicWriteFailureKeepsOldJson();
    void testModuleLifecycleAndBusyPort();
};

// SA-01 : /health/live sans jeton.
void TestApiHealth::testHealthLive()
{
    TestServer server;
    QVERIFY(server.start(true));

    const HttpResult result = httpGet(server.port, QStringLiteral("/health/live"));
    QCOMPARE(result.status, 200);
    QVERIFY2(result.contentType.startsWith(QStringLiteral("application/json")),
             qPrintable(result.contentType));
    QCOMPARE(result.json.size(), 1);
    QCOMPARE(result.json.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));

    // Route publique : même avec un en-tête Authorization invalide.
    const HttpResult withBadAuth =
        httpGet(server.port, QStringLiteral("/health/live"), kInvalidHeaders);
    QCOMPARE(withBadAuth.status, 200);
    QCOMPARE(withBadAuth.json.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
}

// SA-02 : /health/ready quand tous les sous-systèmes sont prêts.
void TestApiHealth::testHealthReadyAllOk()
{
    TestServer server;
    QVERIFY(server.start(true));

    const HttpResult result = httpGet(server.port, QStringLiteral("/health/ready"));
    QCOMPARE(result.status, 200);
    QVERIFY(result.contentType.startsWith(QStringLiteral("application/json")));
    QCOMPARE(result.json.value(QStringLiteral("ready")).toBool(true), true);
    QVERIFY(isValidDateTime(result.json.value(QStringLiteral("checkedAt"))));

    const QJsonArray subsystems = result.json.value(QStringLiteral("subsystems")).toArray();
    QCOMPARE(subsystems.size(), expectedSubsystemNames().size());
    for (int i = 0; i < subsystems.size(); ++i) {
        const QJsonObject subsystem = subsystems.at(i).toObject();
        QCOMPARE(subsystem.value(QStringLiteral("name")).toString(), expectedSubsystemNames().at(i));
        QCOMPARE(subsystem.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
        QVERIFY(isValidDateTime(subsystem.value(QStringLiteral("lastCheck"))));
        QVERIFY(!subsystem.contains(QStringLiteral("message")));
    }
}

// SA-03 : arrêter la domotique met ready à false.
void TestApiHealth::testHealthReadyDomotiqueStopped()
{
    TestServer server;
    QVERIFY(server.start(true));

    server.registry.setState(QStringLiteral("domotique"), Exo::ServiceState::Stopped);
    HttpResult result = httpGet(server.port, QStringLiteral("/health/ready"));
    QCOMPARE(result.status, 200);
    QCOMPARE(result.json.value(QStringLiteral("ready")).toBool(true), false);
    QJsonObject domotique = findSubsystem(result.json, QStringLiteral("domotique"));
    QCOMPARE(domotique.value(QStringLiteral("status")).toString(), QStringLiteral("down"));
    QCOMPARE(domotique.value(QStringLiteral("message")).toString(),
             QStringLiteral("Service domotique arrêté"));
    QCOMPARE(findSubsystem(result.json, QStringLiteral("tts")).value(QStringLiteral("status")).toString(),
             QStringLiteral("ok"));

    // Un service en démarrage laisse le sous-système en degraded.
    server.registry.setState(QStringLiteral("domotique"), Exo::ServiceState::Starting);
    result = httpGet(server.port, QStringLiteral("/health/ready"));
    QCOMPARE(result.status, 200);
    QCOMPARE(result.json.value(QStringLiteral("ready")).toBool(true), false);
    domotique = findSubsystem(result.json, QStringLiteral("domotique"));
    QCOMPARE(domotique.value(QStringLiteral("status")).toString(), QStringLiteral("degraded"));

    // Redémarrage : ready redevient true.
    server.registry.setState(QStringLiteral("domotique"), Exo::ServiceState::Ready);
    result = httpGet(server.port, QStringLiteral("/health/ready"));
    QCOMPARE(result.status, 200);
    QCOMPARE(result.json.value(QStringLiteral("ready")).toBool(), true);
    QCOMPARE(findSubsystem(result.json, QStringLiteral("domotique")).value(QStringLiteral("status")).toString(),
             QStringLiteral("ok"));
}

// SA-03 avec sondes locales : deux services domotique simulés.
void TestApiHealth::testHealthReadyProbeDomotique()
{
    QTcpServer homegraph;
    QTcpServer domotic;
    QVERIFY(homegraph.listen(QHostAddress::LocalHost, 0));
    QVERIFY(domotic.listen(QHostAddress::LocalHost, 0));

    const QHash<QString, QList<quint16>> ports = {
        { QStringLiteral("domotique"),
          { homegraph.serverPort(), domotic.serverPort() } },
    };
    HealthAdapter adapter(nullptr);
    adapter.setProbePorts(ports);

    QList<SubsystemHealth> list = adapter.subsystems();
    QCOMPARE(adapter.isReady(), true);
    for (const SubsystemHealth &subsystem : list)
        QCOMPARE(subsystem.status, QStringLiteral("ok"));

    // Un service sur deux arrêté : degraded, ready false.
    domotic.close();
    adapter.setProbePorts(ports); // vide le cache des sondes
    list = adapter.subsystems();
    QCOMPARE(adapter.isReady(), false);
    for (const SubsystemHealth &subsystem : list) {
        if (subsystem.name == QLatin1String("domotique")) {
            QCOMPARE(subsystem.status, QStringLiteral("degraded"));
            QVERIFY(!subsystem.message.isEmpty());
        }
    }

    // Les deux arrêtés : down, ready false.
    homegraph.close();
    adapter.setProbePorts(ports);
    list = adapter.subsystems();
    QCOMPARE(adapter.isReady(), false);
    bool foundDown = false;
    for (const SubsystemHealth &subsystem : list) {
        if (subsystem.name == QLatin1String("domotique")) {
            foundDown = true;
            QCOMPARE(subsystem.status, QStringLiteral("down"));
            QVERIFY(!subsystem.message.isEmpty());
        }
    }
    QVERIFY(foundDown);
}

// SA-04 : /api/v1/status sans jeton puis avec jeton lecture.
void TestApiHealth::testStatusAuth()
{
    TestServer server;
    QVERIFY(server.start(true));

    HttpResult result = httpGet(server.port, QStringLiteral("/api/v1/status"));
    QCOMPARE(result.status, 401);
    QVERIFY(result.contentType.startsWith(QStringLiteral("application/json")));
    QCOMPARE(result.json.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toString(),
             QStringLiteral("unauthorized"));
    QVERIFY(!result.json.value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString().isEmpty());
    QVERIFY(!result.json.value(QStringLiteral("requestId")).toString().isEmpty());

    result = httpGet(server.port, QStringLiteral("/api/v1/status"), kInvalidHeaders);
    QCOMPARE(result.status, 401);

    // L'identifiant de requête fourni est repris dans l'erreur.
    Headers withRequestId = kNoHeaders;
    withRequestId.append({ QByteArrayLiteral("X-Request-Id"), QByteArrayLiteral("req_test_abc") });
    result = httpGet(server.port, QStringLiteral("/api/v1/status"), withRequestId);
    QCOMPARE(result.status, 401);
    QCOMPARE(result.json.value(QStringLiteral("requestId")).toString(), QStringLiteral("req_test_abc"));

    result = httpGet(server.port, QStringLiteral("/api/v1/status"), kLectureHeaders);
    QCOMPARE(result.status, 200);
    QVERIFY(result.contentType.startsWith(QStringLiteral("application/json")));
    QCOMPARE(result.json.value(QStringLiteral("ready")).toBool(true), true);
    QVERIFY(!result.json.value(QStringLiteral("coreVersion")).toString().isEmpty());
    QCOMPARE(result.json.value(QStringLiteral("apiVersion")).toString(), QStringLiteral("1.0.0"));
    QVERIFY(isValidDateTime(result.json.value(QStringLiteral("generatedAt"))));

    const QJsonArray subsystems = result.json.value(QStringLiteral("subsystems")).toArray();
    QCOMPARE(subsystems.size(), expectedSubsystemNames().size());
    for (int i = 0; i < subsystems.size(); ++i)
        QCOMPARE(subsystems.at(i).toObject().value(QStringLiteral("name")).toString(),
                 expectedSubsystemNames().at(i));

    // Après arrêt de la domotique : 200 avec ready false et domotique down.
    server.registry.setState(QStringLiteral("domotique"), Exo::ServiceState::Stopped);
    result = httpGet(server.port, QStringLiteral("/api/v1/status"), kLectureHeaders);
    QCOMPARE(result.status, 200);
    QCOMPARE(result.json.value(QStringLiteral("ready")).toBool(true), false);
    QCOMPARE(findSubsystem(result.json, QStringLiteral("domotique")).value(QStringLiteral("status")).toString(),
             QStringLiteral("down"));
}

// SA-05 : /api/v1/info avec jeton lecture.
void TestApiHealth::testInfoAuth()
{
    TestServer server;
    QVERIFY(server.start(true));

    HttpResult result = httpGet(server.port, QStringLiteral("/api/v1/info"));
    QCOMPARE(result.status, 401);
    QCOMPARE(result.json.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toString(),
             QStringLiteral("unauthorized"));

    result = httpGet(server.port, QStringLiteral("/api/v1/info"), kLectureHeaders);
    QCOMPARE(result.status, 200);
    QVERIFY(result.contentType.startsWith(QStringLiteral("application/json")));
    QCOMPARE(result.json.value(QStringLiteral("apiVersion")).toString(), QStringLiteral("1.0.0"));
    QVERIFY(!result.json.value(QStringLiteral("coreVersion")).toString().isEmpty());
    QVERIFY(!result.json.value(QStringLiteral("hostName")).toString().isEmpty());
    QCOMPARE(result.json.value(QStringLiteral("hostName")).toString(), QHostInfo::localHostName());
    QCOMPARE(result.json.value(QStringLiteral("mode")).toString(), QStringLiteral("normal"));
    QVERIFY(isValidDateTime(result.json.value(QStringLiteral("startedAt"))));
    QCOMPARE(result.json.size(), 5);

    // Sans Authorizer (production avant T-07/T-08) : aucun jeton accepté.
    TestServer closed;
    QVERIFY(closed.start(false));
    result = httpGet(closed.port, QStringLiteral("/api/v1/info"), kLectureHeaders);
    QCOMPARE(result.status, 401);
    result = httpGet(closed.port, QStringLiteral("/api/v1/status"), kLectureHeaders);
    QCOMPARE(result.status, 401);
    // Les routes publiques restent ouvertes.
    QCOMPARE(httpGet(closed.port, QStringLiteral("/health/live")).status, 200);
    QCOMPARE(httpGet(closed.port, QStringLiteral("/health/ready")).status, 200);
}

// SA-07 : aucune fuite dans /health/live et /health/ready.
void TestApiHealth::testNoLeakInHealth()
{
    TestServer server;
    QVERIFY(server.start(true));
    server.registry.setState(QStringLiteral("domotique"), Exo::ServiceState::Stopped);

    const HttpResult live = httpGet(server.port, QStringLiteral("/health/live"));
    const HttpResult ready = httpGet(server.port, QStringLiteral("/health/ready"));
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

    const QJsonArray subsystems = ready.json.value(QStringLiteral("subsystems")).toArray();
    for (const QJsonValue &value : subsystems) {
        const QJsonObject subsystem = value.toObject();
        const QStringList keys = subsystem.keys();
        for (const QString &key : keys) {
            QVERIFY(key == QLatin1String("name") || key == QLatin1String("status")
                    || key == QLatin1String("lastCheck") || key == QLatin1String("message"));
        }
    }

    const QString combined =
        (QString::fromUtf8(live.raw) + QLatin1Char('\n') + QString::fromUtf8(ready.raw)).toLower();
    const QStringList forbidden = {
        QStringLiteral("token"), QStringLiteral("jeton"), QStringLiteral("authorization"),
        QStringLiteral("version"), QStringLiteral("1.0.0"), QStringLiteral("30.3"),
        QStringLiteral("hostname"), QStringLiteral("d:/"), QStringLiteral("d:\\"),
        QStringLiteral("config/"), QStringLiteral("api.json"), QStringLiteral("password"),
        QStringLiteral("secret"),
    };
    for (const QString &needle : forbidden)
        QVERIFY2(!combined.contains(needle), qPrintable(needle));
}

// Modes de l'adaptateur : normal, degraded, maintenance.
void TestApiHealth::testAdapterModes()
{
    ServiceRegistry registry;
    addAllServicesReady(registry);
    HealthAdapter adapter(&registry);
    QCOMPARE(adapter.isReady(), true);
    QCOMPARE(adapter.mode(), QStringLiteral("normal"));

    adapter.setMaintenance(true);
    QCOMPARE(adapter.mode(), QStringLiteral("maintenance"));
    adapter.setMaintenance(false);

    registry.setState(QStringLiteral("tts"), Exo::ServiceState::Crashed);
    QCOMPARE(adapter.isReady(), false);
    QCOMPARE(adapter.mode(), QStringLiteral("degraded"));
}

// T-05 : configuration relue à chaque chargement et validée strictement.
void TestApiHealth::testConfigValidationAndReload()
{
    const QString baseConfigPath =
        QDir(QStringLiteral(EXO_SOURCE_DIR)).filePath(QStringLiteral("config/api/api.json"));
    const QString testConfigPath =
        QDir(QStringLiteral(EXO_SOURCE_DIR)).filePath(QStringLiteral("config/api/api.test.json"));

    ApiConfig config;
    QString error;
    QVERIFY(config.load(testConfigPath, &error));
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(config.isLoaded());
    QCOMPARE(config.sourcePath(), testConfigPath);
    QCOMPARE(config.profile(), QStringLiteral("test"));
    QCOMPARE(config.host(), QStringLiteral("127.0.0.1"));
    QCOMPARE(config.port(), quint16(8652));
    QCOMPARE(config.maxBodyBytes(), qint64(1048576));
    QCOMPARE(config.proxyPort(), 4443);
    QCOMPARE(config.go2rtcApiPort(), 1994);
    QCOMPARE(config.go2rtcWebrtcPort(), 8565);
    QCOMPARE(config.streamSessionTtlSeconds(), 60);
    QCOMPARE(config.pilotageActionsPerMinutePerDevice(), 60);
    QCOMPARE(config.wsTicketsPerMinutePerDevice(), 20);
    QCOMPARE(config.pairingFailuresPerFiveMinutes(), 5);
    QCOMPARE(config.stateSessionsMax(), 20);
    QCOMPARE(config.tokensFile(), QStringLiteral("D:/EXO/cache/api-test/tokens.json"));

    QVERIFY(config.load(baseConfigPath, &error));
    QCOMPARE(config.profile(), QStringLiteral("production"));
    QCOMPARE(config.port(), quint16(8642));
    QCOMPARE(config.sourcePath(), baseConfigPath);

    // Relecture : le fichier est relu à chaque load().
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString reloadPath = temp.filePath(QStringLiteral("reload.json"));
    QJsonObject root = baseApiConfig();
    QVERIFY(!root.isEmpty());
    root.insert(QStringLiteral("profile"), QStringLiteral("relecture"));
    QJsonObject api = root.value(QStringLiteral("api")).toObject();
    api.insert(QStringLiteral("port"), 8670);
    root.insert(QStringLiteral("api"), api);
    QVERIFY(JsonFileStore::writeObject(reloadPath, root, &error));
    QVERIFY(config.load(reloadPath, &error));
    QCOMPARE(config.profile(), QStringLiteral("relecture"));
    QCOMPARE(config.port(), quint16(8670));
    api.insert(QStringLiteral("port"), 8671);
    root.insert(QStringLiteral("api"), api);
    QVERIFY(JsonFileStore::writeObject(reloadPath, root, &error));
    QVERIFY(config.load(reloadPath, &error));
    QCOMPARE(config.port(), quint16(8671));

    // Hôte non local refusé.
    QJsonObject invalid = root;
    QJsonObject apiInvalid = invalid.value(QStringLiteral("api")).toObject();
    apiInvalid.insert(QStringLiteral("host"), QStringLiteral("0.0.0.0"));
    invalid.insert(QStringLiteral("api"), apiInvalid);
    QVERIFY(JsonFileStore::writeObject(reloadPath, invalid, &error));
    error.clear();
    QVERIFY(!config.load(reloadPath, &error));
    QVERIFY2(error.contains(QStringLiteral("127.0.0.1")), qPrintable(error));
    QVERIFY(!config.isLoaded());

    // Champ obligatoire manquant.
    invalid = root;
    apiInvalid = invalid.value(QStringLiteral("api")).toObject();
    apiInvalid.remove(QStringLiteral("port"));
    invalid.insert(QStringLiteral("api"), apiInvalid);
    QVERIFY(JsonFileStore::writeObject(reloadPath, invalid, &error));
    QVERIFY(!config.load(reloadPath, &error));
    QVERIFY(!error.isEmpty());

    invalid = root;
    invalid.remove(QStringLiteral("limits"));
    QVERIFY(JsonFileStore::writeObject(reloadPath, invalid, &error));
    QVERIFY(!config.load(reloadPath, &error));

    invalid = root;
    QJsonObject storageInvalid = invalid.value(QStringLiteral("storage")).toObject();
    storageInvalid.remove(QStringLiteral("tokensFile"));
    invalid.insert(QStringLiteral("storage"), storageInvalid);
    QVERIFY(JsonFileStore::writeObject(reloadPath, invalid, &error));
    QVERIFY(!config.load(reloadPath, &error));

    // Fichier absent.
    QVERIFY(!config.load(temp.filePath(QStringLiteral("absent.json")), &error));
    QVERIFY(!config.isLoaded());

    // Profil de test par variable d'environnement.
    const QByteArray previous = qgetenv("EXO_API_CONFIG");
    qputenv("EXO_API_CONFIG", testConfigPath.toUtf8());
    QCOMPARE(ApiConfig::defaultPath(), testConfigPath);
    if (previous.isNull())
        qunsetenv("EXO_API_CONFIG");
    else
        qputenv("EXO_API_CONFIG", previous);
}

// T-05 : un échec d'écriture laisse l'ancien JSON intact.
void TestApiHealth::testAtomicWriteFailureKeepsOldJson()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString target = temp.filePath(QStringLiteral("state.json"));
    QString error;

    QJsonObject oldObject;
    oldObject.insert(QStringLiteral("version"), 1);
    oldObject.insert(QStringLiteral("value"), QStringLiteral("ancien"));
    QVERIFY(JsonFileStore::writeObject(target, oldObject, &error));

    QFile oldFile(target);
    QVERIFY(oldFile.open(QIODevice::ReadOnly));
    const QByteArray oldBytes = oldFile.readAll();
    oldFile.close();
    QVERIFY(!oldBytes.isEmpty());

    // Échec : le fichier cible sert de dossier parent.
    QJsonObject nextObject;
    nextObject.insert(QStringLiteral("version"), 2);
    QVERIFY(!JsonFileStore::writeObject(target + QStringLiteral("/enfant.json"), nextObject, &error));
    QVERIFY(!error.isEmpty());

    // Échec : document JSON vide (refusé avant écriture).
    QVERIFY(!JsonFileStore::writeDocument(target, QJsonDocument(), &error));
    QVERIFY(!error.isEmpty());

    // L'ancien JSON est intact et aucun fichier temporaire ne reste.
    QFile check(target);
    QVERIFY(check.open(QIODevice::ReadOnly));
    QCOMPARE(check.readAll(), oldBytes);
    check.close();
    QJsonObject reread;
    QVERIFY(JsonFileStore::readObject(target, &reread, &error));
    QCOMPARE(reread.value(QStringLiteral("version")).toInt(), 1);
    QCOMPARE(reread.value(QStringLiteral("value")).toString(), QStringLiteral("ancien"));
    const QStringList files = QDir(temp.path()).entryList(QDir::Files);
    QCOMPARE(files, QStringList({ QStringLiteral("state.json") }));

    // Écriture réussie : remplacement complet du contenu.
    QVERIFY(JsonFileStore::writeObject(target, nextObject, &error));
    QVERIFY(JsonFileStore::readObject(target, &reread, &error));
    QCOMPARE(reread.value(QStringLiteral("version")).toInt(), 2);
}

// T-04 : port occupé refusé sans bloquer, start/stop répétés, redémarrage.
void TestApiHealth::testModuleLifecycleAndBusyPort()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    QTcpServer blocker;
    QVERIFY(blocker.listen(QHostAddress::LocalHost, 0));
    const quint16 busyPort = blocker.serverPort();
    const QString busyConfig = temp.filePath(QStringLiteral("busy.json"));
    QVERIFY(writeConfigWithPort(busyConfig, busyPort));

    ApiModule module;
    QCOMPARE(module.start(busyConfig), false);
    QVERIFY(!module.isRunning());
    QVERIFY(!module.lastError().isEmpty());
    QCOMPARE(module.port(), quint16(0));

    // Une fois le port libéré, le démarrage passe ; start() répété est sans effet.
    blocker.close();
    const quint16 port = freePort();
    QVERIFY(port != 0);
    const QString configPath = temp.filePath(QStringLiteral("free.json"));
    QVERIFY(writeConfigWithPort(configPath, port));
    const QString otherConfig = temp.filePath(QStringLiteral("other.json"));
    QVERIFY(writeConfigWithPort(otherConfig, port));

    QVERIFY2(module.start(configPath), qPrintable(module.lastError()));
    QVERIFY(module.isRunning());
    QCOMPARE(module.port(), port);
    QVERIFY(module.lastError().isEmpty());
    QCOMPARE(module.start(configPath), true);
    QCOMPARE(module.port(), port);
    QCOMPARE(module.start(otherConfig), false);
    QVERIFY(module.isRunning());
    QCOMPARE(module.port(), port);

    // stop() répété est sans effet.
    module.stop();
    QVERIFY(!module.isRunning());
    QCOMPARE(module.port(), quint16(0));
    module.stop();
    QVERIFY(!module.isRunning());

    // Redémarrage sur le même port après arrêt.
    QVERIFY2(module.start(configPath), qPrintable(module.lastError()));
    QCOMPARE(module.port(), port);
    module.stop();
}

QTEST_GUILESS_MAIN(TestApiHealth)
#include "test_api_health.moc"
