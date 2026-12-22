#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QUrl>

#include <functional>

class EventBus;
class QTimer;
class QWebSocket;

// Adaptateur de la carte réseau de l'API v1 (T-16, débloque CM-18).
//
// Lit la carte réseau depuis le service existant python/network
// (network_map_service, WebSocket ws://127.0.0.1:8790) sans le modifier.
// Le service est lu en lecture seule avec l'action get_topology qui renvoie
// {nodes, links}. Les nœuds et liens sont convertis aux schémas NetworkNode
// et NetworkLink du contrat HTTP. Aucune donnée secrète n'est copiée.
//
// À chaque interrogation, la carte est comparée au cache : un changement
// publie network.updated sur le sujet network avec {generatedAt, nodeCount,
// onlineCount}.
class NetworkAdapter : public QObject
{
    Q_OBJECT

public:
    static constexpr int kDefaultPollIntervalMs = 5000;
    static constexpr int kDefaultRequestTimeoutMs = 3000;
    static constexpr int kDefaultReconnectDelayMs = 3000;

    explicit NetworkAdapter(EventBus *eventBus = nullptr, QObject *parent = nullptr);
    ~NetworkAdapter() override;

    void setEventBus(EventBus *eventBus);
    EventBus *eventBus() const;

    void setServiceUrl(const QUrl &url);
    QUrl serviceUrl() const;

    void setPollIntervalMs(int ms);
    int pollIntervalMs() const;
    void setRequestTimeoutMs(int ms);
    int requestTimeoutMs() const;
    void setReconnectDelayMs(int ms);
    int reconnectDelayMs() const;

    void start();
    void stop();
    bool isActive() const;
    bool isConnected() const;
    bool hasData() const;

    QList<QJsonObject> nodes() const;
    QList<QJsonObject> links() const;
    // Schéma NetworkMap : {generatedAt, nodes, links}.
    QJsonObject mapJson() const;

    // Conversions depuis le service réseau (statiques, testables).
    static QJsonObject nodeFromService(const QJsonObject &raw);
    static QJsonObject linkFromService(const QJsonObject &raw);
    static QJsonObject mapFromService(const QJsonArray &rawNodes,
                                      const QJsonArray &rawLinks,
                                      const QString &generatedAt = QString());
    static int onlineCount(const QJsonArray &nodes);

signals:
    void connectedChanged(bool connected);
    void dataUpdated();

private:
    void onConnected();
    void onDisconnected();
    void onSocketError();
    void onPollTimeout();
    void onRequestTimeout();
    void onTextMessageReceived(const QString &message);
    void scheduleReconnect();
    void sendAction(const QString &action);
    void handleActionResponse(const QJsonObject &response);
    bool publish(const QString &topic, const QString &type, const QJsonObject &data);

    EventBus *m_eventBus = nullptr;
    QWebSocket *m_socket = nullptr;
    QTimer *m_pollTimer = nullptr;
    QTimer *m_requestTimer = nullptr;
    QTimer *m_reconnectTimer = nullptr;

    QUrl m_url = QUrl(QStringLiteral("ws://127.0.0.1:8790"));
    QString m_pendingAction;
    bool m_active = false;
    bool m_connected = false;
    bool m_hasData = false;
    int m_pollIntervalMs = kDefaultPollIntervalMs;
    int m_requestTimeoutMs = kDefaultRequestTimeoutMs;
    int m_reconnectDelayMs = kDefaultReconnectDelayMs;

    QList<QJsonObject> m_nodes;
    QList<QJsonObject> m_links;
    QString m_generatedAt;
};
