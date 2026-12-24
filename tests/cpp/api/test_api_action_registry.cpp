#include "ActionController.h"
#include "ActionRegistry.h"
#include "ApiConfig.h"
#include "ApiModule.h"
#include "HouseAdapter.h"
#include "JsonFileStore.h"
#include "ServiceRegistry.h"
#include "TokenStore.h"

#include <QDir>
#include <QEventLoop>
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

// ═══════════════════════════════════════════════════════
//  test_api_action_registry — T-19 : registre des actions et
//  GET /api/v1/actions (RL-01, RL-11).
//  - Chaque définition a actionId, targetType, label, params,
//    riskLevel et roles.
//  - Les actions des appareils viennent des capacités lues par
//    HouseAdapter : un nouvel appareil ou une capacité apparaît sans
//    mise à jour de l'interface.
//  - Filtres targetType et q.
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

quint16 freePort()
{
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost, 0))
        return 0;
    const quint16 port = server.serverPort();
    server.close();
    return port;
}

QJsonObject findAction(const QJsonArray &items, const QString &actionId)
{
    for (const QJsonValue &value : items) {
        const QJsonObject object = value.toObject();
        if (object.value(QStringLiteral("actionId")).toString() == actionId)
            return object;
    }
    return QJsonObject();
}

bool rolesContain(const QJsonObject &definition, const QString &role)
{
    return definition.value(QStringLiteral("roles")).toArray().contains(QJsonValue(role));
}

bool hasValidShape(const QJsonObject &definition)
{
    const QString actionId = definition.value(QStringLiteral("actionId")).toString();
    const QString targetType = definition.value(QStringLiteral("targetType")).toString();
    static const QStringList targetTypes = {
        QStringLiteral("device"), QStringLiteral("group"), QStringLiteral("scene"),
        QStringLiteral("macro"), QStringLiteral("camera"), QStringLiteral("floorplan"),
        QStringLiteral("assistant"), QStringLiteral("system")
    };
    if (actionId.isEmpty() || !targetTypes.contains(targetType))
        return false;
    if (definition.value(QStringLiteral("label")).toString().isEmpty())
        return false;
    if (!definition.value(QStringLiteral("params")).isArray())
        return false;
    const QString risk = definition.value(QStringLiteral("riskLevel")).toString();
    if (risk != QLatin1String("low") && risk != QLatin1String("medium")
        && risk != QLatin1String("high")) {
        return false;
    }
    const QJsonArray roles = definition.value(QStringLiteral("roles")).toArray();
    if (roles.isEmpty())
        return false;
    for (const QJsonValue &role : roles) {
        const QString name = role.toString();
        if (name != QLatin1String("lecture") && name != QLatin1String("pilotage")
            && name != QLatin1String("administration")) {
            return false;
        }
    }
    return true;
}

QJsonArray rawDevices()
{
    return QJsonArray{
        QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("salon-lampe-01") },
                     { QStringLiteral("name"), QStringLiteral("Lampe salon") },
                     { QStringLiteral("type"), QStringLiteral("light") },
                     { QStringLiteral("room_id"), QStringLiteral("salon") },
                     { QStringLiteral("capabilities"),
                       QJsonArray{ QStringLiteral("on_off"), QStringLiteral("brightness") } },
                     { QStringLiteral("state"),
                       QJsonObject{ { QStringLiteral("on"), true },
                                    { QStringLiteral("level"), 40 } } },
                     { QStringLiteral("online"), true } },
        QJsonObject{ { QStringLiteral("id_exo"), QStringLiteral("salon-volet-01") },
                     { QStringLiteral("name"), QStringLiteral("Volet salon") },
                     { QStringLiteral("type"), QStringLiteral("shutter") },
                     { QStringLiteral("room_id"), QStringLiteral("salon") },
                     { QStringLiteral("capabilities"),
                       QJsonArray{ QStringLiteral("position"), QStringLiteral("open"),
                                   QStringLiteral("close"), QStringLiteral("stop") } },
                     { QStringLiteral("state"), QJsonObject() },
                     { QStringLiteral("online"), true } },
    };
}

struct ActionServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString configPath;
    QString lectureToken;

    ~ActionServer() { module.stop(); }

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
        storage.insert(QStringLiteral("layoutsFile"), temp.filePath(QStringLiteral("layouts.json")));
        storage.insert(QStringLiteral("groupsFile"), temp.filePath(QStringLiteral("groups.json")));
        storage.insert(QStringLiteral("macrosFile"), temp.filePath(QStringLiteral("macros.json")));
        storage.insert(QStringLiteral("tokensFile"), temp.filePath(QStringLiteral("tokens.json")));
        root.insert(QStringLiteral("storage"), storage);
        configPath = temp.filePath(QStringLiteral("api.json"));
        if (!JsonFileStore::writeObject(configPath, root, &error))
            return false;

        module.setServiceRegistry(&registry);
        if (!module.start(configPath) || module.port() != port)
            return false;

        TokenStore *store = module.tokenStore();
        const TokenStore::IssueResult lecture = store->issueToken(
            QStringLiteral("Platine actions"), QStringLiteral("panel"),
            QStringLiteral("lecture"), QStringLiteral("actions-panel"));
        if (!lecture.ok)
            return false;
        lectureToken = lecture.plainToken;
        return true;
    }

    Headers lectureHeaders() const { return bearerHeaders(lectureToken); }
};

} // namespace

class TestApiActionRegistry : public QObject
{
    Q_OBJECT

private slots:
    void testDeviceActionDefinitionContrat();
    void testRegistreDepuisCapacites();
    void testGetActionsHttp();
};

// RL-11 : la définition device.setLevel correspond au contrat (schéma
// ActionDefinition) et une capacité inconnue reste cataloguée.
void TestApiActionRegistry::testDeviceActionDefinitionContrat()
{
    const QJsonObject level = ActionRegistry::deviceActionDefinition(
        QStringLiteral("setLevel"));
    QVERIFY(hasValidShape(level));
    QCOMPARE(level.value(QStringLiteral("actionId")).toString(),
             QStringLiteral("device.setLevel"));
    QCOMPARE(level.value(QStringLiteral("targetType")).toString(),
             QStringLiteral("device"));
    QCOMPARE(level.value(QStringLiteral("label")).toString(),
             QStringLiteral("Régler le niveau"));
    QCOMPARE(level.value(QStringLiteral("riskLevel")).toString(),
             QStringLiteral("low"));
    QVERIFY(rolesContain(level, QStringLiteral("lecture")));
    QVERIFY(rolesContain(level, QStringLiteral("pilotage")));
    QVERIFY(rolesContain(level, QStringLiteral("administration")));
    const QJsonArray params = level.value(QStringLiteral("params")).toArray();
    QCOMPARE(params.size(), 1);
    const QJsonObject param = params.first().toObject();
    QCOMPARE(param.value(QStringLiteral("name")).toString(), QStringLiteral("level"));
    QCOMPARE(param.value(QStringLiteral("label")).toString(), QStringLiteral("Niveau"));
    QCOMPARE(param.value(QStringLiteral("type")).toString(), QStringLiteral("integer"));
    QVERIFY(param.value(QStringLiteral("required")).toBool());
    QCOMPARE(param.value(QStringLiteral("minimum")).toInt(), 0);
    QCOMPARE(param.value(QStringLiteral("maximum")).toInt(), 100);
    QCOMPARE(param.value(QStringLiteral("step")).toInt(), 1);

    // Capacité inconnue : action visible quand même, sans paramètre.
    const QJsonObject unknown = ActionRegistry::deviceActionDefinition(
        QStringLiteral("clignoter"));
    QVERIFY(hasValidShape(unknown));
    QCOMPARE(unknown.value(QStringLiteral("actionId")).toString(),
             QStringLiteral("device.clignoter"));
    QCOMPARE(unknown.value(QStringLiteral("label")).toString(),
             QStringLiteral("clignoter"));
    QCOMPARE(unknown.value(QStringLiteral("params")).toArray().size(), 0);
}

// Le registre lit les capacités des appareils : un nouvel appareil ou une
// nouvelle capacité apparaît après refresh(). Les filtres targetType et q
// fonctionnent.
void TestApiActionRegistry::testRegistreDepuisCapacites()
{
    HouseAdapter adapter;
    adapter.applyDevicesPayload(rawDevices());
    QCOMPARE(adapter.devices().size(), 2);

    ActionRegistry registry(&adapter);

    // Actions des appareils déduites des capacités.
    const QStringList expectedDeviceActions = {
        QStringLiteral("device.on"), QStringLiteral("device.off"),
        QStringLiteral("device.toggle"), QStringLiteral("device.setLevel"),
        QStringLiteral("device.setPosition"), QStringLiteral("device.open"),
        QStringLiteral("device.close"), QStringLiteral("device.stop")
    };
    for (const QString &actionId : expectedDeviceActions)
        QVERIFY2(registry.contains(actionId), qPrintable(actionId));
    QVERIFY(!registry.contains(QStringLiteral("device.setVolume")));

    // Actions fixes des contrôleurs.
    const QStringList expectedStaticActions = {
        QStringLiteral("scene.run"), QStringLiteral("group.run"),
        QStringLiteral("macro.run"), QStringLiteral("camera.snapshot"),
        QStringLiteral("camera.stream"), QStringLiteral("floorplan.createItem"),
        QStringLiteral("floorplan.updateItem"), QStringLiteral("floorplan.deleteItem"),
        QStringLiteral("floorplan.applyScene"), QStringLiteral("assistant.ask")
    };
    for (const QString &actionId : expectedStaticActions)
        QVERIFY2(registry.contains(actionId), qPrintable(actionId));

    // Toutes les définitions respectent le schéma.
    const QList<QJsonObject> all = registry.definitions();
    QVERIFY(all.size() >= expectedDeviceActions.size() + expectedStaticActions.size());
    for (const QJsonObject &definition : all)
        QVERIFY2(hasValidShape(definition),
                 qPrintable(definition.value(QStringLiteral("actionId")).toString()));

    // Filtre targetType.
    const QList<QJsonObject> devicesOnly = registry.definitions(QStringLiteral("device"));
    QVERIFY(!devicesOnly.isEmpty());
    for (const QJsonObject &definition : devicesOnly) {
        QCOMPARE(definition.value(QStringLiteral("targetType")).toString(),
                 QStringLiteral("device"));
    }
    const QList<QJsonObject> scenes = registry.definitions(QStringLiteral("scene"));
    QCOMPARE(scenes.size(), 1);
    QCOMPARE(scenes.first().value(QStringLiteral("actionId")).toString(),
             QStringLiteral("scene.run"));
    QVERIFY(registry.definitions(QStringLiteral("inconnu")).isEmpty());

    // Filtre q (actionId, libellé ou description).
    const QList<QJsonObject> levelMatches = registry.definitions(
        QStringLiteral("device"), QStringLiteral("level"));
    QCOMPARE(levelMatches.size(), 1);
    QCOMPARE(levelMatches.first().value(QStringLiteral("actionId")).toString(),
             QStringLiteral("device.setLevel"));
    const QList<QJsonObject> labelMatches = registry.definitions(
        QString(), QStringLiteral("capture"));
    QVERIFY(!labelMatches.isEmpty());
    QVERIFY(registry.definitions(QString(), QStringLiteral("introuvable-xyz")).isEmpty());

    // RL-11 : capacité déclarée par l'appareil uniquement.
    QVERIFY(registry.deviceSupports(QStringLiteral("salon-lampe-01"),
                                    QStringLiteral("setLevel")));
    QVERIFY(registry.deviceSupports(QStringLiteral("salon-lampe-01"),
                                    QStringLiteral("device.setLevel")));
    QVERIFY(registry.deviceSupports(QStringLiteral("salon-volet-01"),
                                    QStringLiteral("setPosition")));
    QVERIFY(!registry.deviceSupports(QStringLiteral("salon-lampe-01"),
                                     QStringLiteral("setPosition")));
    QVERIFY(!registry.deviceSupports(QStringLiteral("appareil-inconnu"),
                                     QStringLiteral("on")));

    // Un nouvel appareil avec une nouvelle capacité apparaît au catalogue
    // sans mise à jour du code.
    QJsonArray updatedDevices = rawDevices();
    updatedDevices.append(QJsonObject{
        { QStringLiteral("id_exo"), QStringLiteral("salon-enceinte-01") },
        { QStringLiteral("name"), QStringLiteral("Enceinte salon") },
        { QStringLiteral("type"), QStringLiteral("speaker") },
        { QStringLiteral("capabilities"), QJsonArray{ QStringLiteral("volume") } },
        { QStringLiteral("state"), QJsonObject() },
        { QStringLiteral("online"), true } });
    adapter.applyDevicesPayload(updatedDevices);
    QCOMPARE(adapter.devices().size(), 3);
    QVERIFY(registry.refresh());
    QVERIFY(registry.contains(QStringLiteral("device.setVolume")));
    QVERIFY(registry.deviceSupports(QStringLiteral("salon-enceinte-01"),
                                    QStringLiteral("setVolume")));
    const QJsonObject volume = registry.definition(QStringLiteral("device.setVolume"));
    QCOMPARE(volume.value(QStringLiteral("label")).toString(),
             QStringLiteral("Régler le volume"));
    const QJsonObject volumeParam = volume.value(QStringLiteral("params"))
                                        .toArray()
                                        .first()
                                        .toObject();
    QCOMPARE(volumeParam.value(QStringLiteral("name")).toString(),
             QStringLiteral("volume"));
    QCOMPARE(volumeParam.value(QStringLiteral("minimum")).toInt(), 0);
    QCOMPARE(volumeParam.value(QStringLiteral("maximum")).toInt(), 100);
}

// RL-01 : GET /api/v1/actions répond 401 sans jeton, 200 avec lecture.
// Les actions des appareils suivent les capacités lues par HouseAdapter.
void TestApiActionRegistry::testGetActionsHttp()
{
    ActionServer server;
    QVERIFY(server.start());

    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/actions"))
                 .status,
             401);

    // Sans appareils : les actions fixes sont déjà présentes.
    const HttpResult initial = httpRequest(server.port, QByteArrayLiteral("GET"),
                                           QStringLiteral("/api/v1/actions"), QByteArray(),
                                           server.lectureHeaders());
    QCOMPARE(initial.status, 200);
    QVERIFY(initial.json.value(QStringLiteral("items")).isArray());
    const QJsonArray initialItems = initial.json.value(QStringLiteral("items")).toArray();
    QVERIFY(!findAction(initialItems, QStringLiteral("scene.run")).isEmpty());
    QVERIFY(!findAction(initialItems, QStringLiteral("camera.stream")).isEmpty());
    QVERIFY(!findAction(initialItems, QStringLiteral("assistant.ask")).isEmpty());

    // Les appareils lus par HouseAdapter ajoutent leurs actions.
    HouseAdapter *adapter = server.module.houseAdapter();
    QVERIFY(adapter);
    QVERIFY(adapter->applyDevicesPayload(rawDevices()));

    const HttpResult all = httpRequest(server.port, QByteArrayLiteral("GET"),
                                       QStringLiteral("/api/v1/actions"), QByteArray(),
                                       server.lectureHeaders());
    QCOMPARE(all.status, 200);
    const QJsonArray items = all.json.value(QStringLiteral("items")).toArray();
    for (const QJsonValue &value : items)
        QVERIFY(hasValidShape(value.toObject()));
    const QJsonObject setLevel = findAction(items, QStringLiteral("device.setLevel"));
    QVERIFY(!setLevel.isEmpty());
    QCOMPARE(setLevel.value(QStringLiteral("targetType")).toString(),
             QStringLiteral("device"));
    QCOMPARE(setLevel.value(QStringLiteral("riskLevel")).toString(),
             QStringLiteral("low"));
    QVERIFY(rolesContain(setLevel, QStringLiteral("lecture")));
    QVERIFY(!findAction(items, QStringLiteral("device.on")).isEmpty());
    QVERIFY(!findAction(items, QStringLiteral("device.setPosition")).isEmpty());

    // Filtre targetType + q (contrat http-maison.json RL-11).
    const HttpResult filtered = httpRequest(
        server.port, QByteArrayLiteral("GET"),
        QStringLiteral("/api/v1/actions?targetType=device&q=level"), QByteArray(),
        server.lectureHeaders());
    QCOMPARE(filtered.status, 200);
    const QJsonArray filteredItems = filtered.json.value(QStringLiteral("items")).toArray();
    QCOMPARE(filteredItems.size(), 1);
    const QJsonObject filteredLevel = filteredItems.first().toObject();
    QCOMPARE(filteredLevel.value(QStringLiteral("actionId")).toString(),
             QStringLiteral("device.setLevel"));
    QCOMPARE(filteredLevel.value(QStringLiteral("label")).toString(),
             QStringLiteral("Régler le niveau"));
    QCOMPARE(filteredLevel.value(QStringLiteral("icon")).toString(),
             QStringLiteral("brightness"));

    // Paramètres encodés : %XX (UTF-8 compris), espace en '+' et en %20.
    for (const QString &query : { QStringLiteral("targetType=dev%69ce&q=R%C3%A9gler+le+niveau"),
                                  QStringLiteral("targetType=dev%69ce&q=R%C3%A9gler%20le%20niveau") }) {
        const HttpResult encoded = httpRequest(
            server.port, QByteArrayLiteral("GET"),
            QStringLiteral("/api/v1/actions?") + query, QByteArray(),
            server.lectureHeaders());
        QCOMPARE(encoded.status, 200);
        const QJsonArray encodedItems =
            encoded.json.value(QStringLiteral("items")).toArray();
        QCOMPARE(encodedItems.size(), 1);
        QCOMPARE(encodedItems.first().toObject().value(QStringLiteral("actionId")).toString(),
                 QStringLiteral("device.setLevel"));
    }

    // Filtre sur un autre type.
    const HttpResult cameras = httpRequest(
        server.port, QByteArrayLiteral("GET"),
        QStringLiteral("/api/v1/actions?targetType=camera&q=snapshot"), QByteArray(),
        server.lectureHeaders());
    QCOMPARE(cameras.status, 200);
    const QJsonArray cameraItems = cameras.json.value(QStringLiteral("items")).toArray();
    QCOMPARE(cameraItems.size(), 1);
    QCOMPARE(cameraItems.first().toObject().value(QStringLiteral("actionId")).toString(),
             QStringLiteral("camera.snapshot"));

    // Un filtre sans résultat reste 200 avec une liste vide.
    const HttpResult empty = httpRequest(
        server.port, QByteArrayLiteral("GET"),
        QStringLiteral("/api/v1/actions?q=aucune-action-xyz"), QByteArray(),
        server.lectureHeaders());
    QCOMPARE(empty.status, 200);
    QCOMPARE(empty.json.value(QStringLiteral("items")).toArray().size(), 0);
}

QTEST_MAIN(TestApiActionRegistry)
#include "test_api_action_registry.moc"
