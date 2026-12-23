#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <functional>

// Stockage persistant des écrans de l'API v1 (T-36).
//
// Les écrans sont gardés dans le fichier config/api/layouts.json (ou le
// chemin storage.layoutsFile de la configuration API), au format
// {"layouts": [...]}. Chaque création, modification, duplication ou
// suppression est écrite de façon atomique par JsonFileStore. Les dates
// createdAt et updatedAt sont au format ISO 8601 UTC.
//
// Un seul écran est marqué isDefault. L'écran par défaut ne peut pas être
// supprimé (conflit 409). Chaque modification vérifie la révision et
// l'incrémente (conflit 409 version_conflict si elle est périmée).
class LayoutStore
{
public:
    struct Result {
        bool ok = false;
        bool notFound = false;
        // Suppression de l'écran par défaut refusée (409 conflict).
        bool conflict = false;
        // Révision périmée (409 version_conflict).
        bool versionConflict = false;
        QJsonObject layout;
        QJsonObject details;
        QString errorMessage;
    };

    explicit LayoutStore(const QString &filePath = QString());

    void setFilePath(const QString &filePath);
    QString filePath() const;

    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;

    // Lit le fichier. Un fichier absent laisse la liste vide (pas une erreur).
    bool load(QString *error = nullptr);

    QList<QJsonObject> layouts() const;
    QJsonObject layout(const QString &layoutId) const;
    // Premier écran marqué isDefault, objet vide si aucun.
    QJsonObject defaultLayout() const;
    QJsonArray layoutsJson() const;

    Result create(const QJsonObject &body);
    Result update(const QString &layoutId, const QJsonObject &body);
    Result remove(const QString &layoutId);
    Result duplicate(const QString &layoutId, const QJsonObject &body);

    static QString slugify(const QString &text);

private:
    QString timestamp() const;
    QString nextLayoutId(const QString &name) const;
    bool saveLayouts(const QList<QJsonObject> &layouts, QString *error = nullptr) const;
    bool commit(const QList<QJsonObject> &candidate, Result *result);

    QString m_filePath;
    QList<QJsonObject> m_layouts;
    std::function<QDateTime()> m_clock;
};
