#include "PairingService.h"
#include "RateLimiter.h"
#include "TokenStore.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest/QtTest>

// ═══════════════════════════════════════════════════════
//  test_api_tokens — T-07 : jetons, appairage, débit
//  Cas JT-01 à JT-07 et JT-14 du cahier de tests API v1.
//  Les cas portent sur les services (TokenStore, PairingService,
//  RateLimiter). L'exposition HTTP est faite en T-08 et T-09.
// ═══════════════════════════════════════════════════════

namespace {

const QDateTime kNow =
    QDateTime::fromString(QStringLiteral("2026-12-21T08:00:00Z"), Qt::ISODate).toUTC();

QStringList *gCaptured = nullptr;

void captureMessage(QtMsgType, const QMessageLogContext &, const QString &message)
{
    if (gCaptured)
        gCaptured->append(message);
}

struct Fixture {
    QTemporaryDir dir;
    TokenStore store;
    PairingService pairing;

    Fixture()
        : store(dir.filePath(QStringLiteral("tokens.json")))
        , pairing(&store)
    {
    }

    bool isValid() const { return dir.isValid(); }
};

bool isSixDigits(const QString &code)
{
    static const QRegularExpression pattern(QStringLiteral("^[0-9]{6}$"));
    return pattern.match(code).hasMatch();
}

QString readRawFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QString();
    return QString::fromUtf8(file.readAll());
}

} // namespace

class TestApiTokens : public QObject
{
    Q_OBJECT

private slots:
    void testRateLimiter();
    void testTokenGenerationAndHash();
    void testJT01CreateCode();
    void testJT02CreateCodeRequiresAdministration();
    void testJT03PairMobile();
    void testJT04ReplayCode();
    void testJT05ExpiredCode();
    void testJT06FailureLimit();
    void testJT07ListWithoutTokenValue();
    void testJT14NoSecretInLogsOrDisk();
    void testRevokeDisableUpdate();
    void testPersistenceReload();
    void testRoleHierarchy();
};

// RateLimiter : fenêtre glissante, probe, consume, record, reset.
void TestApiTokens::testRateLimiter()
{
    RateLimiter limiter(3, 60000);
    QCOMPARE(limiter.maxEvents(), 3);
    QCOMPARE(limiter.windowMs(), 60000);

    QVERIFY(limiter.consume(QStringLiteral("dev-a"), kNow).allowed);
    QVERIFY(limiter.consume(QStringLiteral("dev-a"), kNow).allowed);
    QVERIFY(limiter.consume(QStringLiteral("dev-a"), kNow).allowed);
    QCOMPARE(limiter.count(QStringLiteral("dev-a"), kNow), 3);

    const RateLimiter::Decision blocked = limiter.probe(QStringLiteral("dev-a"), kNow);
    QCOMPARE(blocked.allowed, false);
    QCOMPARE(blocked.retryAfterSeconds, 60);
    const RateLimiter::Decision refused = limiter.consume(QStringLiteral("dev-a"), kNow);
    QCOMPARE(refused.allowed, false);
    QCOMPARE(limiter.count(QStringLiteral("dev-a"), kNow), 3);

    // Une autre clé n'est pas touchée.
    QVERIFY(limiter.consume(QStringLiteral("dev-b"), kNow).allowed);
    QCOMPARE(limiter.count(QStringLiteral("dev-b"), kNow), 1);

    // À mi-fenêtre, le délai restant est réduit.
    const RateLimiter::Decision half = limiter.probe(QStringLiteral("dev-a"), kNow.addSecs(30));
    QCOMPARE(half.allowed, false);
    QCOMPARE(half.retryAfterSeconds, 30);

    // Après la fenêtre, une nouvelle tentative passe.
    QVERIFY(limiter.consume(QStringLiteral("dev-a"), kNow.addSecs(60)).allowed);
    QCOMPARE(limiter.count(QStringLiteral("dev-a"), kNow.addSecs(60)), 1);

    // record enregistre même au-delà de la limite ; reset libère la clé.
    RateLimiter failures(2, 300000);
    failures.record(QStringLiteral("pair"), kNow);
    failures.record(QStringLiteral("pair"), kNow.addSecs(10));
    const RateLimiter::Decision stop = failures.probe(QStringLiteral("pair"), kNow.addSecs(10));
    QCOMPARE(stop.allowed, false);
    QCOMPARE(stop.retryAfterSeconds, 290);
    failures.reset(QStringLiteral("pair"));
    QVERIFY(failures.probe(QStringLiteral("pair"), kNow.addSecs(10)).allowed);

    QCOMPARE(RateLimiter::secondsUntilRetry(1), 1);
    QCOMPARE(RateLimiter::secondsUntilRetry(1001), 2);
    QCOMPARE(RateLimiter::secondsUntilRetry(0), 0);
}

// Jeton : 256 bits aléatoires en base64url, empreinte SHA-256.
void TestApiTokens::testTokenGenerationAndHash()
{
    const QString first = TokenStore::generateToken();
    const QString second = TokenStore::generateToken();
    QVERIFY(first.startsWith(QStringLiteral("exo_")));
    QVERIFY(second.startsWith(QStringLiteral("exo_")));
    QVERIFY(first != second);

    const QByteArray encoded = first.mid(4).toLatin1();
    const QByteArray bytes =
        QByteArray::fromBase64(encoded, QByteArray::Base64UrlEncoding
                                            | QByteArray::OmitTrailingEquals);
    QCOMPARE(bytes.size(), TokenStore::kTokenBytes);
    QCOMPARE(bytes.size() * 8, 256);
    QVERIFY(!first.contains(QLatin1Char('=')));

    const QString expected = QString::fromLatin1(
        QCryptographicHash::hash(first.toUtf8(), QCryptographicHash::Sha256).toHex());
    QCOMPARE(TokenStore::hashToken(first), expected);
    QCOMPARE(expected.size(), 64);

    const QString tokenId = TokenStore::generateTokenId();
    QVERIFY(tokenId.startsWith(QStringLiteral("tok_")));
    QCOMPARE(tokenId.size(), 20);
    QVERIFY(TokenStore::generateTokenId() != tokenId);
}

// JT-01 : code à 6 chiffres, rôle, expiration à +5 min.
void TestApiTokens::testJT01CreateCode()
{
    Fixture fx;
    QVERIFY(fx.isValid());

    const PairingService::CodeResult result =
        fx.pairing.createCode(QStringLiteral("pilotage"), QStringLiteral("Platine entrée"), kNow);
    QVERIFY(result.ok);
    QCOMPARE(result.httpStatus, 201);
    QVERIFY2(isSixDigits(result.pairingCode.code), qPrintable(result.pairingCode.code));
    QCOMPARE(result.pairingCode.role, QStringLiteral("pilotage"));
    QCOMPARE(result.pairingCode.expiresAt, kNow.addSecs(300));
    QCOMPARE(result.pairingCode.expiresAt.toString(Qt::ISODate),
             QStringLiteral("2026-12-21T08:05:00Z"));

    const QJsonObject json = result.pairingCode.toJson();
    QCOMPARE(json.size(), 3);
    QCOMPARE(json.value(QStringLiteral("code")).toString(), result.pairingCode.code);
    QCOMPARE(json.value(QStringLiteral("role")).toString(), QStringLiteral("pilotage"));
    QCOMPARE(json.value(QStringLiteral("expiresAt")).toString(),
             QStringLiteral("2026-12-21T08:05:00Z"));

    // Un code actif est compté, un code expiré ne l'est plus.
    QCOMPARE(fx.pairing.activeCodeCount(kNow), 1);
    QCOMPARE(fx.pairing.activeCodeCount(kNow.addSecs(301)), 0);

    // Rôle inconnu : 422 validation_failed.
    const PairingService::CodeResult badRole =
        fx.pairing.createCode(QStringLiteral("root"), QString(), kNow);
    QCOMPARE(badRole.ok, false);
    QCOMPARE(badRole.httpStatus, 422);
    QCOMPARE(badRole.errorCode, QStringLiteral("validation_failed"));

    // Nom trop long : 422 validation_failed.
    const PairingService::CodeResult badHint = fx.pairing.createCode(
        QStringLiteral("lecture"), QString(81, QLatin1Char('a')), kNow);
    QCOMPARE(badHint.httpStatus, 422);
    QCOMPARE(badHint.errorCode, QStringLiteral("validation_failed"));
}

// JT-02 : créer un code exige le rôle administration.
void TestApiTokens::testJT02CreateCodeRequiresAdministration()
{
    Fixture fx;
    QVERIFY(fx.isValid());

    const TokenStore::IssueResult admin =
        fx.store.issueToken(QStringLiteral("PC admin"), QStringLiteral("desktop"),
                            QStringLiteral("administration"), QString(), kNow);
    const TokenStore::IssueResult pilotage =
        fx.store.issueToken(QStringLiteral("Smartphone"), QStringLiteral("mobile"),
                            QStringLiteral("pilotage"), QString(), kNow);
    const TokenStore::IssueResult lecture =
        fx.store.issueToken(QStringLiteral("Platine"), QStringLiteral("panel"),
                            QStringLiteral("lecture"), QString(), kNow);
    QVERIFY(admin.ok && pilotage.ok && lecture.ok);

    // Seul administration obtient Allowed ; lecture et pilotage : Forbidden.
    QCOMPARE(fx.store.authorize(admin.plainToken, QStringLiteral("administration"), kNow).status,
             TokenStore::AuthStatus::Allowed);
    QCOMPARE(fx.store.authorize(pilotage.plainToken, QStringLiteral("administration"), kNow).status,
             TokenStore::AuthStatus::Forbidden);
    QCOMPARE(fx.store.authorize(lecture.plainToken, QStringLiteral("administration"), kNow).status,
             TokenStore::AuthStatus::Forbidden);
    QCOMPARE(fx.store.authorize(QStringLiteral("exo_inconnu"), QStringLiteral("administration"),
                                kNow).status,
             TokenStore::AuthStatus::Unauthorized);
    QCOMPARE(fx.store.authorize(QString(), QStringLiteral("administration"), kNow).status,
             TokenStore::AuthStatus::Unauthorized);
}

// JT-03 : appairer un téléphone avec un code valide.
void TestApiTokens::testJT03PairMobile()
{
    Fixture fx;
    QVERIFY(fx.isValid());

    const PairingService::CodeResult code =
        fx.pairing.createCode(QStringLiteral("pilotage"), QStringLiteral("Smartphone"), kNow);
    QVERIFY(code.ok);

    const PairingService::PairResult paired =
        fx.pairing.pair(code.pairingCode.code, QStringLiteral("Smartphone"),
                        QStringLiteral("mobile"), QStringLiteral("tel-01"),
                        QStringLiteral("client-a"), kNow.addSecs(5));
    QVERIFY2(paired.ok, qPrintable(paired.message));
    QCOMPARE(paired.httpStatus, 201);
    QVERIFY(paired.plainToken.startsWith(QStringLiteral("exo_")));
    QVERIFY(!paired.token.tokenId.isEmpty());
    QCOMPARE(paired.token.deviceName, QStringLiteral("Smartphone"));
    QCOMPARE(paired.token.deviceType, QStringLiteral("mobile"));
    QCOMPARE(paired.token.deviceId, QStringLiteral("tel-01"));
    QCOMPARE(paired.token.role, QStringLiteral("pilotage"));
    QCOMPARE(paired.token.createdAt, kNow.addSecs(5));
    QCOMPARE(paired.token.expiresAt, kNow.addSecs(5).addYears(1));
    QCOMPARE(paired.token.enabled, true);

    // Le jeton en clair est valide et seule l'empreinte est stockée.
    QCOMPARE(fx.store.size(), 1);
    QVERIFY(fx.store.verify(paired.plainToken, kNow.addSecs(5)).allowed());
    QCOMPARE(fx.store.tokens().first().tokenHash, TokenStore::hashToken(paired.plainToken));
    QVERIFY(fx.store.tokens().first().tokenHash != paired.plainToken);

    // Le code est retiré du service après usage.
    QCOMPARE(fx.pairing.activeCodeCount(kNow.addSecs(5)), 0);

    // Champs absents ou invalides : 422 validation_failed.
    const PairingService::PairResult badType =
        fx.pairing.pair(code.pairingCode.code, QStringLiteral("X"), QStringLiteral("watch"),
                        QString(), QStringLiteral("client-b"), kNow);
    QCOMPARE(badType.httpStatus, 422);
    QCOMPARE(badType.errorCode, QStringLiteral("validation_failed"));
    const PairingService::PairResult badCode =
        fx.pairing.pair(QStringLiteral("12345"), QStringLiteral("X"), QStringLiteral("mobile"),
                        QString(), QStringLiteral("client-b"), kNow);
    QCOMPARE(badCode.httpStatus, 422);
    QCOMPARE(badCode.errorCode, QStringLiteral("validation_failed"));
    const PairingService::PairResult badName =
        fx.pairing.pair(code.pairingCode.code, QString(), QStringLiteral("mobile"),
                        QString(), QStringLiteral("client-b"), kNow);
    QCOMPARE(badName.httpStatus, 422);
}

// JT-04 : rejouer le même code d'appairage donne 401, aucun second jeton.
void TestApiTokens::testJT04ReplayCode()
{
    Fixture fx;
    QVERIFY(fx.isValid());

    const PairingService::CodeResult code =
        fx.pairing.createCode(QStringLiteral("lecture"), QString(), kNow);
    const PairingService::PairResult first =
        fx.pairing.pair(code.pairingCode.code, QStringLiteral("Tablette"),
                        QStringLiteral("mobile"), QString(), QStringLiteral("client-a"), kNow);
    QVERIFY(first.ok);
    QCOMPARE(fx.store.size(), 1);

    const PairingService::PairResult replay =
        fx.pairing.pair(code.pairingCode.code, QStringLiteral("Tablette"),
                        QStringLiteral("mobile"), QString(), QStringLiteral("client-a"), kNow);
    QCOMPARE(replay.ok, false);
    QCOMPARE(replay.httpStatus, 401);
    QCOMPARE(replay.errorCode, QStringLiteral("pairing_failed"));
    QVERIFY(replay.plainToken.isEmpty());
    QCOMPARE(fx.store.size(), 1);
}

// JT-05 : code expiré après 5 minutes -> 401, message clair.
void TestApiTokens::testJT05ExpiredCode()
{
    Fixture fx;
    QVERIFY(fx.isValid());

    const PairingService::CodeResult code =
        fx.pairing.createCode(QStringLiteral("pilotage"), QString(), kNow);
    QVERIFY(code.ok);

    const PairingService::PairResult expired =
        fx.pairing.pair(code.pairingCode.code, QStringLiteral("Smartphone"),
                        QStringLiteral("mobile"), QString(), QStringLiteral("client-a"),
                        kNow.addSecs(301));
    QCOMPARE(expired.ok, false);
    QCOMPARE(expired.httpStatus, 401);
    QCOMPARE(expired.errorCode, QStringLiteral("pairing_failed"));
    QVERIFY2(expired.message.contains(QStringLiteral("expir"), Qt::CaseInsensitive),
             qPrintable(expired.message));
    QVERIFY(expired.plainToken.isEmpty());
    QCOMPARE(fx.store.size(), 0);

    // Le code expiré est consommé : un second essai donne "inconnu".
    const PairingService::PairResult again =
        fx.pairing.pair(code.pairingCode.code, QStringLiteral("Smartphone"),
                        QStringLiteral("mobile"), QString(), QStringLiteral("client-b"),
                        kNow.addSecs(301));
    QCOMPARE(again.httpStatus, 401);
    QCOMPARE(again.errorCode, QStringLiteral("pairing_failed"));
    QVERIFY(again.message.contains(QStringLiteral("inconnu")));
}

// JT-06 : 5 échecs en moins de 5 min, puis 6e essai -> 429 avec délai.
void TestApiTokens::testJT06FailureLimit()
{
    Fixture fx;
    QVERIFY(fx.isValid());
    QCOMPARE(fx.pairing.failureLimit(), 5);
    QCOMPARE(fx.pairing.failureWindowMs(), 5 * 60 * 1000);

    const PairingService::CodeResult code =
        fx.pairing.createCode(QStringLiteral("pilotage"), QString(), kNow);
    QVERIFY(code.ok);

    QString wrong = QStringLiteral("000000");
    if (wrong == code.pairingCode.code)
        wrong = QStringLiteral("000001");

    for (int attempt = 1; attempt <= 5; ++attempt) {
        const PairingService::PairResult failed =
            fx.pairing.pair(wrong, QStringLiteral("Intrus"), QStringLiteral("mobile"), QString(),
                            QStringLiteral("client-x"), kNow.addSecs(attempt));
        QCOMPARE(failed.httpStatus, 401);
        QCOMPARE(failed.errorCode, QStringLiteral("pairing_failed"));
    }

    // 6e essai, même avec un code valide : 429 rate_limited + retryAfter.
    const PairingService::PairResult blocked =
        fx.pairing.pair(code.pairingCode.code, QStringLiteral("Smartphone"),
                        QStringLiteral("mobile"), QString(), QStringLiteral("client-x"),
                        kNow.addSecs(6));
    QCOMPARE(blocked.ok, false);
    QCOMPARE(blocked.httpStatus, 429);
    QCOMPARE(blocked.errorCode, QStringLiteral("rate_limited"));
    QVERIFY(blocked.retryAfterSeconds > 0);
    QVERIFY(blocked.retryAfterSeconds <= 300);
    QCOMPARE(blocked.retryAfterSeconds, 295);
    QVERIFY(blocked.plainToken.isEmpty());
    QCOMPARE(fx.store.size(), 0);

    // Un autre client n'est pas bloqué par les échecs de client-x.
    const PairingService::PairResult otherClient =
        fx.pairing.pair(code.pairingCode.code, QStringLiteral("Smartphone"),
                        QStringLiteral("mobile"), QString(), QStringLiteral("client-y"),
                        kNow.addSecs(6));
    QVERIFY2(otherClient.ok, qPrintable(otherClient.message));
    QCOMPARE(fx.store.size(), 1);

    // Après la fenêtre de 5 minutes, le client-x peut de nouveau appairer.
    const QDateTime later = kNow.addSecs(302);
    const PairingService::CodeResult freshCode =
        fx.pairing.createCode(QStringLiteral("lecture"), QString(), later);
    QVERIFY(freshCode.ok);
    const PairingService::PairResult retry =
        fx.pairing.pair(freshCode.pairingCode.code, QStringLiteral("Smartphone"),
                        QStringLiteral("mobile"), QString(), QStringLiteral("client-x"), later);
    QVERIFY2(retry.ok, qPrintable(retry.message));
    QCOMPARE(fx.store.size(), 2);
}

// JT-07 : la liste des jetons ne contient aucune valeur de jeton.
void TestApiTokens::testJT07ListWithoutTokenValue()
{
    Fixture fx;
    QVERIFY(fx.isValid());

    const TokenStore::IssueResult first =
        fx.store.issueToken(QStringLiteral("Platine entrée"), QStringLiteral("panel"),
                            QStringLiteral("pilotage"), QString(), kNow);
    const TokenStore::IssueResult second =
        fx.store.issueToken(QStringLiteral("Smartphone administration"), QStringLiteral("mobile"),
                            QStringLiteral("administration"), QString(), kNow.addSecs(60));
    QVERIFY(first.ok && second.ok);

    const TokenStore::ListResult list = fx.store.listTokens(1, 50);
    QCOMPARE(list.page, 1);
    QCOMPARE(list.limit, 50);
    QCOMPARE(list.total, 2);
    QCOMPARE(list.items.size(), 2);

    const QJsonObject body = TokenStore::listToJson(list);
    QCOMPARE(body.value(QStringLiteral("page")).toInt(), 1);
    QCOMPARE(body.value(QStringLiteral("limit")).toInt(), 50);
    QCOMPARE(body.value(QStringLiteral("total")).toInt(), 2);
    QVERIFY(!body.contains(QStringLiteral("nextPage")));

    const QJsonArray items = body.value(QStringLiteral("items")).toArray();
    QCOMPARE(items.size(), 2);
    for (const QJsonValue &value : items) {
        const QJsonObject item = value.toObject();
        QVERIFY(!item.value(QStringLiteral("tokenId")).toString().isEmpty());
        QVERIFY(!item.contains(QStringLiteral("token")));
        QVERIFY(!item.contains(QStringLiteral("tokenHash")));
        QVERIFY(!item.contains(QStringLiteral("hash")));
        QVERIFY(!item.contains(QStringLiteral("plainToken")));
        const QStringList keys = item.keys();
        for (const QString &key : keys) {
            QVERIFY2(key == QLatin1String("tokenId") || key == QLatin1String("deviceName")
                         || key == QLatin1String("deviceType") || key == QLatin1String("role")
                         || key == QLatin1String("createdAt") || key == QLatin1String("lastUsedAt")
                         || key == QLatin1String("expiresAt") || key == QLatin1String("enabled"),
                     qPrintable(key));
        }
    }
    QCOMPARE(items.at(0).toObject().value(QStringLiteral("tokenId")).toString(),
             first.token.tokenId);
    QCOMPARE(items.at(1).toObject().value(QStringLiteral("tokenId")).toString(),
             second.token.tokenId);

    // Le JSON sérialisé ne contient ni jeton en clair ni empreinte.
    const QString raw = QString::fromUtf8(QJsonDocument(body).toJson(QJsonDocument::Compact));
    QVERIFY(!raw.contains(first.plainToken));
    QVERIFY(!raw.contains(second.plainToken));
    QVERIFY(!raw.contains(first.token.tokenHash));
    QVERIFY(!raw.contains(second.token.tokenHash));
    QVERIFY(raw.contains(first.token.tokenId));

    // Pagination : limit 1 -> nextPage 2, puis dernier élément.
    const TokenStore::ListResult page1 = fx.store.listTokens(1, 1);
    QCOMPARE(page1.items.size(), 1);
    const QJsonObject page1Json = TokenStore::listToJson(page1);
    QCOMPARE(page1Json.value(QStringLiteral("nextPage")).toInt(), 2);
    const TokenStore::ListResult page2 = fx.store.listTokens(2, 1);
    QCOMPARE(page2.items.size(), 1);
    QVERIFY(!TokenStore::listToJson(page2).contains(QStringLiteral("nextPage")));
    const TokenStore::ListResult page3 = fx.store.listTokens(3, 1);
    QCOMPARE(page3.items.size(), 0);
}

// JT-14 : le code et le jeton n'apparaissent jamais en clair dans les
// journaux ni dans le fichier des jetons.
void TestApiTokens::testJT14NoSecretInLogsOrDisk()
{
    Fixture fx;
    QVERIFY(fx.isValid());

    QStringList messages;
    gCaptured = &messages;
    QtMessageHandler previous = qInstallMessageHandler(captureMessage);

    const PairingService::CodeResult code =
        fx.pairing.createCode(QStringLiteral("pilotage"), QStringLiteral("Platine entrée"), kNow);
    QVERIFY(code.ok);
    const PairingService::PairResult paired =
        fx.pairing.pair(code.pairingCode.code, QStringLiteral("Platine entrée"),
                        QStringLiteral("panel"), QStringLiteral("platine-entree"),
                        QStringLiteral("client-a"), kNow);
    // Un échec est aussi journalisé, sans le code essayé.
    fx.pairing.pair(QStringLiteral("999999"), QStringLiteral("Intrus"),
                    QStringLiteral("mobile"), QString(), QStringLiteral("client-b"), kNow);

    qInstallMessageHandler(previous);
    gCaptured = nullptr;

    QVERIFY(paired.ok);
    const QString codeValue = code.pairingCode.code;
    const QString plainToken = paired.plainToken;

    // Journaux : ni le code, ni le jeton en clair.
    const QString logs = messages.join(QLatin1Char('\n'));
    QVERIFY(!logs.isEmpty());
    QVERIFY2(!logs.contains(codeValue), "Code d'appairage trouvé dans un journal");
    QVERIFY2(!logs.contains(plainToken), "Jeton en clair trouvé dans un journal");

    // Fichier des jetons : empreinte seulement.
    QFile file(fx.store.filePath());
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray disk = file.readAll();
    file.close();
    QVERIFY(!disk.isEmpty());
    QVERIFY2(!disk.contains(plainToken.toUtf8()), "Jeton en clair trouvé sur disque");
    QVERIFY2(!disk.contains(codeValue.toUtf8()), "Code d'appairage trouvé sur disque");
    QVERIFY(!disk.contains("\"token\""));
    QVERIFY2(disk.contains("\"tokenHash\""), "Empreinte absente du fichier");
    QVERIFY(disk.contains(TokenStore::hashToken(plainToken).toUtf8()));
}

// Rôles, désactivation, expiration et révocation (base de JT-08 à JT-10).
void TestApiTokens::testRevokeDisableUpdate()
{
    Fixture fx;
    QVERIFY(fx.isValid());

    const TokenStore::IssueResult issued =
        fx.store.issueToken(QStringLiteral("Smartphone"), QStringLiteral("mobile"),
                            QStringLiteral("lecture"), QString(), kNow);
    QVERIFY(issued.ok);
    const QString plain = issued.plainToken;
    const QString tokenId = issued.token.tokenId;

    QVERIFY(fx.store.verify(plain, kNow).allowed());

    // Changement de rôle : effet immédiat.
    TokenStore::TokenPatch rolePatch;
    rolePatch.hasRole = true;
    rolePatch.role = QStringLiteral("pilotage");
    TokenStore::UpdateResult updated = fx.store.updateToken(tokenId, rolePatch, kNow);
    QVERIFY(updated.ok);
    QCOMPARE(updated.token.role, QStringLiteral("pilotage"));
    QVERIFY(fx.store.authorize(plain, QStringLiteral("pilotage"), kNow).allowed());
    QCOMPARE(fx.store.authorize(plain, QStringLiteral("administration"), kNow).status,
             TokenStore::AuthStatus::Forbidden);

    // Désactivation puis activation.
    TokenStore::TokenPatch disablePatch;
    disablePatch.hasEnabled = true;
    disablePatch.enabled = false;
    updated = fx.store.updateToken(tokenId, disablePatch, kNow);
    QVERIFY(updated.ok);
    QCOMPARE(fx.store.verify(plain, kNow).status, TokenStore::AuthStatus::Unauthorized);
    disablePatch.enabled = true;
    updated = fx.store.updateToken(tokenId, disablePatch, kNow);
    QVERIFY(updated.ok);
    QVERIFY(fx.store.verify(plain, kNow).allowed());

    // Expiration puis suppression de l'expiration (null).
    TokenStore::TokenPatch expirePatch;
    expirePatch.hasExpiresAt = true;
    expirePatch.expiresAt = kNow.addSecs(60);
    updated = fx.store.updateToken(tokenId, expirePatch, kNow);
    QVERIFY(updated.ok);
    QVERIFY(fx.store.verify(plain, kNow.addSecs(59)).allowed());
    QCOMPARE(fx.store.verify(plain, kNow.addSecs(60)).status,
             TokenStore::AuthStatus::Unauthorized);
    expirePatch.expiresAt = QDateTime();
    updated = fx.store.updateToken(tokenId, expirePatch, kNow);
    QVERIFY(updated.ok);
    QVERIFY(!updated.token.expiresAt.isValid());
    QVERIFY(fx.store.verify(plain, kNow.addSecs(1000)).allowed());

    // Renommage.
    TokenStore::TokenPatch namePatch;
    namePatch.hasDeviceName = true;
    namePatch.deviceName = QStringLiteral("Smartphone salon");
    updated = fx.store.updateToken(tokenId, namePatch, kNow);
    QVERIFY(updated.ok);
    QCOMPARE(updated.token.deviceName, QStringLiteral("Smartphone salon"));

    // Champs invalides et jeton inconnu.
    TokenStore::TokenPatch badPatch;
    badPatch.hasRole = true;
    badPatch.role = QStringLiteral("superadmin");
    updated = fx.store.updateToken(tokenId, badPatch, kNow);
    QCOMPARE(updated.ok, false);
    updated = fx.store.updateToken(QStringLiteral("tok_inconnu"), namePatch, kNow);
    QCOMPARE(updated.ok, false);
    QCOMPARE(updated.notFound, true);

    // Révocation : le jeton n'est plus accepté et disparaît de la liste.
    QString error;
    QVERIFY(fx.store.revokeToken(tokenId, &error));
    QCOMPARE(fx.store.verify(plain, kNow).status, TokenStore::AuthStatus::Unauthorized);
    QCOMPARE(fx.store.size(), 0);
    QCOMPARE(fx.store.listTokens(1, 50).total, 0);
    QVERIFY(!fx.store.revokeToken(tokenId, &error));
}

// Persistance : relecture du fichier, empreinte seule, lastUsedAt.
void TestApiTokens::testPersistenceReload()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("tokens.json"));

    TokenStore store(path);
    QString error;
    QVERIFY2(store.load(&error), qPrintable(error));
    QCOMPARE(store.size(), 0);

    const TokenStore::IssueResult issued =
        store.issueToken(QStringLiteral("Platine entrée"), QStringLiteral("panel"),
                         QStringLiteral("pilotage"), QStringLiteral("platine-entree"), kNow);
    QVERIFY(issued.ok);
    QVERIFY(store.markUsed(issued.token.tokenId, kNow.addSecs(30)));

    TokenStore reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.size(), 1);
    const TokenStore::DeviceToken *token = reloaded.findById(issued.token.tokenId);
    QVERIFY(token != nullptr);
    QCOMPARE(token->deviceName, QStringLiteral("Platine entrée"));
    QCOMPARE(token->deviceId, QStringLiteral("platine-entree"));
    QCOMPARE(token->deviceType, QStringLiteral("panel"));
    QCOMPARE(token->role, QStringLiteral("pilotage"));
    QCOMPARE(token->createdAt, kNow);
    QCOMPARE(token->lastUsedAt, kNow.addSecs(30));
    QCOMPARE(token->expiresAt, kNow.addYears(1));
    QCOMPARE(token->tokenHash, TokenStore::hashToken(issued.plainToken));
    QVERIFY(reloaded.verify(issued.plainToken, kNow.addSecs(31)).allowed());

    const QString raw = readRawFile(path);
    QVERIFY(!raw.contains(issued.plainToken));
    QVERIFY(raw.contains(TokenStore::hashToken(issued.plainToken)));

    // Fichier JSON invalide : erreur signalée, liste vide.
    QFile bad(path);
    QVERIFY(bad.open(QIODevice::WriteOnly | QIODevice::Truncate));
    bad.write("{ pas du json");
    bad.close();
    TokenStore broken(path);
    QVERIFY(!broken.load(&error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(broken.size(), 0);
}

// Hiérarchie administration >= pilotage >= lecture.
void TestApiTokens::testRoleHierarchy()
{
    QCOMPARE(TokenStore::roles().size(), 3);
    QVERIFY(TokenStore::isValidRole(QStringLiteral("lecture")));
    QVERIFY(TokenStore::isValidRole(QStringLiteral("pilotage")));
    QVERIFY(TokenStore::isValidRole(QStringLiteral("administration")));
    QVERIFY(!TokenStore::isValidRole(QStringLiteral("admin")));
    QVERIFY(!TokenStore::isValidRole(QString()));

    QVERIFY(TokenStore::roleSatisfies(QStringLiteral("administration"), QStringLiteral("lecture")));
    QVERIFY(TokenStore::roleSatisfies(QStringLiteral("administration"), QStringLiteral("pilotage")));
    QVERIFY(TokenStore::roleSatisfies(QStringLiteral("administration"),
                                      QStringLiteral("administration")));
    QVERIFY(TokenStore::roleSatisfies(QStringLiteral("pilotage"), QStringLiteral("lecture")));
    QVERIFY(TokenStore::roleSatisfies(QStringLiteral("pilotage"), QStringLiteral("pilotage")));
    QVERIFY(!TokenStore::roleSatisfies(QStringLiteral("pilotage"),
                                       QStringLiteral("administration")));
    QVERIFY(TokenStore::roleSatisfies(QStringLiteral("lecture"), QStringLiteral("lecture")));
    QVERIFY(!TokenStore::roleSatisfies(QStringLiteral("lecture"), QStringLiteral("pilotage")));
    QVERIFY(!TokenStore::roleSatisfies(QStringLiteral("lecture"),
                                       QStringLiteral("administration")));
    QVERIFY(!TokenStore::roleSatisfies(QStringLiteral("inconnu"), QStringLiteral("lecture")));
    QVERIFY(TokenStore::roleSatisfies(QStringLiteral("lecture"), QStringLiteral("none")));
}

QTEST_GUILESS_MAIN(TestApiTokens)
#include "test_api_tokens.moc"
