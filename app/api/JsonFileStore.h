#pragma once

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

// Stockage JSON atomique (T-05).
// Écriture dans un fichier temporaire du même dossier, puis remplacement
// atomique avec QSaveFile. Aucune écriture directe dans le fichier cible.
class JsonFileStore
{
public:
    JsonFileStore() = delete;

    static bool exists(const QString &filePath);

    static bool readDocument(const QString &filePath, QJsonDocument *document, QString *error = nullptr);
    static bool readObject(const QString &filePath, QJsonObject *object, QString *error = nullptr);
    static bool readArray(const QString &filePath, QJsonArray *array, QString *error = nullptr);

    static bool writeDocument(const QString &filePath, const QJsonDocument &document, QString *error = nullptr);
    static bool writeObject(const QString &filePath, const QJsonObject &object, QString *error = nullptr);
    static bool writeArray(const QString &filePath, const QJsonArray &array, QString *error = nullptr);
};
