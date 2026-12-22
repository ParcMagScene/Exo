#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QString>

#include <functional>

// Conservation des clés d'idempotence de l'API v1 (T-21).
//
// - Une clé appartient au jeton qui l'a envoyée (jeton + clé). Une clé
//   acceptée par un jeton n'est jamais visible ni rejouée pour un autre
//   jeton : le second jeton repasse par le contrôle d'occupation normal.
// - Une clé est gardée 24 heures. Le rejeu avec la même empreinte de corps
//   renvoie exactement le même statut et le même corps de réponse (octets
//   d'origine). Un rejeu avec une autre empreinte donne Conflict (409
//   idempotency_conflict).
// - L'empreinte est le hachage SHA-256 du JSON canonique : l'ordre des clés
//   et les espaces ne changent pas le corps.
class IdempotencyStore
{
public:
    static constexpr int kRetentionSeconds = 24 * 60 * 60;

    enum class Outcome {
        Miss,
        Hit,
        Conflict,
    };

    struct Lookup {
        Outcome outcome = Outcome::Miss;
        int httpStatus = 0;
        QByteArray mimeType;
        QByteArray body;
    };

    IdempotencyStore() = default;

    // Horloge injectable pour les tests. Par défaut, heure UTC courante.
    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;

    // Cherche une clé pour un jeton. Purge les clés expirées au passage.
    Lookup lookup(const QString &tokenId,
                  const QString &key,
                  const QByteArray &fingerprint);

    // Enregistre la réponse exacte (statut HTTP, type MIME, corps brut) pour
    // 24 heures.
    void store(const QString &tokenId,
               const QString &key,
               const QByteArray &fingerprint,
               int httpStatus,
               const QByteArray &mimeType,
               const QByteArray &body);

    // Nombre de clés encore valables.
    int size();
    void clear();

    // Empreinte SHA-256 du corps JSON canonique.
    static QByteArray fingerprint(const QByteArray &body);

private:
    struct Entry {
        QByteArray fingerprint;
        int httpStatus = 0;
        QByteArray mimeType;
        QByteArray body;
        QDateTime expiresAt;
    };

    static QString compositeKey(const QString &tokenId, const QString &key);
    void purgeExpired(const QDateTime &nowUtc);

    std::function<QDateTime()> m_clock;
    QHash<QString, Entry> m_entries;
};
