#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <functional>

// Stockage persistant des groupes d'appareils de l'API v1 (T-23).
//
// Les groupes sont gardés dans le fichier config/api/groups.json (ou le
// chemin storage.groupsFile de la configuration API), au format
// {"groups": [...]}. Chaque création, modification ou suppression est écrite
// de façon atomique par JsonFileStore. Les dates createdAt et updatedAt sont
// au format ISO 8601 UTC.
class GroupStore
{
public:
    struct Result {
        bool ok = false;
        bool notFound = false;
        QJsonObject group;
        QJsonObject details;
        QString errorMessage;
    };

    explicit GroupStore(const QString &filePath = QString());

    void setFilePath(const QString &filePath);
    QString filePath() const;

    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;

    // Lit le fichier. Un fichier absent laisse la liste vide (pas une erreur).
    bool load(QString *error = nullptr);

    QList<QJsonObject> groups() const;
    QJsonObject group(const QString &groupId) const;
    QJsonArray groupsJson() const;

    Result create(const QJsonObject &body);
    Result update(const QString &groupId, const QJsonObject &body);
    Result remove(const QString &groupId);

    // Valide un GroupRequest et retourne l'objet normalisé (sans dates ni id).
    static bool validateRequest(const QJsonObject &body,
                                QJsonObject *normalized,
                                QJsonObject *details);
    static QString slugify(const QString &text);

private:
    QString timestamp() const;
    QString nextGroupId(const QString &name) const;
    bool saveGroups(const QList<QJsonObject> &groups, QString *error = nullptr) const;
    bool commit(const QList<QJsonObject> &candidate, Result *result);

    QString m_filePath;
    QList<QJsonObject> m_groups;
    std::function<QDateTime()> m_clock;
};
