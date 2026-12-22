#pragma once

#include <QByteArray>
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

// Adaptateur des caméras de l'API v1 (T-16).
//
// Lit la liste des caméras depuis le service existant python/domotique
// (camera_service, WebSocket ws://127.0.0.1:8786) sans le modifier.
// Le service est lu en lecture seule avec l'action list_cameras. Les caméras
// sont converties au schéma Camera du contrat HTTP. Aucune URL de flux, aucun
// identifiant de flux et aucun secret n'est copié.
//
// À chaque interrogation, l'état de chaque caméra est comparé au cache : un
// changement de online, private ou streamAvailable publie camera.state.changed
// sur le sujet camera:<id> (routé aussi vers cameras par TopicFilter).
class CameraAdapter : public QObject
{
    Q_OBJECT

public:
    static constexpr int kDefaultPollIntervalMs = 5000;
    static constexpr int kDefaultRequestTimeoutMs = 3000;
    static constexpr int kDefaultReconnectDelayMs = 3000;

    explicit CameraAdapter(EventBus *eventBus = nullptr, QObject *parent = nullptr);
    ~CameraAdapter() override;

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

    QList<QJsonObject> cameras() const;
    QJsonObject camera(const QString &cameraId) const;
    // Contenu du sujet cameras : {items: [...]}.
    QJsonObject camerasSnapshot() const;

    // Résout l'URL source côté serveur via l'action get_stream_url du
    // service caméra. L'URL n'est ni affichée, ni journalisée, ni exposée
    // dans l'objet Camera.
    bool resolveStreamUrl(const QString &cameraId,
                          QString *sourceUrl,
                          QString *error) const;

    // Capture une image JPEG unique côté serveur via l'action get_snapshot
    // du service caméra. L'image n'est jamais journalisée.
    bool captureSnapshot(const QString &cameraId, QByteArray *jpeg) const;

    // Conversions depuis le service caméra (statiques, testables).
    static QJsonObject cameraFromService(const QJsonObject &raw);
    static QJsonObject statePayload(const QJsonObject &camera);

    // Applique la liste des caméras (réponse list_cameras) : met à jour le
    // cache et publie camera.state.changed pour chaque changement d'état.
    // Retourne vrai si au moins un événement a été publié.
    bool applyCamerasPayload(const QJsonArray &rawDevices);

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
    bool requestServiceData(const QString &action,
                            const QJsonObject &params,
                            const QString &requestId,
                            int timeoutMs,
                            QJsonObject *data,
                            bool *timedOut) const;

    static constexpr int kServiceTimeoutMs = 25000;

    struct SourceRef {
        QString serial;
        int channel = 1;
    };

    EventBus *m_eventBus = nullptr;
    QWebSocket *m_socket = nullptr;
    QTimer *m_pollTimer = nullptr;
    QTimer *m_requestTimer = nullptr;
    QTimer *m_reconnectTimer = nullptr;

    QUrl m_url = QUrl(QStringLiteral("ws://127.0.0.1:8786"));
    QString m_pendingAction;
    bool m_active = false;
    bool m_connected = false;
    bool m_hasData = false;
    int m_pollIntervalMs = kDefaultPollIntervalMs;
    int m_requestTimeoutMs = kDefaultRequestTimeoutMs;
    int m_reconnectDelayMs = kDefaultReconnectDelayMs;

    QHash<QString, QJsonObject> m_cameras;
    QHash<QString, SourceRef> m_sourceRefs;
    QStringList m_cameraOrder;
};
