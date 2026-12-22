#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QUrlQuery>

class QNetworkAccessManager;

// Client local go2rtc (T-28).
// L'URL source contient les identifiants camera. Elle ne sort jamais du
// client : ni dans les retours, ni dans les erreurs, ni dans les journaux.
// Les redirections HTTP sont refusees. Seuls le nom court du flux et le
// statut HTTP sont exposes.
class MediaGatewayClient : public QObject
{
    Q_OBJECT

public:
    static constexpr const char *kDefaultBaseUrl = "http://127.0.0.1:1984";
    static constexpr int kDefaultTimeoutMs = 3000;

    explicit MediaGatewayClient(QObject *parent = nullptr);
    explicit MediaGatewayClient(const QUrl &baseUrl, QObject *parent = nullptr);
    ~MediaGatewayClient() override;

    void setBaseUrl(const QUrl &baseUrl);
    QUrl baseUrl() const;

    void setRequestTimeoutMs(int ms);
    int requestTimeoutMs() const;

    // GET /api : verifie la passerelle et renvoie sa version.
    bool probe(QString *version = nullptr, QString *error = nullptr) const;

    // PUT /api/streams?src=<url>&name=<nom> : ajoute le flux cote serveur.
    bool createStream(const QString &streamName,
                      const QString &sourceUrl,
                      QString *error = nullptr) const;

    // DELETE /api/streams?src=<nom> : retire le flux.
    bool deleteStream(const QString &streamName,
                      QString *error = nullptr) const;

    // URL locale de signalisation WebRTC, sans identifiant camera.
    QUrl webRtcUrl(const QString &streamName) const;

    static bool isValidStreamName(const QString &streamName);

private:
    struct HttpResponse {
        bool networkOk = false;
        int status = 0;
        QByteArray body;
        QString error;
    };

    HttpResponse request(const QByteArray &method,
                         const QString &path,
                         const QUrlQuery &query = QUrlQuery()) const;
    static bool acceptResponse(const HttpResponse &response, QString *error);
    static QUrl buildUrl(const QUrl &baseUrl,
                         const QString &path,
                         const QUrlQuery &query);
    static QUrl normalizeBaseUrl(const QUrl &baseUrl);
    static void setError(QString *error, const QString &message);

    QNetworkAccessManager *m_network = nullptr;
    QUrl m_baseUrl;
    int m_timeoutMs = kDefaultTimeoutMs;
};
