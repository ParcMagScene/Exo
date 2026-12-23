#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QString>

#include <functional>

// Bus d'événements interne de l'API v1 (T-13).
//
// - Sujets : texte non vide sans espace, par exemple "house",
//   "device:salon-lampe-01", "floorplan:0", "ui.layout".
// - Enveloppe : seq, ts (ISO 8601 UTC), topic, type, data.
// - Compteur seq global au processus EXO, croissant (1, 2, 3, ...).
// - Tampon de reprise : les événements des 5 dernières minutes sont gardés
//   pour une reconnexion avec "since" (contrat api-v1-websocket.md §2).
//   Le nombre d'événements gardés est aussi plafonné (10 000 par défaut).
// - Aucun secret dans les événements : ce bus ne fait aucun contrôle de
//   contenu, les producteurs ne mettent jamais de jeton ni de ticket.
class EventBus : public QObject
{
    Q_OBJECT

public:
    static constexpr qint64 kDefaultRetentionMs = 5 * 60 * 1000;
    static constexpr int kDefaultMaxEvents = 10000;
    static constexpr int kMaxTopicLength = 256;
    static constexpr int kMaxTypeLength = 128;

    struct Event {
        quint64 seq = 0;
        QDateTime ts;
        QString topic;
        QString type;
        QJsonObject data;
        // Jeton destinataire d'un événement ciblé (vide = tous les abonnés).
        // Ce champ n'est pas sérialisé dans l'enveloppe JSON.
        QString targetTokenId;

        bool isValid() const { return seq != 0; }
        // Enveloppe JSON du contrat WebSocket : seq, ts, topic, type, data.
        QJsonObject toJson() const;
        // Objet invalide (champ manquant ou seq nulle) -> Event non valide.
        static Event fromJson(const QJsonObject &object);
    };

    struct ReplayResult {
        QList<Event> events;   // événements avec seq > since, dans l'ordre
        bool complete = false; // vrai si aucun événement manquant n'est sorti du tampon
        quint64 oldestSeq = 0; // plus petit seq encore dans le tampon, 0 si vide
        quint64 lastSeq = 0;   // dernier seq publié
    };

    explicit EventBus(QObject *parent = nullptr);

    // Horloge injectable pour les tests. Par défaut : date UTC courante.
    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;

    // Durée de rétention du tampon (défaut 5 minutes) et taille maximale.
    void setRetentionMs(qint64 ms);
    qint64 retentionMs() const;
    void setMaxEvents(int maxEvents);
    int maxEvents() const;

    quint64 lastSeq() const;
    int bufferedCount() const;
    QList<Event> bufferedEvents() const;

    // Publie un événement : seq suivant, ts de l'horloge, ajout au tampon,
    // puis émission de eventPublished. Sujet ou type invalide -> Event non
    // valide (seq 0), compteur inchangé, aucune émission.
    Event publish(const QString &topic,
                  const QString &type,
                  const QJsonObject &data = QJsonObject());

    // Publie un événement destiné aux sessions d'un jeton précis (par
    // exemple ui.layout résolu pour l'appareil). Même compteur seq et même
    // tampon que publish() ; WsHub filtre la livraison sur targetTokenId.
    Event publishTargeted(const QString &topic,
                          const QString &type,
                          const QJsonObject &data,
                          const QString &targetTokenId);

    // Reprise après le seq "since" : renvoie les événements manquants dans
    // l'ordre. complete vaut false si un événement après since n'est plus
    // dans le tampon, ou si since dépasse le dernier seq (compteur
    // réinitialisé ou incohérent). Il faut alors un snapshot complet +
    // resync.required. since == lastSeq est complet (rien à rejouer).
    ReplayResult replaySince(quint64 since) const;

    static bool isValidTopic(const QString &topic);
    static bool isValidType(const QString &type);

signals:
    void eventPublished(const EventBus::Event &event);

private:
    Event publishInternal(const QString &topic,
                          const QString &type,
                          const QJsonObject &data,
                          const QString &targetTokenId);
    // Retire les événements plus vieux que la rétention et ceux au-delà du
    // plafond. Le dernier seq publié ne change pas.
    void pruneExpired() const;
    static bool isValidText(const QString &value, int maxLength);

    quint64 m_lastSeq = 0;
    mutable QList<Event> m_buffer;
    qint64 m_retentionMs = kDefaultRetentionMs;
    int m_maxEvents = kDefaultMaxEvents;
    std::function<QDateTime()> m_clock;
};

Q_DECLARE_METATYPE(EventBus::Event)
