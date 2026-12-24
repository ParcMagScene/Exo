#include "ApiModule.h"
#include "EventBus.h"
#include "JsonFileStore.h"
#include "LayoutController.h"
#include "LayoutStore.h"
#include "ServiceRegistry.h"
#include "TokenStore.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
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
#include <QUrlQuery>
#include <QWebSocket>
#include <QtTest/QtTest>

#include <functional>

// ═══════════════════════════════════════════════════════
//  test_api_layouts — T-36 : stockage et validation des
//  écrans configurables. Un vrai ApiModule (HTTP) est
//  utilisé, avec des jetons lecture, pilotage et
//  administration.
//  Cas couverts : UI-01, UI-02, UI-04 à UI-08, UI-25
//  (widget inconnu refusé à la création et à la modification).
//  T-37 ajoute UI-03 (résolution appareil, rôle, mode et
//  restriction de layoutId), UI-09 (événement ui.layout) et
//  UI-10 (écran avec une action supprimée ou invalide).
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

bool isIsoDate(const QString &text)
{
    return QDateTime::fromString(text, Qt::ISODate).isValid();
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

// Client WebSocket d'état minimal pour UI-09.
struct WsClient {
    QWebSocket socket;
    QList<QJsonObject> messages;
    bool connected = false;

    WsClient()
    {
        QObject::connect(&socket, &QWebSocket::connected, &socket,
                         [this]() { connected = true; });
        QObject::connect(&socket, &QWebSocket::textMessageReceived, &socket,
                         [this](const QString &text) {
                             const QJsonDocument document =
                                 QJsonDocument::fromJson(text.toUtf8());
                             if (document.isObject())
                                 messages.append(document.object());
                         });
    }

    bool open(quint16 port, const QString &ticket)
    {
        QUrl url;
        url.setScheme(QStringLiteral("ws"));
        url.setHost(QStringLiteral("127.0.0.1"));
        url.setPort(port);
        url.setPath(QStringLiteral("/api/v1/ws"));
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("ticket"), ticket);
        url.setQuery(query);
        socket.open(url);
        return waitFor([this]() { return connected; }, 3000);
    }

    void sendHello(const QStringList &topics,
                   const QString &mode = QString(),
                   qint64 since = -1)
    {
        QJsonArray array;
        for (const QString &topic : topics)
            array.append(topic);
        QJsonObject hello;
        hello.insert(QStringLiteral("type"), QStringLiteral("hello"));
        hello.insert(QStringLiteral("topics"), array);
        if (!mode.isEmpty())
            hello.insert(QStringLiteral("mode"), mode);
        if (since >= 0)
            hello.insert(QStringLiteral("since"), since);
        socket.sendTextMessage(
            QString::fromUtf8(QJsonDocument(hello).toJson(QJsonDocument::Compact)));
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

    QJsonObject firstOfType(const QString &type) const
    {
        const QList<QJsonObject> list = allOfType(type);
        return list.isEmpty() ? QJsonObject() : list.first();
    }
};

QJsonArray platineWidgets()
{
    return QJsonArray{
        QJsonObject{
            { QStringLiteral("id"), QStringLiteral("bouton-salon") },
            { QStringLiteral("type"), QStringLiteral("button_action") },
            { QStringLiteral("label"), QStringLiteral("Lampe salon") },
            { QStringLiteral("target"),
              QJsonObject{ { QStringLiteral("kind"), QStringLiteral("device") },
                           { QStringLiteral("id"), QStringLiteral("salon-lampe-01") },
                           { QStringLiteral("action"), QStringLiteral("toggle") } } },
        },
        QJsonObject{
            { QStringLiteral("id"), QStringLiteral("plan-rdc") },
            { QStringLiteral("type"), QStringLiteral("plan") },
            { QStringLiteral("floor"), QStringLiteral("0") },
            { QStringLiteral("title"), QStringLiteral("Rez-de-chaussée") },
        },
        QJsonObject{
            { QStringLiteral("id"), QStringLiteral("liste-appareils") },
            { QStringLiteral("type"), QStringLiteral("list_filter") },
            { QStringLiteral("title"), QStringLiteral("Appareils") },
            { QStringLiteral("source"), QStringLiteral("devices") },
        },
        QJsonObject{
            { QStringLiteral("id"), QStringLiteral("parler") },
            { QStringLiteral("type"), QStringLiteral("push_to_talk") },
            { QStringLiteral("label"), QStringLiteral("Parler") },
        },
    };
}

QJsonObject platineBody()
{
    QJsonObject body;
    body.insert(QStringLiteral("name"), QStringLiteral("Platine entrée"));
    body.insert(QStringLiteral("description"),
                QStringLiteral("Écran de la platine d'entrée"));
    body.insert(QStringLiteral("device"), QStringLiteral("panel"));
    body.insert(QStringLiteral("widgets"), platineWidgets());
    return body;
}

QJsonObject validBody()
{
    return QJsonObject{
        { QStringLiteral("name"), QStringLiteral("Écran salon") },
        { QStringLiteral("widgets"), platineWidgets() },
    };
}

struct LayoutServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString configPath;

    QString adminToken;
    QString lectureToken;
    QString pilotageToken;

    ~LayoutServer() { module.stop(); }

    bool issue(const QString &name,
               const QString &type,
               const QString &role,
               const QString &deviceId,
               QString *token)
    {
        const TokenStore::IssueResult issued =
            module.tokenStore()->issueToken(name, type, role, deviceId);
        if (!issued.ok)
            return false;
        *token = issued.plainToken;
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

        return issue(QStringLiteral("PC admin"), QStringLiteral("desktop"),
                     QStringLiteral("administration"), QStringLiteral("layout-admin-01"),
                     &adminToken)
            && issue(QStringLiteral("Smartphone lecture"), QStringLiteral("mobile"),
                     QStringLiteral("lecture"), QStringLiteral("layout-lecture-01"),
                     &lectureToken)
            && issue(QStringLiteral("Platine pilotage"), QStringLiteral("panel"),
                     QStringLiteral("pilotage"), QStringLiteral("layout-panel-01"),
                     &pilotageToken);
    }

    HttpResult post(const QString &path,
                    const QString &token,
                    const QJsonObject &body,
                    const QByteArray &idempotencyKey = QByteArray())
    {
        Headers headers = bearerHeaders(token, true);
        if (!idempotencyKey.isEmpty())
            headers.append({ QByteArrayLiteral("Idempotency-Key"), idempotencyKey });
        return httpRequest(port, QByteArrayLiteral("POST"), path, jsonBody(body), headers);
    }

    HttpResult get(const QString &path, const QString &token)
    {
        return httpRequest(port, QByteArrayLiteral("GET"), path, QByteArray(),
                           bearerHeaders(token));
    }

    HttpResult patch(const QString &path, const QString &token, const QJsonObject &body)
    {
        return httpRequest(port, QByteArrayLiteral("PATCH"), path, jsonBody(body),
                           bearerHeaders(token, true));
    }

    HttpResult del(const QString &path, const QString &token)
    {
        return httpRequest(port, QByteArrayLiteral("DELETE"), path, QByteArray(),
                           bearerHeaders(token));
    }

    QString wsTicket(const QString &token)
    {
        const HttpResult result =
            httpRequest(port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/ws-tickets"),
                        QByteArray(), bearerHeaders(token));
        if (result.status != 201)
            return QString();
        return result.json.value(QStringLiteral("ticket")).toString();
    }
};

QString layoutPath(const QString &layoutId)
{
    return QStringLiteral("/api/v1/ui/layouts/") + layoutId;
}

} // namespace

class TestApiLayouts : public QObject
{
    Q_OBJECT

private slots:
    void testUI01EcranParDefaut();
    void testUI02CreerEcranEtLister();
    void testUI04UI05Revision();
    void testUI06RolesEcriture();
    void testUI07Dupliquer();
    void testUI08SupprimerEcranParDefaut();
    void testUI03ResolutionEcran();
    void testUI09EvenementLayout();
    void testUI09ChangementMode();
    void testUI10ActionInvalide();
    void testUI25WidgetInconnu();
};

// UI-01 : GET /ui/layout?device=panel sans écran spécifique renvoie l'écran
// par défaut. Accès lecture et états d'erreur.
void TestApiLayouts::testUI01EcranParDefaut()
{
    LayoutServer server;
    QVERIFY(server.start());
    QVERIFY(server.module.layoutStore() != nullptr);
    QVERIFY(server.module.layoutController() != nullptr);

    // Aucun écran dans le fichier de test : /ui/layout répond 404.
    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layout?device=panel"),
                        server.lectureToken).status,
             404);

    QJsonObject body = platineBody();
    body.insert(QStringLiteral("name"), QStringLiteral("Écran par défaut"));
    body.insert(QStringLiteral("isDefault"), true);
    const HttpResult created =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, body);
    QCOMPARE(created.status, 201);
    const QString layoutId =
        created.json.value(QStringLiteral("layoutId")).toString();
    QVERIFY(!layoutId.isEmpty());
    QVERIFY(created.json.value(QStringLiteral("isDefault")).toBool());

    // Sans écran spécifique, avec un jeton lecture ou administration.
    const HttpResult effective =
        server.get(QStringLiteral("/api/v1/ui/layout?device=panel"),
                   server.lectureToken);
    QCOMPARE(effective.status, 200);
    QCOMPARE(effective.json.value(QStringLiteral("layoutId")).toString(), layoutId);
    QCOMPARE(effective.json.value(QStringLiteral("name")).toString(),
             QStringLiteral("Écran par défaut"));
    QVERIFY(effective.json.value(QStringLiteral("isDefault")).toBool());
    QCOMPARE(effective.json.value(QStringLiteral("revision")).toInt(), 1);

    const HttpResult admin = server.get(QStringLiteral("/api/v1/ui/layout"),
                                        server.adminToken);
    QCOMPARE(admin.status, 200);
    QCOMPARE(admin.json.value(QStringLiteral("layoutId")).toString(), layoutId);

    // Un layoutId explicite renvoie l'écran correspondant si le rôle et
    // l'appareil du jeton sont compatibles, sinon 404.
    const HttpResult explicitLayout =
        server.get(QStringLiteral("/api/v1/ui/layout?layoutId=") + layoutId,
                   server.pilotageToken);
    QCOMPARE(explicitLayout.status, 200);
    QCOMPARE(explicitLayout.json.value(QStringLiteral("layoutId")).toString(),
             layoutId);
    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layout?layoutId=inconnu"),
                        server.pilotageToken).status,
             404);

    // Sans jeton : 401.
    QCOMPARE(httpRequest(server.port, QByteArrayLiteral("GET"),
                         QStringLiteral("/api/v1/ui/layout"))
                 .status,
             401);

    // Liste et lecture d'un écran (rôle lecture).
    const HttpResult list =
        server.get(QStringLiteral("/api/v1/ui/layouts"), server.lectureToken);
    QCOMPARE(list.status, 200);
    const QJsonArray items = list.json.value(QStringLiteral("items")).toArray();
    QCOMPARE(items.size(), 1);
    QCOMPARE(items.at(0).toObject().value(QStringLiteral("layoutId")).toString(),
             layoutId);

    const HttpResult one = server.get(layoutPath(layoutId), server.lectureToken);
    QCOMPARE(one.status, 200);
    QCOMPARE(one.json.value(QStringLiteral("name")).toString(),
             QStringLiteral("Écran par défaut"));
    QCOMPARE(server.get(layoutPath(QStringLiteral("inconnu")), server.lectureToken).status,
             404);
}

// UI-02 : créer un écran « Platine entrée » avec boutons, plan, liste à
// filtres et bouton vocal -> 201, révision 1. Validation 422 et persistance.
void TestApiLayouts::testUI02CreerEcranEtLister()
{
    LayoutServer server;
    QVERIFY(server.start());

    const HttpResult created =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken,
                    platineBody());
    QCOMPARE(created.status, 201);
    const QJsonObject layout = created.json;
    const QString layoutId = layout.value(QStringLiteral("layoutId")).toString();
    QVERIFY(layoutId.startsWith(QStringLiteral("layout_")));
    QCOMPARE(layout.value(QStringLiteral("name")).toString(),
             QStringLiteral("Platine entrée"));
    QCOMPARE(layout.value(QStringLiteral("description")).toString(),
             QStringLiteral("Écran de la platine d'entrée"));
    QCOMPARE(layout.value(QStringLiteral("device")).toString(),
             QStringLiteral("panel"));
    QCOMPARE(layout.value(QStringLiteral("revision")).toInt(), 1);
    QVERIFY(!layout.value(QStringLiteral("isDefault")).toBool());
    QVERIFY(!layout.value(QStringLiteral("locked")).toBool());
    QVERIFY(isIsoDate(layout.value(QStringLiteral("createdAt")).toString()));
    QVERIFY(isIsoDate(layout.value(QStringLiteral("updatedAt")).toString()));
    const QJsonArray widgets = layout.value(QStringLiteral("widgets")).toArray();
    QCOMPARE(widgets.size(), 4);
    QCOMPARE(widgets.at(0).toObject().value(QStringLiteral("type")).toString(),
             QStringLiteral("button_action"));
    QCOMPARE(widgets.at(1).toObject().value(QStringLiteral("type")).toString(),
             QStringLiteral("plan"));
    QCOMPARE(widgets.at(2).toObject().value(QStringLiteral("type")).toString(),
             QStringLiteral("list_filter"));
    QCOMPARE(widgets.at(3).toObject().value(QStringLiteral("type")).toString(),
             QStringLiteral("push_to_talk"));

    // Lecture et liste.
    const HttpResult one = server.get(layoutPath(layoutId), server.lectureToken);
    QCOMPARE(one.status, 200);
    QCOMPARE(one.json.value(QStringLiteral("name")).toString(),
             QStringLiteral("Platine entrée"));
    QCOMPARE(one.json.value(QStringLiteral("widgets")).toArray().size(), 4);

    const HttpResult list =
        server.get(QStringLiteral("/api/v1/ui/layouts"), server.lectureToken);
    QCOMPARE(list.status, 200);
    QCOMPARE(list.json.value(QStringLiteral("items")).toArray().size(), 1);

    // Persistance atomique dans layouts.json.
    QJsonObject stored;
    QString readError;
    QVERIFY(JsonFileStore::readObject(server.temp.filePath(QStringLiteral("layouts.json")),
                                      &stored, &readError));
    const QJsonArray storedLayouts = stored.value(QStringLiteral("layouts")).toArray();
    QCOMPARE(storedLayouts.size(), 1);
    QCOMPARE(storedLayouts.at(0).toObject().value(QStringLiteral("layoutId")).toString(),
             layoutId);

    // Validation : champs obligatoires et valeurs autorisées.
    QJsonObject noName = validBody();
    noName.remove(QStringLiteral("name"));
    const HttpResult missingName =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, noName);
    QCOMPARE(missingName.status, 422);
    QCOMPARE(errorCode(missingName.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(missingName.json).contains(QStringLiteral("name")));

    QJsonObject noWidgets = validBody();
    noWidgets.remove(QStringLiteral("widgets"));
    QCOMPARE(server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken,
                         noWidgets)
                 .status,
             422);

    QJsonObject badDevice = validBody();
    badDevice.insert(QStringLiteral("device"), QStringLiteral("montre"));
    const HttpResult deviceResult =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, badDevice);
    QCOMPARE(deviceResult.status, 422);
    QVERIFY(errorDetails(deviceResult.json).contains(QStringLiteral("device")));

    QJsonObject badTarget = validBody();
    QJsonArray badWidgets;
    badWidgets.append(QJsonObject{
        { QStringLiteral("id"), QStringLiteral("bouton") },
        { QStringLiteral("type"), QStringLiteral("button_action") },
        { QStringLiteral("label"), QStringLiteral("Bouton") },
        { QStringLiteral("target"),
          QJsonObject{ { QStringLiteral("kind"), QStringLiteral("inconnu") },
                       { QStringLiteral("id"), QStringLiteral("x") } } },
    });
    badTarget.insert(QStringLiteral("widgets"), badWidgets);
    const HttpResult targetResult =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, badTarget);
    QCOMPARE(targetResult.status, 422);
    QVERIFY(errorDetails(targetResult.json)
                .contains(QStringLiteral("widgets[0].target.kind")));

    // Cas limites : nom trop long, identifiants en double, widgets trop
    // nombreux, curseur incohérent.
    QJsonObject longName = validBody();
    longName.insert(QStringLiteral("name"), QString(81, QLatin1Char('a')));
    const HttpResult nameTooLong =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, longName);
    QCOMPARE(nameTooLong.status, 422);
    QVERIFY(errorDetails(nameTooLong.json).contains(QStringLiteral("name")));

    QJsonObject duplicateIds = validBody();
    duplicateIds.insert(
        QStringLiteral("widgets"),
        QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("double") },
                                 { QStringLiteral("type"), QStringLiteral("push_to_talk") } },
                    QJsonObject{ { QStringLiteral("id"), QStringLiteral("double") },
                                 { QStringLiteral("type"), QStringLiteral("push_to_talk") } } });
    const HttpResult duplicateResult =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, duplicateIds);
    QCOMPARE(duplicateResult.status, 422);
    QVERIFY(errorDetails(duplicateResult.json).contains(QStringLiteral("widgets[1].id")));

    QJsonArray tooManyWidgets;
    for (int index = 0; index < 51; ++index) {
        tooManyWidgets.append(QJsonObject{
            { QStringLiteral("id"), QStringLiteral("widget-%1").arg(index) },
            { QStringLiteral("type"), QStringLiteral("push_to_talk") } });
    }
    QJsonObject tooMany = validBody();
    tooMany.insert(QStringLiteral("widgets"), tooManyWidgets);
    const HttpResult tooManyResult =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, tooMany);
    QCOMPARE(tooManyResult.status, 422);
    QVERIFY(errorDetails(tooManyResult.json).contains(QStringLiteral("widgets")));

    QJsonObject badSlider = validBody();
    badSlider.insert(
        QStringLiteral("widgets"),
        QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("curseur") },
                                 { QStringLiteral("type"), QStringLiteral("slider") },
                                 { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
                                 { QStringLiteral("label"), QStringLiteral("Luminosité") },
                                 { QStringLiteral("minimum"), 80 },
                                 { QStringLiteral("maximum"), 20 },
                                 { QStringLiteral("step"), 0 } } });
    const HttpResult sliderResult =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, badSlider);
    QCOMPARE(sliderResult.status, 422);
    const QJsonObject sliderDetails = errorDetails(sliderResult.json);
    QVERIFY(sliderDetails.contains(QStringLiteral("widgets[0].minimum")));
    QVERIFY(sliderDetails.contains(QStringLiteral("widgets[0].step")));

    // Les corps refusés n'ont rien écrit.
    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layouts"), server.lectureToken)
                 .json.value(QStringLiteral("items"))
                 .toArray()
                 .size(),
             1);
}

// UI-04 et UI-05 : modification avec la bonne révision (200, révision + 1)
// puis avec une révision ancienne (409 version_conflict, aucune perte).
void TestApiLayouts::testUI04UI05Revision()
{
    LayoutServer server;
    QVERIFY(server.start());

    const HttpResult created =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken,
                    validBody());
    QCOMPARE(created.status, 201);
    const QString layoutId =
        created.json.value(QStringLiteral("layoutId")).toString();
    QCOMPARE(created.json.value(QStringLiteral("revision")).toInt(), 1);

    QJsonArray newWidgets;
    newWidgets.append(QJsonObject{
        { QStringLiteral("id"), QStringLiteral("parler") },
        { QStringLiteral("type"), QStringLiteral("push_to_talk") },
        { QStringLiteral("label"), QStringLiteral("Parler") },
    });
    newWidgets.append(QJsonObject{
        { QStringLiteral("id"), QStringLiteral("lampe") },
        { QStringLiteral("type"), QStringLiteral("switch") },
        { QStringLiteral("deviceId"), QStringLiteral("salon-lampe-01") },
        { QStringLiteral("label"), QStringLiteral("Lampe salon") },
    });
    QJsonObject update;
    update.insert(QStringLiteral("revision"), 1);
    update.insert(QStringLiteral("name"), QStringLiteral("Platine entrée v2"));
    update.insert(QStringLiteral("widgets"), newWidgets);
    const HttpResult updated =
        server.patch(layoutPath(layoutId), server.adminToken, update);
    QCOMPARE(updated.status, 200);
    QCOMPARE(updated.json.value(QStringLiteral("revision")).toInt(), 2);
    QCOMPARE(updated.json.value(QStringLiteral("name")).toString(),
             QStringLiteral("Platine entrée v2"));
    QCOMPARE(updated.json.value(QStringLiteral("widgets")).toArray().size(), 2);
    QVERIFY(isIsoDate(updated.json.value(QStringLiteral("updatedAt")).toString()));

    const HttpResult reread =
        server.get(layoutPath(layoutId), server.lectureToken);
    QCOMPARE(reread.status, 200);
    QCOMPARE(reread.json.value(QStringLiteral("revision")).toInt(), 2);
    QCOMPARE(reread.json.value(QStringLiteral("name")).toString(),
             QStringLiteral("Platine entrée v2"));
    QCOMPARE(reread.json.value(QStringLiteral("widgets")).toArray().size(), 2);

    // Révision ancienne : 409 version_conflict, aucune perte.
    QJsonObject stale;
    stale.insert(QStringLiteral("revision"), 1);
    stale.insert(QStringLiteral("name"), QStringLiteral("Écran périmé"));
    stale.insert(QStringLiteral("widgets"), QJsonArray{});
    const HttpResult conflict =
        server.patch(layoutPath(layoutId), server.adminToken, stale);
    QCOMPARE(conflict.status, 409);
    QCOMPARE(errorCode(conflict.json), QStringLiteral("version_conflict"));

    const HttpResult afterConflict =
        server.get(layoutPath(layoutId), server.lectureToken);
    QCOMPARE(afterConflict.status, 200);
    QCOMPARE(afterConflict.json.value(QStringLiteral("revision")).toInt(), 2);
    QCOMPARE(afterConflict.json.value(QStringLiteral("name")).toString(),
             QStringLiteral("Platine entrée v2"));
    QCOMPARE(afterConflict.json.value(QStringLiteral("widgets")).toArray().size(), 2);

    // Modification partielle : seuls les champs présents changent.
    QJsonObject partial;
    partial.insert(QStringLiteral("revision"), 2);
    partial.insert(QStringLiteral("device"), QStringLiteral("desktop"));
    const HttpResult partialResult =
        server.patch(layoutPath(layoutId), server.adminToken, partial);
    QCOMPARE(partialResult.status, 200);
    QCOMPARE(partialResult.json.value(QStringLiteral("revision")).toInt(), 3);
    QCOMPARE(partialResult.json.value(QStringLiteral("device")).toString(),
             QStringLiteral("desktop"));
    QCOMPARE(partialResult.json.value(QStringLiteral("name")).toString(),
             QStringLiteral("Platine entrée v2"));
    QCOMPARE(partialResult.json.value(QStringLiteral("widgets")).toArray().size(), 2);

    // Revision absente : 422 validation_failed.
    QJsonObject noRevision;
    noRevision.insert(QStringLiteral("name"), QStringLiteral("Sans revision"));
    const HttpResult missingRevision =
        server.patch(layoutPath(layoutId), server.adminToken, noRevision);
    QCOMPARE(missingRevision.status, 422);
    QCOMPARE(errorCode(missingRevision.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(missingRevision.json).contains(QStringLiteral("revision")));

    // Révisions invalides : 0, fraction, chaîne, valeur énorme.
    for (const QJsonValue &badRevision : { QJsonValue(0), QJsonValue(1.5),
                                           QJsonValue(QStringLiteral("3")) }) {
        QJsonObject bad;
        bad.insert(QStringLiteral("revision"), badRevision);
        const HttpResult badResult =
            server.patch(layoutPath(layoutId), server.adminToken, bad);
        QCOMPARE(badResult.status, 422);
        QCOMPARE(errorCode(badResult.json), QStringLiteral("validation_failed"));
        QVERIFY(errorDetails(badResult.json).contains(QStringLiteral("revision")));
    }
    QJsonObject huge;
    huge.insert(QStringLiteral("revision"), 1e18);
    const HttpResult hugeResult =
        server.patch(layoutPath(layoutId), server.adminToken, huge);
    QCOMPARE(hugeResult.status, 409);
    QCOMPARE(errorCode(hugeResult.json), QStringLiteral("version_conflict"));
    const HttpResult afterInvalid = server.get(layoutPath(layoutId), server.lectureToken);
    QCOMPARE(afterInvalid.status, 200);
    QCOMPARE(afterInvalid.json.value(QStringLiteral("revision")).toInt(), 3);

    // Écran inconnu : 404.
    QJsonObject unknownUpdate;
    unknownUpdate.insert(QStringLiteral("revision"), 1);
    QCOMPARE(server.patch(layoutPath(QStringLiteral("inconnu")), server.adminToken,
                          unknownUpdate)
                 .status,
             404);
}

// UI-06 : avec un rôle lecture ou pilotage, la création, la modification,
// la duplication et la suppression sont refusées (403).
void TestApiLayouts::testUI06RolesEcriture()
{
    LayoutServer server;
    QVERIFY(server.start());

    const HttpResult created =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken,
                    validBody());
    QCOMPARE(created.status, 201);
    const QString layoutId =
        created.json.value(QStringLiteral("layoutId")).toString();

    // Création refusée.
    QCOMPARE(server.post(QStringLiteral("/api/v1/ui/layouts"), server.lectureToken,
                         validBody())
                 .status,
             403);
    QCOMPARE(server.post(QStringLiteral("/api/v1/ui/layouts"), server.pilotageToken,
                         validBody())
                 .status,
             403);

    // Modification refusée.
    QJsonObject update;
    update.insert(QStringLiteral("revision"), 1);
    update.insert(QStringLiteral("name"), QStringLiteral("Interdit"));
    for (const QString &token : { server.lectureToken, server.pilotageToken }) {
        const HttpResult patched =
            server.patch(layoutPath(layoutId), token, update);
        QCOMPARE(patched.status, 403);
        QCOMPARE(errorCode(patched.json), QStringLiteral("forbidden"));
    }

    // Duplication et suppression refusées.
    QJsonObject duplicate;
    duplicate.insert(QStringLiteral("name"), QStringLiteral("Copie interdite"));
    QCOMPARE(server.post(layoutPath(layoutId) + QStringLiteral("/duplicate"),
                         server.pilotageToken, duplicate)
                 .status,
             403);
    QCOMPARE(server.post(layoutPath(layoutId) + QStringLiteral("/duplicate"),
                         server.lectureToken, duplicate)
                 .status,
             403);
    QCOMPARE(server.del(layoutPath(layoutId), server.lectureToken).status, 403);
    QCOMPARE(server.del(layoutPath(layoutId), server.pilotageToken).status, 403);

    // L'écran reste intact et lisible.
    const HttpResult reread =
        server.get(layoutPath(layoutId), server.lectureToken);
    QCOMPARE(reread.status, 200);
    QCOMPARE(reread.json.value(QStringLiteral("revision")).toInt(), 1);
    QCOMPARE(reread.json.value(QStringLiteral("name")).toString(),
             QStringLiteral("Écran salon"));
}

// UI-07 : dupliquer un écran -> 201, copie indépendante.
void TestApiLayouts::testUI07Dupliquer()
{
    LayoutServer server;
    QVERIFY(server.start());

    const HttpResult created =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken,
                    platineBody());
    QCOMPARE(created.status, 201);
    const QString sourceId =
        created.json.value(QStringLiteral("layoutId")).toString();

    QJsonObject request;
    request.insert(QStringLiteral("name"), QStringLiteral("Copie entrée"));
    const HttpResult duplicated =
        server.post(layoutPath(sourceId) + QStringLiteral("/duplicate"),
                    server.adminToken, request);
    QCOMPARE(duplicated.status, 201);
    const QJsonObject copy = duplicated.json;
    const QString copyId = copy.value(QStringLiteral("layoutId")).toString();
    QVERIFY(!copyId.isEmpty());
    QVERIFY(copyId != sourceId);
    QCOMPARE(copy.value(QStringLiteral("name")).toString(),
             QStringLiteral("Copie entrée"));
    QCOMPARE(copy.value(QStringLiteral("revision")).toInt(), 1);
    QVERIFY(!copy.value(QStringLiteral("isDefault")).toBool());
    QCOMPARE(copy.value(QStringLiteral("device")).toString(),
             QStringLiteral("panel"));
    QCOMPARE(copy.value(QStringLiteral("description")).toString(),
             QStringLiteral("Écran de la platine d'entrée"));
    QCOMPARE(copy.value(QStringLiteral("widgets")).toArray().size(), 4);
    QVERIFY(isIsoDate(copy.value(QStringLiteral("createdAt")).toString()));

    // Modifier la copie ne change pas l'original.
    QJsonObject change;
    change.insert(QStringLiteral("revision"), 1);
    change.insert(QStringLiteral("name"), QStringLiteral("Copie modifiée"));
    change.insert(QStringLiteral("widgets"),
                  QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("parler") },
                                           { QStringLiteral("type"),
                                             QStringLiteral("push_to_talk") },
                                           { QStringLiteral("label"),
                                             QStringLiteral("Parler") } } });
    const HttpResult updated =
        server.patch(layoutPath(copyId), server.adminToken, change);
    QCOMPARE(updated.status, 200);
    QCOMPARE(updated.json.value(QStringLiteral("revision")).toInt(), 2);
    QCOMPARE(updated.json.value(QStringLiteral("widgets")).toArray().size(), 1);

    const HttpResult original =
        server.get(layoutPath(sourceId), server.lectureToken);
    QCOMPARE(original.status, 200);
    QCOMPARE(original.json.value(QStringLiteral("name")).toString(),
             QStringLiteral("Platine entrée"));
    QCOMPARE(original.json.value(QStringLiteral("revision")).toInt(), 1);
    QCOMPARE(original.json.value(QStringLiteral("widgets")).toArray().size(), 4);

    // La copie d'un écran par défaut n'est pas par défaut.
    QJsonObject defaultBody = validBody();
    defaultBody.insert(QStringLiteral("name"), QStringLiteral("Défaut"));
    defaultBody.insert(QStringLiteral("isDefault"), true);
    const HttpResult defaultCreated =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, defaultBody);
    QCOMPARE(defaultCreated.status, 201);
    const QString defaultId =
        defaultCreated.json.value(QStringLiteral("layoutId")).toString();
    QCOMPARE(created.json.value(QStringLiteral("isDefault")).toBool(), false);
    QJsonObject defaultCopy;
    defaultCopy.insert(QStringLiteral("name"), QStringLiteral("Défaut copie"));
    const HttpResult defaultDuplicated =
        server.post(layoutPath(defaultId) + QStringLiteral("/duplicate"),
                    server.adminToken, defaultCopy);
    QCOMPARE(defaultDuplicated.status, 201);
    QVERIFY(!defaultDuplicated.json.value(QStringLiteral("isDefault")).toBool());

    // Erreurs : source inconnue ou nom absent.
    QCOMPARE(server.post(layoutPath(QStringLiteral("inconnu"))
                             + QStringLiteral("/duplicate"),
                         server.adminToken, request)
                 .status,
             404);
    const HttpResult noName =
        server.post(layoutPath(sourceId) + QStringLiteral("/duplicate"),
                    server.adminToken, QJsonObject());
    QCOMPARE(noName.status, 422);
    QVERIFY(errorDetails(noName.json).contains(QStringLiteral("name")));
}

// UI-08 : l'écran par défaut ne peut pas être supprimé (409 conflict). Un
// autre écran se supprime (204 puis 404). Un seul écran est par défaut.
void TestApiLayouts::testUI08SupprimerEcranParDefaut()
{
    LayoutServer server;
    QVERIFY(server.start());

    QJsonObject defaultBody = validBody();
    defaultBody.insert(QStringLiteral("name"), QStringLiteral("Écran par défaut"));
    defaultBody.insert(QStringLiteral("isDefault"), true);
    const HttpResult defaultCreated =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, defaultBody);
    QCOMPARE(defaultCreated.status, 201);
    const QString defaultId =
        defaultCreated.json.value(QStringLiteral("layoutId")).toString();
    QVERIFY(defaultCreated.json.value(QStringLiteral("isDefault")).toBool());

    const HttpResult refused =
        server.del(layoutPath(defaultId), server.adminToken);
    QCOMPARE(refused.status, 409);
    QCOMPARE(errorCode(refused.json), QStringLiteral("conflict"));
    QCOMPARE(server.get(layoutPath(defaultId), server.lectureToken).status, 200);

    // Un autre écran se supprime.
    const HttpResult other =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken,
                    validBody());
    QCOMPARE(other.status, 201);
    const QString otherId = other.json.value(QStringLiteral("layoutId")).toString();
    QVERIFY(otherId != defaultId);
    const HttpResult removed = server.del(layoutPath(otherId), server.adminToken);
    QCOMPARE(removed.status, 204);
    QCOMPARE(server.get(layoutPath(otherId), server.lectureToken).status, 404);
    QCOMPARE(server.del(layoutPath(otherId), server.adminToken).status, 404);

    // Un deuxième écran par défaut retire le drapeau du premier.
    QJsonObject secondDefault = platineBody();
    secondDefault.insert(QStringLiteral("name"), QStringLiteral("Défaut platine"));
    secondDefault.insert(QStringLiteral("isDefault"), true);
    const HttpResult second =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken,
                    secondDefault);
    QCOMPARE(second.status, 201);
    QVERIFY(second.json.value(QStringLiteral("isDefault")).toBool());
    const HttpResult firstAfter =
        server.get(layoutPath(defaultId), server.lectureToken);
    QCOMPARE(firstAfter.status, 200);
    QVERIFY(!firstAfter.json.value(QStringLiteral("isDefault")).toBool());
    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layout"), server.lectureToken)
                 .json.value(QStringLiteral("layoutId"))
                 .toString(),
             second.json.value(QStringLiteral("layoutId")).toString());
    // L'ancien écran par défaut devient supprimable.
    QCOMPARE(server.del(layoutPath(defaultId), server.adminToken).status, 204);
}

// UI-03 : GET /ui/layout?device=panel renvoie l'écran créé pour la platine.
// La résolution suit l'appareil, le rôle et le mode ; un layoutId n'est
// accepté que si l'écran correspond au rôle et à l'appareil du jeton.
void TestApiLayouts::testUI03ResolutionEcran()
{
    LayoutServer server;
    QVERIFY(server.start());

    auto create = [&server](const QString &name,
                            const QString &device,
                            const QString &role,
                            const QString &mode) {
        QJsonObject body;
        body.insert(QStringLiteral("name"), name);
        body.insert(QStringLiteral("device"), device);
        if (!role.isEmpty())
            body.insert(QStringLiteral("role"), role);
        if (!mode.isEmpty())
            body.insert(QStringLiteral("mode"), mode);
        body.insert(
            QStringLiteral("widgets"),
            QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("parler") },
                                     { QStringLiteral("type"), QStringLiteral("push_to_talk") } } });
        return server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, body);
    };

    // Écran par défaut (repli pour tous les appareils et rôles).
    QJsonObject defBody = platineBody();
    defBody.insert(QStringLiteral("name"), QStringLiteral("Écran par défaut"));
    defBody.insert(QStringLiteral("device"), QStringLiteral("any"));
    defBody.insert(QStringLiteral("isDefault"), true);
    const HttpResult def =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, defBody);
    QCOMPARE(def.status, 201);
    const QString defaultId = def.json.value(QStringLiteral("layoutId")).toString();

    // Création de « Platine entrée » pour le rôle pilotage sur platine.
    QJsonObject panelBody = platineBody();
    panelBody.insert(QStringLiteral("role"), QStringLiteral("pilotage"));
    const HttpResult panel =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, panelBody);
    QCOMPARE(panel.status, 201);
    const QString panelId = panel.json.value(QStringLiteral("layoutId")).toString();

    // UI-03 : GET /ui/layout?device=panel après création.
    const HttpResult resolved =
        server.get(QStringLiteral("/api/v1/ui/layout?device=panel"), server.pilotageToken);
    QCOMPARE(resolved.status, 200);
    QCOMPARE(resolved.json.value(QStringLiteral("layoutId")).toString(), panelId);
    QCOMPARE(resolved.json.value(QStringLiteral("name")).toString(),
             QStringLiteral("Platine entrée"));

    // Paramètre layoutId encodé (%XX) : décodé avant la recherche.
    const HttpResult encodedLayoutId =
        server.get(QStringLiteral("/api/v1/ui/layout?layoutId=%6C") + panelId.mid(1),
                   server.pilotageToken);
    QCOMPARE(encodedLayoutId.status, 200);
    QCOMPARE(encodedLayoutId.json.value(QStringLiteral("layoutId")).toString(), panelId);

    // Résolution progressive : mode seul, rôle, rôle + mode, appareil,
    // appareil + rôle, appareil + rôle + mode.
    const HttpResult modeOnly = create(QStringLiteral("Mode nuit"), QStringLiteral("any"),
                                       QString(), QStringLiteral("nuit"));
    QCOMPARE(modeOnly.status, 201);
    const QString modeOnlyId = modeOnly.json.value(QStringLiteral("layoutId")).toString();
    HttpResult current =
        server.get(QStringLiteral("/api/v1/ui/layout?device=desktop&mode=nuit"),
                   server.lectureToken);
    QCOMPARE(current.status, 200);
    QCOMPARE(current.json.value(QStringLiteral("layoutId")).toString(), modeOnlyId);

    const HttpResult roleOnly = create(QStringLiteral("Lecture"), QStringLiteral("any"),
                                       QStringLiteral("lecture"), QString());
    QCOMPARE(roleOnly.status, 201);
    const QString roleOnlyId = roleOnly.json.value(QStringLiteral("layoutId")).toString();
    current = server.get(QStringLiteral("/api/v1/ui/layout?device=desktop&mode=nuit"),
                         server.lectureToken);
    QCOMPARE(current.json.value(QStringLiteral("layoutId")).toString(), roleOnlyId);

    const HttpResult roleMode = create(QStringLiteral("Lecture nuit"), QStringLiteral("any"),
                                       QStringLiteral("lecture"), QStringLiteral("nuit"));
    QCOMPARE(roleMode.status, 201);
    const QString roleModeId = roleMode.json.value(QStringLiteral("layoutId")).toString();
    current = server.get(QStringLiteral("/api/v1/ui/layout?device=desktop&mode=nuit"),
                         server.lectureToken);
    QCOMPARE(current.json.value(QStringLiteral("layoutId")).toString(), roleModeId);

    const HttpResult deviceOnly = create(QStringLiteral("Bureau"), QStringLiteral("desktop"),
                                         QString(), QString());
    QCOMPARE(deviceOnly.status, 201);
    const QString deviceOnlyId = deviceOnly.json.value(QStringLiteral("layoutId")).toString();
    current = server.get(QStringLiteral("/api/v1/ui/layout?device=desktop&mode=nuit"),
                         server.lectureToken);
    QCOMPARE(current.json.value(QStringLiteral("layoutId")).toString(), deviceOnlyId);

    const HttpResult deviceRole = create(QStringLiteral("Bureau lecture"),
                                         QStringLiteral("desktop"), QStringLiteral("lecture"),
                                         QString());
    QCOMPARE(deviceRole.status, 201);
    const QString deviceRoleId = deviceRole.json.value(QStringLiteral("layoutId")).toString();
    current = server.get(QStringLiteral("/api/v1/ui/layout?device=desktop&mode=nuit"),
                         server.lectureToken);
    QCOMPARE(current.json.value(QStringLiteral("layoutId")).toString(), deviceRoleId);

    const HttpResult deviceRoleMode =
        create(QStringLiteral("Bureau lecture nuit"), QStringLiteral("desktop"),
               QStringLiteral("lecture"), QStringLiteral("nuit"));
    QCOMPARE(deviceRoleMode.status, 201);
    const QString deviceRoleModeId =
        deviceRoleMode.json.value(QStringLiteral("layoutId")).toString();
    current = server.get(QStringLiteral("/api/v1/ui/layout?device=desktop&mode=nuit"),
                         server.lectureToken);
    QCOMPARE(current.json.value(QStringLiteral("layoutId")).toString(), deviceRoleModeId);

    // Paramètres device (%XX) et mode (espace en '+' puis en %20) : décodés
    // avant résolution.
    const HttpResult calmMode = create(QStringLiteral("Bureau nuit calme"),
                                       QStringLiteral("desktop"),
                                       QStringLiteral("lecture"),
                                       QStringLiteral("nuit calme"));
    QCOMPARE(calmMode.status, 201);
    const QString calmModeId = calmMode.json.value(QStringLiteral("layoutId")).toString();
    for (const QString &modeQuery : { QStringLiteral("nuit+calme"),
                                      QStringLiteral("nuit%20calme") }) {
        current = server.get(
            QStringLiteral("/api/v1/ui/layout?device=desk%74op&mode=") + modeQuery,
            server.lectureToken);
        QCOMPARE(current.status, 200);
        QCOMPARE(current.json.value(QStringLiteral("layoutId")).toString(), calmModeId);
    }

    // '+' littéral encodé en %2B : reste un '+', pas un espace. Le mode
    // « nuit+calme » reste distinct du mode « nuit calme ».
    const HttpResult plusMode = create(QStringLiteral("Bureau nuit plus"),
                                       QStringLiteral("desktop"),
                                       QStringLiteral("lecture"),
                                       QStringLiteral("nuit+calme"));
    QCOMPARE(plusMode.status, 201);
    const QString plusModeId = plusMode.json.value(QStringLiteral("layoutId")).toString();
    current = server.get(QStringLiteral("/api/v1/ui/layout?device=desktop&mode=nuit%2Bcalme"),
                         server.lectureToken);
    QCOMPARE(current.status, 200);
    QCOMPARE(current.json.value(QStringLiteral("layoutId")).toString(), plusModeId);
    current = server.get(QStringLiteral("/api/v1/ui/layout?device=desktop&mode=nuit+calme"),
                         server.lectureToken);
    QCOMPARE(current.status, 200);
    QCOMPARE(current.json.value(QStringLiteral("layoutId")).toString(), calmModeId);

    // Sans mode actif, l'écran appareil + rôle gagne.
    current = server.get(QStringLiteral("/api/v1/ui/layout?device=desktop&mode=jour"),
                         server.lectureToken);
    QCOMPARE(current.status, 200);
    QCOMPARE(current.json.value(QStringLiteral("layoutId")).toString(), deviceRoleId);

    // La platine pilotage garde son écran.
    current = server.get(QStringLiteral("/api/v1/ui/layout?device=panel&mode=nuit"),
                         server.pilotageToken);
    QCOMPARE(current.status, 200);
    QCOMPARE(current.json.value(QStringLiteral("layoutId")).toString(), panelId);

    // Sans mode actif, un écran limité à un mode ne correspond pas.
    current = server.get(QStringLiteral("/api/v1/ui/layout"), server.lectureToken);
    QCOMPARE(current.status, 200);
    QCOMPARE(current.json.value(QStringLiteral("layoutId")).toString(), roleOnlyId);

    // Sans paramètre device, le type d'appareil du jeton est utilisé :
    // le smartphone lecture prend l'écran rôle et mode (device any).
    current = server.get(QStringLiteral("/api/v1/ui/layout?mode=nuit"), server.lectureToken);
    QCOMPARE(current.status, 200);
    QCOMPARE(current.json.value(QStringLiteral("layoutId")).toString(), roleModeId);

    // Valeur device invalide : 422 validation_failed.
    const HttpResult badDevice =
        server.get(QStringLiteral("/api/v1/ui/layout?device=montre"), server.lectureToken);
    QCOMPARE(badDevice.status, 422);
    QCOMPARE(errorCode(badDevice.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(badDevice.json).contains(QStringLiteral("device")));

    // Restriction de layoutId au rôle et à l'appareil du jeton.
    const HttpResult adminLayout =
        create(QStringLiteral("Administration bureau"), QStringLiteral("desktop"),
               QStringLiteral("administration"), QString());
    QCOMPARE(adminLayout.status, 201);
    const QString adminId = adminLayout.json.value(QStringLiteral("layoutId")).toString();

    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layout?layoutId=") + adminId,
                        server.adminToken).status,
             200);
    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layout?layoutId=") + adminId,
                        server.lectureToken).status,
             404);
    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layout?layoutId=") + adminId,
                        server.pilotageToken).status,
             404);
    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layout?layoutId=") + panelId,
                        server.adminToken).status,
             404);
    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layout?layoutId=") + panelId,
                        server.pilotageToken).status,
             200);
    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layout?layoutId=") + roleOnlyId,
                        server.lectureToken).status,
             200);
    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layout?layoutId=") + roleOnlyId,
                        server.pilotageToken).status,
             404);
    // Le paramètre device de la requête ne contourne pas l'appareil du jeton.
    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layout?layoutId=") + panelId
                            + QStringLiteral("&device=panel"),
                        server.adminToken).status,
             404);
    // Un écran sans rôle ni appareil spécifiques reste autorisé pour tous.
    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layout?layoutId=") + defaultId,
                        server.lectureToken).status,
             200);
}

// UI-09 : un client connecté reçoit l'événement ui.layout avec l'écran
// résolu pour son appareil dès qu'un écran applicable est modifié. La
// suppression de son écran le renvoie sur l'écran par défaut.
void TestApiLayouts::testUI09EvenementLayout()
{
    LayoutServer server;
    QVERIFY(server.start());

    QJsonObject defBody = platineBody();
    defBody.insert(QStringLiteral("name"), QStringLiteral("Accueil"));
    defBody.insert(QStringLiteral("device"), QStringLiteral("any"));
    defBody.insert(QStringLiteral("isDefault"), true);
    const HttpResult def =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, defBody);
    QCOMPARE(def.status, 201);
    const QString defaultId = def.json.value(QStringLiteral("layoutId")).toString();

    QJsonObject panelBody = platineBody();
    panelBody.insert(QStringLiteral("role"), QStringLiteral("pilotage"));
    panelBody.insert(QStringLiteral("mode"), QStringLiteral("nuit"));
    const HttpResult panel =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, panelBody);
    QCOMPARE(panel.status, 201);
    const QString panelId = panel.json.value(QStringLiteral("layoutId")).toString();

    // Session platine pilotage en mode nuit et session PC administration.
    WsClient platine;
    const QString platineTicket = server.wsTicket(server.pilotageToken);
    QVERIFY(!platineTicket.isEmpty());
    QVERIFY(platine.open(server.port, platineTicket));
    platine.sendHello({ QStringLiteral("ui.layout") }, QStringLiteral("nuit"));
    QVERIFY(waitFor([&platine]() { return platine.countOfType(QStringLiteral("snapshot")) > 0; }));
    const QJsonObject platineSnapshot = platine.firstOfType(QStringLiteral("snapshot"));
    const QJsonObject snapshotLayout =
        platineSnapshot.value(QStringLiteral("data"))
            .toObject()
            .value(QStringLiteral("ui.layout"))
            .toObject();
    QCOMPARE(snapshotLayout.value(QStringLiteral("layoutId")).toString(), panelId);

    // Même jeton sans mode : l'écran de mode ne s'applique pas, repli défaut.
    WsClient platineSansMode;
    const QString sansModeTicket = server.wsTicket(server.pilotageToken);
    QVERIFY(!sansModeTicket.isEmpty());
    QVERIFY(platineSansMode.open(server.port, sansModeTicket));
    platineSansMode.sendHello({ QStringLiteral("ui.layout") });
    QVERIFY(waitFor([&platineSansMode]() {
        return platineSansMode.countOfType(QStringLiteral("snapshot")) > 0;
    }));
    const QJsonObject sansModeLayout =
        platineSansMode.firstOfType(QStringLiteral("snapshot"))
            .value(QStringLiteral("data"))
            .toObject()
            .value(QStringLiteral("ui.layout"))
            .toObject();
    QCOMPARE(sansModeLayout.value(QStringLiteral("layoutId")).toString(), defaultId);

    WsClient bureau;
    const QString bureauTicket = server.wsTicket(server.adminToken);
    QVERIFY(!bureauTicket.isEmpty());
    QVERIFY(bureau.open(server.port, bureauTicket));
    bureau.sendHello({ QStringLiteral("ui.layout") });
    QVERIFY(waitFor([&bureau]() { return bureau.countOfType(QStringLiteral("snapshot")) > 0; }));
    const QJsonObject bureauSnapshot =
        bureau.firstOfType(QStringLiteral("snapshot"))
            .value(QStringLiteral("data"))
            .toObject()
            .value(QStringLiteral("ui.layout"))
            .toObject();
    QCOMPARE(bureauSnapshot.value(QStringLiteral("layoutId")).toString(), defaultId);

    // Modification de l'écran de la platine pendant qu'elle l'affiche.
    QJsonObject update;
    update.insert(QStringLiteral("revision"), 1);
    update.insert(QStringLiteral("name"), QStringLiteral("Platine entrée révisée"));
    update.insert(
        QStringLiteral("widgets"),
        QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("parler") },
                                 { QStringLiteral("type"), QStringLiteral("push_to_talk") },
                                 { QStringLiteral("label"), QStringLiteral("Parler") } } });
    const HttpResult updated =
        server.patch(layoutPath(panelId), server.adminToken, update);
    QCOMPARE(updated.status, 200);
    QCOMPARE(updated.json.value(QStringLiteral("revision")).toInt(), 2);

    QVERIFY(waitFor([&platine]() {
        return platine.countOfType(QStringLiteral("ui.layout")) >= 1;
    }));
    const QList<QJsonObject> events = platine.allOfType(QStringLiteral("ui.layout"));
    const QJsonObject event = events.last();
    QCOMPARE(event.value(QStringLiteral("topic")).toString(),
             QStringLiteral("ui.layout"));
    const QJsonObject pushedLayout =
        event.value(QStringLiteral("data"))
            .toObject()
            .value(QStringLiteral("layout"))
            .toObject();
    QCOMPARE(pushedLayout.value(QStringLiteral("layoutId")).toString(), panelId);
    QCOMPARE(pushedLayout.value(QStringLiteral("name")).toString(),
             QStringLiteral("Platine entrée révisée"));
    QCOMPARE(pushedLayout.value(QStringLiteral("revision")).toInt(), 2);
    QVERIFY(isIsoDate(event.value(QStringLiteral("ts")).toString()));

    // Les sessions sans le mode nuit gardent l'écran par défaut : aucun
    // ui.layout. La session du même jeton mais sans mode ne reçoit rien.
    QTest::qWait(100);
    QCOMPARE(bureau.countOfType(QStringLiteral("ui.layout")), 0);
    QCOMPARE(platineSansMode.countOfType(QStringLiteral("ui.layout")), 0);
    QVERIFY(bureau.countOfType(QStringLiteral("ui.layouts.updated")) >= 1);
    QVERIFY(platineSansMode.countOfType(QStringLiteral("ui.layouts.updated")) >= 1);

    // Suppression de l'écran de la platine : retour à l'écran par défaut.
    QCOMPARE(server.del(layoutPath(panelId), server.adminToken).status, 204);
    QVERIFY(waitFor([&platine]() {
        return platine.countOfType(QStringLiteral("ui.layout")) >= 2;
    }));
    const QJsonObject fallbackEvent =
        platine.allOfType(QStringLiteral("ui.layout")).last();
    QCOMPARE(fallbackEvent.value(QStringLiteral("data"))
                 .toObject()
                 .value(QStringLiteral("layout"))
                 .toObject()
                 .value(QStringLiteral("layoutId"))
                 .toString(),
             defaultId);
    const QJsonObject deletedEvent =
        platine.allOfType(QStringLiteral("ui.layouts.updated")).last();
    QCOMPARE(deletedEvent.value(QStringLiteral("data"))
                 .toObject()
                 .value(QStringLiteral("deleted"))
                 .toBool(),
             true);
    platine.socket.close();
    platineSansMode.socket.close();
    bureau.socket.close();
}

// UI-09 : un événement mode.changed met à jour le mode de chaque session
// et pousse le ui.layout résolu pour le nouveau mode. La session abonnée à
// ui.layout sans modes reçoit quand même son nouvel écran.
void TestApiLayouts::testUI09ChangementMode()
{
    LayoutServer server;
    QVERIFY(server.start());

    QJsonObject defBody = platineBody();
    defBody.insert(QStringLiteral("name"), QStringLiteral("Accueil"));
    defBody.insert(QStringLiteral("device"), QStringLiteral("any"));
    defBody.insert(QStringLiteral("isDefault"), true);
    const HttpResult def =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, defBody);
    QCOMPARE(def.status, 201);
    const QString defaultId = def.json.value(QStringLiteral("layoutId")).toString();

    QJsonObject nightBody = platineBody();
    nightBody.insert(QStringLiteral("role"), QStringLiteral("pilotage"));
    nightBody.insert(QStringLiteral("mode"), QStringLiteral("nuit"));
    const HttpResult night =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, nightBody);
    QCOMPARE(night.status, 201);
    const QString nightId = night.json.value(QStringLiteral("layoutId")).toString();

    auto snapshotLayout = [](WsClient &client) {
        return client.firstOfType(QStringLiteral("snapshot"))
            .value(QStringLiteral("data"))
            .toObject()
            .value(QStringLiteral("ui.layout"))
            .toObject();
    };
    auto pushedLayout = [](WsClient &client) {
        const QList<QJsonObject> events = client.allOfType(QStringLiteral("ui.layout"));
        if (events.isEmpty())
            return QJsonObject();
        return events.last()
            .value(QStringLiteral("data"))
            .toObject()
            .value(QStringLiteral("layout"))
            .toObject();
    };
    auto waitPushedLayout = [&pushedLayout](WsClient &client,
                                            const QString &layoutId,
                                            int revision = 0) {
        return waitFor([&pushedLayout, &client, layoutId, revision]() {
            const QJsonObject layout = pushedLayout(client);
            return layout.value(QStringLiteral("layoutId")).toString() == layoutId
                && (revision == 0
                    || layout.value(QStringLiteral("revision")).toInt() == revision);
        });
    };

    // Platine en mode nuit : snapshot de l'écran de mode.
    WsClient platine;
    const QString platineTicket = server.wsTicket(server.pilotageToken);
    QVERIFY(!platineTicket.isEmpty());
    QVERIFY(platine.open(server.port, platineTicket));
    platine.sendHello({ QStringLiteral("ui.layout"), QStringLiteral("modes") },
                      QStringLiteral("nuit"));
    QVERIFY(waitFor([&platine]() {
        return platine.countOfType(QStringLiteral("snapshot")) > 0;
    }));
    QCOMPARE(snapshotLayout(platine).value(QStringLiteral("layoutId")).toString(),
             nightId);

    // Même jeton sans mode ni abonnement modes : snapshot par défaut.
    WsClient platineSansMode;
    const QString sansModeTicket = server.wsTicket(server.pilotageToken);
    QVERIFY(!sansModeTicket.isEmpty());
    QVERIFY(platineSansMode.open(server.port, sansModeTicket));
    platineSansMode.sendHello({ QStringLiteral("ui.layout") });
    QVERIFY(waitFor([&platineSansMode]() {
        return platineSansMode.countOfType(QStringLiteral("snapshot")) > 0;
    }));
    QCOMPARE(snapshotLayout(platineSansMode)
                 .value(QStringLiteral("layoutId"))
                 .toString(),
             defaultId);

    // PC administration : l'écran par défaut reste le même en mode nuit.
    WsClient bureau;
    const QString bureauTicket = server.wsTicket(server.adminToken);
    QVERIFY(!bureauTicket.isEmpty());
    QVERIFY(bureau.open(server.port, bureauTicket));
    bureau.sendHello({ QStringLiteral("ui.layout"), QStringLiteral("modes") });
    QVERIFY(waitFor([&bureau]() {
        return bureau.countOfType(QStringLiteral("snapshot")) > 0;
    }));

    auto publishMode = [&server](const QString &mode, const QString &previous) {
        return server.module.eventBus()->publish(
            QStringLiteral("modes"), QStringLiteral("mode.changed"),
            QJsonObject{ { QStringLiteral("mode"), mode },
                         { QStringLiteral("previous"), previous } });
    };

    // Passage en mode nuit : les deux sessions de la platine reçoivent
    // l'écran de mode avec le nouveau mode de session.
    publishMode(QStringLiteral("nuit"), QStringLiteral("maison"));
    QVERIFY(waitPushedLayout(platine, nightId));
    QVERIFY(waitPushedLayout(platineSansMode, nightId));
    QVERIFY(waitFor([&platine]() {
        return platine.countOfType(QStringLiteral("mode.changed")) >= 1;
    }));
    QVERIFY(waitFor([&bureau]() {
        return bureau.countOfType(QStringLiteral("mode.changed")) >= 1;
    }));
    QTest::qWait(100);
    QCOMPARE(platineSansMode.countOfType(QStringLiteral("mode.changed")), 0);
    QCOMPARE(bureau.countOfType(QStringLiteral("ui.layout")), 0);

    // Après le changement de mode, une modification de l'écran de mode est
    // poussée avec le bon ciblage (jeton et mode nuit).
    QJsonObject update;
    update.insert(QStringLiteral("revision"), 1);
    update.insert(QStringLiteral("name"), QStringLiteral("Platine nuit révisée"));
    QCOMPARE(server.patch(layoutPath(nightId), server.adminToken, update).status, 200);
    QVERIFY(waitPushedLayout(platine, nightId, 2));
    QVERIFY(waitPushedLayout(platineSansMode, nightId, 2));
    QTest::qWait(100);
    QCOMPARE(bureau.countOfType(QStringLiteral("ui.layout")), 0);

    // Retour en mode maison : les deux sessions reviennent au défaut.
    const qint64 beforeMode = server.module.eventBus()->lastSeq();
    publishMode(QStringLiteral("maison"), QStringLiteral("nuit"));
    QVERIFY(waitPushedLayout(platine, defaultId));
    QVERIFY(waitPushedLayout(platineSansMode, defaultId));
    QCOMPARE(bureau.countOfType(QStringLiteral("ui.layout")), 0);

    // Rejeu since : mode.changed met à jour le mode de la session, puis le
    // ui.layout ciblé pour le nouveau mode est livré.
    publishMode(QStringLiteral("nuit"), QStringLiteral("maison"));
    WsClient reprise;
    const QString repriseTicket = server.wsTicket(server.pilotageToken);
    QVERIFY(!repriseTicket.isEmpty());
    QVERIFY(reprise.open(server.port, repriseTicket));
    reprise.sendHello({ QStringLiteral("ui.layout") }, QString(), beforeMode);
    QVERIFY(waitPushedLayout(reprise, nightId));
    QCOMPARE(reprise.countOfType(QStringLiteral("snapshot")), 0);

    platine.socket.close();
    platineSansMode.socket.close();
    bureau.socket.close();
    reprise.socket.close();
}

// UI-10 : un écran qui contient une action supprimée ou invalide reste
// lisible et poussé tel quel. Le serveur ne bloque pas sur une cible
// inexistante ; le client affiche le bouton en erreur claire.
void TestApiLayouts::testUI10ActionInvalide()
{
    LayoutServer server;
    QVERIFY(server.start());

    QJsonObject defBody = validBody();
    defBody.insert(QStringLiteral("name"), QStringLiteral("Accueil"));
    defBody.insert(QStringLiteral("device"), QStringLiteral("any"));
    defBody.insert(QStringLiteral("isDefault"), true);
    QCOMPARE(server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, defBody)
                 .status,
             201);

    QJsonObject body;
    body.insert(QStringLiteral("name"), QStringLiteral("Écran action supprimée"));
    body.insert(QStringLiteral("device"), QStringLiteral("panel"));
    body.insert(QStringLiteral("role"), QStringLiteral("pilotage"));
    body.insert(
        QStringLiteral("widgets"),
        QJsonArray{
            QJsonObject{
                { QStringLiteral("id"), QStringLiteral("bouton-supprime") },
                { QStringLiteral("type"), QStringLiteral("button_action") },
                { QStringLiteral("label"), QStringLiteral("Appareil supprimé") },
                { QStringLiteral("target"),
                  QJsonObject{ { QStringLiteral("kind"), QStringLiteral("device") },
                               { QStringLiteral("id"), QStringLiteral("appareil-supprime") },
                               { QStringLiteral("action"), QStringLiteral("toggle") } } } },
            QJsonObject{ { QStringLiteral("id"), QStringLiteral("interrupteur") },
                         { QStringLiteral("type"), QStringLiteral("switch") },
                         { QStringLiteral("deviceId"), QStringLiteral("appareil-inconnu") },
                         { QStringLiteral("label"), QStringLiteral("Inconnu") } } });
    const HttpResult created =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken, body);
    QCOMPARE(created.status, 201);
    const QString layoutId = created.json.value(QStringLiteral("layoutId")).toString();

    // L'écran reste servi sans erreur bloquante, avec ses widgets intacts.
    const HttpResult effective =
        server.get(QStringLiteral("/api/v1/ui/layout?device=panel"), server.pilotageToken);
    QCOMPARE(effective.status, 200);
    QCOMPARE(effective.json.value(QStringLiteral("layoutId")).toString(), layoutId);
    const QJsonArray widgets = effective.json.value(QStringLiteral("widgets")).toArray();
    QCOMPARE(widgets.size(), 2);
    QCOMPARE(widgets.at(0).toObject().value(QStringLiteral("target")).toObject()
                 .value(QStringLiteral("id")).toString(),
             QStringLiteral("appareil-supprime"));
    QCOMPARE(widgets.at(1).toObject().value(QStringLiteral("deviceId")).toString(),
             QStringLiteral("appareil-inconnu"));

    // Modification avec révision correcte : l'écran invalide reste modifiable.
    QJsonObject update;
    update.insert(QStringLiteral("revision"), 1);
    update.insert(QStringLiteral("description"), QStringLiteral("Action absente"));
    const HttpResult updated =
        server.patch(layoutPath(layoutId), server.adminToken, update);
    QCOMPARE(updated.status, 200);
    QCOMPARE(updated.json.value(QStringLiteral("revision")).toInt(), 2);
    QCOMPARE(updated.json.value(QStringLiteral("widgets")).toArray().size(), 2);
}

// UI-25 : un widget de type inconnu est refusé à la création et à la
// modification (422 validation_failed), sans rien modifier.
void TestApiLayouts::testUI25WidgetInconnu()
{
    LayoutServer server;
    QVERIFY(server.start());

    QJsonObject unknownBody = validBody();
    unknownBody.insert(
        QStringLiteral("widgets"),
        QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("inconnu-1") },
                                 { QStringLiteral("type"), QStringLiteral("hologramme") },
                                 { QStringLiteral("label"), QStringLiteral("?") } } });
    const HttpResult refused =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken,
                    unknownBody);
    QCOMPARE(refused.status, 422);
    QCOMPARE(errorCode(refused.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(refused.json)
                .contains(QStringLiteral("widgets[0].type")));
    QCOMPARE(server.get(QStringLiteral("/api/v1/ui/layouts"), server.lectureToken)
                 .json.value(QStringLiteral("items"))
                 .toArray()
                 .size(),
             0);

    // Un widget inconnu dans un groupe de tuiles est aussi refusé.
    QJsonObject nestedBody = validBody();
    nestedBody.insert(
        QStringLiteral("widgets"),
        QJsonArray{ QJsonObject{
            { QStringLiteral("id"), QStringLiteral("groupe") },
            { QStringLiteral("type"), QStringLiteral("tile_group") },
            { QStringLiteral("items"),
              QJsonArray{ QJsonObject{
                  { QStringLiteral("id"), QStringLiteral("tuile-inconnue") },
                  { QStringLiteral("type"), QStringLiteral("hologramme") },
                  { QStringLiteral("label"), QStringLiteral("?") } } } } } });
    const HttpResult nestedRefused =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken,
                    nestedBody);
    QCOMPARE(nestedRefused.status, 422);
    QVERIFY(errorDetails(nestedRefused.json)
                .contains(QStringLiteral("widgets[0].items[0].type")));

    // Modification avec un widget inconnu : refusée, écran inchangé.
    const HttpResult created =
        server.post(QStringLiteral("/api/v1/ui/layouts"), server.adminToken,
                    validBody());
    QCOMPARE(created.status, 201);
    const QString layoutId =
        created.json.value(QStringLiteral("layoutId")).toString();
    QJsonObject update;
    update.insert(QStringLiteral("revision"), 1);
    update.insert(
        QStringLiteral("widgets"),
        QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("inconnu-2") },
                                 { QStringLiteral("type"), QStringLiteral("hologramme") } } });
    const HttpResult patchRefused =
        server.patch(layoutPath(layoutId), server.adminToken, update);
    QCOMPARE(patchRefused.status, 422);
    QCOMPARE(errorCode(patchRefused.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(patchRefused.json)
                .contains(QStringLiteral("widgets[0].type")));

    const HttpResult unchanged =
        server.get(layoutPath(layoutId), server.lectureToken);
    QCOMPARE(unchanged.status, 200);
    QCOMPARE(unchanged.json.value(QStringLiteral("revision")).toInt(), 1);
    QCOMPARE(unchanged.json.value(QStringLiteral("widgets")).toArray().size(), 4);
}

QTEST_MAIN(TestApiLayouts)
#include "test_api_layouts.moc"
