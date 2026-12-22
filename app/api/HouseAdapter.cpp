#include "HouseAdapter.h"

#include "EventBus.h"

#include <QAbstractSocket>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QSet>
#include <QTimer>
#include <QWebSocket>
#include <QWebSocketProtocol>

Q_LOGGING_CATEGORY(lcHouseAdapter, "exo.api.house")

namespace {

// Convertit une capacité HomeGraph vers les actions du contrat API.
QStringList mapCapabilities(const QJsonArray &rawCapabilities)
{
    static const QHash<QString, QStringList> map = {
        { QStringLiteral("on_off"), { QStringLiteral("on"), QStringLiteral("off"),
                                      QStringLiteral("toggle") } },
        { QStringLiteral("brightness"), { QStringLiteral("setLevel") } },
        { QStringLiteral("color"), { QStringLiteral("setColor") } },
        { QStringLiteral("temp"), { QStringLiteral("setTemperature") } },
        { QStringLiteral("position"), { QStringLiteral("setPosition") } },
        { QStringLiteral("volume"), { QStringLiteral("setVolume") } },
        { QStringLiteral("source"), { QStringLiteral("setSource") } },
        { QStringLiteral("mute"), { QStringLiteral("setMute") } },
        { QStringLiteral("mode"), { QStringLiteral("setMode") } },
        { QStringLiteral("snapshot"), { QStringLiteral("snapshot") } },
        { QStringLiteral("stream"), { QStringLiteral("stream") } },
    };

    QStringList capabilities;
    for (const QJsonValue &value : rawCapabilities) {
        const QString raw = value.toString().trimmed();
        if (raw.isEmpty())
            continue;
        const QStringList mapped = map.value(raw, QStringList{ raw });
        for (const QString &capability : mapped) {
            if (!capabilities.contains(capability))
                capabilities.append(capability);
        }
    }
    return capabilities;
}

QString isoFromLastSeen(const QJsonObject &raw)
{
    const QJsonValue isoValue = raw.value(QStringLiteral("lastSeen"));
    if (isoValue.isString()) {
        const QDateTime parsed = QDateTime::fromString(isoValue.toString(), Qt::ISODate);
        if (parsed.isValid())
            return parsed.toUTC().toString(Qt::ISODate);
    }
    const QJsonValue epochValue = raw.value(QStringLiteral("last_seen"));
    if (epochValue.isDouble()) {
        const double rawValue = epochValue.toDouble();
        qint64 msecs = static_cast<qint64>(rawValue);
        if (rawValue > 0 && rawValue < 1.0e12)
            msecs = static_cast<qint64>(rawValue * 1000.0);
        const QDateTime parsed = QDateTime::fromMSecsSinceEpoch(msecs, Qt::UTC);
        if (parsed.isValid())
            return parsed.toString(Qt::ISODate);
    }
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

bool isActiveState(const QJsonObject &state)
{
    return state.value(QStringLiteral("on")).toBool()
        || state.value(QStringLiteral("playing")).toBool();
}

QString slugify(const QString &text)
{
    const QString decomposed = text.normalized(QString::NormalizationForm_D);
    QString slug;
    bool lastDash = true;
    for (const QChar character : decomposed) {
        if (character.unicode() >= 128)
            continue;
        if (character.isLetterOrNumber()) {
            slug.append(character.toLower());
            lastDash = false;
        } else if (!lastDash) {
            slug.append(QLatin1Char('-'));
            lastDash = true;
        }
    }
    while (slug.endsWith(QLatin1Char('-')))
        slug.chop(1);
    return slug;
}

QString stringField(const QJsonObject &object, const QStringList &keys)
{
    for (const QString &key : keys) {
        const QJsonValue value = object.value(key);
        if (value.isString() && !value.toString().trimmed().isEmpty())
            return value.toString().trimmed();
    }
    return QString();
}

void insertIfNotEmpty(QJsonObject &object, const QString &key, const QString &value)
{
    if (!value.isEmpty())
        object.insert(key, value);
}

QJsonObject withoutState(const QJsonObject &device)
{
    QJsonObject copy = device;
    copy.remove(QStringLiteral("state"));
    copy.remove(QStringLiteral("lastSeen"));
    copy.remove(QStringLiteral("quality"));
    copy.remove(QStringLiteral("online"));
    return copy;
}

} // namespace

HouseAdapter::HouseAdapter(EventBus *eventBus, QObject *parent)
    : QObject(parent)
    , m_eventBus(eventBus)
{
    m_socket = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this);
    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(m_pollIntervalMs);
    m_requestTimer = new QTimer(this);
    m_requestTimer->setSingleShot(true);
    m_reconnectTimer = new QTimer(this);
    m_reconnectTimer->setSingleShot(true);
    m_reconnectTimer->setInterval(m_reconnectDelayMs);

    connect(m_socket, &QWebSocket::connected, this, &HouseAdapter::onConnected);
    connect(m_socket, &QWebSocket::disconnected, this, &HouseAdapter::onDisconnected);
    connect(m_socket, &QWebSocket::textMessageReceived, this,
            &HouseAdapter::onTextMessageReceived);
    connect(m_socket, &QWebSocket::errorOccurred, this,
            [this](QAbstractSocket::SocketError) { onSocketError(); });
    connect(m_pollTimer, &QTimer::timeout, this, &HouseAdapter::onPollTimeout);
    connect(m_requestTimer, &QTimer::timeout, this, &HouseAdapter::onRequestTimeout);
    connect(m_reconnectTimer, &QTimer::timeout, this, [this]() {
        if (!m_active || m_connected)
            return;
        m_pendingAction.clear();
        m_refreshQueue.clear();
        m_requestTimer->stop();
        m_socket->abort();
        m_socket->open(m_url);
    });
}

HouseAdapter::~HouseAdapter()
{
    stop();
}

void HouseAdapter::setEventBus(EventBus *eventBus)
{
    m_eventBus = eventBus;
}

EventBus *HouseAdapter::eventBus() const
{
    return m_eventBus;
}

void HouseAdapter::setHomeGraphUrl(const QUrl &url)
{
    m_url = url;
    if (m_active && !m_connected)
        scheduleReconnect();
}

QUrl HouseAdapter::homeGraphUrl() const
{
    return m_url;
}

void HouseAdapter::setPollIntervalMs(int ms)
{
    if (ms < 10)
        return;
    m_pollIntervalMs = ms;
    m_pollTimer->setInterval(ms);
}

int HouseAdapter::pollIntervalMs() const
{
    return m_pollIntervalMs;
}

void HouseAdapter::setRequestTimeoutMs(int ms)
{
    if (ms < 10)
        return;
    m_requestTimeoutMs = ms;
}

int HouseAdapter::requestTimeoutMs() const
{
    return m_requestTimeoutMs;
}

void HouseAdapter::setReconnectDelayMs(int ms)
{
    if (ms < 10)
        return;
    m_reconnectDelayMs = ms;
    m_reconnectTimer->setInterval(ms);
}

int HouseAdapter::reconnectDelayMs() const
{
    return m_reconnectDelayMs;
}

void HouseAdapter::start()
{
    if (m_active)
        return;
    if (!m_url.isValid() || m_url.isEmpty()) {
        qCWarning(lcHouseAdapter) << "URL du service domotique invalide";
        return;
    }
    m_active = true;
    m_hasData = false;
    m_pendingAction.clear();
    m_refreshQueue.clear();
    m_socket->abort();
    m_socket->open(m_url);
}

void HouseAdapter::stop()
{
    const bool wasConnected = m_connected;
    m_active = false;
    m_connected = false;
    m_pollTimer->stop();
    m_requestTimer->stop();
    m_reconnectTimer->stop();
    m_pendingAction.clear();
    m_refreshQueue.clear();
    if (m_socket && m_socket->state() != QAbstractSocket::UnconnectedState)
        m_socket->abort();
    if (wasConnected)
        emit connectedChanged(false);
}

bool HouseAdapter::isActive() const
{
    return m_active;
}

bool HouseAdapter::isConnected() const
{
    return m_connected;
}

bool HouseAdapter::hasData() const
{
    return m_hasData;
}

QList<QJsonObject> HouseAdapter::rooms() const
{
    QList<QJsonObject> result;
    result.reserve(m_roomOrder.size());
    for (const QString &roomId : m_roomOrder) {
        QJsonObject room = m_rooms.value(roomId);
        if (room.isEmpty())
            continue;
        int deviceCount = 0;
        int activeCount = 0;
        for (const QString &deviceId : m_deviceOrder) {
            const QJsonObject device = m_devices.value(deviceId);
            if (device.value(QStringLiteral("roomId")).toString() != roomId)
                continue;
            ++deviceCount;
            if (isActiveState(device.value(QStringLiteral("state")).toObject()))
                ++activeCount;
        }
        room.insert(QStringLiteral("deviceCount"), deviceCount);
        room.insert(QStringLiteral("activeCount"), activeCount);
        result.append(room);
    }
    return result;
}

QList<QJsonObject> HouseAdapter::devices() const
{
    QList<QJsonObject> result;
    result.reserve(m_deviceOrder.size());
    for (const QString &deviceId : m_deviceOrder) {
        const QJsonObject device = m_devices.value(deviceId);
        if (!device.isEmpty())
            result.append(device);
    }
    return result;
}

QJsonObject HouseAdapter::device(const QString &deviceId) const
{
    return m_devices.value(deviceId);
}

QList<QJsonObject> HouseAdapter::scenes() const
{
    return m_scenes;
}

QJsonObject HouseAdapter::houseSnapshot() const
{
    QJsonArray deviceArray;
    for (const QJsonObject &device : devices())
        deviceArray.append(device);
    QJsonArray roomArray;
    for (const QJsonObject &room : rooms())
        roomArray.append(room);
    QJsonArray sceneArray;
    for (const QJsonObject &scene : m_scenes)
        sceneArray.append(scene);

    QJsonObject snapshot;
    snapshot.insert(QStringLiteral("devices"), deviceArray);
    snapshot.insert(QStringLiteral("rooms"), roomArray);
    snapshot.insert(QStringLiteral("scenes"), sceneArray);
    return snapshot;
}

QJsonObject HouseAdapter::roomFromHomeGraph(const QJsonObject &raw)
{
    const QString roomId = stringField(raw, { QStringLiteral("roomId"),
                                              QStringLiteral("room_id"),
                                              QStringLiteral("id") });
    if (roomId.isEmpty())
        return QJsonObject();

    QJsonObject room;
    room.insert(QStringLiteral("roomId"), roomId);
    const QString name = stringField(raw, { QStringLiteral("name") });
    room.insert(QStringLiteral("name"), name.isEmpty() ? roomId : name);
    const QString floor = stringField(raw, { QStringLiteral("floor"),
                                             QStringLiteral("floor_id") });
    room.insert(QStringLiteral("floor"), floor.isEmpty() ? QStringLiteral("0") : floor);
    room.insert(QStringLiteral("deviceCount"), 0);
    room.insert(QStringLiteral("activeCount"), 0);
    insertIfNotEmpty(room, QStringLiteral("icon"),
                     stringField(raw, { QStringLiteral("icon") }));
    return room;
}

QJsonObject HouseAdapter::deviceFromHomeGraph(const QJsonObject &raw, const QString &floor)
{
    const QString deviceId = stringField(raw, { QStringLiteral("deviceId"),
                                                QStringLiteral("id_exo"),
                                                QStringLiteral("id") });
    if (deviceId.isEmpty())
        return QJsonObject();

    QJsonObject device;
    device.insert(QStringLiteral("deviceId"), deviceId);
    const QString name = stringField(raw, { QStringLiteral("name") });
    device.insert(QStringLiteral("name"), name.isEmpty() ? deviceId : name);
    const QString type = stringField(raw, { QStringLiteral("type") });
    device.insert(QStringLiteral("type"), type.isEmpty() ? QStringLiteral("unknown") : type);

    const QString roomId = stringField(raw, { QStringLiteral("roomId"),
                                              QStringLiteral("room_id") });
    insertIfNotEmpty(device, QStringLiteral("roomId"), roomId);
    QString resolvedFloor = floor;
    if (resolvedFloor.isEmpty())
        resolvedFloor = stringField(raw, { QStringLiteral("floor") });
    insertIfNotEmpty(device, QStringLiteral("floor"), resolvedFloor);

    QJsonArray capabilities;
    for (const QString &capability : mapCapabilities(raw.value(QStringLiteral("capabilities")).toArray()))
        capabilities.append(capability);
    device.insert(QStringLiteral("capabilities"), capabilities);

    const QJsonObject state = raw.value(QStringLiteral("state")).toObject();
    device.insert(QStringLiteral("state"), state);

    const bool online = raw.contains(QStringLiteral("online"))
        ? raw.value(QStringLiteral("online")).toBool()
        : true;
    QString quality = stringField(raw, { QStringLiteral("quality") });
    if (quality != QLatin1String("confirmed") && quality != QLatin1String("estimated")
        && quality != QLatin1String("stale")) {
        quality = online ? QStringLiteral("confirmed") : QStringLiteral("stale");
    }
    device.insert(QStringLiteral("quality"), quality);
    device.insert(QStringLiteral("online"), online);
    device.insert(QStringLiteral("lastSeen"), isoFromLastSeen(raw));
    insertIfNotEmpty(device, QStringLiteral("vendor"),
                     stringField(raw, { QStringLiteral("vendor") }));
    insertIfNotEmpty(device, QStringLiteral("model"),
                     stringField(raw, { QStringLiteral("model") }));
    insertIfNotEmpty(device, QStringLiteral("source"),
                     stringField(raw, { QStringLiteral("source") }));
    return device;
}

QJsonObject HouseAdapter::sceneFromHomeGraph(const QJsonObject &raw)
{
    QString sceneId = stringField(raw, { QStringLiteral("sceneId"),
                                         QStringLiteral("scene_id"),
                                         QStringLiteral("entity_id"),
                                         QStringLiteral("id") });
    const QString name = stringField(raw, { QStringLiteral("name") });
    if (sceneId.isEmpty()) {
        const QString slug = slugify(name);
        sceneId = slug.isEmpty() ? QString() : QStringLiteral("scene-") + slug;
    }
    if (sceneId.isEmpty())
        return QJsonObject();
    sceneId.replace(QLatin1Char('.'), QLatin1Char('-'));

    const QString displayName = name.isEmpty() ? sceneId : name;
    QString riskLevel = stringField(raw, { QStringLiteral("riskLevel") });
    if (riskLevel != QLatin1String("low") && riskLevel != QLatin1String("medium")
        && riskLevel != QLatin1String("high")) {
        riskLevel.clear();
    }
    bool requiresConfirmation = false;
    if (raw.value(QStringLiteral("requiresConfirmation")).isBool()) {
        requiresConfirmation = raw.value(QStringLiteral("requiresConfirmation")).toBool();
    } else {
        const QString key = slugify(displayName);
        requiresConfirmation = key == QLatin1String("nuit") || key == QLatin1String("absence");
    }
    if (riskLevel.isEmpty()) {
        const QString key = slugify(displayName);
        if (requiresConfirmation)
            riskLevel = QStringLiteral("high");
        else if (key == QLatin1String("securite"))
            riskLevel = QStringLiteral("medium");
        else
            riskLevel = QStringLiteral("low");
    }
    if (riskLevel == QLatin1String("high"))
        requiresConfirmation = true;

    QJsonObject scene;
    scene.insert(QStringLiteral("sceneId"), sceneId);
    scene.insert(QStringLiteral("name"), displayName);
    insertIfNotEmpty(scene, QStringLiteral("description"),
                     stringField(raw, { QStringLiteral("description") }));
    insertIfNotEmpty(scene, QStringLiteral("icon"),
                     stringField(raw, { QStringLiteral("icon") }));
    scene.insert(QStringLiteral("requiresConfirmation"), requiresConfirmation);
    scene.insert(QStringLiteral("riskLevel"), riskLevel);
    return scene;
}

bool HouseAdapter::publish(const QString &topic, const QString &type, const QJsonObject &data)
{
    if (!m_eventBus)
        return false;
    return m_eventBus->publish(topic, type, data).isValid();
}

bool HouseAdapter::applyDevicesPayload(const QJsonArray &rawDevices)
{
    QHash<QString, QJsonObject> newDevices;
    QStringList newOrder;
    for (const QJsonValue &value : rawDevices) {
        const QJsonObject raw = value.toObject();
        const QString roomId = stringField(raw, { QStringLiteral("roomId"),
                                                  QStringLiteral("room_id") });
        QString floor;
        if (m_rooms.contains(roomId))
            floor = m_rooms.value(roomId).value(QStringLiteral("floor")).toString();
        const QJsonObject device = deviceFromHomeGraph(raw, floor);
        const QString deviceId = device.value(QStringLiteral("deviceId")).toString();
        if (deviceId.isEmpty() || newDevices.contains(deviceId))
            continue;
        newDevices.insert(deviceId, device);
        newOrder.append(deviceId);
    }

    bool published = false;
    for (const QString &deviceId : newOrder) {
        const QJsonObject device = newDevices.value(deviceId);
        if (!m_devices.contains(deviceId)) {
            if (publish(QStringLiteral("house"), QStringLiteral("device.added"), device))
                published = true;
            continue;
        }
        const QJsonObject previous = m_devices.value(deviceId);
        const QJsonObject newState = device.value(QStringLiteral("state")).toObject();
        const QJsonObject oldState = previous.value(QStringLiteral("state")).toObject();
        const bool onlineChanged = previous.value(QStringLiteral("online")).toBool()
            != device.value(QStringLiteral("online")).toBool();
        if (oldState != newState || onlineChanged) {
            QJsonObject data = newState;
            data.insert(QStringLiteral("quality"), device.value(QStringLiteral("quality")));
            data.insert(QStringLiteral("online"), device.value(QStringLiteral("online")));
            if (publish(QStringLiteral("device:") + deviceId, QStringLiteral("state.changed"),
                        data)) {
                published = true;
            }
        }
        if (withoutState(previous) != withoutState(device)) {
            QJsonObject updated = device;
            updated.remove(QStringLiteral("state"));
            if (publish(QStringLiteral("house"), QStringLiteral("device.updated"), updated))
                published = true;
        }
    }
    for (const QString &deviceId : m_deviceOrder) {
        if (newDevices.contains(deviceId))
            continue;
        QJsonObject data;
        data.insert(QStringLiteral("deviceId"), deviceId);
        if (publish(QStringLiteral("house"), QStringLiteral("device.removed"), data))
            published = true;
    }

    m_devices = newDevices;
    m_deviceOrder = newOrder;
    return published;
}

void HouseAdapter::onConnected()
{
    if (!m_active)
        return;
    m_connected = true;
    m_reconnectTimer->stop();
    m_pollTimer->stop();
    m_pendingAction.clear();
    m_refreshQueue = { QStringLiteral("list_rooms"), QStringLiteral("list_scenarios"),
                       QStringLiteral("list_devices") };
    emit connectedChanged(true);
    sendNextRequest();
}

void HouseAdapter::onDisconnected()
{
    const bool wasConnected = m_connected;
    m_connected = false;
    m_pollTimer->stop();
    m_requestTimer->stop();
    m_pendingAction.clear();
    m_refreshQueue.clear();
    if (wasConnected)
        emit connectedChanged(false);
    if (m_active)
        scheduleReconnect();
}

void HouseAdapter::onSocketError()
{
    if (m_active && !m_connected)
        scheduleReconnect();
}

void HouseAdapter::onPollTimeout()
{
    if (!m_active || !m_connected || !m_pendingAction.isEmpty()
        || !m_refreshQueue.isEmpty()) {
        return;
    }
    sendAction(QStringLiteral("list_devices"));
}

void HouseAdapter::onRequestTimeout()
{
    if (m_pendingAction.isEmpty())
        return;
    qCDebug(lcHouseAdapter) << "Délai dépassé pour" << m_pendingAction;
    m_pendingAction.clear();
    sendNextRequest();
}

void HouseAdapter::scheduleReconnect()
{
    if (!m_active || m_reconnectTimer->isActive())
        return;
    m_reconnectTimer->start();
}

void HouseAdapter::sendNextRequest()
{
    if (!m_active || !m_connected || !m_pendingAction.isEmpty())
        return;
    if (!m_refreshQueue.isEmpty()) {
        sendAction(m_refreshQueue.takeFirst());
        return;
    }
    if (m_hasData && !m_pollTimer->isActive())
        m_pollTimer->start(m_pollIntervalMs);
}

void HouseAdapter::sendAction(const QString &action)
{
    if (!m_active || !m_connected || m_socket->state() != QAbstractSocket::ConnectedState)
        return;
    m_pendingAction = action;
    QJsonObject request;
    request.insert(QStringLiteral("action"), action);
    QJsonObject params;
    request.insert(QStringLiteral("params"), params);
    m_socket->sendTextMessage(
        QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact)));
    m_requestTimer->start(m_requestTimeoutMs);
}

void HouseAdapter::onTextMessageReceived(const QString &message)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(message.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return;
    const QJsonObject response = document.object();
    // Messages de service (ready, pong) : ignorés, seules les réponses aux
    // actions portent le champ "ok".
    if (!response.contains(QStringLiteral("ok")))
        return;
    if (m_pendingAction.isEmpty())
        return;
    const QString action = m_pendingAction;
    m_pendingAction.clear();
    m_requestTimer->stop();
    handleActionResponse(action, response);
    sendNextRequest();
}

void HouseAdapter::handleActionResponse(const QString &action, const QJsonObject &response)
{
    if (!response.value(QStringLiteral("ok")).toBool()) {
        qCDebug(lcHouseAdapter) << "Réponse en erreur pour" << action
                                << response.value(QStringLiteral("error")).toString();
        return;
    }
    const QJsonObject data = response.value(QStringLiteral("data")).toObject();
    if (action == QLatin1String("list_rooms")) {
        m_rooms.clear();
        m_roomOrder.clear();
        const QJsonArray rawRooms = data.value(QStringLiteral("rooms")).toArray();
        for (const QJsonValue &value : rawRooms) {
            const QJsonObject room = roomFromHomeGraph(value.toObject());
            if (room.isEmpty())
                continue;
            const QString roomId = room.value(QStringLiteral("roomId")).toString();
            if (m_rooms.contains(roomId))
                continue;
            m_rooms.insert(roomId, room);
            m_roomOrder.append(roomId);
        }
    } else if (action == QLatin1String("list_scenarios")) {
        m_scenes.clear();
        const QJsonArray rawScenes = data.value(QStringLiteral("scenarios")).toArray();
        for (const QJsonValue &value : rawScenes) {
            const QJsonObject scene = sceneFromHomeGraph(value.toObject());
            if (!scene.isEmpty())
                m_scenes.append(scene);
        }
    } else if (action == QLatin1String("list_devices")) {
        applyDevicesPayload(data.value(QStringLiteral("devices")).toArray());
        m_hasData = true;
        emit dataUpdated();
    }
}
