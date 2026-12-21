#include "ApiConfig.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>

#include <cmath>

namespace {

void setError(QString *error, const QString &message)
{
    if (error)
        *error = message;
}

bool readString(const QJsonObject &parent, const QString &key, QString *out,
                const QString &context, QString *error)
{
    if (!parent.contains(key)) {
        setError(error, QStringLiteral("%1.%2 manquant").arg(context, key));
        return false;
    }
    const QJsonValue value = parent.value(key);
    if (!value.isString() || value.toString().trimmed().isEmpty()) {
        setError(error, QStringLiteral("%1.%2 doit être une chaîne non vide").arg(context, key));
        return false;
    }
    *out = value.toString();
    return true;
}

bool readInt(const QJsonObject &parent, const QString &key, int minimum, int maximum,
             int *out, const QString &context, QString *error)
{
    if (!parent.contains(key)) {
        setError(error, QStringLiteral("%1.%2 manquant").arg(context, key));
        return false;
    }
    const QJsonValue value = parent.value(key);
    if (!value.isDouble()) {
        setError(error, QStringLiteral("%1.%2 doit être un entier").arg(context, key));
        return false;
    }
    const double raw = value.toDouble();
    if (!std::isfinite(raw) || std::floor(raw) != raw || raw < minimum || raw > maximum) {
        setError(error, QStringLiteral("%1.%2 doit être un entier entre %3 et %4")
                            .arg(context, key)
                            .arg(minimum)
                            .arg(maximum));
        return false;
    }
    *out = static_cast<int>(raw);
    return true;
}

} // namespace

ApiConfig::ApiConfig()
{
    clear();
}

QString ApiConfig::defaultPath()
{
    const QString overridePath = qEnvironmentVariable("EXO_API_CONFIG").trimmed();
    if (!overridePath.isEmpty())
        return overridePath;
    return QStringLiteral("D:/EXO/config/api/api.json");
}

void ApiConfig::clear()
{
    m_loaded = false;
    m_sourcePath.clear();
    m_profile = QStringLiteral("production");
    m_host = QStringLiteral("127.0.0.1");
    m_port = 0;
    m_maxBodyBytes = kDefaultMaxBodyBytes;
    m_proxyPort = 443;
    m_publicUrl = QStringLiteral("https://exo.hal9000.local");
    m_go2rtcApiPort = 1984;
    m_go2rtcWebrtcPort = 8555;
    m_streamSessionTtlSeconds = 60;
    m_pilotageActionsPerMinutePerDevice = 60;
    m_wsTicketsPerMinutePerDevice = 20;
    m_pairingFailuresPerFiveMinutes = 5;
    m_stateSessionsMax = 20;
    m_dataDir.clear();
    m_auditDir.clear();
    m_layoutsFile.clear();
    m_groupsFile.clear();
    m_macrosFile.clear();
    m_tokensFile.clear();
}

bool ApiConfig::load(const QString &filePath, QString *error)
{
    if (error)
        error->clear();
    clear();

    if (filePath.trimmed().isEmpty()) {
        setError(error, QStringLiteral("Chemin de configuration API vide"));
        return false;
    }
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        setError(error, QStringLiteral("Lecture impossible de %1: %2").arg(filePath, file.errorString()));
        return false;
    }
    const QByteArray data = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        setError(error, QStringLiteral("Lecture impossible de %1: %2").arg(filePath, file.errorString()));
        return false;
    }
    file.close();

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        setError(error, QStringLiteral("JSON invalide dans %1 (position %2): %3")
                            .arg(filePath)
                            .arg(parseError.offset)
                            .arg(parseError.errorString()));
        return false;
    }
    if (!document.isObject()) {
        setError(error, QStringLiteral("Configuration API %1: objet JSON attendu").arg(filePath));
        return false;
    }

    const QJsonObject root = document.object();
    auto fail = [&](const QString &message) {
        setError(error, QStringLiteral("Configuration API %1: %2").arg(filePath, message));
        clear();
        return false;
    };

    QString detail;
    if (root.contains(QStringLiteral("profile"))) {
        if (!readString(root, QStringLiteral("profile"), &m_profile, QStringLiteral("racine"), &detail))
            return fail(detail);
    }

    // Section api : le port local est obligatoire, l'hôte reste local.
    if (!root.value(QStringLiteral("api")).isObject())
        return fail(QStringLiteral("section api manquante ou invalide"));
    const QJsonObject api = root.value(QStringLiteral("api")).toObject();
    if (api.contains(QStringLiteral("host"))) {
        if (!readString(api, QStringLiteral("host"), &m_host, QStringLiteral("api"), &detail))
            return fail(detail);
        if (m_host != QStringLiteral("127.0.0.1"))
            return fail(QStringLiteral("api.host doit valoir 127.0.0.1 (écoute locale uniquement)"));
    }
    int intValue = 0;
    if (!readInt(api, QStringLiteral("port"), 1, 65535, &intValue, QStringLiteral("api"), &detail))
        return fail(detail);
    m_port = static_cast<quint16>(intValue);
    if (api.contains(QStringLiteral("maxBodyBytes"))) {
        if (!readInt(api, QStringLiteral("maxBodyBytes"), 1, 64 * 1024 * 1024, &intValue,
                     QStringLiteral("api"), &detail))
            return fail(detail);
        m_maxBodyBytes = intValue;
    }

    // Proxy TLS local (facultatif).
    if (root.contains(QStringLiteral("proxy"))) {
        if (!root.value(QStringLiteral("proxy")).isObject())
            return fail(QStringLiteral("section proxy invalide"));
        const QJsonObject proxy = root.value(QStringLiteral("proxy")).toObject();
        if (proxy.contains(QStringLiteral("port"))) {
            if (!readInt(proxy, QStringLiteral("port"), 1, 65535, &intValue,
                         QStringLiteral("proxy"), &detail))
                return fail(detail);
            m_proxyPort = intValue;
        }
        if (proxy.contains(QStringLiteral("publicUrl"))) {
            if (!readString(proxy, QStringLiteral("publicUrl"), &m_publicUrl,
                            QStringLiteral("proxy"), &detail))
                return fail(detail);
        }
    }

    // Passerelle vidéo (facultatif).
    if (root.contains(QStringLiteral("media"))) {
        if (!root.value(QStringLiteral("media")).isObject())
            return fail(QStringLiteral("section media invalide"));
        const QJsonObject media = root.value(QStringLiteral("media")).toObject();
        if (media.contains(QStringLiteral("go2rtc"))) {
            if (!media.value(QStringLiteral("go2rtc")).isObject())
                return fail(QStringLiteral("section media.go2rtc invalide"));
            const QJsonObject go2rtc = media.value(QStringLiteral("go2rtc")).toObject();
            if (go2rtc.contains(QStringLiteral("apiPort"))) {
                if (!readInt(go2rtc, QStringLiteral("apiPort"), 1, 65535, &intValue,
                             QStringLiteral("media.go2rtc"), &detail))
                    return fail(detail);
                m_go2rtcApiPort = intValue;
            }
            if (go2rtc.contains(QStringLiteral("webrtcPort"))) {
                if (!readInt(go2rtc, QStringLiteral("webrtcPort"), 1, 65535, &intValue,
                             QStringLiteral("media.go2rtc"), &detail))
                    return fail(detail);
                m_go2rtcWebrtcPort = intValue;
            }
        }
        if (media.contains(QStringLiteral("streamSessionTtlSeconds"))) {
            if (!readInt(media, QStringLiteral("streamSessionTtlSeconds"), 1, 3600, &intValue,
                         QStringLiteral("media"), &detail))
                return fail(detail);
            m_streamSessionTtlSeconds = intValue;
        }
    }

    // Limites (obligatoires).
    if (!root.value(QStringLiteral("limits")).isObject())
        return fail(QStringLiteral("section limits manquante ou invalide"));
    const QJsonObject limits = root.value(QStringLiteral("limits")).toObject();
    if (!readInt(limits, QStringLiteral("pilotageActionsPerMinutePerDevice"), 1, 100000,
                 &m_pilotageActionsPerMinutePerDevice, QStringLiteral("limits"), &detail))
        return fail(detail);
    if (!readInt(limits, QStringLiteral("wsTicketsPerMinutePerDevice"), 1, 100000,
                 &m_wsTicketsPerMinutePerDevice, QStringLiteral("limits"), &detail))
        return fail(detail);
    if (!readInt(limits, QStringLiteral("pairingFailuresPerFiveMinutes"), 1, 100000,
                 &m_pairingFailuresPerFiveMinutes, QStringLiteral("limits"), &detail))
        return fail(detail);
    if (!readInt(limits, QStringLiteral("stateSessionsMax"), 1, 100000,
                 &m_stateSessionsMax, QStringLiteral("limits"), &detail))
        return fail(detail);

    // Chemins (obligatoires).
    if (!root.value(QStringLiteral("storage")).isObject())
        return fail(QStringLiteral("section storage manquante ou invalide"));
    const QJsonObject storage = root.value(QStringLiteral("storage")).toObject();
    if (!readString(storage, QStringLiteral("dataDir"), &m_dataDir, QStringLiteral("storage"), &detail))
        return fail(detail);
    if (!readString(storage, QStringLiteral("auditDir"), &m_auditDir, QStringLiteral("storage"), &detail))
        return fail(detail);
    if (!readString(storage, QStringLiteral("layoutsFile"), &m_layoutsFile, QStringLiteral("storage"), &detail))
        return fail(detail);
    if (!readString(storage, QStringLiteral("groupsFile"), &m_groupsFile, QStringLiteral("storage"), &detail))
        return fail(detail);
    if (!readString(storage, QStringLiteral("macrosFile"), &m_macrosFile, QStringLiteral("storage"), &detail))
        return fail(detail);
    if (!readString(storage, QStringLiteral("tokensFile"), &m_tokensFile, QStringLiteral("storage"), &detail))
        return fail(detail);

    m_sourcePath = filePath;
    m_loaded = true;
    return true;
}

bool ApiConfig::isLoaded() const
{
    return m_loaded;
}

QString ApiConfig::sourcePath() const
{
    return m_sourcePath;
}

QString ApiConfig::profile() const
{
    return m_profile;
}

QString ApiConfig::host() const
{
    return m_host;
}

quint16 ApiConfig::port() const
{
    return m_port;
}

qint64 ApiConfig::maxBodyBytes() const
{
    return m_maxBodyBytes;
}

int ApiConfig::proxyPort() const
{
    return m_proxyPort;
}

QString ApiConfig::publicUrl() const
{
    return m_publicUrl;
}

int ApiConfig::go2rtcApiPort() const
{
    return m_go2rtcApiPort;
}

int ApiConfig::go2rtcWebrtcPort() const
{
    return m_go2rtcWebrtcPort;
}

int ApiConfig::streamSessionTtlSeconds() const
{
    return m_streamSessionTtlSeconds;
}

int ApiConfig::pilotageActionsPerMinutePerDevice() const
{
    return m_pilotageActionsPerMinutePerDevice;
}

int ApiConfig::wsTicketsPerMinutePerDevice() const
{
    return m_wsTicketsPerMinutePerDevice;
}

int ApiConfig::pairingFailuresPerFiveMinutes() const
{
    return m_pairingFailuresPerFiveMinutes;
}

int ApiConfig::stateSessionsMax() const
{
    return m_stateSessionsMax;
}

QString ApiConfig::dataDir() const
{
    return m_dataDir;
}

QString ApiConfig::auditDir() const
{
    return m_auditDir;
}

QString ApiConfig::layoutsFile() const
{
    return m_layoutsFile;
}

QString ApiConfig::groupsFile() const
{
    return m_groupsFile;
}

QString ApiConfig::macrosFile() const
{
    return m_macrosFile;
}

QString ApiConfig::tokensFile() const
{
    return m_tokensFile;
}
