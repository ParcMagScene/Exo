#include "StreamSessionManager.h"

#include "MediaGatewayClient.h"

#include <QByteArray>
#include <QLatin1Char>
#include <QRandomGenerator>
#include <QStringList>
#include <QTimer>

#include <utility>

namespace {
constexpr int kPurgeIntervalMs = 1000;
}

StreamSessionManager::StreamSessionManager(MediaGatewayClient *gateway, QObject *parent)
    : QObject(parent)
    , m_gateway(gateway)
    , m_purgeTimer(new QTimer(this))
{
    m_purgeTimer->setInterval(kPurgeIntervalMs);
    connect(m_purgeTimer, &QTimer::timeout, this, &StreamSessionManager::purgeExpired);
}

StreamSessionManager::~StreamSessionManager()
{
    stop();
}

void StreamSessionManager::setPublicBaseUrl(const QUrl &baseUrl)
{
    if (baseUrl.isValid() && !baseUrl.isEmpty())
        m_publicBaseUrl = baseUrl;
}

void StreamSessionManager::setTtlSeconds(int seconds)
{
    if (seconds < 1 || seconds > 3600)
        return;
    m_ttlSeconds = seconds;
}

void StreamSessionManager::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime StreamSessionManager::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

void StreamSessionManager::start()
{
    if (!m_purgeTimer->isActive())
        m_purgeTimer->start();
}

void StreamSessionManager::stop()
{
    m_purgeTimer->stop();
    const QStringList sessionIds = m_sessions.keys();
    for (const QString &sessionId : sessionIds) {
        const auto it = m_sessions.find(sessionId);
        if (it == m_sessions.end())
            continue;
        m_sessions.erase(it);
        deleteStreamBestEffort(sessionId);
    }
    m_endingAnnounced.clear();
}

QString StreamSessionManager::generateSessionId() const
{
    for (;;) {
        QByteArray randomBytes(16, Qt::Uninitialized);
        QRandomGenerator *generator = QRandomGenerator::system();
        for (int index = 0; index < randomBytes.size(); ++index)
            randomBytes[index] = static_cast<char>(generator->bounded(256));
        const QString suffix = QString::fromLatin1(
            randomBytes.toBase64(QByteArray::Base64UrlEncoding
                                 | QByteArray::OmitTrailingEquals));
        const QString sessionId = QStringLiteral("stream_") + suffix;
        if (!m_sessions.contains(sessionId))
            return sessionId;
    }
}

QString StreamSessionManager::buildPlayUrl(const QString &sessionId) const
{
    QUrl base = m_publicBaseUrl;
    if (!base.isValid() || base.isEmpty() || base.scheme().isEmpty()
        || base.host().isEmpty()) {
        base = QUrl(QStringLiteral("https://exo.hal9000.local"));
    }
    QString path = base.path();
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    // Le nom court de session est la seule donnée présente dans playUrl.
    base.setPath(path + QStringLiteral("/webrtc/") + sessionId);
    base.setQuery(QString());
    base.setFragment(QString());
    return base.toString(QUrl::FullyEncoded);
}

QJsonObject StreamSessionManager::sessionToJson(const QString &sessionId,
                                                const Session &session)
{
    QJsonObject object;
    object.insert(QStringLiteral("sessionId"), sessionId);
    object.insert(QStringLiteral("cameraId"), session.cameraId);
    object.insert(QStringLiteral("playUrl"), session.playUrl);
    object.insert(QStringLiteral("protocol"), QStringLiteral("webrtc"));
    object.insert(QStringLiteral("expiresAt"),
                  session.expiresAt.toUTC().toString(Qt::ISODate));
    object.insert(QStringLiteral("createdAt"),
                  session.createdAt.toUTC().toString(Qt::ISODate));
    return object;
}

void StreamSessionManager::deleteStreamBestEffort(const QString &streamName)
{
    if (!m_gateway || !MediaGatewayClient::isValidStreamName(streamName))
        return;
    m_gateway->deleteStream(streamName, nullptr);
}

StreamSessionManager::CreateResult StreamSessionManager::create(
    const QString &cameraId,
    const ApiAuth::Identity &identity,
    const SourceResolver &resolver)
{
    purgeExpired();

    CreateResult result;
    if (cameraId.trimmed().isEmpty()) {
        result.message = QStringLiteral("Source vidéo indisponible");
        return result;
    }

    const QDateTime current = now();
    const int limit = identity.deviceType == QLatin1String("panel")
        ? kSessionsKiosk
        : kSessionsPerDevice;
    int active = 0;
    for (const Session &session : m_sessions) {
        if (session.cameraId == cameraId && session.tokenId == identity.tokenId
            && session.expiresAt.isValid() && current < session.expiresAt.toUTC()) {
            ++active;
        }
    }
    if (active >= limit) {
        result.outcome = Outcome::LimitReached;
        result.message = limit == 1
            ? QStringLiteral("Limite de 1 flux simultané atteinte pour cette caméra")
            : QStringLiteral("Limite de 2 flux simultanés atteinte pour cette caméra");
        result.retryAfterSeconds = m_ttlSeconds;
        return result;
    }

    QString sourceUrl;
    if (!resolver || !resolver(cameraId, &sourceUrl, nullptr)) {
        result.message = QStringLiteral("Source vidéo indisponible");
        return result;
    }
    sourceUrl = sourceUrl.trimmed();
    if (sourceUrl.isEmpty() || sourceUrl.contains(QLatin1Char('\r'))
        || sourceUrl.contains(QLatin1Char('\n'))) {
        result.message = QStringLiteral("Source vidéo indisponible");
        return result;
    }

    const QString sessionId = generateSessionId();
    if (!m_gateway || !m_gateway->createStream(sessionId, sourceUrl, nullptr)) {
        result.message = QStringLiteral("Passerelle vidéo indisponible");
        return result;
    }

    const QDateTime createdAt = now();
    Session session;
    session.cameraId = cameraId;
    session.tokenId = identity.tokenId;
    session.playUrl = buildPlayUrl(sessionId);
    session.createdAt = createdAt;
    session.expiresAt = createdAt.addSecs(m_ttlSeconds);
    m_sessions.insert(sessionId, session);

    result.outcome = Outcome::Created;
    result.session = sessionToJson(sessionId, session);
    return result;
}

void StreamSessionManager::purgeExpired()
{
    const QDateTime current = now();
    QStringList expired;
    for (auto it = m_sessions.constBegin(); it != m_sessions.constEnd(); ++it) {
        const QString &sessionId = it.key();
        const Session &session = it.value();
        const QDateTime expiresAt = session.expiresAt.toUTC();
        if (!session.expiresAt.isValid() || current >= expiresAt) {
            expired.append(sessionId);
            continue;
        }
        if (!m_endingAnnounced.contains(sessionId)
            && current >= expiresAt.addSecs(-kEndingNoticeSeconds)) {
            m_endingAnnounced.insert(sessionId);
            emit sessionEnding(session.cameraId, sessionId, expiresAt);
        }
    }
    for (const QString &sessionId : expired) {
        m_sessions.remove(sessionId);
        m_endingAnnounced.remove(sessionId);
        deleteStreamBestEffort(sessionId);
    }
}

bool StreamSessionManager::close(const QString &cameraId,
                                 const QString &sessionId,
                                 const QString &tokenId)
{
    purgeExpired();
    if (cameraId.isEmpty() || sessionId.isEmpty() || tokenId.isEmpty())
        return false;
    const auto it = m_sessions.constFind(sessionId);
    if (it == m_sessions.constEnd())
        return false;
    if (it.value().cameraId != cameraId || it.value().tokenId != tokenId)
        return false;
    m_sessions.remove(sessionId);
    m_endingAnnounced.remove(sessionId);
    deleteStreamBestEffort(sessionId);
    return true;
}
