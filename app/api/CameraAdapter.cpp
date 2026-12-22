#include "CameraAdapter.h"

#include "EventBus.h"

#include <QAbstractSocket>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QTimer>
#include <QWebSocket>
#include <QWebSocketProtocol>

Q_LOGGING_CATEGORY(lcCameraAdapter, "exo.api.camera")

namespace {

QString stringField(const QJsonObject &object, const QStringList &keys)
{
    for (const QString &key : keys) {
        const QJsonValue value = object.value(key);
        if (value.isString() && !value.toString().trimmed().isEmpty())
            return value.toString().trimmed();
    }
    return QString();
}

bool sameState(const QJsonObject &left, const QJsonObject &right)
{
    return left.value(QStringLiteral("online")).toBool()
               == right.value(QStringLiteral("online")).toBool()
        && left.value(QStringLiteral("private")).toBool()
               == right.value(QStringLiteral("private")).toBool()
        && left.value(QStringLiteral("streamAvailable")).toBool()
               == right.value(QStringLiteral("streamAvailable")).toBool();
}

} // namespace

CameraAdapter::CameraAdapter(EventBus *eventBus, QObject *parent)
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

    connect(m_socket, &QWebSocket::connected, this, &CameraAdapter::onConnected);
    connect(m_socket, &QWebSocket::disconnected, this, &CameraAdapter::onDisconnected);
    connect(m_socket, &QWebSocket::textMessageReceived, this,
            &CameraAdapter::onTextMessageReceived);
    connect(m_socket, &QWebSocket::errorOccurred, this,
            [this](QAbstractSocket::SocketError) { onSocketError(); });
    connect(m_pollTimer, &QTimer::timeout, this, &CameraAdapter::onPollTimeout);
    connect(m_requestTimer, &QTimer::timeout, this, &CameraAdapter::onRequestTimeout);
    connect(m_reconnectTimer, &QTimer::timeout, this, [this]() {
        if (!m_active || m_connected)
            return;
        m_pendingAction.clear();
        m_requestTimer->stop();
        m_socket->abort();
        m_socket->open(m_url);
    });
}

CameraAdapter::~CameraAdapter()
{
    stop();
}

void CameraAdapter::setEventBus(EventBus *eventBus)
{
    m_eventBus = eventBus;
}

EventBus *CameraAdapter::eventBus() const
{
    return m_eventBus;
}

void CameraAdapter::setServiceUrl(const QUrl &url)
{
    m_url = url;
    if (m_active && !m_connected)
        scheduleReconnect();
}

QUrl CameraAdapter::serviceUrl() const
{
    return m_url;
}

void CameraAdapter::setPollIntervalMs(int ms)
{
    if (ms < 10)
        return;
    m_pollIntervalMs = ms;
    m_pollTimer->setInterval(ms);
}

int CameraAdapter::pollIntervalMs() const
{
    return m_pollIntervalMs;
}

void CameraAdapter::setRequestTimeoutMs(int ms)
{
    if (ms < 10)
        return;
    m_requestTimeoutMs = ms;
}

int CameraAdapter::requestTimeoutMs() const
{
    return m_requestTimeoutMs;
}

void CameraAdapter::setReconnectDelayMs(int ms)
{
    if (ms < 10)
        return;
    m_reconnectDelayMs = ms;
    m_reconnectTimer->setInterval(ms);
}

int CameraAdapter::reconnectDelayMs() const
{
    return m_reconnectDelayMs;
}

void CameraAdapter::start()
{
    if (m_active)
        return;
    if (!m_url.isValid() || m_url.isEmpty()) {
        qCWarning(lcCameraAdapter) << "URL du service caméra invalide";
        return;
    }
    m_active = true;
    m_hasData = false;
    m_pendingAction.clear();
    m_socket->abort();
    m_socket->open(m_url);
}

void CameraAdapter::stop()
{
    const bool wasConnected = m_connected;
    m_active = false;
    m_connected = false;
    m_pollTimer->stop();
    m_requestTimer->stop();
    m_reconnectTimer->stop();
    m_pendingAction.clear();
    if (m_socket && m_socket->state() != QAbstractSocket::UnconnectedState)
        m_socket->abort();
    if (wasConnected)
        emit connectedChanged(false);
}

bool CameraAdapter::isActive() const
{
    return m_active;
}

bool CameraAdapter::isConnected() const
{
    return m_connected;
}

bool CameraAdapter::hasData() const
{
    return m_hasData;
}

QList<QJsonObject> CameraAdapter::cameras() const
{
    QList<QJsonObject> result;
    result.reserve(m_cameraOrder.size());
    for (const QString &cameraId : m_cameraOrder) {
        const QJsonObject camera = m_cameras.value(cameraId);
        if (!camera.isEmpty())
            result.append(camera);
    }
    return result;
}

QJsonObject CameraAdapter::camera(const QString &cameraId) const
{
    return m_cameras.value(cameraId);
}

QJsonObject CameraAdapter::camerasSnapshot() const
{
    QJsonArray items;
    for (const QJsonObject &camera : cameras())
        items.append(camera);
    QJsonObject snapshot;
    snapshot.insert(QStringLiteral("items"), items);
    return snapshot;
}

bool CameraAdapter::requestServiceData(const QString &action,
                                       const QJsonObject &params,
                                       const QString &requestId,
                                       int timeoutMs,
                                       QJsonObject *data,
                                       bool *timedOut) const
{
    if (data)
        *data = QJsonObject();
    if (timedOut)
        *timedOut = false;
    if (!m_url.isValid() || m_url.isEmpty())
        return false;

    QWebSocket socket;
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    bool done = false;
    bool success = false;
    QJsonObject result;
    const auto quit = [&done, &loop]() {
        if (done)
            return;
        done = true;
        loop.quit();
    };

    QObject::connect(&socket, &QWebSocket::connected, &socket, [&]() {
        QJsonObject request;
        request.insert(QStringLiteral("action"), action);
        request.insert(QStringLiteral("params"), params);
        if (!requestId.isEmpty())
            request.insert(QStringLiteral("id"), requestId);
        socket.sendTextMessage(
            QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact)));
    });
    QObject::connect(&socket, &QWebSocket::textMessageReceived, &socket,
                     [&](const QString &message) {
        QJsonParseError parseError;
        const QJsonDocument document =
            QJsonDocument::fromJson(message.toUtf8(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject())
            return;
        const QJsonObject response = document.object();
        if (!response.contains(QStringLiteral("ok")))
            return;
        if (!requestId.isEmpty() && response.contains(QStringLiteral("id"))
            && response.value(QStringLiteral("id")).toString() != requestId) {
            return;
        }
        if (!response.value(QStringLiteral("ok")).toBool()) {
            quit();
            return;
        }
        result = response.value(QStringLiteral("data")).toObject();
        success = true;
        quit();
    });
    QObject::connect(&socket, &QWebSocket::errorOccurred, &socket,
                     [&](QAbstractSocket::SocketError) { quit(); });
    QObject::connect(&socket, &QWebSocket::disconnected, &socket, [&]() {
        if (!done)
            quit();
    });
    QObject::connect(&timer, &QTimer::timeout, &timer, [&]() {
        if (timedOut)
            *timedOut = true;
        quit();
    });

    timer.start(timeoutMs);
    socket.open(m_url);
    if (!done)
        loop.exec();
    timer.stop();
    if (socket.state() != QAbstractSocket::UnconnectedState)
        socket.abort();
    if (!success)
        return false;
    if (data)
        *data = result;
    return true;
}

bool CameraAdapter::resolveStreamUrl(const QString &cameraId,
                                     QString *sourceUrl,
                                     QString *error) const
{
    if (sourceUrl)
        sourceUrl->clear();
    if (error)
        error->clear();
    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (!m_url.isValid() || m_url.isEmpty())
        return fail(QStringLiteral("Service caméra indisponible"));
    const SourceRef ref = m_sourceRefs.value(cameraId);
    if (ref.serial.trimmed().isEmpty())
        return fail(QStringLiteral("Source de flux indisponible"));

    QJsonObject params;
    params.insert(QStringLiteral("serial"), ref.serial);
    params.insert(QStringLiteral("channel"), ref.channel);
    params.insert(QStringLiteral("quality"), 2);
    QJsonObject data;
    bool timedOut = false;
    if (!requestServiceData(QStringLiteral("get_stream_url"), params,
                            QStringLiteral("stream-source"), kServiceTimeoutMs,
                            &data, &timedOut)) {
        return fail(timedOut ? QStringLiteral("Délai dépassé pour la source vidéo")
                             : QStringLiteral("Source de flux indisponible"));
    }

    const QString url = data.value(QStringLiteral("url")).toString().trimmed();
    const QUrl parsed(url);
    const QString scheme = parsed.scheme().toLower();
    const bool schemeAllowed = scheme == QLatin1String("http")
        || scheme == QLatin1String("https") || scheme == QLatin1String("rtsp")
        || scheme == QLatin1String("rtsps");
    if (url.isEmpty() || !parsed.isValid() || !schemeAllowed
        || parsed.host().isEmpty() || url.contains(QLatin1Char('\r'))
        || url.contains(QLatin1Char('\n'))) {
        return fail(QStringLiteral("Source de flux indisponible"));
    }
    if (sourceUrl)
        *sourceUrl = url;
    return true;
}

bool CameraAdapter::captureSnapshot(const QString &cameraId, QByteArray *jpeg) const
{
    if (jpeg)
        jpeg->clear();
    const SourceRef ref = m_sourceRefs.value(cameraId);
    if (ref.serial.trimmed().isEmpty())
        return false;
    QJsonObject params;
    params.insert(QStringLiteral("serial"), ref.serial);
    params.insert(QStringLiteral("channel"), ref.channel);
    QJsonObject data;
    if (!requestServiceData(QStringLiteral("get_snapshot"), params,
                            QStringLiteral("snapshot-request"), kServiceTimeoutMs,
                            &data, nullptr)) {
        return false;
    }

    const QString image = data.value(QStringLiteral("image")).toString().trimmed();
    const QString prefix = QStringLiteral("data:image/jpeg;base64,");
    if (!image.startsWith(prefix))
        return false;
    const QByteArray encoded = image.mid(prefix.size()).toLatin1();
    constexpr int kMaxSnapshotBytes = 10 * 1024 * 1024;
    if (encoded.isEmpty()
        || encoded.size() > ((kMaxSnapshotBytes + 2) / 3) * 4 + 64) {
        return false;
    }
    const QByteArray decoded =
        QByteArray::fromBase64(encoded, QByteArray::AbortOnBase64DecodingErrors);
    static const QByteArray kJpegSoi("\xFF\xD8\xFF", 3);
    static const QByteArray kJpegEoi("\xFF\xD9", 2);
    if (decoded.size() <= kJpegSoi.size() + kJpegEoi.size()
        || decoded.size() > kMaxSnapshotBytes || !decoded.startsWith(kJpegSoi)
        || !decoded.endsWith(kJpegEoi)) {
        return false;
    }
    if (jpeg)
        *jpeg = decoded;
    return true;
}

QJsonObject CameraAdapter::cameraFromService(const QJsonObject &raw)
{
    const QString cameraId = stringField(raw, { QStringLiteral("cameraId"),
                                                QStringLiteral("id"),
                                                QStringLiteral("serial") });
    if (cameraId.isEmpty())
        return QJsonObject();
    QString name = stringField(raw, { QStringLiteral("name"),
                                      QStringLiteral("display_name") });
    if (name.isEmpty())
        name = cameraId;
    const bool online = raw.contains(QStringLiteral("online"))
        ? raw.value(QStringLiteral("online")).toBool()
        : true;
    bool isPrivate = false;
    if (raw.value(QStringLiteral("private")).isBool())
        isPrivate = raw.value(QStringLiteral("private")).toBool();
    else if (raw.value(QStringLiteral("isPrivate")).isBool())
        isPrivate = raw.value(QStringLiteral("isPrivate")).toBool();
    bool streamAvailable = online;
    if (raw.value(QStringLiteral("streamAvailable")).isBool())
        streamAvailable = raw.value(QStringLiteral("streamAvailable")).toBool();

    QJsonObject camera;
    camera.insert(QStringLiteral("cameraId"), cameraId);
    camera.insert(QStringLiteral("name"), name);
    camera.insert(QStringLiteral("online"), online);
    camera.insert(QStringLiteral("private"), isPrivate);
    camera.insert(QStringLiteral("streamAvailable"), streamAvailable);
    const QString roomId = stringField(raw, { QStringLiteral("roomId"),
                                              QStringLiteral("room_id") });
    if (!roomId.isEmpty())
        camera.insert(QStringLiteral("roomId"), roomId);

    QJsonArray capabilities;
    if (raw.value(QStringLiteral("capabilities")).isArray()) {
        for (const QJsonValue &value : raw.value(QStringLiteral("capabilities")).toArray()) {
            const QString capability = value.toString().trimmed();
            if (!capability.isEmpty())
                capabilities.append(capability);
        }
    } else {
        capabilities.append(QStringLiteral("snapshot"));
        capabilities.append(QStringLiteral("stream"));
    }
    camera.insert(QStringLiteral("capabilities"), capabilities);

    const QString lastSnapshotAt = stringField(raw, { QStringLiteral("lastSnapshotAt") });
    if (!lastSnapshotAt.isEmpty()) {
        const QDateTime parsed = QDateTime::fromString(lastSnapshotAt, Qt::ISODate);
        if (parsed.isValid())
            camera.insert(QStringLiteral("lastSnapshotAt"),
                          parsed.toUTC().toString(Qt::ISODate));
    }
    return camera;
}

QJsonObject CameraAdapter::statePayload(const QJsonObject &camera)
{
    QJsonObject state;
    state.insert(QStringLiteral("online"), camera.value(QStringLiteral("online")).toBool());
    state.insert(QStringLiteral("private"), camera.value(QStringLiteral("private")).toBool());
    state.insert(QStringLiteral("streamAvailable"),
                 camera.value(QStringLiteral("streamAvailable")).toBool());
    return state;
}

bool CameraAdapter::applyCamerasPayload(const QJsonArray &rawDevices)
{
    QHash<QString, QJsonObject> newCameras;
    QHash<QString, SourceRef> newSourceRefs;
    QStringList newOrder;
    for (const QJsonValue &value : rawDevices) {
        const QJsonObject raw = value.toObject();
        const QJsonObject camera = cameraFromService(raw);
        const QString cameraId = camera.value(QStringLiteral("cameraId")).toString();
        if (cameraId.isEmpty() || newCameras.contains(cameraId))
            continue;
        newCameras.insert(cameraId, camera);
        SourceRef sourceRef;
        sourceRef.serial = stringField(raw, { QStringLiteral("serial") });
        const QJsonValue channelValue = raw.value(QStringLiteral("channel"));
        if (channelValue.isDouble()) {
            const int channel = channelValue.toInt(1);
            if (channel >= 1)
                sourceRef.channel = channel;
        } else if (channelValue.isString()) {
            bool ok = false;
            const int channel = channelValue.toString().trimmed().toInt(&ok);
            if (ok && channel >= 1)
                sourceRef.channel = channel;
        }
        newSourceRefs.insert(cameraId, sourceRef);
        newOrder.append(cameraId);
    }

    const bool initial = !m_hasData;
    bool published = false;
    if (!initial) {
        for (const QString &cameraId : newOrder) {
            const QJsonObject camera = newCameras.value(cameraId);
            const bool isNew = !m_cameras.contains(cameraId);
            if (!isNew && sameState(m_cameras.value(cameraId), camera))
                continue;
            // Nouvelle caméra ou changement d'état : camera.state.changed.
            if (publish(QStringLiteral("camera:") + cameraId,
                        QStringLiteral("camera.state.changed"), statePayload(camera))) {
                published = true;
            }
        }
    }

    const bool cacheChanged = m_cameras != newCameras || m_cameraOrder != newOrder;
    m_cameras = newCameras;
    m_sourceRefs = newSourceRefs;
    m_cameraOrder = newOrder;
    const bool firstData = !m_hasData;
    m_hasData = true;
    if (firstData || published || cacheChanged)
        emit dataUpdated();
    return published;
}

void CameraAdapter::onConnected()
{
    if (!m_active)
        return;
    m_connected = true;
    m_reconnectTimer->stop();
    m_pollTimer->stop();
    m_pendingAction.clear();
    emit connectedChanged(true);
    sendAction(QStringLiteral("list_cameras"));
}

void CameraAdapter::onDisconnected()
{
    const bool wasConnected = m_connected;
    m_connected = false;
    m_pollTimer->stop();
    m_requestTimer->stop();
    m_pendingAction.clear();
    if (wasConnected)
        emit connectedChanged(false);
    if (m_active)
        scheduleReconnect();
}

void CameraAdapter::onSocketError()
{
    if (m_active && !m_connected)
        scheduleReconnect();
}

void CameraAdapter::onPollTimeout()
{
    if (!m_active || !m_connected || !m_pendingAction.isEmpty())
        return;
    sendAction(QStringLiteral("list_cameras"));
}

void CameraAdapter::onRequestTimeout()
{
    if (m_pendingAction.isEmpty())
        return;
    qCDebug(lcCameraAdapter) << "Délai dépassé pour" << m_pendingAction;
    m_pendingAction.clear();
    if (m_hasData && !m_pollTimer->isActive())
        m_pollTimer->start(m_pollIntervalMs);
}

void CameraAdapter::scheduleReconnect()
{
    if (!m_active || m_reconnectTimer->isActive())
        return;
    m_reconnectTimer->start();
}

void CameraAdapter::sendAction(const QString &action)
{
    if (!m_active || !m_connected || m_socket->state() != QAbstractSocket::ConnectedState)
        return;
    m_pendingAction = action;
    QJsonObject request;
    request.insert(QStringLiteral("action"), action);
    request.insert(QStringLiteral("params"), QJsonObject());
    m_socket->sendTextMessage(
        QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact)));
    m_requestTimer->start(m_requestTimeoutMs);
}

void CameraAdapter::onTextMessageReceived(const QString &message)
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
    m_pendingAction.clear();
    m_requestTimer->stop();
    handleActionResponse(response);
    if (m_active && m_connected && m_hasData && !m_pollTimer->isActive())
        m_pollTimer->start(m_pollIntervalMs);
}

void CameraAdapter::handleActionResponse(const QJsonObject &response)
{
    if (!response.value(QStringLiteral("ok")).toBool()) {
        qCDebug(lcCameraAdapter) << "Réponse en erreur :"
                                 << response.value(QStringLiteral("error")).toString();
        return;
    }
    const QJsonObject data = response.value(QStringLiteral("data")).toObject();
    applyCamerasPayload(data.value(QStringLiteral("devices")).toArray());
}

bool CameraAdapter::publish(const QString &topic, const QString &type, const QJsonObject &data)
{
    if (!m_eventBus)
        return false;
    return m_eventBus->publish(topic, type, data).isValid();
}
