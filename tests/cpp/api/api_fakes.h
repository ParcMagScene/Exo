#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

// ════════════════════════════════════════════════════════════════
//  Jeu de test API v1 (T-02) : appareils simulés, pannes simulées,
//  caméras de test. Aucun code de l'API ici : uniquement des données
//  et des doubles de test réutilisables par les tests C++.
// ════════════════════════════════════════════════════════════════

namespace ApiFakes {

inline constexpr int kMinSimulatedDevices = 12;
inline constexpr int kSlowDelayMs = 8000;

namespace ids {
inline constexpr char kSlowDevice[] = "salon-volet-01";
inline constexpr char kOfflineDevice[] = "entree-capteur-01";
inline constexpr char kPrivateCamera[] = "cam-entree-01";
inline constexpr char kOfflineCamera[] = "cam-garage-01";
inline constexpr char kPublicCamera[] = "cam-salon-01";
} // namespace ids

struct Room {
    QString roomId;
    QString name;
    QString floor;
};

struct Device {
    QString deviceId;
    QString name;
    QString type; // light, plug, shutter, thermostat, lock, sensor, media
    QString roomId;
    QString floor;
    QStringList capabilities;
    QJsonObject state;
    QString quality; // confirmed, estimated, stale
    bool online = true;
    QString vendor;
    QString model;
    QString source = QStringLiteral("test-fake");
    QDateTime lastSeen;

    // Schéma Device de l'API (OpenAPI v1)
    QJsonObject toJson() const;
};

struct Camera {
    QString cameraId;
    QString name;
    QString roomId;
    bool online = true;
    bool isPrivate = false;
    bool streamAvailable = true;
    // Référence de flux simulée : reste côté serveur, jamais dans le JSON public.
    QString streamRef;
    QDateTime lastSnapshotAt;

    // Schéma Camera de l'API (OpenAPI v1), sans streamRef
    QJsonObject toJson() const;
};

struct Faults {
    QString slowDeviceId;
    int slowDelayMs = kSlowDelayMs;
    QString offlineDeviceId;
    QString privateCameraId;
    QString offlineCameraId;
};

struct Dataset {
    QList<Room> rooms;
    QList<Device> devices;
    QList<Camera> cameras;
    Faults faults;

    const Device *findDevice(const QString &deviceId) const;
    Device *findDevice(const QString &deviceId);
    const Camera *findCamera(const QString &cameraId) const;
    Camera *findCamera(const QString &cameraId);

    int deviceCountOfType(const QString &type) const;
    QJsonArray roomsJson() const;
    QJsonArray devicesJson() const;
    QJsonArray camerasJson() const;
};

// Jeu de test par défaut : 14 appareils (dont 1 lent 8 s, 1 hors ligne),
// 3 caméras (1 publique, 1 privée, 1 hors ligne), 5 pièces.
Dataset makeDefaultDataset();

// Capture JPEG 1x1 valide pour simuler une capture caméra.
QByteArray fakeJpegSnapshot();

} // namespace ApiFakes
