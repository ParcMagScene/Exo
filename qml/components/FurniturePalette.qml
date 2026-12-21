import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../theme"
import "../core"

// ═══════════════════════════════════════════════════════
//  FurniturePalette — palette de mobilier catégorisée
//
//  Modal / popup affichant des catégories de meubles.
//  Click = crée un item Furniture via controller.
//  Glisser = signale itemDropped pour un dépôt sur le canvas.
//  Clavier = flèches pour choisir, Entrée pour créer, Échap pour fermer.
// ═══════════════════════════════════════════════════════

Rectangle {
    id: paletteRoot
    color: Theme.bgElevated
    border.color: Theme.borderLight
    border.width: 1
    radius: Theme.radiusMedium

    // ── Injections ──
    property var controller: null
    property int targetFloor: 0
    property real dropX: 200
    property real dropY: 200

    // ── Signal pour fermer ──
    signal closed()

    // ── Glisser-déposer d'un item ──
    // dragItem = { label, icon, w, h, x, y } pendant le glisser, sinon null.
    property var dragItem: null
    property bool dragCanceled: false
    signal itemDropped(var item)

    function cancelDrag() {
        if (!dragItem) return
        dragItem = null
        dragCanceled = true
    }

    function createItem(label, icon, w, h, x, y) {
        if (!controller) return
        var newId = controller.createItemWithUndo("furniture", {
            x: x, y: y, width: w, height: h, rotation: 0,
            properties: { name: label, icon: icon, floor: targetFloor }
        })
        controller.selectItem(newId, false)
        closed()
    }

    // ── Catalogue ──
    readonly property var categories: [
        {
            name: "Salon",
            items: [
                { label: "Canapé",       icon: "🛋️", w: 180, h: 80 },
                { label: "Fauteuil",     icon: "🪑", w: 70,  h: 70 },
                { label: "Table basse",  icon: "🟫", w: 100, h: 60 },
                { label: "Meuble TV",    icon: "📺", w: 150, h: 40 },
                { label: "Bibliothèque", icon: "📚", w: 120, h: 30 },
                { label: "Lampe",        icon: "💡", w: 30,  h: 30 }
            ]
        },
        {
            name: "Chambre",
            items: [
                { label: "Lit double",   icon: "🛏️", w: 160, h: 200 },
                { label: "Lit simple",   icon: "🛏️", w: 100, h: 200 },
                { label: "Armoire",      icon: "🚪", w: 120, h: 60 },
                { label: "Commode",      icon: "🗄️", w: 80,  h: 45 },
                { label: "Table de nuit",icon: "🔲", w: 45,  h: 45 },
                { label: "Bureau",       icon: "🖥️", w: 120, h: 60 }
            ]
        },
        {
            name: "Cuisine",
            items: [
                { label: "Plan de travail", icon: "🔲", w: 200, h: 60 },
                { label: "Table",           icon: "🟫", w: 120, h: 80 },
                { label: "Chaise",          icon: "🪑", w: 40,  h: 40 },
                { label: "Réfrigérateur",   icon: "🧊", w: 60,  h: 60 },
                { label: "Four/Cuisinière",  icon: "🔥", w: 60,  h: 60 },
                { label: "Évier",           icon: "🚰", w: 80,  h: 60 }
            ]
        },
        {
            name: "Bureau",
            items: [
                { label: "Bureau",       icon: "🖥️", w: 140, h: 70 },
                { label: "Chaise bureau",icon: "💺", w: 50,  h: 50 },
                { label: "Étagère",      icon: "📚", w: 100, h: 30 },
                { label: "Imprimante",   icon: "🖨️", w: 45,  h: 40 },
                { label: "Classeur",     icon: "🗄️", w: 45,  h: 60 }
            ]
        },
        {
            name: "Salle de bain",
            items: [
                { label: "Baignoire",    icon: "🛁", w: 170, h: 75 },
                { label: "Douche",       icon: "🚿", w: 90,  h: 90 },
                { label: "Lavabo",       icon: "🚰", w: 60,  h: 45 },
                { label: "WC",           icon: "🚽", w: 40,  h: 60 },
                { label: "Meuble vasque",icon: "🔲", w: 100, h: 50 }
            ]
        },
        {
            name: "Divers",
            items: [
                { label: "Plante",       icon: "🪴", w: 40,  h: 40 },
                { label: "Tapis",        icon: "🟫", w: 150, h: 100 },
                { label: "Escalier",     icon: "🪜", w: 100, h: 30 },
                { label: "Radiateur",    icon: "♨️", w: 80,  h: 15 },
                { label: "Cheminée",     icon: "🔥", w: 100, h: 25 }
            ]
        }
    ]

    property int currentCategory: 0

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.spacing8
        spacing: Theme.spacing8

        // ── Header ──
        RowLayout {
            Layout.fillWidth: true
            Text {
                text: SettingsLabels.t("comp.furniture")
                font.pixelSize: Theme.fontH3
                font.weight: Font.DemiBold
                color: Theme.textPrimary
                Layout.fillWidth: true
            }
            Rectangle {
                width: 24; height: 24; radius: 12
                color: closeMa.containsMouse ? Theme.bgHover : "transparent"
                Text {
                    anchors.centerIn: parent
                    text: "✕"
                    font.pixelSize: Theme.fontSmall
                    color: Theme.textSecondary
                }
                MouseArea {
                    id: closeMa
                    anchors.fill: parent; hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: paletteRoot.closed()
                }
            }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: Theme.border }

        // ── Category tabs ──
        Row {
            Layout.fillWidth: true
            spacing: Theme.spacing2

            Repeater {
                model: paletteRoot.categories
                Rectangle {
                    required property int index
                    required property var modelData
                    width: catText.width + Theme.spacing16
                    height: 28
                    radius: Theme.radiusSmall
                    color: paletteRoot.currentCategory === index
                           ? Theme.accentActive : catMa.containsMouse
                           ? Theme.bgHover : "transparent"
                    Text {
                        id: catText
                        anchors.centerIn: parent
                        text: modelData.name
                        font.pixelSize: Theme.fontMicro
                        font.weight: paletteRoot.currentCategory === index ? Font.DemiBold : Font.Normal
                        color: paletteRoot.currentCategory === index ? Theme.accent : Theme.textSecondary
                    }
                    MouseArea {
                        id: catMa
                        anchors.fill: parent; hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            paletteRoot.currentCategory = index
                            itemsGrid.currentIndex = 0
                        }
                    }
                }
            }
        }

        // ── Items grid ──
        GridView {
            id: itemsGrid
            Layout.fillWidth: true
            Layout.fillHeight: true
            cellWidth: 90
            cellHeight: 76
            clip: true
            focus: visible
            keyNavigationWraps: true

            model: (paletteRoot.categories[paletteRoot.currentCategory] || { items: [] }).items

            function createCurrent() {
                var list = (paletteRoot.categories[paletteRoot.currentCategory] || { items: [] }).items
                var it = list[itemsGrid.currentIndex]
                if (it) paletteRoot.createItem(it.label, it.icon, it.w, it.h,
                                              paletteRoot.dropX, paletteRoot.dropY)
            }

            Keys.onReturnPressed: itemsGrid.createCurrent()
            Keys.onEnterPressed: itemsGrid.createCurrent()
            Keys.onEscapePressed: {
                paletteRoot.cancelDrag()
                paletteRoot.closed()
            }

            delegate: Rectangle {
                required property var modelData
                required property int index
                readonly property bool isCurrent: GridView.isCurrentItem
                width: 84; height: 70
                radius: Theme.radiusSmall
                color: (itemMa.containsMouse || isCurrent) ? Theme.bgHover : Theme.bgSecondary
                border.color: (itemMa.containsMouse || isCurrent) ? Theme.accent : Theme.border
                border.width: (itemMa.containsMouse || isCurrent) ? 1 : 0

                Column {
                    anchors.centerIn: parent
                    spacing: Theme.spacing4
                    Text {
                        text: modelData.icon
                        font.pixelSize: 22
                        anchors.horizontalCenter: parent.horizontalCenter
                    }
                    Text {
                        text: modelData.label
                        font.pixelSize: Theme.fontMicro
                        color: Theme.textSecondary
                        width: 78
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                    }
                }
                MouseArea {
                    id: itemMa
                    anchors.fill: parent; hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    preventStealing: true

                    property point pressPos

                    function scenePos(mouse) {
                        return itemMa.mapToItem(null, mouse.x, mouse.y)
                    }

                    onPressed: function(mouse) {
                        pressPos = scenePos(mouse)
                        paletteRoot.dragItem = null
                        paletteRoot.dragCanceled = false
                    }

                    onPositionChanged: function(mouse) {
                        if (!pressed || paletteRoot.dragCanceled) return
                        var sp = scenePos(mouse)
                        if (!paletteRoot.dragItem) {
                            var dx = sp.x - pressPos.x
                            var dy = sp.y - pressPos.y
                            if (dx * dx + dy * dy < 100) return
                        }
                        paletteRoot.dragItem = {
                            label: modelData.label, icon: modelData.icon,
                            w: modelData.w, h: modelData.h,
                            x: sp.x, y: sp.y
                        }
                    }

                    onReleased: function(mouse) {
                        var item = paletteRoot.dragItem
                        paletteRoot.dragItem = null
                        if (item) {
                            var sp = scenePos(mouse)
                            item.x = sp.x
                            item.y = sp.y
                            paletteRoot.itemDropped(item)
                            return
                        }
                        // Glisser annulé (Échap) : pas de création
                        if (paletteRoot.dragCanceled) {
                            paletteRoot.dragCanceled = false
                            return
                        }
                        paletteRoot.createItem(modelData.label, modelData.icon,
                                               modelData.w, modelData.h,
                                               paletteRoot.dropX, paletteRoot.dropY)
                    }

                    onCanceled: {
                        paletteRoot.dragItem = null
                        paletteRoot.dragCanceled = false
                    }

                    ToolTip.visible: itemMa.containsMouse
                    ToolTip.text: modelData.label
                    ToolTip.delay: 350
                }
            }
        }
    }
}
