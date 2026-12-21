#include "api_fakes.h"

#include <QJsonValue>

namespace ApiFakes {

namespace {

QDateTime fixedNow()
{
    return QDateTime::fromString(QStringLiteral("2026-12-21T08:00:00Z"), Qt::ISODate);
}

QString iso(const QDateTime &dt)
{
    return dt.toUTC().toString(Qt::ISODate);
}

Device makeDevice(const QString &deviceId, const QString &name, const QString &type,
                  const QString &roomId, const QString &floor, const QStringList &capabilities,
                  const QJsonObject &state, bool online = true, const QString &quality = QStringLiteral("confirmed"),
                  const QString &vendor = QStringLiteral("FakeVendor"), const QString &model = QStringLiteral("SIM-1"))
{
    Device d;
    d.deviceId = deviceId;
    d.name = name;
    d.type = type;
    d.roomId = roomId;
    d.floor = floor;
    d.capabilities = capabilities;
    d.state = state;
    d.quality = quality;
    d.online = online;
    d.vendor = vendor;
    d.model = model;
    d.lastSeen = online ? fixedNow() : fixedNow().addSecs(-3600);
    return d;
}

} // namespace

QJsonObject Device::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("deviceId"), deviceId);
    o.insert(QStringLiteral("name"), name);
    o.insert(QStringLiteral("type"), type);
    o.insert(QStringLiteral("roomId"), roomId);
    o.insert(QStringLiteral("floor"), floor);
    QJsonArray caps;
    for (const QString &c : capabilities)
        caps.append(c);
    o.insert(QStringLiteral("capabilities"), caps);
    o.insert(QStringLiteral("state"), state);
    o.insert(QStringLiteral("quality"), quality);
    o.insert(QStringLiteral("online"), online);
    o.insert(QStringLiteral("lastSeen"), iso(lastSeen));
    o.insert(QStringLiteral("vendor"), vendor);
    o.insert(QStringLiteral("model"), model);
    o.insert(QStringLiteral("source"), source);
    return o;
}

QJsonObject Camera::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("cameraId"), cameraId);
    o.insert(QStringLiteral("name"), name);
    o.insert(QStringLiteral("roomId"), roomId);
    o.insert(QStringLiteral("online"), online);
    o.insert(QStringLiteral("private"), isPrivate);
    QJsonArray caps;
    if (online && streamAvailable) {
        caps.append(QStringLiteral("stream"));
        caps.append(QStringLiteral("snapshot"));
    }
    o.insert(QStringLiteral("capabilities"), caps);
    if (lastSnapshotAt.isValid())
        o.insert(QStringLiteral("lastSnapshotAt"), iso(lastSnapshotAt));
    o.insert(QStringLiteral("streamAvailable"), streamAvailable);
    return o;
}

const Device *Dataset::findDevice(const QString &deviceId) const
{
    for (const Device &d : devices) {
        if (d.deviceId == deviceId)
            return &d;
    }
    return nullptr;
}

Device *Dataset::findDevice(const QString &deviceId)
{
    for (Device &d : devices) {
        if (d.deviceId == deviceId)
            return &d;
    }
    return nullptr;
}

const Camera *Dataset::findCamera(const QString &cameraId) const
{
    for (const Camera &c : cameras) {
        if (c.cameraId == cameraId)
            return &c;
    }
    return nullptr;
}

Camera *Dataset::findCamera(const QString &cameraId)
{
    for (Camera &c : cameras) {
        if (c.cameraId == cameraId)
            return &c;
    }
    return nullptr;
}

int Dataset::deviceCountOfType(const QString &type) const
{
    int n = 0;
    for (const Device &d : devices) {
        if (d.type == type)
            ++n;
    }
    return n;
}

QJsonArray Dataset::roomsJson() const
{
    QJsonArray arr;
    for (const Room &r : rooms) {
        int total = 0;
        int active = 0;
        for (const Device &d : devices) {
            if (d.roomId == r.roomId) {
                ++total;
                if (d.online)
                    ++active;
            }
        }
        QJsonObject o;
        o.insert(QStringLiteral("roomId"), r.roomId);
        o.insert(QStringLiteral("name"), r.name);
        o.insert(QStringLiteral("floor"), r.floor);
        o.insert(QStringLiteral("deviceCount"), total);
        o.insert(QStringLiteral("activeCount"), active);
        arr.append(o);
    }
    return arr;
}

QJsonArray Dataset::devicesJson() const
{
    QJsonArray arr;
    for (const Device &d : devices)
        arr.append(d.toJson());
    return arr;
}

QJsonArray Dataset::camerasJson() const
{
    QJsonArray arr;
    for (const Camera &c : cameras)
        arr.append(c.toJson());
    return arr;
}

Dataset makeDefaultDataset()
{
    Dataset ds;

    ds.rooms = {
        {QStringLiteral("salon"), QStringLiteral("Salon"), QStringLiteral("0")},
        {QStringLiteral("cuisine"), QStringLiteral("Cuisine"), QStringLiteral("0")},
        {QStringLiteral("chambre"), QStringLiteral("Chambre"), QStringLiteral("1")},
        {QStringLiteral("entree"), QStringLiteral("Entrée"), QStringLiteral("0")},
        {QStringLiteral("garage"), QStringLiteral("Garage"), QStringLiteral("0")},
    };

    // Lumière avec niveau et couleur
    QJsonObject light1;
    light1.insert(QStringLiteral("on"), true);
    light1.insert(QStringLiteral("level"), 40);
    light1.insert(QStringLiteral("color"), QStringLiteral("#FFD6A5"));
    ds.devices.append(makeDevice(QStringLiteral("salon-lampe-01"), QStringLiteral("Lampe salon"),
        QStringLiteral("light"), QStringLiteral("salon"), QStringLiteral("0"),
        {QStringLiteral("on"), QStringLiteral("off"), QStringLiteral("toggle"),
         QStringLiteral("setLevel"), QStringLiteral("setColor")},
        light1));

    QJsonObject light2;
    light2.insert(QStringLiteral("on"), false);
    light2.insert(QStringLiteral("level"), 0);
    ds.devices.append(makeDevice(QStringLiteral("salon-lampe-02"), QStringLiteral("Lampe canapé"),
        QStringLiteral("light"), QStringLiteral("salon"), QStringLiteral("0"),
        {QStringLiteral("on"), QStringLiteral("off"), QStringLiteral("toggle"),
         QStringLiteral("setLevel")},
        light2));

    // Prises
    QJsonObject plug1;
    plug1.insert(QStringLiteral("on"), true);
    ds.devices.append(makeDevice(QStringLiteral("cuisine-prise-01"), QStringLiteral("Prise café"),
        QStringLiteral("plug"), QStringLiteral("cuisine"), QStringLiteral("0"),
        {QStringLiteral("on"), QStringLiteral("off"), QStringLiteral("toggle")}, plug1));

    QJsonObject plug2;
    plug2.insert(QStringLiteral("on"), false);
    ds.devices.append(makeDevice(QStringLiteral("bureau-prise-01"), QStringLiteral("Prise bureau"),
        QStringLiteral("plug"), QStringLiteral("chambre"), QStringLiteral("1"),
        {QStringLiteral("on"), QStringLiteral("off"), QStringLiteral("toggle")}, plug2));

    // Volets (dont l'appareil lent à 8 s)
    QJsonObject shutter1;
    shutter1.insert(QStringLiteral("position"), 60);
    ds.devices.append(makeDevice(QStringLiteral("salon-volet-01"), QStringLiteral("Volet salon"),
        QStringLiteral("shutter"), QStringLiteral("salon"), QStringLiteral("0"),
        {QStringLiteral("open"), QStringLiteral("close"), QStringLiteral("stop"),
         QStringLiteral("setPosition")},
        shutter1));

    QJsonObject shutter2;
    shutter2.insert(QStringLiteral("position"), 0);
    ds.devices.append(makeDevice(QStringLiteral("chambre-volet-01"), QStringLiteral("Volet chambre"),
        QStringLiteral("shutter"), QStringLiteral("chambre"), QStringLiteral("1"),
        {QStringLiteral("open"), QStringLiteral("close"), QStringLiteral("stop"),
         QStringLiteral("setPosition")},
        shutter2));

    // Thermostats
    QJsonObject thermo1;
    thermo1.insert(QStringLiteral("temperature"), 20.5);
    thermo1.insert(QStringLiteral("mode"), QStringLiteral("confort"));
    ds.devices.append(makeDevice(QStringLiteral("salon-thermostat-01"), QStringLiteral("Thermostat salon"),
        QStringLiteral("thermostat"), QStringLiteral("salon"), QStringLiteral("0"),
        {QStringLiteral("setTemperature"), QStringLiteral("setMode")}, thermo1));

    QJsonObject thermo2;
    thermo2.insert(QStringLiteral("temperature"), 18.0);
    thermo2.insert(QStringLiteral("mode"), QStringLiteral("eco"));
    ds.devices.append(makeDevice(QStringLiteral("chambre-thermostat-01"), QStringLiteral("Thermostat chambre"),
        QStringLiteral("thermostat"), QStringLiteral("chambre"), QStringLiteral("1"),
        {QStringLiteral("setTemperature"), QStringLiteral("setMode")}, thermo2));

    // Serrures
    QJsonObject lock1;
    lock1.insert(QStringLiteral("locked"), true);
    ds.devices.append(makeDevice(QStringLiteral("entree-serrure-01"), QStringLiteral("Serrure entrée"),
        QStringLiteral("lock"), QStringLiteral("entree"), QStringLiteral("0"),
        {QStringLiteral("lock"), QStringLiteral("unlock")}, lock1));

    QJsonObject lock2;
    lock2.insert(QStringLiteral("locked"), true);
    ds.devices.append(makeDevice(QStringLiteral("garage-serrure-01"), QStringLiteral("Serrure garage"),
        QStringLiteral("lock"), QStringLiteral("garage"), QStringLiteral("0"),
        {QStringLiteral("lock"), QStringLiteral("unlock")}, lock2));

    // Capteurs (dont l'appareil hors ligne)
    QJsonObject sensor1;
    sensor1.insert(QStringLiteral("temperature"), 21.4);
    sensor1.insert(QStringLiteral("humidity"), 48);
    sensor1.insert(QStringLiteral("motion"), false);
    ds.devices.append(makeDevice(QStringLiteral("cuisine-capteur-01"), QStringLiteral("Capteur cuisine"),
        QStringLiteral("sensor"), QStringLiteral("cuisine"), QStringLiteral("0"),
        {QStringLiteral("read")}, sensor1));

    QJsonObject sensor2;
    sensor2.insert(QStringLiteral("motion"), false);
    sensor2.insert(QStringLiteral("contact"), true);
    ds.devices.append(makeDevice(QStringLiteral("entree-capteur-01"), QStringLiteral("Capteur entrée"),
        QStringLiteral("sensor"), QStringLiteral("entree"), QStringLiteral("0"),
        {QStringLiteral("read")}, sensor2, false, QStringLiteral("stale"),
        QStringLiteral("FakeVendor"), QStringLiteral("SIM-OFF")));

    // Médias
    QJsonObject media1;
    media1.insert(QStringLiteral("playing"), false);
    media1.insert(QStringLiteral("volume"), 30);
    media1.insert(QStringLiteral("source"), QStringLiteral("tv"));
    ds.devices.append(makeDevice(QStringLiteral("salon-media-01"), QStringLiteral("Média salon"),
        QStringLiteral("media"), QStringLiteral("salon"), QStringLiteral("0"),
        {QStringLiteral("play"), QStringLiteral("pause"), QStringLiteral("stop"),
         QStringLiteral("setVolume")}, media1));

    QJsonObject media2;
    media2.insert(QStringLiteral("playing"), true);
    media2.insert(QStringLiteral("volume"), 20);
    media2.insert(QStringLiteral("source"), QStringLiteral("radio"));
    ds.devices.append(makeDevice(QStringLiteral("chambre-media-01"), QStringLiteral("Média chambre"),
        QStringLiteral("media"), QStringLiteral("chambre"), QStringLiteral("1"),
        {QStringLiteral("play"), QStringLiteral("pause"), QStringLiteral("stop"),
         QStringLiteral("setVolume")}, media2));

    // Caméras de test : publique, privée, hors ligne
    Camera pub;
    pub.cameraId = QString::fromLatin1(ids::kPublicCamera);
    pub.name = QStringLiteral("Caméra salon");
    pub.roomId = QStringLiteral("salon");
    pub.online = true;
    pub.isPrivate = false;
    pub.streamAvailable = true;
    pub.streamRef = QStringLiteral("rtsp://127.0.0.1:8565/sim/cam-salon-01");
    pub.lastSnapshotAt = fixedNow();
    ds.cameras.append(pub);

    Camera priv;
    priv.cameraId = QString::fromLatin1(ids::kPrivateCamera);
    priv.name = QStringLiteral("Caméra entrée");
    priv.roomId = QStringLiteral("entree");
    priv.online = true;
    priv.isPrivate = true;
    priv.streamAvailable = true;
    priv.streamRef = QStringLiteral("rtsp://127.0.0.1:8565/sim/cam-entree-01");
    priv.lastSnapshotAt = fixedNow();
    ds.cameras.append(priv);

    Camera off;
    off.cameraId = QString::fromLatin1(ids::kOfflineCamera);
    off.name = QStringLiteral("Caméra garage");
    off.roomId = QStringLiteral("garage");
    off.online = false;
    off.isPrivate = false;
    off.streamAvailable = false;
    off.streamRef.clear();
    ds.cameras.append(off);

    ds.faults.slowDeviceId = QString::fromLatin1(ids::kSlowDevice);
    ds.faults.slowDelayMs = kSlowDelayMs;
    ds.faults.offlineDeviceId = QString::fromLatin1(ids::kOfflineDevice);
    ds.faults.privateCameraId = QString::fromLatin1(ids::kPrivateCamera);
    ds.faults.offlineCameraId = QString::fromLatin1(ids::kOfflineCamera);

    return ds;
}

QByteArray fakeJpegSnapshot()
{
    static const char kBase64[] =
        "/9j/4AAQSkZJRgABAQEAYABgAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0a"
        "HBwgJC4nICIsIxwcKDcpLDAxNDQ0Hyc5PTgyPC4zNDL/wAALCAABAAEBAREA/8QAHwAAAQUBAQEB"
        "AQEAAAAAAAAAAAECAwQFBgcICQoL/8QAtRAAAgEDAwIEAwUFBAQAAAF9AQIDAAQRBRIhMUEG"
        "E1FhByJxFDKBkaEII0KxwRVS0fAkM2JyggkKFhcYGRolJicoKSo0NTY3ODk6Q0RFRkdISUpTVFVW"
        "V1hZWmNkZWZnaGlqc3R1dnd4eXqDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ipqrKztLW2t7i5usLD"
        "xMXGx8jJytLT1NXW19jZ2uHi4+Tl5ufo6erx8vP09fb3+Pn6/9oACAEBAAA/APn+iiigD//Z";
    return QByteArray::fromBase64(QByteArray(kBase64));
}

} // namespace ApiFakes
