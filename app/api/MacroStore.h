#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <functional>

// Stockage persistant des macros de l'API v1 (T-24).
//
// Les macros sont gardées dans le fichier config/api/macros.json (ou le
// chemin storage.macrosFile de la configuration API), au format
// {"macros": [...]}. Chaque création, modification ou suppression est écrite
// de façon atomique par JsonFileStore. Les dates createdAt et updatedAt sont
// au format ISO 8601 UTC.
class MacroStore
{
public:
    struct Result {
        bool ok = false;
        bool notFound = false;
        QJsonObject macro;
        QJsonObject details;
        QString errorMessage;
    };

    explicit MacroStore(const QString &filePath = QString());

    void setFilePath(const QString &filePath);
    QString filePath() const;

    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;

    // Lit le fichier. Un fichier absent laisse la liste vide (pas une erreur).
    bool load(QString *error = nullptr);

    QList<QJsonObject> macros() const;
    QJsonObject macro(const QString &macroId) const;
    QJsonArray macrosJson() const;

    Result create(const QJsonObject &body);
    Result update(const QString &macroId, const QJsonObject &body);
    Result remove(const QString &macroId);

    // Valide un MacroRequest et retourne l'objet normalisé (sans dates ni id).
    static bool validateRequest(const QJsonObject &body,
                                QJsonObject *normalized,
                                QJsonObject *details);
    static QString slugify(const QString &text);

private:
    QString timestamp() const;
    QString nextMacroId(const QString &name) const;
    bool saveMacros(const QList<QJsonObject> &macros, QString *error = nullptr) const;
    bool commit(const QList<QJsonObject> &candidate, Result *result);

    QString m_filePath;
    QList<QJsonObject> m_macros;
    std::function<QDateTime()> m_clock;
};
