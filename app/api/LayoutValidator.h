#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

// Validation des écrans configurables de l'API v1 (T-36).
//
// Un écran contient des widgets déclaratifs (contrat OpenAPI LayoutCreate et
// LayoutUpdate). Un type de widget inconnu est refusé (422 validation_failed).
// Les champs normalisés contiennent seulement les champs du contrat, avec
// les valeurs par défaut de la création.
class LayoutValidator
{
public:
    static constexpr int kMaxWidgets = 50;
    static constexpr int kMaxNameLength = 80;

    static const QStringList &widgetTypes();
    static bool isKnownWidgetType(const QString &type);

    // Valide un nom d'écran (1 à 80 caractères). Renvoie le nom sans espaces
    // autour, ou ajoute l'erreur sous la clé name.
    static bool validateName(const QJsonValue &value,
                             QString *name,
                             QJsonObject *details);

    // Valide un corps de création : name et widgets obligatoires.
    static bool validateCreate(const QJsonObject &body,
                               QJsonObject *normalized,
                               QJsonObject *details);

    // Valide une modification partielle : seuls les champs présents sont
    // contrôlés et renvoyés. Le champ revision est contrôlé par LayoutStore.
    static bool validateUpdate(const QJsonObject &body,
                               QJsonObject *normalized,
                               QJsonObject *details);

    // Valide une liste de widgets (0 à 50 éléments).
    static bool validateWidgets(const QJsonValue &value,
                                QJsonArray *normalized,
                                QJsonObject *details);
};
