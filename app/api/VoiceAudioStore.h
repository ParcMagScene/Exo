#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QString>

#include <functional>

// Stockage court des réponses vocales TTS (T-33).
//
// - Les octets WAV restent uniquement en mémoire, sous un identifiant opaque
//   "audio_...", et ne sont servis qu'au jeton qui a créé la session voix.
// - Chaque réponse expire 60 s au plus tard (kDefaultTtlSeconds) et est alors
//   supprimée. Aucun enregistrement n'est conservé sur disque.
class VoiceAudioStore
{
public:
    static constexpr int kDefaultTtlSeconds = 60;

    struct StoredAudio {
        bool ok = false;
        QString audioId;
        QDateTime expiresAt;
    };

    VoiceAudioStore();

    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;

    StoredAudio store(const QString &tokenId,
                      const QByteArray &audioBytes,
                      int ttlSeconds = kDefaultTtlSeconds);

    // Retourne les octets si l'audio existe, n'est pas expiré et appartient
    // au jeton demandé.
    bool get(const QString &audioId,
             const QString &tokenId,
             QByteArray *audioBytes = nullptr) const;

    int size() const;
    void clear();

private:
    struct Entry {
        QString tokenId;
        QByteArray bytes;
        QDateTime expiresAt;
    };

    QString generateAudioId() const;
    void purgeExpired() const;

    mutable QHash<QString, Entry> m_entries;
    std::function<QDateTime()> m_clock;
};
