#include "ApiModule.h"
#include "AuditLog.h"
#include "JsonFileStore.h"
#include "ServiceDescriptor.h"
#include "ServiceRegistry.h"
#include "ServiceState.h"
#include "TokenController.h"
#include "TokenStore.h"

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QtTest/QtTest>

// ═══════════════════════════════════════════════════════
//  test_api_audit — T-10 : journal d'audit, rotation des
//  fichiers et test SC-06 (aucun secret dans les journaux).
// ═══════════════════════════════════════════════════════

namespace {

struct HttpResult {
    int status = 0;
    QByteArray contentType;
    QByteArray requestIdHeader;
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
    request.setTransferTimeout(10000);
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
    timeout.start(10000);
    loop.exec();

    if (reply->isFinished()) {
        result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        result.contentType = reply->rawHeader("Content-Type");
        result.requestIdHeader = reply->rawHeader("X-Request-Id");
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

QString isoTime(const QDateTime &value)
{
    return value.toUTC().toString(Qt::ISODate);
}

QByteArray jsonBody(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QJsonObject findEntry(const QJsonArray &items, const QString &requestId)
{
    for (const QJsonValue &value : items) {
        const QJsonObject item = value.toObject();
        if (item.value(QStringLiteral("requestId")).toString() == requestId)
            return item;
    }
    return QJsonObject();
}

bool isRequiredAuditEntry(const QJsonObject &entry)
{
    static const QStringList required = {
        QStringLiteral("auditId"), QStringLiteral("ts"),     QStringLiteral("tokenId"),
        QStringLiteral("deviceName"), QStringLiteral("role"), QStringLiteral("action"),
        QStringLiteral("target"),   QStringLiteral("result"),
    };
    for (const QString &key : required) {
        if (!entry.contains(key) || !entry.value(key).isString())
            return false;
    }
    const QString auditId = entry.value(QStringLiteral("auditId")).toString();
    const QString role = entry.value(QStringLiteral("role")).toString();
    const QString result = entry.value(QStringLiteral("result")).toString();
    const QDateTime ts =
        QDateTime::fromString(entry.value(QStringLiteral("ts")).toString(), Qt::ISODate);
    if (!auditId.startsWith(QStringLiteral("aud_")))
        return false;
    if (!ts.isValid())
        return false;
    if (role != QLatin1String("lecture") && role != QLatin1String("pilotage")
        && role != QLatin1String("administration"))
        return false;
    if (result != QLatin1String("ok") && result != QLatin1String("failed"))
        return false;
    return true;
}

int lineCount(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return -1;
    int lines = 0;
    while (!file.atEnd()) {
        if (!file.readLine().trimmed().isEmpty())
            ++lines;
    }
    return lines;
}

struct AuditServer {
    QTemporaryDir temp;
    ServiceRegistry registry;
    ApiModule module;
    quint16 port = 0;
    QString adminToken;
    QString adminTokenId;
    QString lectureToken;
    QString lectureTokenId;
    QString pilotageToken;

    ~AuditServer()
    {
        module.stop();
    }

    QString auditDir() const { return temp.filePath(QStringLiteral("audit")); }
    Headers adminHeaders() const { return bearerHeaders(adminToken); }
    Headers lectureHeaders() const { return bearerHeaders(lectureToken); }
    Headers pilotageHeaders() const { return bearerHeaders(pilotageToken); }

    bool start()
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
        QJsonObject storage = root.value(QStringLiteral("storage")).toObject();
        storage.insert(QStringLiteral("tokensFile"),
                       temp.filePath(QStringLiteral("tokens.json")));
        storage.insert(QStringLiteral("auditDir"), auditDir());
        root.insert(QStringLiteral("storage"), storage);
        const QString configPath = temp.filePath(QStringLiteral("api.json"));
        if (!JsonFileStore::writeObject(configPath, root, &error))
            return false;

        Exo::ServiceDescriptor descriptor;
        descriptor.name = QStringLiteral("assistant");
        registry.registerService(descriptor);
        registry.setState(QStringLiteral("assistant"), Exo::ServiceState::Ready);
        module.setServiceRegistry(&registry);
        if (!(module.start(configPath) && module.port() == port))
            return false;

        TokenStore *store = module.tokenStore();
        const TokenStore::IssueResult admin = store->issueToken(
            QStringLiteral("PC admin"), QStringLiteral("desktop"),
            QStringLiteral("administration"), QStringLiteral("desktop-audit"));
        const TokenStore::IssueResult lecture = store->issueToken(
            QStringLiteral("Platine"), QStringLiteral("panel"), QStringLiteral("lecture"),
            QStringLiteral("panel-audit"));
        const TokenStore::IssueResult pilotage = store->issueToken(
            QStringLiteral("Smartphone"), QStringLiteral("mobile"), QStringLiteral("pilotage"),
            QStringLiteral("mobile-audit"));
        if (!admin.ok || !lecture.ok || !pilotage.ok)
            return false;
        adminToken = admin.plainToken;
        adminTokenId = admin.token.tokenId;
        lectureToken = lecture.plainToken;
        lectureTokenId = lecture.token.tokenId;
        pilotageToken = pilotage.plainToken;
        return true;
    }

    HttpResult createCode(const QByteArray &body, const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"),
                           QStringLiteral("/api/v1/pairing-codes"), body, headers);
    }

    HttpResult pairCode(const QByteArray &body, const Headers &headers) const
    {
        return httpRequest(port, QByteArrayLiteral("POST"), QStringLiteral("/api/v1/pair"),
                           body, headers);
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

    HttpResult listAudit(const QString &query, const Headers &headers) const
    {
        QString path = QStringLiteral("/api/v1/audit");
        if (!query.isEmpty())
            path += QStringLiteral("?") + query;
        return httpRequest(port, QByteArrayLiteral("GET"), path, QByteArray(), headers);
    }
};

} // namespace

class TestApiAudit : public QObject
{
    Q_OBJECT

private slots:
    void testEntryAndQuery();
    void testRotation();
    void testSecretsRedacted();
    void testHTTPAuditAndSC06();
};

// Format d'entrée, lecture, filtres et pagination du journal d'audit.
void TestApiAudit::testEntryAndQuery()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    AuditLog log(temp.filePath(QStringLiteral("audit")));
    QCOMPARE(log.directory(), temp.filePath(QStringLiteral("audit")));
    QCOMPARE(log.maxFileBytes(), AuditLog::kDefaultMaxFileBytes);
    QCOMPARE(log.maxFiles(), AuditLog::kDefaultMaxFiles);

    QDateTime fixed = QDateTime::currentDateTimeUtc();
    fixed.setTime(QTime(12, 0, 0));
    log.setClock([&fixed]() { return fixed; });

    AuditLog::Entry entry;
    entry.tokenId = QStringLiteral("tok_abc");
    entry.deviceName = QStringLiteral("PC admin");
    entry.role = QStringLiteral("administration");
    entry.action = QStringLiteral("token.revoke");
    entry.target = QStringLiteral("token:tok_xyz");
    entry.result = QStringLiteral("ok");
    entry.requestId = QStringLiteral("req_123456");
    QString error;
    QVERIFY2(log.record(entry, &error), qPrintable(error));
    QVERIFY(QFileInfo::exists(log.currentFilePath()));

    {
        QFile file(log.currentFilePath());
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QList<QByteArray> lines = file.readAll().split('\n');
        QVERIFY(!lines.isEmpty());
        const QJsonDocument document = QJsonDocument::fromJson(lines.first());
        QVERIFY(document.isObject());
        const QJsonObject stored = document.object();
        QVERIFY(isRequiredAuditEntry(stored));
        QVERIFY(stored.value(QStringLiteral("auditId"))
                    .toString()
                    .startsWith(QStringLiteral("aud_")));
        QCOMPARE(stored.value(QStringLiteral("ts")).toString(), isoTime(fixed));
        QCOMPARE(stored.value(QStringLiteral("tokenId")).toString(), QStringLiteral("tok_abc"));
        QCOMPARE(stored.value(QStringLiteral("deviceName")).toString(),
                 QStringLiteral("PC admin"));
        QCOMPARE(stored.value(QStringLiteral("role")).toString(),
                 QStringLiteral("administration"));
        QCOMPARE(stored.value(QStringLiteral("action")).toString(),
                 QStringLiteral("token.revoke"));
        QCOMPARE(stored.value(QStringLiteral("target")).toString(),
                 QStringLiteral("token:tok_xyz"));
        QCOMPARE(stored.value(QStringLiteral("result")).toString(), QStringLiteral("ok"));
        QCOMPARE(stored.value(QStringLiteral("requestId")).toString(),
                 QStringLiteral("req_123456"));
        QVERIFY(!stored.contains(QStringLiteral("errorCode")));
    }

    fixed = fixed.addSecs(5);
    AuditLog::Entry second;
    second.tokenId = QStringLiteral("tok_other");
    second.deviceName = QStringLiteral("Platine");
    second.role = QStringLiteral("lecture");
    second.action = QStringLiteral("device.pair");
    second.target = QStringLiteral("token:tok_2");
    second.result = QStringLiteral("failed");
    second.requestId = QStringLiteral("req_123457");
    second.errorCode = QStringLiteral("pairing_failed");
    QVERIFY2(log.record(second, &error), qPrintable(error));

    const AuditLog::QueryResult all = log.query();
    QCOMPARE(all.total, 2);
    QCOMPARE(all.items.size(), 2);
    QCOMPARE(all.items.at(0).action, QStringLiteral("device.pair"));
    QCOMPARE(all.items.at(0).errorCode, QStringLiteral("pairing_failed"));
    QCOMPARE(all.items.at(1).action, QStringLiteral("token.revoke"));

    AuditLog::Filter filter;
    filter.tokenId = QStringLiteral("tok_abc");
    const AuditLog::QueryResult byToken = log.query(filter);
    QCOMPARE(byToken.total, 1);
    QCOMPARE(byToken.items.first().action, QStringLiteral("token.revoke"));
    QVERIFY(byToken.items.first().auditId.startsWith(QStringLiteral("aud_")));
    QVERIFY(byToken.items.first().auditId != all.items.at(0).auditId);

    filter = AuditLog::Filter{};
    filter.target = QStringLiteral("token:tok_2");
    QCOMPARE(log.query(filter).total, 1);

    filter = AuditLog::Filter{};
    filter.result = QStringLiteral("failed");
    const AuditLog::QueryResult failed = log.query(filter);
    QCOMPARE(failed.total, 1);
    QCOMPARE(failed.items.first().action, QStringLiteral("device.pair"));

    filter = AuditLog::Filter{};
    filter.from = fixed.addSecs(-1);
    QCOMPARE(log.query(filter).total, 1);
    QCOMPARE(log.query(filter).items.first().action, QStringLiteral("device.pair"));

    filter = AuditLog::Filter{};
    filter.to = fixed.addSecs(-1);
    QCOMPARE(log.query(filter).total, 1);
    QCOMPARE(log.query(filter).items.first().action, QStringLiteral("token.revoke"));

    const AuditLog::QueryResult page1 = log.query(AuditLog::Filter(), 1, 1);
    QCOMPARE(page1.total, 2);
    QCOMPARE(page1.items.size(), 1);
    const QJsonObject page1Json = AuditLog::listToJson(page1);
    QCOMPARE(page1Json.value(QStringLiteral("page")).toInt(), 1);
    QCOMPARE(page1Json.value(QStringLiteral("limit")).toInt(), 1);
    QCOMPARE(page1Json.value(QStringLiteral("total")).toInt(), 2);
    QCOMPARE(page1Json.value(QStringLiteral("nextPage")).toInt(), 2);
    QVERIFY(page1Json.value(QStringLiteral("items")).isArray());
    QVERIFY(isRequiredAuditEntry(page1Json.value(QStringLiteral("items"))
                                     .toArray()
                                     .first()
                                     .toObject()));

    const AuditLog::QueryResult page2 = log.query(AuditLog::Filter(), 2, 1);
    QCOMPARE(page2.items.size(), 1);
    QVERIFY(!AuditLog::listToJson(page2).contains(QStringLiteral("nextPage")));
    const AuditLog::QueryResult page3 = log.query(AuditLog::Filter(), 3, 1);
    QCOMPARE(page3.items.size(), 0);
}

// Rotation par taille et conservation du nombre de fichiers.
void TestApiAudit::testRotation()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString directory = temp.filePath(QStringLiteral("audit"));
    QDateTime fixed = QDateTime::currentDateTimeUtc();
    fixed.setTime(QTime(12, 0, 0));

    auto makeEntry = [](int index) {
        AuditLog::Entry entry;
        entry.tokenId = QStringLiteral("tok_%1").arg(index, 4, 10, QLatin1Char('0'));
        entry.deviceName = QStringLiteral("PC admin");
        entry.role = QStringLiteral("administration");
        entry.action = QStringLiteral("test.action");
        entry.target = QStringLiteral("test:%1").arg(index);
        entry.result = QStringLiteral("ok");
        entry.requestId = QStringLiteral("req_%1").arg(index, 8, 10, QLatin1Char('0'));
        return entry;
    };

    // Mesure la taille d'une ligne d'audit.
    AuditLog probe(directory);
    probe.setClock([&fixed]() { return fixed; });
    QString error;
    QVERIFY2(probe.record(makeEntry(0), &error), qPrintable(error));
    QFile probeFile(probe.currentFilePath());
    QVERIFY(probeFile.open(QIODevice::ReadOnly));
    const qint64 lineSize = probeFile.readLine().size();
    probeFile.close();
    QVERIFY(lineSize > 0);
    QVERIFY(QFile::remove(probe.currentFilePath()));

    AuditLog log(directory);
    log.setClock([&fixed]() { return fixed; });
    log.setRotation(lineSize * 2, 3);
    QCOMPARE(log.maxFileBytes(), lineSize * 2);
    QCOMPARE(log.maxFiles(), 3);

    for (int index = 1; index <= 8; ++index) {
        QVERIFY2(log.record(makeEntry(index), &error), qPrintable(error));
        QFileInfo activeInfo(log.currentFilePath());
        QVERIFY(activeInfo.size() <= lineSize * 2);
    }

    const QDir dir(directory);
    const QStringList files =
        dir.entryList(QStringList() << QStringLiteral("audit*.jsonl"), QDir::Files);
    QCOMPARE(files.size(), 3);
    QVERIFY(files.contains(QStringLiteral("audit.jsonl")));
    QVERIFY(files.contains(QStringLiteral("audit.1.jsonl")));
    QVERIFY(files.contains(QStringLiteral("audit.2.jsonl")));
    QVERIFY(!files.contains(QStringLiteral("audit.3.jsonl")));
    for (const QString &name : files) {
        const QFileInfo info(dir.filePath(name));
        QVERIFY2(info.size() <= lineSize * 2, qPrintable(name));
        QCOMPARE(lineCount(dir.filePath(name)), 2);
    }

    // Fichier actif = entrées 7,8 ; audit.1 = 5,6 ; audit.2 = 3,4.
    QCOMPARE(lineCount(dir.filePath(QStringLiteral("audit.jsonl"))), 2);
    const AuditLog::QueryResult kept = log.query();
    QCOMPARE(kept.total, 6);
    QStringList targets;
    for (const AuditLog::Entry &entry : kept.items)
        targets.append(entry.target);
    QCOMPARE(targets, QStringList({ QStringLiteral("test:8"), QStringLiteral("test:7"),
                                    QStringLiteral("test:6"), QStringLiteral("test:5"),
                                    QStringLiteral("test:4"), QStringLiteral("test:3") }));

    // Une nouvelle entrée déclenche encore la rotation et évince la plus ancienne.
    QVERIFY2(log.record(makeEntry(9), &error), qPrintable(error));
    const AuditLog::QueryResult after = log.query();
    QCOMPARE(after.total, 5);
    targets.clear();
    for (const AuditLog::Entry &entry : after.items)
        targets.append(entry.target);
    QCOMPARE(targets, QStringList({ QStringLiteral("test:9"), QStringLiteral("test:8"),
                                    QStringLiteral("test:7"), QStringLiteral("test:6"),
                                    QStringLiteral("test:5") }));
    const QStringList filesAfter =
        dir.entryList(QStringList() << QStringLiteral("audit*.jsonl"), QDir::Files);
    QCOMPARE(filesAfter.size(), 3);
    QVERIFY(!filesAfter.contains(QStringLiteral("audit.3.jsonl")));
    QVERIFY(QFileInfo(log.currentFilePath()).size() <= lineSize * 2);
}

// Les valeurs qui ressemblent à un jeton, un ticket ou un mot de passe sont masquées.
void TestApiAudit::testSecretsRedacted()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    AuditLog log(temp.filePath(QStringLiteral("audit")));

    AuditLog::Entry entry;
    entry.tokenId = QStringLiteral("tok_audit_ok");
    entry.deviceName = QStringLiteral("Porteur exo_secretTokenValue123");
    entry.role = QStringLiteral("administration");
    entry.action = QStringLiteral("auth.password");
    entry.target = QStringLiteral("password=hunter2; wst_ticket_abcdef12");
    entry.result = QStringLiteral("ok");
    entry.requestId = QStringLiteral("Bearer exo_anotherToken123");
    entry.errorCode = QStringLiteral("secret: topsecret");
    QString error;
    QVERIFY2(log.record(entry, &error), qPrintable(error));

    QFile file(log.currentFilePath());
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray raw = file.readAll();
    file.close();
    QVERIFY(!raw.contains("exo_secretTokenValue123"));
    QVERIFY(!raw.contains("exo_anotherToken123"));
    QVERIFY(!raw.contains("wst_ticket_abcdef12"));
    QVERIFY(!raw.contains("hunter2"));
    QVERIFY(!raw.contains("topsecret"));

    const AuditLog::QueryResult stored = log.query();
    QCOMPARE(stored.total, 1);
    const AuditLog::Entry masked = stored.items.first();
    QVERIFY(masked.deviceName.contains(QStringLiteral("[masqué]")));
    QVERIFY(masked.target.contains(QStringLiteral("[masqué]")));
    QVERIFY(masked.requestId.contains(QStringLiteral("[masqué]")));
    QVERIFY(masked.errorCode.contains(QStringLiteral("[masqué]")));
    QVERIFY(!masked.deviceName.contains(QStringLiteral("exo_")));
    QVERIFY(!masked.target.contains(QStringLiteral("hunter2")));
    QVERIFY(!masked.errorCode.contains(QStringLiteral("topsecret")));

    QCOMPARE(AuditLog::redactSecrets(QStringLiteral("connexion exo_abcdefgh12345")),
             QStringLiteral("connexion [masqué]"));
    QCOMPARE(AuditLog::redactSecrets(QStringLiteral("ticket wst_TicketValue123")),
             QStringLiteral("ticket [masqué]"));
    QCOMPARE(AuditLog::redactSecrets(QStringLiteral("password=secret42")),
             QStringLiteral("[masqué]"));

    // Texte normal conservé tel quel.
    AuditLog::Entry normal;
    normal.tokenId = QStringLiteral("tok_normal");
    normal.deviceName = QStringLiteral("Platine entrée");
    normal.role = QStringLiteral("lecture");
    normal.action = QStringLiteral("device.turnOn");
    normal.target = QStringLiteral("device:salon-lampe-01");
    normal.result = QStringLiteral("ok");
    normal.requestId = QStringLiteral("req_normal");
    QVERIFY2(log.record(normal, &error), qPrintable(error));
    AuditLog::Filter filter;
    filter.target = QStringLiteral("device:salon-lampe-01");
    const AuditLog::QueryResult normalResult = log.query(filter);
    QCOMPARE(normalResult.total, 1);
    QCOMPARE(normalResult.items.first().deviceName, QStringLiteral("Platine entrée"));
    QCOMPARE(normalResult.items.first().action, QStringLiteral("device.turnOn"));
    QCOMPARE(normalResult.items.first().result, QStringLiteral("ok"));
}

// Actions HTTP réelles : une entrée d'audit par action, consultation filtrée
// et test SC-06 (aucun jeton, ticket ni mot de passe dans les journaux).
void TestApiAudit::testHTTPAuditAndSC06()
{
    AuditServer server;
    QVERIFY(server.start());

    QDateTime clockTime = QDateTime::currentDateTimeUtc();
    clockTime.setTime(QTime(12, 0, 0));
    server.module.tokenController()->setClock([&clockTime]() { return clockTime; });

    MessageCapture capture;

    const QJsonObject codeRequest{ { QStringLiteral("role"), QStringLiteral("pilotage") },
                                   { QStringLiteral("deviceNameHint"),
                                     QStringLiteral("Platine entrée") } };
    const HttpResult codeResponse =
        server.createCode(jsonBody(codeRequest),
                          withRequestId(server.adminHeaders(), "req_audit_0001"));
    QCOMPARE(codeResponse.status, 201);
    const QString pairingCode = codeResponse.json.value(QStringLiteral("code")).toString();
    QVERIFY(!pairingCode.isEmpty());

    const QJsonObject pairRequest{ { QStringLiteral("code"), pairingCode },
                                   { QStringLiteral("deviceName"),
                                     QStringLiteral("Platine entrée") },
                                   { QStringLiteral("deviceType"), QStringLiteral("panel") },
                                   { QStringLiteral("deviceId"),
                                     QStringLiteral("platine-audit") } };
    const HttpResult pairResponse =
        server.pairCode(jsonBody(pairRequest), withRequestId(Headers(), "req_audit_0002"));
    QCOMPARE(pairResponse.status, 201);
    const QString pairedToken = pairResponse.json.value(QStringLiteral("token")).toString();
    const QString pairedTokenId = pairResponse.json.value(QStringLiteral("tokenId")).toString();
    QVERIFY(!pairedToken.isEmpty());
    QVERIFY(!pairedTokenId.isEmpty());

    // Code déjà consommé : échec d'appairage.
    const HttpResult replayResponse = server.pairCode(
        jsonBody(pairRequest), withRequestId(Headers(), "req_audit_0003"));
    QCOMPARE(replayResponse.status, 401);

    // Validation refusée : rôle inconnu.
    const HttpResult badCodeResponse =
        server.createCode(jsonBody(QJsonObject{ { QStringLiteral("role"),
                                                 QStringLiteral("root") } }),
                          withRequestId(server.adminHeaders(), "req_audit_0004"));
    QCOMPARE(badCodeResponse.status, 422);

    clockTime = clockTime.addSecs(60);

    const HttpResult patchResponse = server.patchToken(
        pairedTokenId,
        jsonBody(QJsonObject{ { QStringLiteral("role"), QStringLiteral("lecture") },
                              { QStringLiteral("deviceName"),
                                QStringLiteral("Platine entrée 2") } }),
        withRequestId(server.adminHeaders(), "req_audit_0005"));
    QCOMPARE(patchResponse.status, 200);

    const HttpResult deleteResponse = server.deleteToken(
        pairedTokenId, withRequestId(server.adminHeaders(), "req_audit_0006"));
    QCOMPARE(deleteResponse.status, 204);

    const HttpResult notFoundResponse =
        server.patchToken(QStringLiteral("tok_inconnu"),
                          jsonBody(QJsonObject{ { QStringLiteral("role"),
                                                 QStringLiteral("lecture") } }),
                          withRequestId(server.adminHeaders(), "req_audit_0007"));
    QCOMPARE(notFoundResponse.status, 404);

    // Consultation réservée au rôle administration.
    QCOMPARE(server.listAudit(QString(), Headers()).status, 401);
    QCOMPARE(server.listAudit(QString(), server.lectureHeaders()).status, 403);
    QCOMPARE(server.listAudit(QString(), server.pilotageHeaders()).status, 403);

    const HttpResult listResponse = server.listAudit(QString(), server.adminHeaders());
    QCOMPARE(listResponse.status, 200);
    const QJsonArray items = listResponse.json.value(QStringLiteral("items")).toArray();
    QCOMPARE(items.size(), 7);
    QCOMPARE(listResponse.json.value(QStringLiteral("total")).toInt(), 7);
    QCOMPARE(listResponse.json.value(QStringLiteral("page")).toInt(), 1);
    QCOMPARE(listResponse.json.value(QStringLiteral("limit")).toInt(), 50);
    for (const QJsonValue &value : items)
        QVERIFY(isRequiredAuditEntry(value.toObject()));

    const QJsonObject createEntry = findEntry(items, QStringLiteral("req_audit_0001"));
    QVERIFY(!createEntry.isEmpty());
    QCOMPARE(createEntry.value(QStringLiteral("action")).toString(),
             QStringLiteral("pairing.code.create"));
    QCOMPARE(createEntry.value(QStringLiteral("target")).toString(),
             QStringLiteral("pairing:code"));
    QCOMPARE(createEntry.value(QStringLiteral("result")).toString(), QStringLiteral("ok"));
    QCOMPARE(createEntry.value(QStringLiteral("tokenId")).toString(), server.adminTokenId);
    QCOMPARE(createEntry.value(QStringLiteral("deviceName")).toString(),
             QStringLiteral("PC admin"));
    QCOMPARE(createEntry.value(QStringLiteral("role")).toString(),
             QStringLiteral("administration"));

    const QJsonObject pairEntry = findEntry(items, QStringLiteral("req_audit_0002"));
    QVERIFY(!pairEntry.isEmpty());
    QCOMPARE(pairEntry.value(QStringLiteral("action")).toString(),
             QStringLiteral("device.pair"));
    QCOMPARE(pairEntry.value(QStringLiteral("target")).toString(),
             QStringLiteral("token:") + pairedTokenId);
    QCOMPARE(pairEntry.value(QStringLiteral("result")).toString(), QStringLiteral("ok"));
    QCOMPARE(pairEntry.value(QStringLiteral("tokenId")).toString(), pairedTokenId);
    QCOMPARE(pairEntry.value(QStringLiteral("deviceName")).toString(),
             QStringLiteral("Platine entrée"));
    QCOMPARE(pairEntry.value(QStringLiteral("role")).toString(), QStringLiteral("pilotage"));

    const QJsonObject replayEntry = findEntry(items, QStringLiteral("req_audit_0003"));
    QVERIFY(!replayEntry.isEmpty());
    QCOMPARE(replayEntry.value(QStringLiteral("action")).toString(),
             QStringLiteral("device.pair"));
    QCOMPARE(replayEntry.value(QStringLiteral("result")).toString(), QStringLiteral("failed"));
    QCOMPARE(replayEntry.value(QStringLiteral("errorCode")).toString(),
             QStringLiteral("pairing_failed"));
    QCOMPARE(replayEntry.value(QStringLiteral("target")).toString(),
             QStringLiteral("pairing:code"));

    const QJsonObject badCodeEntry = findEntry(items, QStringLiteral("req_audit_0004"));
    QVERIFY(!badCodeEntry.isEmpty());
    QCOMPARE(badCodeEntry.value(QStringLiteral("action")).toString(),
             QStringLiteral("pairing.code.create"));
    QCOMPARE(badCodeEntry.value(QStringLiteral("result")).toString(), QStringLiteral("failed"));
    QCOMPARE(badCodeEntry.value(QStringLiteral("errorCode")).toString(),
             QStringLiteral("validation_failed"));
    QCOMPARE(badCodeEntry.value(QStringLiteral("tokenId")).toString(), server.adminTokenId);

    const QJsonObject patchEntry = findEntry(items, QStringLiteral("req_audit_0005"));
    QVERIFY(!patchEntry.isEmpty());
    QCOMPARE(patchEntry.value(QStringLiteral("action")).toString(),
             QStringLiteral("token.update"));
    QCOMPARE(patchEntry.value(QStringLiteral("target")).toString(),
             QStringLiteral("token:") + pairedTokenId);
    QCOMPARE(patchEntry.value(QStringLiteral("result")).toString(), QStringLiteral("ok"));

    const QJsonObject deleteEntry = findEntry(items, QStringLiteral("req_audit_0006"));
    QVERIFY(!deleteEntry.isEmpty());
    QCOMPARE(deleteEntry.value(QStringLiteral("action")).toString(),
             QStringLiteral("token.revoke"));
    QCOMPARE(deleteEntry.value(QStringLiteral("target")).toString(),
             QStringLiteral("token:") + pairedTokenId);
    QCOMPARE(deleteEntry.value(QStringLiteral("result")).toString(), QStringLiteral("ok"));

    const QJsonObject notFoundEntry = findEntry(items, QStringLiteral("req_audit_0007"));
    QVERIFY(!notFoundEntry.isEmpty());
    QCOMPARE(notFoundEntry.value(QStringLiteral("action")).toString(),
             QStringLiteral("token.update"));
    QCOMPARE(notFoundEntry.value(QStringLiteral("target")).toString(),
             QStringLiteral("token:tok_inconnu"));
    QCOMPARE(notFoundEntry.value(QStringLiteral("result")).toString(), QStringLiteral("failed"));
    QCOMPARE(notFoundEntry.value(QStringLiteral("errorCode")).toString(),
             QStringLiteral("not_found"));

    // Filtres.
    const HttpResult failedList =
        server.listAudit(QStringLiteral("result=failed"), server.adminHeaders());
    QCOMPARE(failedList.status, 200);
    QCOMPARE(failedList.json.value(QStringLiteral("total")).toInt(), 3);
    for (const QJsonValue &value :
         failedList.json.value(QStringLiteral("items")).toArray()) {
        QCOMPARE(value.toObject().value(QStringLiteral("result")).toString(),
                 QStringLiteral("failed"));
    }

    const HttpResult adminList = server.listAudit(QStringLiteral("tokenId=") + server.adminTokenId,
                                                  server.adminHeaders());
    QCOMPARE(adminList.status, 200);
    QCOMPARE(adminList.json.value(QStringLiteral("total")).toInt(), 5);

    const HttpResult targetList =
        server.listAudit(QStringLiteral("target=token:") + pairedTokenId, server.adminHeaders());
    QCOMPARE(targetList.status, 200);
    QCOMPARE(targetList.json.value(QStringLiteral("total")).toInt(), 3);

    const QString from = isoTime(clockTime.addSecs(-30));
    const HttpResult fromList =
        server.listAudit(QStringLiteral("from=") + from, server.adminHeaders());
    QCOMPARE(fromList.status, 200);
    QCOMPARE(fromList.json.value(QStringLiteral("total")).toInt(), 3);

    const HttpResult toList = server.listAudit(
        QStringLiteral("to=") + from, server.adminHeaders());
    QCOMPARE(toList.status, 200);
    QCOMPARE(toList.json.value(QStringLiteral("total")).toInt(), 4);

    // Paramètres encodés (%3A) : mêmes résultats qu'avec les deux-points bruts.
    const HttpResult encodedTargetList =
        server.listAudit(QStringLiteral("target=token%3A") + pairedTokenId,
                         server.adminHeaders());
    QCOMPARE(encodedTargetList.status, 200);
    QCOMPARE(encodedTargetList.json.value(QStringLiteral("total")).toInt(), 3);

    QString encodedFrom = from;
    encodedFrom.replace(QLatin1Char(':'), QStringLiteral("%3A"));
    const HttpResult encodedFromList =
        server.listAudit(QStringLiteral("from=") + encodedFrom, server.adminHeaders());
    QCOMPARE(encodedFromList.status, 200);
    QCOMPARE(encodedFromList.json.value(QStringLiteral("total")).toInt(), 3);

    // Pagination.
    const HttpResult pageOne =
        server.listAudit(QStringLiteral("page=1&limit=2"), server.adminHeaders());
    QCOMPARE(pageOne.status, 200);
    QCOMPARE(pageOne.json.value(QStringLiteral("items")).toArray().size(), 2);
    QCOMPARE(pageOne.json.value(QStringLiteral("nextPage")).toInt(), 2);
    QCOMPARE(pageOne.json.value(QStringLiteral("total")).toInt(), 7);
    const HttpResult pageFour =
        server.listAudit(QStringLiteral("page=4&limit=2"), server.adminHeaders());
    QCOMPARE(pageFour.status, 200);
    QCOMPARE(pageFour.json.value(QStringLiteral("items")).toArray().size(), 1);
    QVERIFY(!pageFour.json.contains(QStringLiteral("nextPage")));
    const HttpResult pageFive =
        server.listAudit(QStringLiteral("page=5&limit=2"), server.adminHeaders());
    QCOMPARE(pageFive.status, 200);
    QCOMPARE(pageFive.json.value(QStringLiteral("items")).toArray().size(), 0);

    // Paramètres invalides.
    const HttpResult badFrom =
        server.listAudit(QStringLiteral("from=pas-une-date"), server.adminHeaders());
    QCOMPARE(badFrom.status, 422);
    QCOMPARE(errorCode(badFrom.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(badFrom.json).contains(QStringLiteral("from")));
    const HttpResult badResult =
        server.listAudit(QStringLiteral("result=inconnu"), server.adminHeaders());
    QCOMPARE(badResult.status, 422);
    QCOMPARE(errorCode(badResult.json), QStringLiteral("validation_failed"));
    QVERIFY(errorDetails(badResult.json).contains(QStringLiteral("result")));
    const HttpResult badLimit =
        server.listAudit(QStringLiteral("limit=201"), server.adminHeaders());
    QCOMPARE(badLimit.status, 422);
    QVERIFY(errorDetails(badLimit.json).contains(QStringLiteral("limit")));
    const HttpResult badPage =
        server.listAudit(QStringLiteral("page=0"), server.adminHeaders());
    QCOMPARE(badPage.status, 422);
    QVERIFY(errorDetails(badPage.json).contains(QStringLiteral("page")));

    // Auto-contrôle SC-06 : un ticket ou un mot de passe passé par erreur
    // est masqué par le journal d'audit.
    AuditLog::Entry injected;
    injected.tokenId = QStringLiteral("tok_x");
    injected.deviceName = QStringLiteral("Caméra");
    injected.role = QStringLiteral("administration");
    injected.action = QStringLiteral("test.secret");
    injected.target =
        QStringLiteral("wst_ticket123456 password=cameraSecret99");
    injected.result = QStringLiteral("ok");
    injected.requestId = QStringLiteral("req_secret_test");
    QVERIFY(server.module.auditLog()->record(injected));

    // SC-06 : aucun jeton, ticket, mot de passe ni secret dans les
    // fichiers d'audit et les journaux applicatifs.
    const QDir auditDir(server.auditDir());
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

    const QString logsText = capture.messages.join(QLatin1Char('\n'));
    const QStringList forbiddenSecrets = {
        server.adminToken,
        server.lectureToken,
        server.pilotageToken,
        pairedToken,
        pairingCode,
        QStringLiteral("wst_ticket123456"),
        QStringLiteral("cameraSecret99"),
    };
    for (const QString &secret : forbiddenSecrets) {
        QVERIFY(!secret.isEmpty());
        QVERIFY2(!allAuditRaw.contains(secret), "Secret trouvé dans le journal d'audit");
        QVERIFY2(!logsText.contains(secret), "Secret trouvé dans les journaux");
    }

    static const QRegularExpression tokenPattern(QStringLiteral("exo_[A-Za-z0-9_-]{8,}"));
    static const QRegularExpression ticketPattern(QStringLiteral("wst_[A-Za-z0-9_-]{8,}"));
    static const QRegularExpression passwordPattern(
        QStringLiteral("(?i)(?:password|passwd|pwd|mot de passe|secret)\\s*[:=]\\s*\\S+"));
    QVERIFY(!tokenPattern.match(allAuditRaw).hasMatch());
    QVERIFY(!ticketPattern.match(allAuditRaw).hasMatch());
    QVERIFY(!passwordPattern.match(allAuditRaw).hasMatch());
    QVERIFY(!tokenPattern.match(logsText).hasMatch());
    QVERIFY(!ticketPattern.match(logsText).hasMatch());
    QVERIFY(!passwordPattern.match(logsText).hasMatch());
}

QTEST_MAIN(TestApiAudit)
#include "test_api_audit.moc"
