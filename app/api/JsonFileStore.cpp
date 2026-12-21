#include "JsonFileStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonParseError>
#include <QLoggingCategory>
#include <QSaveFile>

Q_LOGGING_CATEGORY(lcApiStore, "exo.api.store")

namespace {

void setStoreError(QString *error, const QString &message)
{
    if (error)
        *error = message;
}

} // namespace

bool JsonFileStore::exists(const QString &filePath)
{
    return !filePath.trimmed().isEmpty() && QFileInfo::exists(filePath);
}

bool JsonFileStore::readDocument(const QString &filePath, QJsonDocument *document, QString *error)
{
    if (error)
        error->clear();
    if (!document) {
        setStoreError(error, QStringLiteral("Pointeur de sortie nul pour %1").arg(filePath));
        return false;
    }
    if (filePath.trimmed().isEmpty()) {
        setStoreError(error, QStringLiteral("Chemin de fichier vide"));
        return false;
    }
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        setStoreError(error, QStringLiteral("Lecture impossible de %1: %2").arg(filePath, file.errorString()));
        return false;
    }
    const QByteArray data = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        setStoreError(error, QStringLiteral("Lecture impossible de %1: %2").arg(filePath, file.errorString()));
        return false;
    }
    file.close();

    QJsonParseError parseError;
    const QJsonDocument parsed = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        setStoreError(error, QStringLiteral("JSON invalide dans %1 (position %2): %3")
                                 .arg(filePath)
                                 .arg(parseError.offset)
                                 .arg(parseError.errorString()));
        return false;
    }
    if (!parsed.isObject() && !parsed.isArray()) {
        setStoreError(error, QStringLiteral("Objet ou tableau JSON attendu dans %1").arg(filePath));
        return false;
    }
    *document = parsed;
    return true;
}

bool JsonFileStore::readObject(const QString &filePath, QJsonObject *object, QString *error)
{
    if (!object) {
        setStoreError(error, QStringLiteral("Pointeur de sortie nul pour %1").arg(filePath));
        return false;
    }
    QJsonDocument document;
    if (!readDocument(filePath, &document, error))
        return false;
    if (!document.isObject()) {
        setStoreError(error, QStringLiteral("Objet JSON attendu dans %1").arg(filePath));
        return false;
    }
    *object = document.object();
    return true;
}

bool JsonFileStore::readArray(const QString &filePath, QJsonArray *array, QString *error)
{
    if (!array) {
        setStoreError(error, QStringLiteral("Pointeur de sortie nul pour %1").arg(filePath));
        return false;
    }
    QJsonDocument document;
    if (!readDocument(filePath, &document, error))
        return false;
    if (!document.isArray()) {
        setStoreError(error, QStringLiteral("Tableau JSON attendu dans %1").arg(filePath));
        return false;
    }
    *array = document.array();
    return true;
}

bool JsonFileStore::writeDocument(const QString &filePath, const QJsonDocument &document, QString *error)
{
    if (error)
        error->clear();
    if (filePath.trimmed().isEmpty()) {
        setStoreError(error, QStringLiteral("Chemin de fichier vide"));
        return false;
    }
    if (!document.isObject() && !document.isArray()) {
        setStoreError(error, QStringLiteral("Document JSON vide ou non valide pour %1").arg(filePath));
        return false;
    }

    const QFileInfo info(filePath);
    const QString directoryPath = info.absolutePath();
    if (!QDir().mkpath(directoryPath)) {
        const QString message = QStringLiteral("Création du dossier impossible: %1").arg(directoryPath);
        setStoreError(error, message);
        qCWarning(lcApiStore) << message;
        return false;
    }

    // QSaveFile écrit dans un fichier temporaire du dossier, puis remplace
    // le fichier cible de façon atomique au commit.
    QSaveFile file(info.absoluteFilePath());
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly)) {
        const QString message = QStringLiteral("Ouverture en écriture impossible pour %1: %2")
                                    .arg(info.absoluteFilePath(), file.errorString());
        setStoreError(error, message);
        qCWarning(lcApiStore) << message;
        return false;
    }

    const QByteArray payload = document.toJson(QJsonDocument::Indented);
    const qint64 written = file.write(payload);
    if (written != payload.size()) {
        const QString reason = file.errorString();
        file.cancelWriting();
        const QString message = QStringLiteral("Écriture incomplète pour %1: %2")
                                    .arg(info.absoluteFilePath(), reason);
        setStoreError(error, message);
        qCWarning(lcApiStore) << message;
        return false;
    }

    if (!file.commit()) {
        const QString message = QStringLiteral("Remplacement atomique impossible pour %1: %2")
                                    .arg(info.absoluteFilePath(), file.errorString());
        setStoreError(error, message);
        qCWarning(lcApiStore) << message;
        return false;
    }
    return true;
}

bool JsonFileStore::writeObject(const QString &filePath, const QJsonObject &object, QString *error)
{
    return writeDocument(filePath, QJsonDocument(object), error);
}

bool JsonFileStore::writeArray(const QString &filePath, const QJsonArray &array, QString *error)
{
    return writeDocument(filePath, QJsonDocument(array), error);
}
