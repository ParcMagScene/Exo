// ════════════════════════════════════════════════════════════════
//  test_api_fakes — Vérifie le jeu de test T-02 (appareils simulés,
//  pannes simulées, caméras de test, config/api/api.test.json).
// ════════════════════════════════════════════════════════════════
#include <QtTest/QtTest>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include "api_fakes.h"

#ifndef EXO_SOURCE_DIR
#define EXO_SOURCE_DIR "D:/EXO"
#endif

using namespace ApiFakes;

class TestApiFakes : public QObject
{
    Q_OBJECT

private slots:
    void defaultDatasetHasEnoughDevices();
    void defaultDatasetCoversAllTypes();
    void defaultDatasetHasSimulatedFaults();
    void defaultDatasetHasTestCameras();
    void deviceJsonMatchesContract();
    void roomsJsonMatchesContract();
    void fakeJpegIsValid();
    void testConfigMatchesTicket();
    void faultsCanBeChanged();
};

void TestApiFakes::defaultDatasetHasEnoughDevices()
{
    const Dataset ds = makeDefaultDataset();
    QVERIFY(ds.devices.size() >= kMinSimulatedDevices);
    QCOMPARE(ds.devices.size(), 14);

    QSet<QString> ids;
    for (const Device &d : ds.devices) {
        QVERIFY(!d.deviceId.isEmpty());
        ids.insert(d.deviceId);
    }
    QCOMPARE(ids.size(), ds.devices.size());
}

void TestApiFakes::defaultDatasetCoversAllTypes()
{
    const Dataset ds = makeDefaultDataset();
    for (const QString &type : {QStringLiteral("light"), QStringLiteral("plug"),
                                QStringLiteral("shutter"), QStringLiteral("thermostat"),
                                QStringLiteral("lock"), QStringLiteral("sensor"),
                                QStringLiteral("media")}) {
        QVERIFY2(ds.deviceCountOfType(type) >= 1, qPrintable(type));
    }

    // Lumière avec niveau et couleur
    const Device *light = ds.findDevice(QStringLiteral("salon-lampe-01"));
    QVERIFY(light != nullptr);
    QVERIFY(light->capabilities.contains(QStringLiteral("setLevel")));
    QVERIFY(light->capabilities.contains(QStringLiteral("setColor")));
    QVERIFY(light->state.contains(QStringLiteral("level")));
    QVERIFY(light->state.contains(QStringLiteral("color")));
}

void TestApiFakes::defaultDatasetHasSimulatedFaults()
{
    const Dataset ds = makeDefaultDataset();

    // Appareil hors ligne
    QCOMPARE(ds.faults.offlineDeviceId, QString::fromLatin1(ids::kOfflineDevice));
    const Device *offline = ds.findDevice(ds.faults.offlineDeviceId);
    QVERIFY(offline != nullptr);
    QVERIFY(!offline->online);
    QCOMPARE(offline->quality, QStringLiteral("stale"));

    // Appareil lent (8 s)
    QCOMPARE(ds.faults.slowDelayMs, 8000);
    QCOMPARE(ds.faults.slowDelayMs, kSlowDelayMs);
    const Device *slow = ds.findDevice(ds.faults.slowDeviceId);
    QVERIFY(slow != nullptr);
    QVERIFY(slow->online);

    // Les autres appareils sont en ligne
    int onlineCount = 0;
    for (const Device &d : ds.devices) {
        if (d.online)
            ++onlineCount;
    }
    QCOMPARE(onlineCount, ds.devices.size() - 1);
}

void TestApiFakes::defaultDatasetHasTestCameras()
{
    const Dataset ds = makeDefaultDataset();
    QCOMPARE(ds.cameras.size(), 3);

    const Camera *pub = ds.findCamera(QString::fromLatin1(ids::kPublicCamera));
    QVERIFY(pub != nullptr);
    QVERIFY(pub->online);
    QVERIFY(!pub->isPrivate);
    QVERIFY(pub->streamAvailable);
    QVERIFY(pub->streamRef.startsWith(QStringLiteral("rtsp://")));

    const Camera *priv = ds.findCamera(QString::fromLatin1(ids::kPrivateCamera));
    QVERIFY(priv != nullptr);
    QVERIFY(priv->online);
    QVERIFY(priv->isPrivate);

    const Camera *off = ds.findCamera(QString::fromLatin1(ids::kOfflineCamera));
    QVERIFY(off != nullptr);
    QVERIFY(!off->online);
    QVERIFY(!off->streamAvailable);

    // La référence de flux ne doit jamais sortir dans le JSON public
    for (const Camera &c : ds.cameras) {
        const QJsonObject j = c.toJson();
        QVERIFY(!j.contains(QStringLiteral("streamRef")));
        QVERIFY(j.contains(QStringLiteral("cameraId")));
        QVERIFY(j.contains(QStringLiteral("online")));
        QVERIFY(j.contains(QStringLiteral("private")));
        QVERIFY(j.contains(QStringLiteral("streamAvailable")));
    }
}

void TestApiFakes::deviceJsonMatchesContract()
{
    const Dataset ds = makeDefaultDataset();
    const QJsonArray arr = ds.devicesJson();
    QCOMPARE(arr.size(), ds.devices.size());

    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        for (const QString &key : {QStringLiteral("deviceId"), QStringLiteral("name"),
                                   QStringLiteral("type"), QStringLiteral("capabilities"),
                                   QStringLiteral("state"), QStringLiteral("quality"),
                                   QStringLiteral("online"), QStringLiteral("lastSeen")}) {
            QVERIFY2(o.contains(key), qPrintable(key));
        }
        const QString quality = o.value(QStringLiteral("quality")).toString();
        QVERIFY(quality == QStringLiteral("confirmed")
                || quality == QStringLiteral("estimated")
                || quality == QStringLiteral("stale"));
    }
    const QJsonArray cams = ds.camerasJson();
    QCOMPARE(cams.size(), 3);
}

void TestApiFakes::roomsJsonMatchesContract()
{
    const Dataset ds = makeDefaultDataset();
    const QJsonArray rooms = ds.roomsJson();
    QCOMPARE(rooms.size(), ds.rooms.size());

    int total = 0;
    for (const QJsonValue &v : rooms) {
        const QJsonObject o = v.toObject();
        for (const QString &key : {QStringLiteral("roomId"), QStringLiteral("name"),
                                   QStringLiteral("floor"), QStringLiteral("deviceCount"),
                                   QStringLiteral("activeCount")}) {
            QVERIFY2(o.contains(key), qPrintable(key));
        }
        total += o.value(QStringLiteral("deviceCount")).toInt();
    }
    QCOMPARE(total, ds.devices.size());
}

void TestApiFakes::fakeJpegIsValid()
{
    const QByteArray jpeg = fakeJpegSnapshot();
    QVERIFY(jpeg.size() > 100);
    QCOMPARE(static_cast<unsigned char>(jpeg.at(0)), static_cast<unsigned char>(0xFF));
    QCOMPARE(static_cast<unsigned char>(jpeg.at(1)), static_cast<unsigned char>(0xD8));
    QCOMPARE(static_cast<unsigned char>(jpeg.at(jpeg.size() - 2)), static_cast<unsigned char>(0xFF));
    QCOMPARE(static_cast<unsigned char>(jpeg.at(jpeg.size() - 1)), static_cast<unsigned char>(0xD9));
}

void TestApiFakes::testConfigMatchesTicket()
{
    const QString path = QStringLiteral(EXO_SOURCE_DIR) + QStringLiteral("/config/api/api.test.json");
    QFile f(path);
    QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(path));
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    QVERIFY2(err.error == QJsonParseError::NoError, qPrintable(err.errorString()));
    QVERIFY(doc.isObject());
    const QJsonObject root = doc.object();

    QCOMPARE(root.value(QStringLiteral("profile")).toString(), QStringLiteral("test"));

    const QJsonObject api = root.value(QStringLiteral("api")).toObject();
    QCOMPARE(api.value(QStringLiteral("host")).toString(), QStringLiteral("127.0.0.1"));
    QCOMPARE(api.value(QStringLiteral("port")).toInt(), 8652);
    QCOMPARE(api.value(QStringLiteral("maxBodyBytes")).toInt(), 1048576);

    const QJsonObject proxy = root.value(QStringLiteral("proxy")).toObject();
    QCOMPARE(proxy.value(QStringLiteral("port")).toInt(), 4443);
    QCOMPARE(proxy.value(QStringLiteral("publicUrl")).toString(),
             QStringLiteral("https://exo.hal9000.local:4443"));

    const QJsonObject go2rtc = root.value(QStringLiteral("media")).toObject()
                                   .value(QStringLiteral("go2rtc")).toObject();
    QCOMPARE(go2rtc.value(QStringLiteral("apiPort")).toInt(), 1994);
    QCOMPARE(go2rtc.value(QStringLiteral("webrtcPort")).toInt(), 8565);

    const QJsonObject limits = root.value(QStringLiteral("limits")).toObject();
    QCOMPARE(limits.value(QStringLiteral("pilotageActionsPerMinutePerDevice")).toInt(), 60);
    QCOMPARE(limits.value(QStringLiteral("wsTicketsPerMinutePerDevice")).toInt(), 20);
    QCOMPARE(limits.value(QStringLiteral("pairingFailuresPerFiveMinutes")).toInt(), 5);
    QCOMPARE(limits.value(QStringLiteral("stateSessionsMax")).toInt(), 20);

    QCOMPARE(root.value(QStringLiteral("fakes")).toObject()
                 .value(QStringLiteral("slowDelayMs")).toInt(), kSlowDelayMs);

    // Les ports de test sont distincts des ports de production
    QVERIFY(api.value(QStringLiteral("port")).toInt() != 8642);
    QVERIFY(proxy.value(QStringLiteral("port")).toInt() != 443);
    QVERIFY(go2rtc.value(QStringLiteral("apiPort")).toInt() != 1984);
    QVERIFY(go2rtc.value(QStringLiteral("webrtcPort")).toInt() != 8555);
}

void TestApiFakes::faultsCanBeChanged()
{
    Dataset ds = makeDefaultDataset();
    Device *d = ds.findDevice(QStringLiteral("salon-lampe-01"));
    QVERIFY(d != nullptr);
    d->online = false;
    d->quality = QStringLiteral("stale");
    QVERIFY(!ds.findDevice(QStringLiteral("salon-lampe-01"))->online);

    Camera *c = ds.findCamera(QString::fromLatin1(ids::kPublicCamera));
    QVERIFY(c != nullptr);
    c->online = false;
    c->streamAvailable = false;
    QVERIFY(!ds.findCamera(QString::fromLatin1(ids::kPublicCamera))->streamAvailable);
    QVERIFY(ds.findDevice(QStringLiteral("inexistant")) == nullptr);
    QVERIFY(ds.findCamera(QStringLiteral("inexistante")) == nullptr);
}

QTEST_GUILESS_MAIN(TestApiFakes)
#include "test_api_fakes.moc"
