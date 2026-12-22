#include "NetworkAdapter.h"

#include "EventBus.h"

#include <QAbstractSocket>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QTimer>
#include <QWebSocket>
#include <QWebSocketProtocol>

Q_LOGGING_CATEGORY(lcNetworkAdapter, "exo.api.network")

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

void insertIfNotEmpty(QJsonObject &object, const QString &key, const QString &value)
{
    if (!value.isEmpty())
        object.insert(key, value);
}

} // namespace

NetworkAdapter::NetworkAdapter(EventBus *eventBus, QObject *parent)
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

    connect(m_socket, &QWebSocket::connected, this, &NetworkAdapter::onConnected);
    connect(m_socket, &QWebSocket::disconnected, this, &NetworkAdapter::onDisconnected);
    connect(m_socket, &QWebSocket::textMessageReceived, this,
            &NetworkAdapter::onTextMessageReceived);
    connect(m_socket, &QWebSocket::errorOccurred, this,
            [this](QAbstractSocket::SocketError) { onSocketError(); });
    connect(m_pollTimer, &QTimer::timeout, this, &NetworkAdapter::onPollTimeout);
    connect(m_requestTimer, &QTimer::timeout, this, &NetworkAdapter::onRequestTimeout);
    connect(m_reconnectTimer, &QTimer::timeout, this, [this]() {
        if (!m_active || m_connected)
            return;
        m_pendingAction.clear();
        m_requestTimer->stop();
        m_socket->abort();
        m_socket->open(m_url);
    });
}

NetworkAdapter::~NetworkAdapter()
{
    stop();
}

void NetworkAdapter::setEventBus(EventBus *eventBus)
{
    m_eventBus = eventBus;
}

EventBus *NetworkAdapter::eventBus() const
{
    return m_eventBus;
}

void NetworkAdapter::setServiceUrl(const QUrl &url)
{
    m_url = url;
    if (m_active && !m_connected)
        scheduleReconnect();
}

QUrl NetworkAdapter::serviceUrl() const
{
    return m_url;
}

void NetworkAdapter::setPollIntervalMs(int ms)
{
    if (ms < 10)
        return;
    m_pollIntervalMs = ms;
    m_pollTimer->setInterval(ms);
}

int NetworkAdapter::pollIntervalMs() const
{
    return m_pollIntervalMs;
}

void NetworkAdapter::setRequestTimeoutMs(int ms)
{
    if (ms < 10)
        return;
    m_requestTimeoutMs = ms;
}

int NetworkAdapter::requestTimeoutMs() const
{
    return m_requestTimeoutMs;
}

void NetworkAdapter::setReconnectDelayMs(int ms)
{
    if (ms < 10)
        return;
    m_reconnectDelayMs = ms;
    m_reconnectTimer->setInterval(ms);
}

int NetworkAdapter::reconnectDelayMs() const
{
    return m_reconnectDelayMs;
}

void NetworkAdapter::start()
{
    if (m_active)
        return;
    if (!m_url.isValid() || m_url.isEmpty()) {
        qCWarning(lcNetworkAdapter) << "URL du service réseau invalide";
        return;
    }
    m_active = true;
    m_hasData = false;
    m_pendingAction.clear();
    m_socket->abort();
    m_socket->open(m_url);
}

void NetworkAdapter::stop()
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

bool NetworkAdapter::isActive() const
{
    return m_active;
}

bool NetworkAdapter::isConnected() const
{
    return m_connected;
}

bool NetworkAdapter::hasData() const
{
    return m_hasData;
}

QList<QJsonObject> NetworkAdapter::nodes() const
{
    return m_nodes;
}

QList<QJsonObject> NetworkAdapter::links() const
{
    return m_links;
}

QJsonObject NetworkAdapter::mapJson() const
{
    QJsonArray nodeArray;
    for (const QJsonObject &node : m_nodes)
        nodeArray.append(node);
    QJsonArray linkArray;
    for (const QJsonObject &link : m_links)
        linkArray.append(link);
    const QString generated = m_generatedAt.isEmpty()
        ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
        : m_generatedAt;
    QJsonObject map;
    map.insert(QStringLiteral("generatedAt"), generated);
    map.insert(QStringLiteral("nodes"), nodeArray);
    map.insert(QStringLiteral("links"), linkArray);
    return map;
}

QJsonObject NetworkAdapter::nodeFromService(const QJsonObject &raw)
{
    const QString ip = stringField(raw, { QStringLiteral("ip") });
    const QString mac = stringField(raw, { QStringLiteral("mac") });
    QString id = stringField(raw, { QStringLiteral("id"), QStringLiteral("id_exo") });
    if (id.isEmpty())
        id = !mac.isEmpty() ? mac : ip;
    if (id.isEmpty())
        return QJsonObject();

    QString name = stringField(raw, { QStringLiteral("name"),
                                      QStringLiteral("hostname") });
    if (name.isEmpty())
        name = id;
    QString type = stringField(raw, { QStringLiteral("type") });
    if (type.isEmpty())
        type = QStringLiteral("unknown");
    const bool online = raw.contains(QStringLiteral("online"))
        ? raw.value(QStringLiteral("online")).toBool()
        : true;

    QJsonObject node;
    node.insert(QStringLiteral("id"), id);
    node.insert(QStringLiteral("name"), name);
    node.insert(QStringLiteral("type"), type);
    node.insert(QStringLiteral("online"), online);
    insertIfNotEmpty(node, QStringLiteral("ip"), ip);
    insertIfNotEmpty(node, QStringLiteral("mac"), mac);
    insertIfNotEmpty(node, QStringLiteral("roomId"),
                     stringField(raw, { QStringLiteral("roomId"),
                                        QStringLiteral("room_id") }));
    insertIfNotEmpty(node, QStringLiteral("vendor"),
                     stringField(raw, { QStringLiteral("vendor") }));
    return node;
}

QJsonObject NetworkAdapter::linkFromService(const QJsonObject &raw)
{
    const QString source = stringField(raw, { QStringLiteral("source"),
                                              QStringLiteral("from_id") });
    const QString target = stringField(raw, { QStringLiteral("target"),
                                              QStringLiteral("to_id") });
    if (source.isEmpty() || target.isEmpty())
        return QJsonObject();
    QString type = stringField(raw, { QStringLiteral("type") });
    if (type.isEmpty())
        type = QStringLiteral("unknown");
    QJsonObject link;
    link.insert(QStringLiteral("source"), source);
    link.insert(QStringLiteral("target"), target);
    link.insert(QStringLiteral("type"), type);
    return link;
}

QJsonObject NetworkAdapter::mapFromService(const QJsonArray &rawNodes,
                                           const QJsonArray &rawLinks,
                                           const QString &generatedAt)
{
    QJsonArray nodes;
    for (const QJsonValue &value : rawNodes) {
        const QJsonObject node = nodeFromService(value.toObject());
        if (!node.isEmpty())
            nodes.append(node);
    }
    QJsonArray links;
    for (const QJsonValue &value : rawLinks) {
        const QJsonObject link = linkFromService(value.toObject());
        if (!link.isEmpty())
            links.append(link);
    }
    QJsonObject map;
    map.insert(QStringLiteral("generatedAt"),
               generatedAt.isEmpty() ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                                     : generatedAt);
    map.insert(QStringLiteral("nodes"), nodes);
    map.insert(QStringLiteral("links"), links);
    return map;
}

int NetworkAdapter::onlineCount(const QJsonArray &nodes)
{
    int count = 0;
    for (const QJsonValue &value : nodes) {
        if (value.toObject().value(QStringLiteral("online")).toBool())
            ++count;
    }
    return count;
}

void NetworkAdapter::onConnected()
{
    if (!m_active)
        return;
    m_connected = true;
    m_reconnectTimer->stop();
    m_pollTimer->stop();
    m_pendingAction.clear();
    emit connectedChanged(true);
    sendAction(QStringLiteral("get_topology"));
}

void NetworkAdapter::onDisconnected()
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

void NetworkAdapter::onSocketError()
{
    if (m_active && !m_connected)
        scheduleReconnect();
}

void NetworkAdapter::onPollTimeout()
{
    if (!m_active || !m_connected || !m_pendingAction.isEmpty())
        return;
    sendAction(QStringLiteral("get_topology"));
}

void NetworkAdapter::onRequestTimeout()
{
    if (m_pendingAction.isEmpty())
        return;
    qCDebug(lcNetworkAdapter) << "Délai dépassé pour" << m_pendingAction;
    m_pendingAction.clear();
    if (m_hasData && !m_pollTimer->isActive())
        m_pollTimer->start(m_pollIntervalMs);
}

void NetworkAdapter::scheduleReconnect()
{
    if (!m_active || m_reconnectTimer->isActive())
        return;
    m_reconnectTimer->start();
}

void NetworkAdapter::sendAction(const QString &action)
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

void NetworkAdapter::onTextMessageReceived(const QString &message)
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

void NetworkAdapter::handleActionResponse(const QJsonObject &response)
{
    if (!response.value(QStringLiteral("ok")).toBool()) {
        qCDebug(lcNetworkAdapter) << "Réponse en erreur :"
                                  << response.value(QStringLiteral("error")).toString();
        return;
    }
    const QJsonObject data = response.value(QStringLiteral("data")).toObject();
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QJsonObject map = mapFromService(data.value(QStringLiteral("nodes")).toArray(),
                                           data.value(QStringLiteral("links")).toArray(),
                                           now.toString(Qt::ISODate));
    const QJsonArray nodeArray = map.value(QStringLiteral("nodes")).toArray();
    const QJsonArray linkArray = map.value(QStringLiteral("links")).toArray();

    const QList<QJsonObject> newNodeList = [&nodeArray]() {
        QList<QJsonObject> list;
        for (const QJsonValue &value : nodeArray)
            list.append(value.toObject());
        return list;
    }();
    const QList<QJsonObject> newLinkList = [&linkArray]() {
        QList<QJsonObject> list;
        for (const QJsonValue &value : linkArray)
            list.append(value.toObject());
        return list;
    }();
    const bool changed = m_hasData && (newNodeList != m_nodes || newLinkList != m_links);

    m_nodes = newNodeList;
    m_links = newLinkList;
    m_generatedAt = now.toString(Qt::ISODate);
    const bool firstData = !m_hasData;
    m_hasData = true;

    if (changed) {
        QJsonObject eventData;
        eventData.insert(QStringLiteral("generatedAt"), m_generatedAt);
        eventData.insert(QStringLiteral("nodeCount"), nodeArray.size());
        eventData.insert(QStringLiteral("onlineCount"), onlineCount(nodeArray));
        publish(QStringLiteral("network"), QStringLiteral("network.updated"), eventData);
    }
    if (firstData || changed)
        emit dataUpdated();
}

bool NetworkAdapter::publish(const QString &topic, const QString &type, const QJsonObject &data)
{
    if (!m_eventBus)
        return false;
    return m_eventBus->publish(topic, type, data).isValid();
}
