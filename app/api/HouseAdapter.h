#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>

class EventBus;
class QTimer;
class QWebSocket;

// Adaptateur maison de l'API v1 (T-15).
//
// Lit les pièces, les appareils et les scènes depuis le service domotique
// existant (HomeGraph, WebSocket ws://127.0.0.1:8784) sans le modifier.
// Le service est lu en lecture seule avec les actions list_rooms,
// list_devices et list_scenarios. Les appareils sont comparés à chaque
// interrogation : un changement d'état ou de présence publie state.changed
// sur le sujet device:<id> (routé aussi vers house par TopicFilter), un
// nouvel appareil publie device.added, un appareil retiré device.removed.
//
// Aucune donnée secrète n'est publiée. Aucun événement n'est émis tant que
// l'adaptateur n'est pas démarré (start()).
class HouseAdapter : public QObject
{
    Q_OBJECT

public:
    static constexpr int kDefaultPollIntervalMs = 1000;
    static constexpr int kDefaultRequestTimeoutMs = 3000;
    static constexpr int kDefaultReconnectDelayMs = 3000;

    explicit HouseAdapter(EventBus *eventBus = nullptr, QObject *parent = nullptr);
    ~HouseAdapter() override;

    void setEventBus(EventBus *eventBus);
    EventBus *eventBus() const;

    void setHomeGraphUrl(const QUrl &url);
    QUrl homeGraphUrl() const;

    void setPollIntervalMs(int ms);
    int pollIntervalMs() const;
    void setRequestTimeoutMs(int ms);
    int requestTimeoutMs() const;
    void setReconnectDelayMs(int ms);
    int reconnectDelayMs() const;

    // Ouvre la connexion au service domotique et démarre la lecture.
    // Sans effet si déjà démarré. stop() ferme la connexion et les minuteurs.
    void start();
    void stop();
    bool isActive() const;
    bool isConnected() const;
    // Vrai après la première lecture réussie des appareils.
    bool hasData() const;

    // Cache local au format du contrat HTTP (schémas Room, Device, Scene).
    QList<QJsonObject> rooms() const;
    QList<QJsonObject> devices() const;
    QJsonObject device(const QString &deviceId) const;
    QList<QJsonObject> scenes() const;
    // Contenu du sujet house du snapshot : {devices, rooms, scenes}.
    QJsonObject houseSnapshot() const;

    // Conversions depuis le format HomeGraph (statiques, testables).
    static QJsonObject roomFromHomeGraph(const QJsonObject &raw);
    static QJsonObject deviceFromHomeGraph(const QJsonObject &raw,
                                           const QString &floor = QString());
    static QJsonObject sceneFromHomeGraph(const QJsonObject &raw);

    // Applique une liste d'appareils HomeGraph (réponse list_devices) :
    // met à jour le cache et publie les événements. Retourne vrai si au
    // moins un événement a été publié.
    bool applyDevicesPayload(const QJsonArray &rawDevices);

signals:
    void connectedChanged(bool connected);
    void dataUpdated();

private:
    void onConnected();
    void onDisconnected();
    void onTextMessageReceived(const QString &message);
    void onSocketError();
    void onPollTimeout();
    void onRequestTimeout();
    void scheduleReconnect();
    void sendNextRequest();
    void sendAction(const QString &action);
    void handleActionResponse(const QString &action, const QJsonObject &response);
    bool publish(const QString &topic, const QString &type, const QJsonObject &data);

    EventBus *m_eventBus = nullptr;
    QWebSocket *m_socket = nullptr;
    QTimer *m_pollTimer = nullptr;
    QTimer *m_requestTimer = nullptr;
    QTimer *m_reconnectTimer = nullptr;

    QUrl m_url = QUrl(QStringLiteral("ws://127.0.0.1:8784"));
    QString m_pendingAction;
    QStringList m_refreshQueue;
    bool m_active = false;
    bool m_connected = false;
    bool m_hasData = false;
    int m_pollIntervalMs = kDefaultPollIntervalMs;
    int m_requestTimeoutMs = kDefaultRequestTimeoutMs;
    int m_reconnectDelayMs = kDefaultReconnectDelayMs;

    QHash<QString, QJsonObject> m_rooms;
    QStringList m_roomOrder;
    QHash<QString, QJsonObject> m_devices;
    QStringList m_deviceOrder;
    QList<QJsonObject> m_scenes;
};
