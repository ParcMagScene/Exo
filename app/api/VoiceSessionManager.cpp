#include "VoiceSessionManager.h"

#include "WsTicketStore.h"

#include <QByteArray>
#include <QLatin1Char>
#include <QRandomGenerator>
#include <QTimer>
#include <QUrlQuery>

#include <utility>

namespace {
constexpr int kPurgeIntervalMs = 1000;
}

VoiceSessionManager::VoiceSessionManager(WsTicketStore *ticketStore, QObject *parent)
    : QObject(parent)
    , m_ticketStore(ticketStore)
    , m_purgeTimer(new QTimer(this))
{
    m_purgeTimer->setInterval(kPurgeIntervalMs);
    connect(m_purgeTimer, &QTimer::timeout, this, [this]() { purgeExpired(); });
}

VoiceSessionManager::~VoiceSessionManager()
{
    stop();
}

void VoiceSessionManager::setPublicBaseUrl(const QUrl &baseUrl)
{
    if (baseUrl.isValid() && !baseUrl.isEmpty())
        m_publicBaseUrl = baseUrl;
}

void VoiceSessionManager::setTtlSeconds(int seconds)
{
    if (seconds < 1 || seconds > kMaxTtlSeconds)
        return;
    m_ttlSeconds = seconds;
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

void VoiceSessionManager::start()
{
    if (!m_purgeTimer->isActive())
        m_purgeTimer->start();
}

void VoiceSessionManager::stop()
{
    m_purgeTimer->stop();
    m_sessions.clear();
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
    if (!base.isValid() || base.isEmpty() || base.scheme().isEmpty()
        || base.host().isEmpty()) {
        base = QUrl(QStringLiteral("https://exo.hal9000.local"));
    }
    const QString scheme = base.scheme().toLower();
    if (scheme == QLatin1String("https"))
        base.setScheme(QStringLiteral("wss"));
    else if (scheme == QLatin1String("http"))
        base.setScheme(QStringLiteral("ws"));
    else if (scheme != QLatin1String("wss") && scheme != QLatin1String("ws"))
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
        const Session &session = it.value();
        if (!session.expiresAt.isValid()
            || current >= session.expiresAt.toUTC()) {
            it = m_sessions.erase(it);
        } else {
            ++it;
        }
    }
}

VoiceSessionManager::CreateResult VoiceSessionManager::create(
    const ApiAuth::Identity &identity,
    const QString &deviceName,
    const QString &language,
    const QString &mode)
{
    purgeExpired();

    CreateResult result;
    if (!identity.isValid() || identity.role.isEmpty()) {
        result.message = QStringLiteral("Identité invalide pour la session micro");
        return result;
    }
    if (identity.deviceType != QLatin1String("panel")) {
        result.outcome = Outcome::PanelRequired;
        result.message = QStringLiteral("Session micro réservée aux appareils de type panel");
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
        m_ticketStore->issueVoice(identity, sessionId, m_ttlSeconds);
    if (!issued.ok) {
        result.message = QStringLiteral("Génération du ticket voix impossible");
        return result;
    }

    const QDateTime createdAt = now();
    Session session;
    session.voiceSessionId = sessionId;
    session.tokenId = identity.tokenId;
    session.panelKey = panelKey;
    session.deviceName = deviceName.trimmed();
    session.language = language;
    session.mode = mode;
    session.state = QStringLiteral("idle");
    session.wsUrl = buildWsUrl(issued.ticket);
    session.createdAt = createdAt;
    session.expiresAt = createdAt.addSecs(m_ttlSeconds);
    m_sessions.insert(sessionId, session);

    result.outcome = Outcome::Created;
    result.voiceSessionId = sessionId;
    result.ticket = issued.ticket;
    result.wsUrl = session.wsUrl;
    result.expiresIn = m_ttlSeconds;
    result.session = sessionToJson(sessionId, session, m_ttlSeconds);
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

    const qint64 remaining = now().secsTo(session.expiresAt.toUTC());
    if (remaining <= 0)
        return QJsonObject();
    if (found)
        *found = true;
    return sessionToJson(voiceSessionId, session,
                         static_cast<int>(qMin<qint64>(remaining, m_ttlSeconds)));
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

int VoiceSessionManager::activeSessionCount() const
{
    purgeExpired();
    return m_sessions.size();
}
