#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <functional>

// Journal d'audit de l'API v1 (T-10).
//
// Une entrée par action : qui (tokenId, deviceName, rôle), quoi (action),
// cible (target), résultat (ok ou failed), identifiant de requête, erreur
// éventuelle. Les entrées sont écrites une par ligne au format JSON dans
// <dossier>/audit.jsonl, avec rotation vers audit.1.jsonl, audit.2.jsonl, ...
// Aucun secret n'est écrit : les valeurs qui ressemblent à un jeton, un
// ticket ou un mot de passe sont masquées.
class AuditLog
{
public:
    static constexpr qint64 kDefaultMaxFileBytes = 5 * 1024 * 1024;
    static constexpr int kDefaultMaxFiles = 5;

    struct Entry {
        QString auditId;
        QDateTime ts;
        QString tokenId;
        QString deviceName;
        QString role;
        QString action;
        QString target;
        QString result; // ok, failed
        QString requestId;
        QString errorCode;

        QJsonObject toJson() const;
    };

    struct Filter {
        QDateTime from;
        QDateTime to;
        QString tokenId;
        QString target;
        QString result;
    };

    struct QueryResult {
        QList<Entry> items;
        int page = 1;
        int limit = 50;
        int total = 0;
    };

    explicit AuditLog(const QString &directoryPath = QString());

    void setDirectory(const QString &directoryPath);
    QString directory() const;

    // Rotation : taille maximale d'un fichier actif avant rotation, et
    // nombre total de fichiers conservés (actif + archives).
    void setRotation(qint64 maxFileBytes, int maxFiles);
    qint64 maxFileBytes() const;
    int maxFiles() const;

    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;

    // Ajoute une entrée (auditId et ts générés si absents).
    bool record(const Entry &entry, QString *error = nullptr);
    bool record(const QString &tokenId,
                const QString &deviceName,
                const QString &role,
                const QString &action,
                const QString &target,
                const QString &result,
                const QString &requestId,
                const QString &errorCode = QString(),
                QString *error = nullptr);

    // Entrée d'audit d'une action HTTP : result vaut ok pour un statut 2xx,
    // failed sinon. Le code d'erreur peut venir de la réponse (voir
    // errorCodeFromResponseBody) ou du contrôleur.
    bool recordAction(const QString &tokenId,
                      const QString &deviceName,
                      const QString &role,
                      const QString &requestId,
                      const QString &action,
                      const QString &target,
                      int httpStatus,
                      const QString &errorCode = QString(),
                      QString *error = nullptr);

    // Code d'erreur (error.code) d'une réponse JSON d'erreur, vide sinon.
    static QString errorCodeFromResponseBody(const QByteArray &responseBody);

    // Liste filtrée, de l'entrée la plus récente à la plus ancienne.
    QueryResult query(const Filter &filter = Filter(),
                      int page = 1,
                      int limit = 50) const;

    static QJsonObject listToJson(const QueryResult &result);
    static QJsonObject entryToJson(const Entry &entry);

    // Masque les motifs de secrets connus (jeton exo_, ticket wst_,
    // Bearer, mot de passe).
    static QString redactSecrets(const QString &value);

    QString currentFilePath() const;
    // index 0 : audit.jsonl ; index >= 1 : audit.<index>.jsonl.
    static QString fileNameFor(int index);

private:
    bool rotate(QString *error);
    static Entry fromJson(const QJsonObject &object);

    QString m_directory;
    qint64 m_maxFileBytes = kDefaultMaxFileBytes;
    int m_maxFiles = kDefaultMaxFiles;
    std::function<QDateTime()> m_clock;
};
