#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVariantMap>

#include <functional>

class EventBus;
class FloorPlanModel;

// Adaptateur du plan 2D de l'API v1 (T-16).
//
// Lit le plan depuis le module existant app/floorplan (FloorPlanModel et
// FloorPlanSerializer, sans modification) et le convertit au schéma Floorplan
// du contrat HTTP. Chaque modification du modèle (ajout, retrait, mise à
// jour d'un élément) incrémente la version et publie floorplan.updated sur le
// sujet floorplan:<floor>.
//
// Par défaut, le plan est chargé depuis config/floorplan.json (ou
// EXO_FLOORPLAN_FILE). save() écrit le plan courant dans planPath, de
// façon atomique, pour le conserver après un redémarrage.
class FloorplanAdapter : public QObject
{
    Q_OBJECT

public:
    static constexpr double kDefaultWidth = 20.0;
    static constexpr double kDefaultHeight = 15.0;

    explicit FloorplanAdapter(EventBus *eventBus = nullptr, QObject *parent = nullptr);
    ~FloorplanAdapter() override;

    void setEventBus(EventBus *eventBus);
    EventBus *eventBus() const;

    void setPlanPath(const QString &path);
    QString planPath() const;
    void setFloorId(const QString &floorId);
    QString floorId() const;

    void setClock(std::function<QDateTime()> clock);
    QDateTime now() const;

    // Charge le plan depuis planPath (sans événement) et branche les signaux
    // du modèle. Sans effet sur le journal d'événements.
    void load();
    // Enregistre le plan courant dans planPath (écriture atomique).
    // Retourne false si le fichier n'a pas pu être écrit.
    bool save();
    bool isLoaded() const;
    int revision() const;
    QDateTime updatedAt() const;
    QString version() const;

    // Modèle du plan. Toute modification (createItem, moveItem, setItemData,
    // deleteItem...) publie floorplan.updated.
    FloorPlanModel *model() const;

    // Lot de modifications (applyScene) : pendant le lot, aucune version ni
    // aucun événement n'est publié. endBatch() publie une seule paire
    // floorplan.updated + floorplan.item.changed pour changedItemId.
    void beginBatch();
    void endBatch(const QString &changedItemId);

    // Schéma Floorplan du contrat OpenAPI.
    QJsonObject floorplanJson() const;

    // Conversions depuis le modèle existant (statiques, testables).
    static QJsonArray roomsFromModel(const FloorPlanModel *model);
    static QJsonArray wallsFromModel(const FloorPlanModel *model);
    static QJsonArray itemsFromModel(const FloorPlanModel *model);
    static QJsonObject itemToApi(const QVariantMap &item);

signals:
    void planChanged();

private:
    void onItemChanged(const QString &itemId);
    void onItemRemoved(const QString &itemId);
    void publishPlanUpdated(const QString &changedItemId);

    EventBus *m_eventBus = nullptr;
    FloorPlanModel *m_model = nullptr;
    QString m_planPath;
    QString m_floorId = QStringLiteral("0");
    bool m_loaded = false;
    int m_revision = 0;
    int m_batchDepth = 0;
    QDateTime m_updatedAt;
    std::function<QDateTime()> m_clock;
};
