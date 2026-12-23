#include "VoiceAudioStore.h"

#include <QByteArray>
#include <QRandomGenerator>

#include <utility>

VoiceAudioStore::VoiceAudioStore() = default;

void VoiceAudioStore::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime VoiceAudioStore::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

QString VoiceAudioStore::generateAudioId() const
{
    for (;;) {
        QByteArray randomBytes(16, Qt::Uninitialized);
        QRandomGenerator *generator = QRandomGenerator::system();
        for (int index = 0; index < randomBytes.size(); ++index)
            randomBytes[index] = static_cast<char>(generator->bounded(256));
        const QString suffix = QString::fromLatin1(
            randomBytes.toBase64(QByteArray::Base64UrlEncoding
                                 | QByteArray::OmitTrailingEquals));
        const QString audioId = QStringLiteral("audio_") + suffix;
        if (!m_entries.contains(audioId))
            return audioId;
    }
}

void VoiceAudioStore::purgeExpired() const
{
    const QDateTime current = now();
    for (auto it = m_entries.begin(); it != m_entries.end();) {
        if (!it.value().expiresAt.isValid()
            || current >= it.value().expiresAt.toUTC()) {
            it = m_entries.erase(it);
        } else {
            ++it;
        }
    }
}

VoiceAudioStore::StoredAudio VoiceAudioStore::store(const QString &tokenId,
                                                    const QByteArray &audioBytes,
                                                    int ttlSeconds)
{
    purgeExpired();
    StoredAudio result;
    if (tokenId.trimmed().isEmpty() || audioBytes.isEmpty())
        return result;
    if (ttlSeconds < 1 || ttlSeconds > kDefaultTtlSeconds)
        ttlSeconds = kDefaultTtlSeconds;

    Entry entry;
    entry.tokenId = tokenId;
    entry.bytes = audioBytes;
    entry.expiresAt = now().addSecs(ttlSeconds);
    const QString audioId = generateAudioId();
    m_entries.insert(audioId, entry);

    result.ok = true;
    result.audioId = audioId;
    result.expiresAt = entry.expiresAt;
    return result;
}

bool VoiceAudioStore::get(const QString &audioId,
                          const QString &tokenId,
                          QByteArray *audioBytes) const
{
    purgeExpired();
    if (audioId.isEmpty() || tokenId.isEmpty())
        return false;
    const auto it = m_entries.constFind(audioId);
    if (it == m_entries.constEnd() || it.value().tokenId != tokenId)
        return false;
    if (audioBytes)
        *audioBytes = it.value().bytes;
    return true;
}

int VoiceAudioStore::size() const
{
    purgeExpired();
    return m_entries.size();
}

void VoiceAudioStore::clear()
{
    m_entries.clear();
}
