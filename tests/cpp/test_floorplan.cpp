#include <QtTest/QtTest>
#include <QSignalSpy>
#include "FloorPlanController.h"
#include "FloorPlanModel.h"

// ═══════════════════════════════════════════════════════
//  test_floorplan — Tests unitaires pour le Plan 2D
//  (Annuler / Rétablir, sélection, identifiants)
// ═══════════════════════════════════════════════════════

class TestFloorPlan : public QObject
{
    Q_OBJECT

private slots:
    void init();

    void testUndoRedoCreateKeepsIdAndSelection();
    void testUndoRedoDeleteSelection();
    void testUndoRedoMove();
    void testUndoRedoResize();
    void testUndoRemoveTwice();

private:
    QVariantMap furniture(qreal x, qreal y) const;

    FloorPlanModel      *m_model = nullptr;
    FloorPlanController *m_ctrl = nullptr;
};

QVariantMap TestFloorPlan::furniture(qreal x, qreal y) const
{
    QVariantMap data;
    data["x"] = x;
    data["y"] = y;
    data["width"] = 100.0;
    data["height"] = 50.0;
    data["rotation"] = 0.0;
    QVariantMap props;
    props["floor"] = 0;
    data["properties"] = props;
    return data;
}

void TestFloorPlan::init()
{
    delete m_ctrl;
    delete m_model;
    m_model = new FloorPlanModel();
    m_model->setSnapEnabled(false);
    m_ctrl = new FloorPlanController();
    m_ctrl->setModel(m_model);
}

void TestFloorPlan::testUndoRedoCreateKeepsIdAndSelection()
{
    QSignalSpy selectionSpy(m_ctrl, &FloorPlanController::selectionChanged);

    const QString id = m_ctrl->createItemWithUndo("furniture", furniture(10, 20));
    QVERIFY(!id.isEmpty());
    m_ctrl->selectItem(id, false);
    QCOMPARE(m_model->count(), 1);
    QCOMPARE(m_ctrl->selectedIds(), QStringList{id});

    // Annuler la création : élément supprimé, sélection nettoyée
    m_ctrl->undo();
    QCOMPARE(m_model->count(), 0);
    QVERIFY(m_ctrl->selectedIds().isEmpty());
    QVERIFY(selectionSpy.count() > 0);

    // Rétablir : même identifiant, élément sélectionné
    const int before = selectionSpy.count();
    m_ctrl->redo();
    QCOMPARE(m_model->count(), 1);
    QCOMPARE(m_model->getItemIds().first(), id);
    QCOMPARE(m_ctrl->selectedIds(), QStringList{id});
    QVERIFY(selectionSpy.count() > before);
}

void TestFloorPlan::testUndoRedoDeleteSelection()
{
    const QString id = m_ctrl->createItemWithUndo("furniture", furniture(10, 20));
    m_ctrl->deselectAll();
    m_ctrl->deleteItemWithUndo(id);
    QCOMPARE(m_model->count(), 0);
    QVERIFY(m_ctrl->selectedIds().isEmpty());

    // Annuler la suppression : élément restauré avec le même id, sélectionné
    m_ctrl->undo();
    QCOMPARE(m_model->count(), 1);
    QCOMPARE(m_ctrl->selectedIds(), QStringList{id});

    // Rétablir la suppression : élément supprimé, sélection nettoyée
    m_ctrl->redo();
    QCOMPARE(m_model->count(), 0);
    QVERIFY(m_ctrl->selectedIds().isEmpty());
}

void TestFloorPlan::testUndoRedoMove()
{
    const QString id = m_ctrl->createItemWithUndo("furniture", furniture(10, 20));
    m_ctrl->moveItemWithUndo(id, 50, 60);
    QCOMPARE(m_model->getItemData(id).value("x").toReal(), 50.0);
    QCOMPARE(m_model->getItemData(id).value("y").toReal(), 60.0);

    m_ctrl->undo();
    QCOMPARE(m_model->getItemData(id).value("x").toReal(), 10.0);
    QCOMPARE(m_model->getItemData(id).value("y").toReal(), 20.0);

    m_ctrl->redo();
    QCOMPARE(m_model->getItemData(id).value("x").toReal(), 50.0);
    QCOMPARE(m_model->getItemData(id).value("y").toReal(), 60.0);
}

void TestFloorPlan::testUndoRedoResize()
{
    const QString id = m_ctrl->createItemWithUndo("furniture", furniture(10, 20));

    QVariantMap resized;
    resized["id"] = id;
    QVariantMap data;
    data["width"] = 200.0;
    data["height"] = 80.0;
    resized["data"] = data;
    m_ctrl->updateItemsWithUndo(QVariantList{resized});
    QCOMPARE(m_model->getItemData(id).value("width").toReal(), 200.0);
    QCOMPARE(m_model->getItemData(id).value("height").toReal(), 80.0);

    m_ctrl->undo();
    QCOMPARE(m_model->getItemData(id).value("width").toReal(), 100.0);
    QCOMPARE(m_model->getItemData(id).value("height").toReal(), 50.0);

    m_ctrl->redo();
    QCOMPARE(m_model->getItemData(id).value("width").toReal(), 200.0);
    QCOMPARE(m_model->getItemData(id).value("height").toReal(), 80.0);
}

void TestFloorPlan::testUndoRemoveTwice()
{
    const QString id = m_ctrl->createItemWithUndo("furniture", furniture(10, 20));
    m_ctrl->undo();
    QCOMPARE(m_model->count(), 0);
    m_ctrl->redo();
    QCOMPARE(m_model->count(), 1);
    QCOMPARE(m_model->getItemIds().first(), id);

    // Un second Annuler doit encore supprimer l'élément recréé
    m_ctrl->undo();
    QCOMPARE(m_model->count(), 0);
}

QTEST_MAIN(TestFloorPlan)
#include "test_floorplan.moc"
