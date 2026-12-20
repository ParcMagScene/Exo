import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../theme"

// ═══════════════════════════════════════════════════════
//  ReseauPage — Organigramme du réseau
//  Box → hubs/ponts → équipements (miniatures)
// ═══════════════════════════════════════════════════════

Item {
    id: root

    // Données injectées par MainWindow (HomeGraph)
    property var devices: []
    property var rooms: []
    property var layout: ({ cards: [], lines: [], curves: [], legend: [], width: 0, height: 0 })
    property string selectedId: ""
    property bool commandPending: false
    property string commandError: ""

    signal deviceCommand(string deviceId, string command, var params)

    readonly property var selectedCard: {
        if (!selectedId) return null
        var cards = layout.cards || []
        for (var i = 0; i < cards.length; i++) {
            if (cards[i].dev && cards[i].dev.id_exo === selectedId)
                return cards[i]
        }
        return null
    }

    // Palette des branches
    readonly property string cRouter: "#0078D4"
    readonly property string sRouter: "#12304A"
    readonly property string cHubA: "#E8A33D"
    readonly property string sHubA: "#3A2F1C"
    readonly property string cHubB: "#569CD6"
    readonly property string sHubB: "#1F3044"
    readonly property string cDirect: "#6E9E8A"
    readonly property string sDirect: "#22302C"

    readonly property int cardW: 118
    readonly property int cardH: 104
    readonly property int cardGX: 14
    readonly property int cardGY: 12
    readonly property int rootW: 138
    readonly property int rootH: 108

    readonly property var deviceIcons: ({
        "router": "📶", "bridge": "🔗", "light": "💡", "plug": "🔌",
        "switch": "🔌", "camera": "📷", "tv": "📺", "soundbar": "🔊",
        "speaker": "🔊", "shutter": "🪟", "heater": "🔥", "sensor": "📡",
        "litter": "🐈", "phone": "📱", "pc": "💻", "nas": "💾",
        "printer": "🖨️", "automation": "⚙️", "unknown": "📦"
    })

    readonly property var switchableTypes: ({
        "light": true, "plug": true, "switch": true,
        "speaker": true, "soundbar": true, "tv": true, "heater": true
    })

    onDevicesChanged: rebuild()
    onRoomsChanged: rebuild()
    Component.onCompleted: rebuild()

    function deviceIcon(d) {
        return root.deviceIcons[String(d && d.type || "").toLowerCase()] || "📦"
    }

    function stateLabel(card) {
        if (!card || !card.dev) return "—"
        var d = card.dev
        if (d.online === false) return "Hors ligne"
        var st = d.state || {}
        if (d.type === "shutter") {
            if (st.on === true) return "En ligne · Ouvert"
            if (st.on === false) return "En ligne · Fermé"
        }
        if (root.switchableTypes[d.type] && st.on !== undefined)
            return st.on ? "En ligne · Allumé" : "En ligne · Éteint"
        return "En ligne"
    }

    function canControl(card) {
        if (!card || !card.dev || card.dev.online === false) return false
        return (card.dev.capabilities || []).indexOf("on_off") >= 0
    }

    function actionIsOn(card) {
        return !!(card && card.dev && card.dev.state && card.dev.state.on)
    }

    function actionLabel(card) {
        if (!card || !card.dev) return ""
        if (card.dev.type === "shutter")
            return root.actionIsOn(card) ? "Fermer" : "Ouvrir"
        return root.actionIsOn(card) ? "Éteindre" : "Allumer"
    }

    function actionCommand(card) {
        if (!card || !card.dev) return ""
        if (card.dev.type === "shutter")
            return root.actionIsOn(card) ? "close_cover" : "open_cover"
        return root.actionIsOn(card) ? "turn_off" : "turn_on"
    }

    function rebuild() {
        var devs = root.devices || []
        var roomsList = root.rooms || []

        var roomMap = ({})
        for (var r = 0; r < roomsList.length; r++) {
            var rm = roomsList[r]
            if (rm && rm.id)
                roomMap[rm.id] = String(rm.name || rm.id).trim()
        }

        if (devs.length === 0) {
            root.layout = { cards: [], lines: [], curves: [], legend: [], width: 0, height: 0 }
            return
        }

        function nm(d) { return String(d && d.name ? d.name : "").trim() }

        // Index des appareils et racine : le routeur réseau.
        var byId = ({})
        for (var i = 0; i < devs.length; i++) {
            if (devs[i] && devs[i].id_exo)
                byId[devs[i].id_exo] = devs[i]
        }
        var router = null
        for (i = 0; i < devs.length; i++) {
            var d = devs[i]
            if (d && d.source === "network" && d.type === "router" && !d.parent_id) {
                router = d
                break
            }
        }
        var rootDev = router || {
            id_exo: "__root__", name: "Réseau", type: "router", source: "network", online: true
        }
        var rootId = rootDev.id_exo

        // Rattachement explicite fourni par HomeGraph (champ parent_id).
        var children = ({})
        var hasRouter = router !== null
        for (i = 0; i < devs.length; i++) {
            d = devs[i]
            if (!d || d === router || d.id_exo === rootId) continue
            var pid = d.parent_id || ""
            if (!pid) {
                // Sans box détectée : repli des appareils directs sous la racine virtuelle.
                if (!hasRouter && d.type !== "sensor")
                    pid = rootId
                else
                    continue
            } else if (!byId[pid]) {
                pid = rootId
            }
            if (!children[pid]) children[pid] = []
            children[pid].push(d)
        }

        var rootKids = children[rootId] || []
        var hubBlocks = []
        var direct = []
        for (i = 0; i < rootKids.length; i++) {
            var kid = rootKids[i]
            var grandKids = children[kid.id_exo] || []
            if (grandKids.length > 0)
                hubBlocks.push({ hub: kid, kids: grandKids })
            else
                direct.push(kid)
        }

        var cards = []
        var lines = []
        var curves = []
        var legend = []

        function addCard(dev, cx, y, role, color, soft, subtitle) {
            var w = role === "root" ? root.rootW : root.cardW
            var h = role === "root" ? root.rootH : root.cardH
            cards.push({
                dev: dev,
                x: Math.round(cx - w / 2),
                y: Math.round(y),
                w: w,
                h: h,
                role: role,
                color: color,
                soft: soft,
                icon: role === "hub" ? "🔗" : root.deviceIcon(dev),
                displayName: nm(dev) || "Sans nom",
                roomName: roomMap[dev && dev.room_id ? dev.room_id : ""] || "",
                subtitle: subtitle || ""
            })
        }

        var margin = 24
        var blockGap = 44
        var levelGap = 54
        var busDrop = 26

        var hubStyles = [
            { color: root.cHubA, soft: root.sHubA },
            { color: root.cHubB, soft: root.sHubB }
        ]
        for (i = 0; i < hubBlocks.length; i++) {
            var style = hubStyles[i % hubStyles.length]
            hubBlocks[i].color = style.color
            hubBlocks[i].soft = style.soft
        }

        var defs = []
        if (hubBlocks.length > 0) defs.push(hubBlocks[0])
        if (direct.length > 0)
            defs.push({ hub: null, kids: direct, color: root.cDirect, soft: root.sDirect })
        for (i = 1; i < hubBlocks.length; i++) defs.push(hubBlocks[i])

        var blocks = []
        for (i = 0; i < defs.length; i++) {
            var b = defs[i]
            var n = b.kids.length
            b.cols = n <= 1 ? 1 : (n <= 4 ? 2 : 3)
            b.width = n > 0 ? b.cols * (root.cardW + root.cardGX) - root.cardGX : root.cardW
            blocks.push(b)
        }

        var totalW = margin * 2
        for (i = 0; i < blocks.length; i++)
            totalW += blocks[i].width + (i > 0 ? blockGap : 0)
        totalW = Math.max(totalW, root.rootW + margin * 2)

        var rootCx = totalW / 2
        var rootTop = margin
        var rootBottom = rootTop + root.rootH
        var branchTop = rootBottom + levelGap
        var maxBottom = rootBottom

        var cursorX = margin
        for (i = 0; i < blocks.length; i++) {
            b = blocks[i]
            var bx = cursorX
            var blockCenter = bx + b.width / 2
            var gridTop = branchTop + (b.hub ? root.cardH + levelGap : 0)

            if (b.hub) {
                var count = b.kids.length
                addCard(b.hub, blockCenter, branchTop, "hub", b.color, b.soft,
                        count + (count > 1 ? " appareils" : " appareil"))
                curves.push({
                    x1: rootCx, y1: rootBottom,
                    x2: blockCenter, y2: branchTop,
                    color: b.color
                })
                maxBottom = Math.max(maxBottom, branchTop + root.cardH)
            }

            var centers = []
            for (var k = 0; k < b.kids.length; k++) {
                var col = k % b.cols
                var row = Math.floor(k / b.cols)
                var cx = bx + col * (root.cardW + root.cardGX) + root.cardW / 2
                var cy = gridTop + row * (root.cardH + root.cardGY)
                var kid = b.kids[k]
                addCard(kid, cx, cy, "child", b.color, b.soft, roomMap[kid.room_id] || "")
                centers.push(cx)
                maxBottom = Math.max(maxBottom, cy + root.cardH)
            }

            if (b.kids.length > 0) {
                var minX = centers[0]
                var maxX = centers[0]
                for (var c = 1; c < centers.length; c++) {
                    if (centers[c] < minX) minX = centers[c]
                    if (centers[c] > maxX) maxX = centers[c]
                }
                var busY = gridTop - busDrop
                var stemX = Math.min(Math.max(blockCenter, minX), maxX)
                if (b.hub) {
                    lines.push({
                        x1: blockCenter, y1: branchTop + root.cardH,
                        x2: stemX, y2: busY, color: b.color
                    })
                } else {
                    curves.push({
                        x1: rootCx, y1: rootBottom,
                        x2: stemX, y2: busY, color: b.color
                    })
                }
                lines.push({ x1: minX, y1: busY, x2: maxX, y2: busY, color: b.color })
                for (c = 0; c < centers.length; c++) {
                    lines.push({
                        x1: centers[c], y1: busY,
                        x2: centers[c], y2: gridTop, color: b.color
                    })
                }
            }
            cursorX += b.width + blockGap
        }

        addCard(rootDev, rootCx, rootTop, "root", root.cRouter, root.sRouter, "Box Internet")

        for (i = 0; i < blocks.length; i++) {
            var blk = blocks[i]
            legend.push({
                label: blk.hub ? (nm(blk.hub) || "Hub") : "Wi-Fi direct",
                color: blk.color
            })
        }

        root.layout = {
            cards: cards,
            lines: lines,
            curves: curves,
            legend: legend,
            width: Math.round(totalW),
            height: Math.round(maxBottom + margin)
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.spacing12
        spacing: Theme.spacing12

        // ── En-tête ──
        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.spacing12

            Text {
                text: "📶  Réseau"
                font.pixelSize: Theme.fontH1
                font.weight: Font.Bold
                color: Theme.textPrimary
            }

            Text {
                text: root.layout.cards.length + " appareils"
                font.pixelSize: Theme.fontSmall
                color: Theme.textMuted
                Layout.alignment: Qt.AlignBottom
            }

            Item { Layout.fillWidth: true }

            Repeater {
                model: root.layout.legend
                delegate: RowLayout {
                    required property var modelData
                    spacing: Theme.spacing6

                    Rectangle {
                        width: 8
                        height: 8
                        radius: 4
                        color: modelData.color
                    }
                    Text {
                        text: modelData.label
                        font.pixelSize: Theme.fontMicro
                        color: Theme.textSecondary
                    }
                }
            }
        }

        // ── Zone organigramme ──
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: Theme.radiusXL
            color: Theme.bgSecondary
            border.color: Theme.border
            clip: true

            Flickable {
                id: flick
                anchors.fill: parent
                anchors.margins: Theme.spacing8
                contentWidth: Math.max(width, root.layout.width)
                contentHeight: Math.max(height, root.layout.height)
                boundsBehavior: Flickable.StopAtBounds
                clip: true

                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }

                Item {
                    id: graph
                    width: root.layout.width
                    height: root.layout.height
                    x: Math.max(0, (flick.width - width) / 2)
                    y: 0

                    Canvas {
                        id: wires
                        anchors.fill: parent

                        onPaint: {
                            var ctx = getContext("2d")
                            ctx.reset()
                            ctx.lineCap = "round"
                            ctx.lineJoin = "round"

                            var i
                            for (i = 0; i < root.layout.curves.length; i++) {
                                var c = root.layout.curves[i]
                                ctx.beginPath()
                                ctx.moveTo(c.x1, c.y1)
                                var my = (c.y1 + c.y2) / 2
                                ctx.bezierCurveTo(c.x1, my, c.x2, my, c.x2, c.y2)
                                ctx.strokeStyle = c.color
                                ctx.globalAlpha = 0.7
                                ctx.lineWidth = 2
                                ctx.stroke()
                            }
                            for (i = 0; i < root.layout.lines.length; i++) {
                                var l = root.layout.lines[i]
                                ctx.beginPath()
                                ctx.moveTo(l.x1, l.y1)
                                ctx.lineTo(l.x2, l.y2)
                                ctx.strokeStyle = l.color
                                ctx.globalAlpha = 0.7
                                ctx.lineWidth = 1.5
                                ctx.stroke()
                            }
                            ctx.globalAlpha = 1
                        }
                    }

                    Repeater {
                        model: root.layout.cards
                        delegate: Rectangle {
                            id: card
                            required property var modelData

                            readonly property bool isSelected: modelData.dev &&
                                root.selectedId === modelData.dev.id_exo

                            x: modelData.x
                            y: modelData.y
                            width: modelData.w
                            height: modelData.h
                            radius: Theme.radiusLarge
                            color: (modelData.role === "root" || modelData.role === "hub")
                                   ? modelData.soft : Theme.bgElevated
                            border.color: isSelected ? Theme.textPrimary : modelData.color
                            border.width: isSelected ? 3 : (modelData.role === "child" ? 1 : 2)
                            z: isSelected ? 2 : (hover.containsMouse ? 3 : 1)
                            scale: hover.containsMouse ? 1.04 : 1.0
                            Behavior on scale { NumberAnimation { duration: 90 } }

                            MouseArea {
                                id: hover
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    var id = modelData.dev ? modelData.dev.id_exo : ""
                                    root.selectedId = root.selectedId === id ? "" : id
                                }
                            }

                            // Miniature de l'équipement
                            Rectangle {
                                width: 38
                                height: 38
                                radius: 11
                                anchors.horizontalCenter: parent.horizontalCenter
                                anchors.top: parent.top
                                anchors.topMargin: 7
                                color: modelData.soft
                                border.color: modelData.color
                                border.width: 1

                                Text {
                                    anchors.centerIn: parent
                                    text: modelData.icon
                                    font.pixelSize: 19
                                }
                            }

                            // État en ligne
                            Rectangle {
                                width: 8
                                height: 8
                                radius: 4
                                anchors.right: parent.right
                                anchors.rightMargin: 8
                                anchors.top: parent.top
                                anchors.topMargin: 8
                                color: modelData.dev && modelData.dev.online === false
                                       ? Theme.error : Theme.success
                            }

                            Text {
                                anchors.top: parent.top
                                anchors.topMargin: 49
                                anchors.horizontalCenter: parent.horizontalCenter
                                width: parent.width - 12
                                text: modelData.displayName
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.WordWrap
                                maximumLineCount: 2
                                elide: Text.ElideRight
                                font.pixelSize: modelData.role === "child"
                                                ? Theme.fontLabel : Theme.fontSmall
                                font.weight: modelData.role === "child"
                                             ? Font.Normal : Font.DemiBold
                                color: Theme.textPrimary
                                lineHeight: 0.95
                            }

                            Text {
                                anchors.bottom: parent.bottom
                                anchors.bottomMargin: 6
                                anchors.horizontalCenter: parent.horizontalCenter
                                width: parent.width - 10
                                text: modelData.subtitle
                                visible: text.length > 0
                                horizontalAlignment: Text.AlignHCenter
                                elide: Text.ElideRight
                                font.pixelSize: Theme.fontMicro
                                color: Theme.textSecondary
                            }
                        }
                    }
                }
            }

            // ── Fiche de l'équipement sélectionné ──
            Rectangle {
                id: infoPanel
                readonly property var card: root.selectedCard
                readonly property var dev: card ? card.dev : null
                visible: card !== null
                z: 10
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.margins: Theme.spacing16
                width: 268
                height: infoLayout.implicitHeight + Theme.spacing24
                radius: Theme.radiusXL
                color: Theme.bgElevated
                border.color: card ? card.color : Theme.border
                border.width: 1.5

                ColumnLayout {
                    id: infoLayout
                    anchors.fill: parent
                    anchors.margins: Theme.spacing12
                    spacing: Theme.spacing8

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.spacing8

                        Rectangle {
                            width: 34
                            height: 34
                            radius: 10
                            color: infoPanel.card ? infoPanel.card.soft : Theme.bgSecondary
                            border.color: infoPanel.card ? infoPanel.card.color : Theme.border
                            border.width: 1

                            Text {
                                anchors.centerIn: parent
                                text: infoPanel.card ? infoPanel.card.icon : ""
                                font.pixelSize: 17
                            }
                        }

                        Text {
                            Layout.fillWidth: true
                            text: infoPanel.card ? infoPanel.card.displayName : ""
                            font.pixelSize: Theme.fontBody
                            font.weight: Font.Bold
                            color: Theme.textPrimary
                            wrapMode: Text.WordWrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                        }

                        Rectangle {
                            width: 24
                            height: 24
                            radius: 12
                            color: closeMouse.containsMouse ? Theme.bgHover : Theme.bgSecondary

                            Text {
                                anchors.centerIn: parent
                                text: "✕"
                                font.pixelSize: 12
                                color: Theme.textSecondary
                            }
                            MouseArea {
                                id: closeMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: root.selectedId = ""
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 1
                        color: Theme.border
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        columns: 2
                        columnSpacing: Theme.spacing12
                        rowSpacing: Theme.spacing6

                        Text {
                            text: "Pièce"
                            font.pixelSize: Theme.fontMicro
                            color: Theme.textMuted
                        }
                        Text {
                            Layout.fillWidth: true
                            text: infoPanel.card && infoPanel.card.roomName
                                  ? infoPanel.card.roomName : "—"
                            font.pixelSize: Theme.fontSmall
                            color: Theme.textPrimary
                            elide: Text.ElideRight
                        }

                        Text {
                            text: "IP"
                            font.pixelSize: Theme.fontMicro
                            color: Theme.textMuted
                        }
                        Text {
                            Layout.fillWidth: true
                            text: infoPanel.dev && infoPanel.dev.ip ? infoPanel.dev.ip : "—"
                            font.family: Theme.fontMono
                            font.pixelSize: Theme.fontMicro
                            color: Theme.textPrimary
                            elide: Text.ElideRight
                        }

                        Text {
                            text: "MAC"
                            font.pixelSize: Theme.fontMicro
                            color: Theme.textMuted
                        }
                        Text {
                            Layout.fillWidth: true
                            text: infoPanel.dev && infoPanel.dev.mac ? infoPanel.dev.mac : "—"
                            font.family: Theme.fontMono
                            font.pixelSize: Theme.fontMicro
                            color: Theme.textPrimary
                            elide: Text.ElideRight
                        }

                        Text {
                            text: "État"
                            font.pixelSize: Theme.fontMicro
                            color: Theme.textMuted
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.spacing6

                            Rectangle {
                                width: 8
                                height: 8
                                radius: 4
                                color: infoPanel.dev && infoPanel.dev.online === false
                                       ? Theme.error : Theme.success
                            }
                            Text {
                                Layout.fillWidth: true
                                text: infoPanel.card ? root.stateLabel(infoPanel.card) : ""
                                font.pixelSize: Theme.fontSmall
                                color: Theme.textPrimary
                                elide: Text.ElideRight
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 34
                        visible: root.canControl(infoPanel.card)
                        radius: Theme.radiusLarge
                        color: actionMouse.enabled
                               ? (actionMouse.containsMouse ? Theme.accentHover : Theme.accent)
                               : Theme.bgActive

                        Text {
                            anchors.centerIn: parent
                            text: root.commandPending
                                  ? "Commande…"
                                  : root.actionLabel(infoPanel.card)
                            font.pixelSize: Theme.fontSmall
                            font.weight: Font.DemiBold
                            color: "#FFFFFF"
                        }

                        MouseArea {
                            id: actionMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: !root.commandPending
                            cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                            onClicked: {
                                var card = infoPanel.card
                                if (!card || !card.dev) return
                                root.commandPending = true
                                root.commandError = ""
                                root.deviceCommand(card.dev.id_exo,
                                                   root.actionCommand(card), {})
                            }
                        }
                    }

                    Text {
                        Layout.fillWidth: true
                        visible: root.commandError.length > 0
                        text: root.commandError
                        font.pixelSize: Theme.fontMicro
                        color: Theme.error
                        wrapMode: Text.WordWrap
                    }
                }
            }

            ColumnLayout {
                anchors.centerIn: parent
                visible: root.layout.cards.length === 0
                spacing: Theme.spacing6

                Text {
                    Layout.alignment: Qt.AlignHCenter
                    text: "Aucun équipement"
                    font.pixelSize: Theme.fontH3
                    color: Theme.textSecondary
                }
                Text {
                    Layout.alignment: Qt.AlignHCenter
                    text: "Les équipements découverts apparaissent ici automatiquement."
                    font.pixelSize: Theme.fontSmall
                    color: Theme.textMuted
                }
            }
        }
    }

    Connections {
        target: root
        function onLayoutChanged() { wires.requestPaint() }
    }
}
