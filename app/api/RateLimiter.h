#pragma once

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QString>

// Limiteur de débit à fenêtre glissante (T-07).
// Chaque clé (appareil, client, ...) a sa propre liste d'événements.
// Sert aux échecs d'appairage, aux actions de pilotage et aux tickets
// WebSocket. Aucune donnée secrète n'est stockée ici.
class RateLimiter
{
public:
    struct Decision {
        bool allowed = true;
        int retryAfterSeconds = 0;
    };

    RateLimiter() = default;
    RateLimiter(int maxEvents, qint64 windowMs);

    // Remet la limite à zéro et efface les événements en mémoire.
    void setLimit(int maxEvents, qint64 windowMs);
    int maxEvents() const;
    qint64 windowMs() const;

    // Vérifie sans enregistrer d'événement.
    Decision probe(const QString &key,
                   const QDateTime &now = QDateTime::currentDateTimeUtc()) const;
    // Vérifie puis enregistre l'événement si la limite n'est pas atteinte.
    Decision consume(const QString &key,
                     const QDateTime &now = QDateTime::currentDateTimeUtc());
    // Enregistre un événement (par exemple un échec), même au-delà de la limite.
    void record(const QString &key,
                const QDateTime &now = QDateTime::currentDateTimeUtc());
    // Nombre d'événements dans la fenêtre courante.
    int count(const QString &key,
              const QDateTime &now = QDateTime::currentDateTimeUtc()) const;

    void reset(const QString &key);
    void clear();

    // Secondes à attendre avant une nouvelle tentative (arrondi au supérieur).
    static int secondsUntilRetry(qint64 retryAfterMs);

private:
    static void prune(QList<qint64> &events, qint64 nowMs, qint64 windowMs);
    Decision decide(const QList<qint64> &events, qint64 nowMs) const;

    mutable QHash<QString, QList<qint64>> m_events;
    int m_maxEvents = 0;
    qint64 m_windowMs = 0;
};
