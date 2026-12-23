#include "VoiceSessionManager.h"

#include "WsTicketStore.h"

#include <QByteArray>
#include <QLatin1Char>
#include <QRandomGenerator>
#include <QUrlQuery>

#include <utility>

VoiceSessionManager::VoiceSessionManager(WsTicketStore *ticketStore, QObject *parent)
    : QObject(parent)
    , m_ticketStore(ticketStore)
{
}

void VoiceSessionManager::setPublicBaseUrl(const QUrl &baseUrl)
{
    if (baseUrl.isValid() && !baseUrl.isEmpty())
        m_publicBaseUrl = baseUrl;
}

void VoiceSessionManager::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime VoiceSessionManager::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

QString VoiceSessionManager::generateSessionId() const
{
    for (;;) {
        QByteArray randomBytes(16, Qt::Uninitialized);
        QRandomGenerator *generator = QRandomGenerator::system();
        for (int index = 0; index < randomBytes.size(); ++index)
            randomBytes[index] = static_cast<char>(generator->bounded(256));
        const QString suffix = QString::fromLatin1(
            randomBytes.toBase64(QByteArray::Base64UrlEncoding
                                 | QByteArray::OmitTrailingEquals));
        const QString sessionId = QStringLiteral("voice_") + suffix;
        if (!m_sessions.contains(sessionId))
            return sessionId;
    }
}

QString VoiceSessionManager::buildWsUrl(const QString &ticket) const
{
    QUrl base = m_publicBaseUrl;
    if (!base.isValid() || base.host().isEmpty())
        base = QUrl(QStringLiteral("https://exo.hal9000.local"));
    if (base.scheme() == QLatin1String("http"))
        base.setScheme(QStringLiteral("ws"));
    else
        base.setScheme(QStringLiteral("wss"));

    QString path = base.path();
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    base.setPath(path + QStringLiteral("/api/v1/voice/ws"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("ticket"), ticket);
    base.setQuery(query);
    base.setFragment(QString());
    return base.toString(QUrl::FullyEncoded);
}

QString VoiceSessionManager::panelKeyFor(const ApiAuth::Identity &identity)
{
    const QString deviceId = identity.deviceId.trimmed();
    if (!deviceId.isEmpty())
        return QStringLiteral("device:") + deviceId;
    return QStringLiteral("token:") + identity.tokenId;
}

bool VoiceSessionManager::isKnownState(const QString &state)
{
    return state == QLatin1String("idle") || state == QLatin1String("listening")
        || state == QLatin1String("processing") || state == QLatin1String("speaking")
        || state == QLatin1String("ended");
}

QJsonObject VoiceSessionManager::sessionToJson(const QString &voiceSessionId,
                                                const Session &session,
                                                int expiresIn)
{
    QJsonObject object;
    object.insert(QStringLiteral("voiceSessionId"), voiceSessionId);
    object.insert(QStringLiteral("wsUrl"), session.wsUrl);
    object.insert(QStringLiteral("expiresIn"), expiresIn);
    object.insert(QStringLiteral("state"), session.state);
    return object;
}

void VoiceSessionManager::purgeExpired() const
{
    const QDateTime current = now();
    for (auto it = m_sessions.begin(); it != m_sessions.end();) {
        if (!it.value().expiresAt.isValid()
            || current >= it.value().expiresAt.toUTC()) {
            it = m_sessions.erase(it);
        } else {
            ++it;
        }
    }
}

VoiceSessionManager::CreateResult VoiceSessionManager::create(
    const ApiAuth::Identity &identity)
{
    purgeExpired();

    CreateResult result;
    if (!identity.isValid()) {
        result.message = QStringLiteral("Identité invalide pour la session micro");
        return result;
    }

    const QString panelKey = panelKeyFor(identity);
    for (const Session &session : m_sessions) {
        if (session.panelKey == panelKey) {
            result.outcome = Outcome::Conflict;
            result.message = QStringLiteral("Une session micro est déjà active sur cette platine");
            return result;
        }
    }

    if (!m_ticketStore) {
        result.message = QStringLiteral("Service des tickets voix indisponible");
        return result;
    }

    const QString sessionId = generateSessionId();
    const WsTicketStore::IssueResult issued =
        m_ticketStore->issueVoice(identity, sessionId, kTtlSeconds);
    if (!issued.ok) {
        result.message = QStringLiteral("Génération du ticket voix impossible");
        return result;
    }

    Session session;
    session.tokenId = identity.tokenId;
    session.panelKey = panelKey;
    session.state = QStringLiteral("idle");
    session.wsUrl = buildWsUrl(issued.ticket);
    session.expiresAt = now().addSecs(kTtlSeconds);
    m_sessions.insert(sessionId, session);

    result.outcome = Outcome::Created;
    result.voiceSessionId = sessionId;
    result.session = sessionToJson(sessionId, session, kTtlSeconds);
    return result;
}

QJsonObject VoiceSessionManager::sessionJson(const QString &voiceSessionId,
                                             const QString &tokenId,
                                             bool *found) const
{
    if (found)
        *found = false;
    purgeExpired();
    if (voiceSessionId.isEmpty() || tokenId.isEmpty())
        return QJsonObject();

    const auto it = m_sessions.constFind(voiceSessionId);
    if (it == m_sessions.constEnd())
        return QJsonObject();
    const Session &session = it.value();
    if (session.tokenId != tokenId)
        return QJsonObject();

    const qint64 remainingMs = now().msecsTo(session.expiresAt.toUTC());
    if (remainingMs <= 0)
        return QJsonObject();
    const int expiresIn = static_cast<int>(qBound<qint64>(
        qint64(1), remainingMs / 1000, qint64(kTtlSeconds)));
    if (found)
        *found = true;
    return sessionToJson(voiceSessionId, session, expiresIn);
}

bool VoiceSessionManager::close(const QString &voiceSessionId,
                                const QString &tokenId,
                                const QString &reason)
{
    purgeExpired();
    if (voiceSessionId.isEmpty() || tokenId.isEmpty())
        return false;

    const auto it = m_sessions.constFind(voiceSessionId);
    if (it == m_sessions.constEnd())
        return false;
    if (it.value().tokenId != tokenId)
        return false;

    m_sessions.remove(voiceSessionId);
    emit sessionStopped(voiceSessionId, tokenId,
                        reason.trimmed().isEmpty() ? QStringLiteral("cancelled")
                                                   : reason.trimmed());
    return true;
}

bool VoiceSessionManager::setState(const QString &voiceSessionId,
                                   const QString &tokenId,
                                   const QString &state)
{
    purgeExpired();
    if (voiceSessionId.isEmpty() || tokenId.isEmpty() || !isKnownState(state))
        return false;

    auto it = m_sessions.find(voiceSessionId);
    if (it == m_sessions.end())
        return false;
    if (it.value().tokenId != tokenId)
        return false;
    it.value().state = state;
    return true;
}

QString VoiceSessionManager::sessionOwner(const QString &voiceSessionId) const
{
    purgeExpired();
    if (voiceSessionId.isEmpty())
        return QString();
    const auto it = m_sessions.constFind(voiceSessionId);
    if (it == m_sessions.constEnd())
        return QString();
    return it.value().tokenId;
}

int VoiceSessionManager::remainingMs(const QString &voiceSessionId,
                                     const QString &tokenId) const
{
    purgeExpired();
    const auto it = m_sessions.constFind(voiceSessionId);
    if (it == m_sessions.constEnd() || it.value().tokenId != tokenId)
        return 0;
    const qint64 remaining = now().msecsTo(it.value().expiresAt.toUTC());
    return remaining > 0 ? static_cast<int>(remaining) : 0;
}

int VoiceSessionManager::activeSessionCount() const
{
    purgeExpired();
    return m_sessions.size();
}
