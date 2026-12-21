#pragma once

#include <QString>
#include <QtGlobal>

// Configuration de l'API v1 (T-05), lue depuis config/api/api.json.
// Le profil de test peut être choisi avec la variable d'environnement
// EXO_API_CONFIG (par exemple D:/EXO/config/api/api.test.json).
class ApiConfig
{
public:
    static constexpr quint16 kDefaultPort = 8642;
    static constexpr qint64 kDefaultMaxBodyBytes = 1048576;

    ApiConfig();

    // Chemin par défaut : EXO_API_CONFIG si défini, sinon D:/EXO/config/api/api.json.
    static QString defaultPath();

    // Relit le fichier et valide son contenu. En cas d'erreur, la
    // configuration est vidée et error contient un message lisible.
    bool load(const QString &filePath, QString *error = nullptr);

    bool isLoaded() const;
    QString sourcePath() const;
    QString profile() const;

    QString host() const;
    quint16 port() const;
    qint64 maxBodyBytes() const;

    int proxyPort() const;
    QString publicUrl() const;

    int go2rtcApiPort() const;
    int go2rtcWebrtcPort() const;
    int streamSessionTtlSeconds() const;

    int pilotageActionsPerMinutePerDevice() const;
    int wsTicketsPerMinutePerDevice() const;
    int pairingFailuresPerFiveMinutes() const;
    int stateSessionsMax() const;

    QString dataDir() const;
    QString auditDir() const;
    QString layoutsFile() const;
    QString groupsFile() const;
    QString macrosFile() const;
    QString tokensFile() const;

private:
    void clear();

    bool m_loaded = false;
    QString m_sourcePath;
    QString m_profile;
    QString m_host;
    quint16 m_port = 0;
    qint64 m_maxBodyBytes = kDefaultMaxBodyBytes;
    int m_proxyPort = 443;
    QString m_publicUrl;
    int m_go2rtcApiPort = 1984;
    int m_go2rtcWebrtcPort = 8555;
    int m_streamSessionTtlSeconds = 60;
    int m_pilotageActionsPerMinutePerDevice = 60;
    int m_wsTicketsPerMinutePerDevice = 20;
    int m_pairingFailuresPerFiveMinutes = 5;
    int m_stateSessionsMax = 20;
    QString m_dataDir;
    QString m_auditDir;
    QString m_layoutsFile;
    QString m_groupsFile;
    QString m_macrosFile;
    QString m_tokensFile;
};
