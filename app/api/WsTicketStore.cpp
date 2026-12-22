#include "WsTicketStore.h"

#include <QByteArray>
#include <QRandomGenerator>

#include <utility>

WsTicketStore::WsTicketStore() = default;

void WsTicketStore::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime WsTicketStore::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

WsTicketStore::IssueResult WsTicketStore::issue(const ApiAuth::Identity &identity,
                                                int ttlSeconds)
{
    return issueInternal(identity, Kind::State, QString(), ttlSeconds,
                         QStringLiteral("wst_"));
}

WsTicketStore::IssueResult WsTicketStore::issueVoice(const ApiAuth::Identity &identity,
                                                     const QString &voiceSessionId,
                                                     int ttlSeconds)
{
    return issueInternal(identity, Kind::Voice, voiceSessionId, ttlSeconds,
                         QStringLiteral("vct_"));
}

WsTicketStore::IssueResult WsTicketStore::issueInternal(const ApiAuth::Identity &identity,
                                                        Kind kind,
                                                        const QString &voiceSessionId,
                                                        int ttlSeconds,
                                                        const QString &prefix)
{
    IssueResult result;
    purgeExpired();

    if (!identity.isValid() || identity.role.isEmpty()) {
        result.error = QStringLiteral("Identité invalide pour le ticket");
        return result;
    }
    if (kind == Kind::Voice && voiceSessionId.trimmed().isEmpty()) {
        result.error = QStringLiteral("Session voix manquante");
        return result;
    }
    if (ttlSeconds < 1 || ttlSeconds > 600)
        ttlSeconds = kind == Kind::Voice ? kVoiceTtlSeconds : kStateTtlSeconds;

    QByteArray randomBytes(24, Qt::Uninitialized);
    QRandomGenerator *generator = QRandomGenerator::system();
    for (int i = 0; i < randomBytes.size(); ++i)
        randomBytes[i] = static_cast<char>(generator->bounded(256));
    const QString ticket = prefix
        + QString::fromLatin1(
            randomBytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));

    Ticket entry;
    entry.tokenId = identity.tokenId;
    entry.deviceName = identity.deviceName;
    entry.deviceId = identity.deviceId;
    entry.deviceType = identity.deviceType;
    entry.role = identity.role;
    entry.kind = kind;
    entry.voiceSessionId = kind == Kind::Voice ? voiceSessionId.trimmed() : QString();
    entry.expiresAt = now().addSecs(ttlSeconds);

    Entry stored;
    stored.ticket = entry;
    m_entries.insert(ticket, stored);

    result.ok = true;
    result.ticket = ticket;
    result.expiresAt = entry.expiresAt;
    result.expiresIn = ttlSeconds;
    return result;
}

bool WsTicketStore::consume(const QString &ticket, Ticket *ticketInfo)
{
    purgeExpired();
    if (ticket.isEmpty())
        return false;

    const auto it = m_entries.find(ticket);
    if (it == m_entries.constEnd())
        return false;

    const Ticket stored = it.value().ticket;
    m_entries.erase(it);

    if (!stored.expiresAt.isValid() || now() >= stored.expiresAt.toUTC())
        return false;
    if (ticketInfo)
        *ticketInfo = stored;
    return true;
}

int WsTicketStore::size() const
{
    purgeExpired();
    return m_entries.size();
}

void WsTicketStore::clear()
{
    m_entries.clear();
}

void WsTicketStore::purgeExpired() const
{
    if (m_entries.isEmpty())
        return;
    const QDateTime current = now();
    for (auto it = m_entries.begin(); it != m_entries.end();) {
        const Ticket &stored = it.value().ticket;
        if (!stored.expiresAt.isValid() || current >= stored.expiresAt.toUTC())
            it = m_entries.erase(it);
        else
            ++it;
    }
}
