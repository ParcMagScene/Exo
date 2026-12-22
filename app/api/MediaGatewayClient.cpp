#include "MediaGatewayClient.h"

#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTimer>
#include <QUrlQuery>

// ═══════════════════════════════════════════════════════
//  MediaGatewayClient — T-28 : acces local a go2rtc.
//  Aucune URL source, aucun identifiant et aucun corps de
//  reponse ne sont exposes. Les redirections sont refusees.
// ═══════════════════════════════════════════════════════

MediaGatewayClient::MediaGatewayClient(QObject *parent)
    : MediaGatewayClient(QUrl(QString::fromLatin1(kDefaultBaseUrl)), parent)
{
}

MediaGatewayClient::MediaGatewayClient(const QUrl &baseUrl, QObject *parent)
    : QObject(parent)
    , m_network(new QNetworkAccessManager(this))
    , m_baseUrl(normalizeBaseUrl(baseUrl))
{
    // Passerelle strictement locale : ignorer un proxy systeme.
    m_network->setProxy(QNetworkProxy::NoProxy);
}

MediaGatewayClient::~MediaGatewayClient() = default;

void MediaGatewayClient::setBaseUrl(const QUrl &baseUrl)
{
    m_baseUrl = normalizeBaseUrl(baseUrl);
}

QUrl MediaGatewayClient::baseUrl() const
{
    return m_baseUrl;
}

void MediaGatewayClient::setRequestTimeoutMs(int ms)
{
    if (ms > 0)
        m_timeoutMs = ms;
}

int MediaGatewayClient::requestTimeoutMs() const
{
    return m_timeoutMs;
}

bool MediaGatewayClient::isValidStreamName(const QString &streamName)
{
    if (streamName.isEmpty() || streamName.size() > 128)
        return false;
    static const QRegularExpression pattern(
        QStringLiteral("\\A[A-Za-z0-9_.:-]+\\z"));
    return pattern.match(streamName).hasMatch();
}

QUrl MediaGatewayClient::normalizeBaseUrl(const QUrl &baseUrl)
{
    QUrl result = baseUrl;
    if (!result.isValid() || result.isEmpty()
        || (result.scheme() != QLatin1String("http")
            && result.scheme() != QLatin1String("https"))
        || result.host().isEmpty()) {
        return QUrl(QString::fromLatin1(kDefaultBaseUrl));
    }
    result.setQuery(QString());
    result.setFragment(QString());
    QString path = result.path();
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    result.setPath(path);
    return result;
}

QUrl MediaGatewayClient::buildUrl(const QUrl &baseUrl,
                                  const QString &path,
                                  const QUrlQuery &query)
{
    QUrl url = baseUrl;
    QString basePath = url.path();
    while (basePath.endsWith(QLatin1Char('/')))
        basePath.chop(1);
    url.setPath(basePath + path);
    if (query.isEmpty())
        url.setQuery(QString());
    else
        url.setQuery(query);
    return url;
}

void MediaGatewayClient::setError(QString *error, const QString &message)
{
    if (error)
        *error = message;
}

bool MediaGatewayClient::acceptResponse(const HttpResponse &response,
                                        QString *error)
{
    if (!response.networkOk) {
        setError(error, response.error);
        return false;
    }
    if (response.status < 200 || response.status >= 300) {
        setError(error, QStringLiteral("Passerelle vidéo : HTTP %1")
                             .arg(response.status));
        return false;
    }
    if (error)
        error->clear();
    return true;
}

MediaGatewayClient::HttpResponse MediaGatewayClient::request(
    const QByteArray &method, const QString &path, const QUrlQuery &query) const
{
    HttpResponse result;
    QNetworkRequest request(buildUrl(m_baseUrl, path, query));
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QByteArrayLiteral("EXO-MediaGatewayClient/1.0"));
    // Ne jamais suivre une redirection avec la query contenant sourceUrl.
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);

    QNetworkReply *reply = method == QByteArrayLiteral("GET")
        ? m_network->get(request)
        : m_network->sendCustomRequest(request, method);
    if (!reply) {
        result.error = QStringLiteral("Passerelle vidéo injoignable");
        return result;
    }

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    bool timedOut = false;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&loop, &timedOut]() {
        timedOut = true;
        loop.quit();
    });
    timer.start(m_timeoutMs);
    if (!reply->isFinished())
        loop.exec();
    timer.stop();

    if (timedOut && !reply->isFinished()) {
        QObject::disconnect(reply, nullptr, &loop, nullptr);
        reply->abort();
        reply->deleteLater();
        result.error = QStringLiteral("Passerelle vidéo : délai dépassé");
        return result;
    }

    const int status =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const bool networkError = (reply->error() != QNetworkReply::NoError);
    result.body = reply->readAll();
    reply->deleteLater();

    if (status <= 0) {
        result.error = networkError
            ? QStringLiteral("Passerelle vidéo injoignable")
            : QStringLiteral("Passerelle vidéo : réponse vide");
        return result;
    }

    result.networkOk = true;
    result.status = status;
    return result;
}

bool MediaGatewayClient::probe(QString *version, QString *error) const
{
    if (version)
        version->clear();
    const HttpResponse response =
        request(QByteArrayLiteral("GET"), QStringLiteral("/api"));
    if (!acceptResponse(response, error))
        return false;

    QJsonParseError parseError;
    const QJsonDocument document =
        QJsonDocument::fromJson(response.body, &parseError);
    const QString found =
        (parseError.error == QJsonParseError::NoError && document.isObject())
        ? document.object().value(QStringLiteral("version")).toString()
        : QString();
    if (found.isEmpty()) {
        setError(error, QStringLiteral("Passerelle vidéo : réponse invalide"));
        return false;
    }
    if (version)
        *version = found;
    return true;
}

bool MediaGatewayClient::createStream(const QString &streamName,
                                      const QString &sourceUrl,
                                      QString *error) const
{
    if (!isValidStreamName(streamName)) {
        setError(error, QStringLiteral("Nom de flux invalide"));
        return false;
    }
    if (sourceUrl.trimmed().isEmpty() || sourceUrl.size() > 4096
        || sourceUrl.contains(QLatin1Char('\r'))
        || sourceUrl.contains(QLatin1Char('\n'))) {
        setError(error, QStringLiteral("Source de flux invalide"));
        return false;
    }

    QUrlQuery query;
    query.addQueryItem(QStringLiteral("src"), sourceUrl);
    query.addQueryItem(QStringLiteral("name"), streamName);
    return acceptResponse(
        request(QByteArrayLiteral("PUT"), QStringLiteral("/api/streams"), query),
        error);
}

bool MediaGatewayClient::deleteStream(const QString &streamName,
                                      QString *error) const
{
    if (!isValidStreamName(streamName)) {
        setError(error, QStringLiteral("Nom de flux invalide"));
        return false;
    }

    QUrlQuery query;
    query.addQueryItem(QStringLiteral("src"), streamName);
    return acceptResponse(
        request(QByteArrayLiteral("DELETE"), QStringLiteral("/api/streams"),
                query),
        error);
}

QUrl MediaGatewayClient::webRtcUrl(const QString &streamName) const
{
    if (!isValidStreamName(streamName))
        return QUrl();
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("src"), streamName);
    return buildUrl(m_baseUrl, QStringLiteral("/api/webrtc"), query);
}
