#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

class HouseAdapter;

// Registre des actions pilotables de l'API v1 (T-19).
//
// Le catalogue est construit depuis le cœur :
// - actions fixes des contrôleurs (scènes, groupes, macros, caméras, plan,
//   assistant, système) ;
// - actions des appareils, déduites des capacités déclarées par chaque
//   appareil lu par HouseAdapter. Un nouvel appareil ou une nouvelle
//   capacité apparaît donc dans GET /api/v1/actions sans mise à jour de
//   l'interface.
//
// Chaque définition respecte le schéma ActionDefinition du contrat HTTP :
// actionId, targetType, label, description, icon, params, riskLevel, roles.
class ActionRegistry
{
public:
    explicit ActionRegistry(HouseAdapter *houseAdapter = nullptr);

    void setHouseAdapter(HouseAdapter *houseAdapter);
    HouseAdapter *houseAdapter() const;

    // Reconstruit les actions des appareils depuis les capacités du cache
    // HouseAdapter. Retourne vrai si le catalogue des appareils a changé.
    bool refresh() const;

    // Catalogue filtré : targetType vide = tous les types ; query vide =
    // toutes les actions. Le filtre query cherche dans actionId, label,
    // description et targetType (sans tenir compte de la casse).
    QList<QJsonObject> definitions(const QString &targetType = QString(),
                                   const QString &query = QString()) const;

    QJsonObject definition(const QString &actionId) const;
    QStringList actionIds() const;
    bool contains(const QString &actionId) const;

    // Vrai si l'appareil existe et déclare la capacité demandée
    // (le préfixe "device." est toléré). Sert au contrôle RL-11.
    bool deviceSupports(const QString &deviceId, const QString &capability) const;

    // Définition d'une action d'appareil à partir de sa capacité (statique,
    // testable). Une capacité inconnue produit quand même une définition.
    static QJsonObject deviceActionDefinition(const QString &capability);

private:
    void buildStaticDefinitions();

    HouseAdapter *m_houseAdapter = nullptr;
    QMap<QString, QJsonObject> m_static;
    mutable QMap<QString, QJsonObject> m_device;
};
