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
    property bool refreshing: false
    property string refreshError: ""
    property string searchText: ""
    property string typeFilter: ""
    property bool offlineOnly: false
    property int matchCount: 0
    property int nowTick: 0

    readonly property bool filterActive: root.searchText.trim().length > 0 ||
                                         root.typeFilter !== "" || root.offlineOnly
    readonly property bool noResults: root.filterActive && root.matchCount === 0 &&
                                      (root.devices || []).length > 0

    signal deviceCommand(string deviceId, string command, var params)
    signal deviceRoomRequested(string deviceId, string roomId)
    signal refreshRequested()

    readonly property int onlineCount: {
        var devs = root.devices || []
        var n = 0
        for (var i = 0; i < devs.length; i++)
            if (devs[i] && devs[i].online !== false) n++
        return n
    }
    readonly property int offlineCount: Math.max(0, (root.devices || []).length - onlineCount)

    readonly property var typeOptions: {
        var labels = ({
            "light": "Lumière", "plug": "Prise", "switch": "Interrupteur",
            "shutter": "Volet", "camera": "Caméra", "speaker": "Enceinte",
            "soundbar": "Barre de son", "tv": "Télévision", "sensor": "Capteur",
            "bridge": "Pont", "heater": "Chauffage", "litter": "Litière",
            "phone": "Téléphone", "pc": "Ordinateur", "nas": "NAS",
            "printer": "Imprimante"
        })
        var seen = ({})
        var opts = [{ value: "", label: "Tous les types" }]
        var devs = root.devices || []
        for (var i = 0; i < devs.length; i++) {
            var t = String(devs[i] && devs[i].type || "").toLowerCase()
            if (!t || t === "router" || seen[t]) continue
            seen[t] = true
            opts.push({ value: t, label: labels[t] || t })
        }
        opts.sort(function(a, b) {
            if (a.value === "") return -1
            if (b.value === "") return 1
            return a.label.localeCompare(b.label)
        })
        return opts
    }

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
    onSearchTextChanged: rebuild()
    onTypeFilterChanged: rebuild()
    onOfflineOnlyChanged: rebuild()
    Component.onCompleted: rebuild()

    function pad2(n) {
        return n < 10 ? "0" + n : String(n)
    }

    function agoText(ts) {
        if (!ts || ts <= 0) return ""
        var secs = Math.max(0, Math.floor(Date.now() / 1000 - ts))
        if (secs < 60) return "moins d'une minute"
        var mins = Math.floor(secs / 60)
        if (mins < 60) return mins + " min"
        var hours = Math.floor(mins / 60)
        if (hours < 24) return hours + " h"
        var dt = new Date(ts * 1000)
        return "le " + root.pad2(dt.getDate()) + "/" + root.pad2(dt.getMonth() + 1) +
               " à " + root.pad2(dt.getHours()) + ":" + root.pad2(dt.getMinutes())
    }

    function activityLabel(dev, tick) {
        if (!dev) return "—"
        var t = root.agoText(dev.last_seen)
        if (!t) return "—"
        var isDate = t.indexOf("le ") === 0
        if (dev.online === false)
            return "Hors ligne depuis " + t
        return isDate ? ("Vu " + t) : ("Vu il y a " + t)
    }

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
            root.matchCount = 0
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

        // Filtres d'affichage : recherche (nom, IP, MAC, pièce), type, hors ligne.
        var q = root.searchText.trim().toLowerCase()
        var filtering = root.filterActive
        var matched = ({})
        var matchedCount = 0
        if (filtering) {
            for (i = 0; i < devs.length; i++) {
                d = devs[i]
                if (!d) continue
                var hay = (String(d.name || "") + " " + String(d.ip || "") + " " +
                           String(d.mac || "") + " " +
                           (roomMap[d.room_id] || "")).toLowerCase()
                if (q && hay.indexOf(q) < 0) continue
                if (root.typeFilter && String(d.type || "").toLowerCase() !== root.typeFilter) continue
                if (root.offlineOnly && d.online !== false) continue
                matched[d.id_exo] = true
                matchedCount++
            }
        }

        var rootKids = children[rootId] || []
        var hubBlocks = []
        var direct = []
        for (i = 0; i < rootKids.length; i++) {
            var kid = rootKids[i]
            var grandKids = children[kid.id_exo] || []
            if (grandKids.length > 0) {
                var kept = []
                for (var g = 0; g < grandKids.length; g++) {
                    if (!filtering || matched[grandKids[g].id_exo])
                        kept.push(grandKids[g])
                }
                if (!filtering || matched[kid.id_exo] || kept.length > 0)
                    hubBlocks.push({ hub: kid, kids: kept })
            } else if (!filtering || matched[kid.id_exo]) {
                direct.push(kid)
            }
        }
        root.matchCount = filtering ? matchedCount : devs.length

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
                text: root.onlineCount + " en ligne"
                font.pixelSize: Theme.fontSmall
                color: Theme.success
                Layout.alignment: Qt.AlignBottom
            }

            Text {
                text: "· " + root.offlineCount + " hors ligne"
                font.pixelSize: Theme.fontSmall
                color: root.offlineCount > 0 ? Theme.error : Theme.textMuted
                Layout.alignment: Qt.AlignBottom
            }

            Item { Layout.fillWidth: true }

            Rectangle {
                Layout.preferredHeight: 30
                implicitWidth: refreshRow.implicitWidth + Theme.spacing16
                radius: Theme.radiusLarge
                color: refreshMouse.enabled
                       ? (refreshMouse.containsMouse ? Theme.bgHover : Theme.bgElevated)
                       : Theme.bgActive
                border.color: Theme.border
                border.width: 1

                RowLayout {
                    id: refreshRow
                    anchors.centerIn: parent
                    spacing: Theme.spacing6

                    Text {
                        text: "⟳"
                        font.pixelSize: 15
                        color: Theme.textSecondary
                    }
                    Text {
                        text: root.refreshing ? "Rafraîchissement…" : "Rafraîchir"
                        font.pixelSize: Theme.fontSmall
                        color: Theme.textPrimary
                    }
                }

                MouseArea {
                    id: refreshMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: !root.refreshing
                    cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onClicked: {
                        root.refreshError = ""
                        root.refreshing = true
                        root.refreshRequested()
                    }
                }
            }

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

        // ── Recherche et filtres ──
        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.spacing8

            TextField {
                id: searchField
                Layout.preferredWidth: 320
                Layout.preferredHeight: 30
                placeholderText: "Rechercher (nom, IP, MAC, pièce)"
                font.pixelSize: Theme.fontSmall
                color: Theme.textPrimary
                selectByMouse: true
                onTextChanged: root.searchText = text
                background: Rectangle {
                    color: Theme.bgInput
                    radius: Theme.radiusSmall
                    border.color: searchField.activeFocus ? Theme.borderFocus : Theme.border
                }
            }

            ComboBox {
                id: typeCombo
                Layout.preferredWidth: 170
                Layout.preferredHeight: 30
                model: root.typeOptions
                textRole: "label"
                valueRole: "value"
                onActivated: root.typeFilter = currentValue
            }

            Rectangle {
                Layout.preferredHeight: 30
                implicitWidth: offlineRow.implicitWidth + Theme.spacing16
                radius: 15
                color: root.offlineOnly ? Theme.errorDim
                       : (offlineMouse.containsMouse ? Theme.bgHover : Theme.bgElevated)
                border.color: root.offlineOnly ? Theme.error : Theme.border
                border.width: 1

                RowLayout {
                    id: offlineRow
                    anchors.centerIn: parent
                    spacing: Theme.spacing6

                    Rectangle {
                        implicitWidth: 8
                        implicitHeight: 8
                        radius: 4
                        color: Theme.error
                    }
                    Text {
                        text: "Hors ligne"
                        font.pixelSize: Theme.fontSmall
                        color: Theme.textPrimary
                    }
                }
                MouseArea {
                    id: offlineMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.offlineOnly = !root.offlineOnly
                }
            }

            Item { Layout.fillWidth: true }

            Text {
                visible: root.refreshError.length > 0
                text: root.refreshError
                font.pixelSize: Theme.fontMicro
                color: Theme.error
                elide: Text.ElideRight
                Layout.maximumWidth: 260
            }

            Text {
                visible: root.filterActive
                text: root.matchCount + (root.matchCount > 1 ? " résultats" : " résultat")
                font.pixelSize: Theme.fontSmall
                color: Theme.textSecondary
            }

            Rectangle {
                visible: root.filterActive
                Layout.preferredHeight: 30
                implicitWidth: resetRow.implicitWidth + Theme.spacing16
                radius: Theme.radiusLarge
                color: resetMouse.containsMouse ? Theme.bgHover : Theme.bgElevated
                border.color: Theme.border
                border.width: 1

                RowLayout {
                    id: resetRow
                    anchors.centerIn: parent

                    Text {
                        text: "Effacer les filtres"
                        font.pixelSize: Theme.fontSmall
                        color: Theme.textPrimary
                    }
                }
                MouseArea {
                    id: resetMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        searchField.text = ""
                        typeCombo.currentIndex = 0
                        root.typeFilter = ""
                        root.offlineOnly = false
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
                        Item {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 22
                            readonly property bool canPick: !!infoPanel.dev &&
                                infoPanel.dev.id_exo !== "__root__"

                            Rectangle {
                                anchors.fill: parent
                                radius: Theme.radiusSmall
                                color: roomPickMouse.containsMouse ? Theme.bgHover : "transparent"
                            }
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                anchors.left: parent.left
                                anchors.leftMargin: 4
                                width: parent.width - 20
                                text: infoPanel.card && infoPanel.card.roomName
                                      ? infoPanel.card.roomName : "Choisir…"
                                font.pixelSize: Theme.fontSmall
                                color: infoPanel.card && infoPanel.card.roomName
                                       ? Theme.textPrimary : Theme.textMuted
                                elide: Text.ElideRight
                            }
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                anchors.right: parent.right
                                anchors.rightMargin: 4
                                visible: parent.canPick
                                text: "▾"
                                font.pixelSize: Theme.fontMicro
                                color: Theme.textSecondary
                            }
                            MouseArea {
                                id: roomPickMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                enabled: parent.canPick
                                cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                                onClicked: {
                                    roomPicker.deviceId = infoPanel.dev.id_exo
                                    roomPicker.deviceName = infoPanel.card.displayName
                                    roomPicker.currentRoomId = infoPanel.dev.room_id || ""
                                    roomPicker.open()
                                }
                            }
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

                        Text {
                            text: "Activité"
                            font.pixelSize: Theme.fontMicro
                            color: Theme.textMuted
                        }
                        Text {
                            Layout.fillWidth: true
                            text: root.activityLabel(infoPanel.dev, root.nowTick)
                            font.pixelSize: Theme.fontSmall
                            color: infoPanel.dev && infoPanel.dev.online === false
                                   ? Theme.error : Theme.textSecondary
                            wrapMode: Text.WordWrap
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
                visible: root.layout.cards.length === 0 || root.noResults
                spacing: Theme.spacing6

                Text {
                    Layout.alignment: Qt.AlignHCenter
                    text: root.noResults ? "Aucun résultat" : "Aucun équipement"
                    font.pixelSize: Theme.fontH3
                    color: Theme.textSecondary
                }
                Text {
                    Layout.alignment: Qt.AlignHCenter
                    text: root.noResults
                          ? "Modifiez la recherche ou effacez les filtres."
                          : "Les équipements découverts apparaissent ici automatiquement."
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

    Timer {
        interval: 60000
        repeat: true
        running: root.visible
        onTriggered: root.nowTick++
    }

    Popup {
        id: roomPicker
        property string deviceId: ""
        property string deviceName: ""
        property string currentRoomId: ""

        modal: true
        focus: true
        width: 280
        height: Math.min(420, pickerColumn.implicitHeight + Theme.spacing12 * 2)
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
        padding: Theme.spacing12
        x: Math.round((root.width - width) / 2)
        y: Math.round((root.height - height) / 2)

        background: Rectangle {
            color: Theme.bgElevated
            radius: Theme.radius12
            border.color: Theme.border
            border.width: 1
        }

        contentItem: ColumnLayout {
            id: pickerColumn
            spacing: Theme.spacing4

            Text {
                text: "Pièce de " + roomPicker.deviceName
                font.pixelSize: Theme.fontMD
                font.weight: Font.DemiBold
                color: Theme.textPrimary
                elide: Text.ElideRight
                Layout.fillWidth: true
            }

            Repeater {
                model: root.rooms
                delegate: Rectangle {
                    required property var modelData
                    Layout.fillWidth: true
                    implicitHeight: 32
                    radius: Theme.radius8
                    color: modelData.id === roomPicker.currentRoomId ? Theme.accent
                           : (roomItemMouse.containsMouse ? Theme.bgHover : "transparent")
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.leftMargin: Theme.spacing8
                        text: modelData.name || modelData.id
                        font.pixelSize: Theme.fontSM
                        color: modelData.id === roomPicker.currentRoomId ? "#FFF" : Theme.textPrimary
                    }
                    MouseArea {
                        id: roomItemMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            roomPicker.close()
                            root.deviceRoomRequested(roomPicker.deviceId, modelData.id)
                        }
                    }
                }
            }
        }
    }
}
