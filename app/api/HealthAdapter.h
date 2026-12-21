#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

class ServiceRegistry;

// Santé d'un sous-système de l'API v1 (schéma SubsystemHealth).
struct SubsystemHealth {
    QString name;
    QString status; // ok, degraded, down
    QDateTime lastCheck;
    QString message;

    QJsonObject toJson() const;
};

// Adaptateur d'état (T-06) : traduit l'état du cœur et des services
// supervisés en santé des sous-systèmes de l'API v1.
// Aucune donnée secrète, aucun chemin de fichier dans les messages.
class HealthAdapter
{
public:
    explicit HealthAdapter(ServiceRegistry *registry = nullptr);

    void setRegistry(ServiceRegistry *registry);
    ServiceRegistry *registry() const;

    // Remplace la table des ports locaux sondés pour les sous-systèmes
    // externes (domotique, réseau, caméras). Sert aussi aux tests.
    void setProbePorts(const QHash<QString, QList<quint16>> &ports);
    QHash<QString, QList<quint16>> probePorts() const;

    // Mode maintenance : information seulement (Info.mode).
    void setMaintenance(bool enabled);
    bool isMaintenance() const;

    // Liste des sous-systèmes dans l'ordre du contrat OpenAPI.
    QList<SubsystemHealth> subsystems(const QDateTime &now = QDateTime::currentDateTimeUtc()) const;
    bool isReady() const;
    // normal, degraded ou maintenance.
    QString mode() const;

    static QStringList subsystemNames();
    static bool allOk(const QList<SubsystemHealth> &subsystems);

private:
    struct SourceState {
        QString status;
        QString message;
    };

    QList<SourceState> registrySources(const QString &subsystem) const;
    QList<SourceState> probeSources(const QString &subsystem) const;
    bool probeLocalPort(quint16 port) const;
    SubsystemHealth evaluate(const QString &name, const QDateTime &now) const;
    static SubsystemHealth aggregate(const QString &name,
                                     const QList<SourceState> &states,
                                     const QDateTime &now);
    static QString displayName(const QString &subsystem);

    ServiceRegistry *m_registry = nullptr;
    QHash<QString, QList<quint16>> m_probePorts;
    bool m_maintenance = false;
    mutable QHash<quint16, QPair<qint64, bool>> m_probeCache;
    static constexpr qint64 kProbeCacheMs = 500;
};
