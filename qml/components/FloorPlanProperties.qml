import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../theme"
import "../core"

// ═══════════════════════════════════════════════════════
//  FloorPlanProperties — panneau de propriétés de l'élément
//  sélectionné dans l'éditeur de plan 2D.
//
//  • Géométrie : position, taille, rotation
//  • Étage de l'élément
//  • Pièce : lien vers une pièce Maison + épaisseur des murs
//  • Escalier : étage d'arrivée
//  • Équipement : lien vers un équipement Maison
// ═══════════════════════════════════════════════════════

Rectangle {
    id: propPanel
    color: Theme.bgSecondary
    border.color: Theme.border
    border.width: 1
    clip: true

    // ── Injections ──
    property var controller: null
    property var floorModel: null
    property var rooms: []
    property var devices: []

    // ── Sélection ──
    property var selectedData: null
    property string selectedId: ""
    property int selCount: (controller && controller.selectedIds) ? controller.selectedIds.length : 0
    property int dataRevision: 0

    readonly property var props: (selectedData && selectedData.properties) ? selectedData.properties : ({})
    readonly property string selType: selectedData ? String(selectedData.type || "").toLowerCase() : ""

    // ── Choix « Pièce Maison » ──
    readonly property var roomChoices: {
        var out = [{ id: "", name: "— Aucune —" }]
        var list = propPanel.rooms || []
        for (var i = 0; i < list.length; i++)
            out.push({ id: list[i].id, name: list[i].name || list[i].id })
        return out
    }

    // ── Équipements de la pièce Maison liée ──
    readonly property var roomDevices: {
        var out = []
        var rid = propPanel.props.roomId || ""
        if (!rid) return out
        var list = propPanel.devices || []
        for (var i = 0; i < list.length; i++)
            if (list[i] && list[i].room_id === rid) out.push(list[i])
        return out
    }

    // ── Équipements Maison déjà placés dans cette pièce ──
    readonly property var placedRoomDeviceIds: {
        var revision = propPanel.dataRevision // dépendance de liaison
        var out = {}
        var rid = String(propPanel.props.roomId || "")
        if (!rid || !propPanel.floorModel) return out
        var fl = Math.round(propPanel.num(propPanel.props.floor, 0))
        var ids = propPanel.floorModel.getItemIds()
        for (var i = 0; i < ids.length; i++) {
            var d = propPanel.floorModel.getItemData(ids[i])
            if (!d) continue
            if (String(d.type || "").toLowerCase() !== "device") continue
            var dp = d.properties || {}
            if (String(dp.roomId || "") !== rid) continue
            if (Math.round(propPanel.num(dp.floor, 0)) !== fl) continue
            if (d.linkedDeviceId) out[String(d.linkedDeviceId)] = true
        }
        return out
    }

    readonly property int unplacedCount: {
        var placed = propPanel.placedRoomDeviceIds
        var list = propPanel.roomDevices || []
        var n = 0
        for (var i = 0; i < list.length; i++) {
            var dev = list[i]
            var id = dev ? String(dev.id_exo || dev.id_origin || "") : ""
            if (!id || placed[id]) continue
            n++
        }
        return n
    }

    // ── Choix « Équipement Maison » ──
    readonly property var deviceChoices: {
        var out = [{ id: "", name: "— Aucun —", roomId: "", type: "" }]
        var rid = propPanel.props.roomId || ""
        var list = propPanel.devices || []
        for (var i = 0; i < list.length; i++) {
            var d = list[i]
            if (!d) continue
            if (rid && d.room_id !== rid) continue
            out.push({
                id: d.id_exo || d.id_origin || "",
                name: d.name || d.id_exo || "Appareil",
                roomId: d.room_id || "",
                type: d.type || ""
            })
        }
        return out
    }

    // ── Validation différée pendant la saisie ──
    property string liveField: ""

    Timer {
        id: liveTimer
        interval: 400
        repeat: false
        onTriggered: {
            if (propPanel.liveField === "name") propPanel.commitName()
            else if (propPanel.liveField === "geometry") propPanel.commitGeometry()
        }
    }

    function queueLive(kind) {
        liveField = kind
        liveTimer.restart()
    }

    Connections {
        target: controller
        function onSelectionChanged() { refreshData() }
    }

    Connections {
        target: floorModel
        function onItemAdded() { propPanel.dataRevision++ }
        function onItemRemoved(id) {
            propPanel.dataRevision++
            if (id === selectedId) refreshData()
        }
        function onItemUpdated(id) {
            propPanel.dataRevision++
            if (id === selectedId) refreshData()
        }
        function onModelReset() {
            propPanel.dataRevision++
            refreshData()
        }
    }

    onRoomsChanged: loadFields()
    onDevicesChanged: loadFields()

    function indexById(choices, id) {
        for (var i = 0; i < choices.length; i++)
            if (choices[i].id === id) return i
        return 0
    }

    function refreshData() {
        if (!controller || !floorModel) { selectedData = null; return }
        var ids = controller.selectedIds
        if (ids.length === 1) {
            var d = floorModel.getItemData(ids[0])
            if (!d || !d.id) {
                selectedId = ""
                selectedData = null
                return
            }
            selectedId = ids[0]
            selectedData = d
            loadFields()
        } else {
            selectedId = ""
            selectedData = null
        }
    }

    function loadFields() {
        if (!selectedData) return
        fieldName.text      = props.name || ""
        fieldX.text         = String(Math.round((selectedData.x || 0) * 100) / 100)
        fieldY.text         = String(Math.round((selectedData.y || 0) * 100) / 100)
        fieldW.text         = String(Math.round((selectedData.width || 0) * 100) / 100)
        fieldH.text         = String(Math.round((selectedData.height || 0) * 100) / 100)
        fieldRot.text       = String(Math.round((selectedData.rotation || 0) * 10) / 10)
        fieldFloor.text     = String(Number(props.floor || 0))
        fieldWall.text      = String(Number(props.wallThickness || 8))
        fieldToFloor.text   = String(props.toFloor !== undefined ? Number(props.toFloor) : 1)
        roomCombo.currentIndex = indexById(roomChoices, props.roomId || "")
        deviceCombo.currentIndex = indexById(deviceChoices, selectedData.linkedDeviceId || "")
    }

    function updateProps(mutator) {
        if (!controller || !floorModel || !selectedId) return
        var d = floorModel.getItemData(selectedId)
        if (!d) return
        var next = {}
        var src = d.properties || {}
        for (var k in src) next[k] = src[k]
        mutator(next)
        if (JSON.stringify(next) === JSON.stringify(src)) return
        controller.updateItemWithUndo(selectedId, { properties: next })
    }

    // ── Équipements contenus dans une pièce ──

    function isRoom(d) {
        return d && String(d.type || "").toLowerCase() === "room"
    }

    function num(v, fallback) {
        var n = Number(v)
        return isFinite(n) ? n : fallback
    }

    function roomMargin(room) {
        var rp = (room && room.properties) || {}
        var t = propPanel.num(rp.wallThickness, 8)
        var w = Math.max(0, propPanel.num(room && room.width, 0))
        var h = Math.max(0, propPanel.num(room && room.height, 0))
        return Math.max(0, Math.min(Math.max(2, t), w / 4, h / 4))
    }

    function roomInner(room) {
        var m = propPanel.roomMargin(room)
        var rx = propPanel.num(room && room.x, 0)
        var ry = propPanel.num(room && room.y, 0)
        var rw = Math.max(1, propPanel.num(room && room.width, 1))
        var rh = Math.max(1, propPanel.num(room && room.height, 1))
        return {
            x: rx + m, y: ry + m,
            width: Math.max(1, rw - 2 * m),
            height: Math.max(1, rh - 2 * m)
        }
    }

    function clampInsideRoom(rect, room) {
        var inner = propPanel.roomInner(room)
        var w = Math.min(Math.max(1, propPanel.num(rect && rect.width, 1)), inner.width)
        var h = Math.min(Math.max(1, propPanel.num(rect && rect.height, 1)), inner.height)
        var x = Math.min(Math.max(propPanel.num(rect && rect.x, inner.x), inner.x),
                         inner.x + inner.width - w)
        var y = Math.min(Math.max(propPanel.num(rect && rect.y, inner.y), inner.y),
                         inner.y + inner.height - h)
        return { x: x, y: y, width: w, height: h }
    }

    function scaledFollower(f, origRoom, newRoom) {
        var ow = Math.max(1, propPanel.num(origRoom && origRoom.width, 1))
        var oh = Math.max(1, propPanel.num(origRoom && origRoom.height, 1))
        var sx = Math.max(0, propPanel.num(newRoom && newRoom.width, 0)) / ow
        var sy = Math.max(0, propPanel.num(newRoom && newRoom.height, 0)) / oh
        var fx = propPanel.num(f && f.x, 0)
        var fy = propPanel.num(f && f.y, 0)
        var fw = Math.max(1, propPanel.num(f && f.width, 10))
        var fh = Math.max(1, propPanel.num(f && f.height, 10))
        var rect = {
            x: propPanel.num(newRoom && newRoom.x, 0) +
               (fx - propPanel.num(origRoom && origRoom.x, 0)) * sx,
            y: propPanel.num(newRoom && newRoom.y, 0) +
               (fy - propPanel.num(origRoom && origRoom.y, 0)) * sy,
            width: Math.max(10, fw * sx),
            height: Math.max(10, fh * sy)
        }
        return propPanel.clampInsideRoom(rect, newRoom)
    }

    function roomFollowers(room) {
        var out = []
        if (!room || !floorModel) return out
        var rp = room.properties || {}
        var roomId = String(rp.roomId || "")
        var floorF = Math.round(propPanel.num(rp.floor, 0))
        var rx = propPanel.num(room.x, 0), ry = propPanel.num(room.y, 0)
        var rw = Math.max(1, propPanel.num(room.width, 10))
        var rh = Math.max(1, propPanel.num(room.height, 10))
        var ids = floorModel.getItemIds()
        for (var i = 0; i < ids.length; i++) {
            var id = ids[i]
            if (id === selectedId) continue
            var d = floorModel.getItemData(id)
            if (!d) continue
            var t = String(d.type || "").toLowerCase()
            if (t !== "device" && t !== "camera" && t !== "sensor") continue
            var dp = d.properties || {}
            var linked = roomId.length > 0 && String(dp.roomId || "") === roomId
            var sameFloor = Math.round(propPanel.num(dp.floor, 0)) === floorF
            var cx = propPanel.num(d.x, 0) + Math.max(1, propPanel.num(d.width, 10)) / 2
            var cy = propPanel.num(d.y, 0) + Math.max(1, propPanel.num(d.height, 10)) / 2
            var inside = cx >= rx && cx <= rx + rw && cy >= ry && cy <= ry + rh
            if (linked || (sameFloor && inside))
                out.push(d)
        }
        return out
    }

    function commitGeometry() {
        liveTimer.stop()
        if (!controller || !selectedId || !floorModel) return
        var d = floorModel.getItemData(selectedId)
        if (!d) return
        var x = parseFloat(fieldX.text) || 0
        var y = parseFloat(fieldY.text) || 0
        var w = Math.max(4, parseFloat(fieldW.text) || 10)
        var h = Math.max(4, parseFloat(fieldH.text) || 10)
        var rot = parseFloat(fieldRot.text) || 0
        // Rien à changer : pas de nouvelle action Annuler
        if (propPanel.num(d.x, 0) === x && propPanel.num(d.y, 0) === y &&
                propPanel.num(d.width, 0) === w && propPanel.num(d.height, 0) === h &&
                propPanel.num(d.rotation, 0) === rot)
            return
        var updates = [{
            id: selectedId,
            data: { x: x, y: y, width: w, height: h, rotation: rot }
        }]
        if (propPanel.isRoom(d)) {
            var newRoom = { x: x, y: y, width: w, height: h, properties: d.properties || {} }
            var followers = propPanel.roomFollowers(d)
            for (var i = 0; i < followers.length; i++) {
                var f = followers[i]
                updates.push({
                    id: f.id,
                    data: propPanel.scaledFollower(f, d, newRoom)
                })
            }
        }
        controller.updateItemsWithUndo(updates)
    }

    function commitName() {
        liveTimer.stop()
        updateProps(function(p) { p.name = fieldName.text })
    }

    function commitFloor() {
        var f = Math.round(parseFloat(fieldFloor.text) || 0)
        updateProps(function(p) { p.floor = f })
        controller.deselectAll()
    }

    function commitToFloor() {
        var f = Math.round(parseFloat(fieldToFloor.text) || 0)
        updateProps(function(p) { p.toFloor = f })
    }

    function commitWallThickness() {
        var t = Math.max(2, Math.min(40, parseFloat(fieldWall.text) || 8))
        updateProps(function(p) { p.wallThickness = t })
    }

    function linkRoom(roomId) {
        var name = ""
        for (var i = 0; i < roomChoices.length; i++)
            if (roomChoices[i].id === roomId) name = roomChoices[i].name
        updateProps(function(p) {
            p.roomId = roomId
            if (roomId) p.name = name
        })
    }

    function linkDevice(deviceId) {
        if (!deviceId) {
            controller.updateItemWithUndo(selectedId, { linkedDeviceId: "" })
            return
        }
        var choice = null
        for (var i = 0; i < deviceChoices.length; i++)
            if (deviceChoices[i].id === deviceId) choice = deviceChoices[i]
        if (!choice) return
        var d = floorModel.getItemData(selectedId)
        var next = {}
        var src = (d && d.properties) ? d.properties : {}
        for (var k in src) next[k] = src[k]
        next.name = choice.name
        next.deviceType = choice.type
        if (choice.roomId) next.roomId = choice.roomId
        controller.updateItemWithUndo(selectedId, {
            linkedDeviceId: deviceId,
            properties: next
        })
    }

    function countDevicesInRoom(floorF, roomId) {
        var count = 0
        if (!floorModel) return 0
        var ids = floorModel.getItemIds()
        for (var i = 0; i < ids.length; i++) {
            var it = floorModel.getItemData(ids[i])
            if (!it || String(it.type || "").toLowerCase() !== "device") continue
            var ip = it.properties || {}
            if (Math.round(propPanel.num(ip.floor, 0)) !== floorF) continue
            if (roomId && String(ip.roomId || "") !== roomId) continue
            count++
        }
        return count
    }

    function placeDeviceSlot(room, dev, slot) {
        if (!controller || !floorModel || !room || !dev) return ""
        var rp = room.properties || {}
        var roomId = String(rp.roomId || "")
        var floorF = Math.round(propPanel.num(rp.floor, 0))
        var inner = propPanel.roomInner(room)
        var cell = 36
        var cols = Math.max(1, Math.floor(inner.width / cell))
        var col = Math.max(0, slot) % cols
        var row = Math.floor(Math.max(0, slot) / cols)
        // Position dans la grille puis contrainte dans la pièce :
        // une pièce trop petite réduit et borne l'équipement.
        var rect = propPanel.clampInsideRoom({
            x: inner.x + col * cell,
            y: inner.y + row * 38,
            width: 28,
            height: 28
        }, room)
        var newId = controller.createItemWithUndo("device", {
            x: rect.x, y: rect.y,
            width: rect.width, height: rect.height,
            rotation: 0,
            linkedDeviceId: dev.id_exo || dev.id_origin || "",
            properties: {
                name: dev.name || "",
                roomId: roomId,
                floor: floorF,
                deviceType: dev.type || ""
            }
        })
        return newId
    }

    function addDeviceToRoom(dev) {
        if (!controller || !floorModel || !selectedId || !dev) return
        var room = floorModel.getItemData(selectedId)
        if (!room || !propPanel.isRoom(room)) return
        var rp = room.properties || {}
        var roomId = String(rp.roomId || "")
        var floorF = Math.round(propPanel.num(rp.floor, 0))
        var slot = propPanel.countDevicesInRoom(floorF, roomId)
        var newId = propPanel.placeDeviceSlot(room, dev, slot)
        if (newId) controller.selectItem(newId, false)
    }

    function placeAllRoomDevices() {
        if (!controller || !floorModel || !selectedId) return
        var room = floorModel.getItemData(selectedId)
        if (!room || !propPanel.isRoom(room)) return
        var rp = room.properties || {}
        var roomId = String(rp.roomId || "")
        if (!roomId) return
        var floorF = Math.round(propPanel.num(rp.floor, 0))
        var placed = propPanel.placedRoomDeviceIds
        var seen = {}
        var list = propPanel.roomDevices || []
        var slot = propPanel.countDevicesInRoom(floorF, roomId)
        for (var i = 0; i < list.length; i++) {
            var dev = list[i]
            if (!dev) continue
            var devId = String(dev.id_exo || dev.id_origin || "")
            if (devId && (seen[devId] || placed[devId])) continue
            var newId = propPanel.placeDeviceSlot(room, dev, slot)
            if (newId) {
                if (devId) seen[devId] = true
                slot++
            }
        }
    }

    // ── Multi-sélection ──

    function selectedItems() {
        var out = []
        if (!controller || !floorModel) return out
        var ids = controller.selectedIds
        for (var i = 0; i < ids.length; ++i) {
            var d = floorModel.getItemData(ids[i])
            if (d && d.id) out.push(d)
        }
        return out
    }

    function rotateSelection(delta) {
        if (!controller) return
        var list = selectedItems()
        var updates = []
        for (var i = 0; i < list.length; ++i) {
            var angle = propPanel.num(list[i].rotation, 0) + delta
            updates.push({ id: list[i].id, data: {
                rotation: Math.round(angle / 15) * 15
            } })
        }
        if (updates.length > 0) controller.updateItemsWithUndo(updates)
    }

    function moveSelection(dx, dy) {
        if (!controller || (dx === 0 && dy === 0)) return
        var list = selectedItems()
        var updates = []
        for (var i = 0; i < list.length; ++i) {
            updates.push({ id: list[i].id, data: {
                x: propPanel.num(list[i].x, 0) + dx,
                y: propPanel.num(list[i].y, 0) + dy
            } })
        }
        if (updates.length > 0) controller.updateItemsWithUndo(updates)
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.spacing8
        spacing: Theme.spacing6

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: selCount > 1 ? (selCount + " éléments") : "Propriétés"
                font.pixelSize: Theme.fontH3
                font.weight: Font.DemiBold
                color: Theme.textPrimary
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.border }

        Text {
            visible: selCount === 0
            text: SettingsLabels.t("floorplan.selectElement")
            font.pixelSize: Theme.fontSmall
            color: Theme.textMuted
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }

        Flickable {
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentHeight: singleCol.height
            clip: true
            visible: selCount === 1

            ColumnLayout {
                id: singleCol
                width: parent.width
                spacing: Theme.spacing6

                Text {
                    font.pixelSize: Theme.fontSmall
                    font.weight: Font.Medium
                    color: Theme.accent
                    text: {
                        var t = propPanel.selType
                        if (t === "room") return "Pièce"
                        if (t === "wall") return "Mur"
                        if (t === "door") return "Porte"
                        if (t === "window") return "Fenêtre"
                        if (t === "stairs") return "Escalier"
                        if (t === "device") return "Équipement"
                        if (t === "camera") return "Caméra"
                        if (t === "sensor") return "Capteur"
                        if (t === "furniture") return "Meuble"
                        return t
                    }
                }

                // ── Nom ──
                PropLabel { text: "Nom" }
                PropInput {
                    id: fieldName
                    Layout.fillWidth: true
                    placeholderText: "Nom"
                    onTextEdited: propPanel.queueLive("name")
                    onEditingFinished: commitName()
                }

                // ── Étage ──
                PropLabel { text: "Étage" }
                PropInput {
                    id: fieldFloor
                    Layout.preferredWidth: 70
                    placeholderText: "0"
                    onEditingFinished: commitFloor()
                }

                // ── Pièce Maison ──
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spacing4
                    visible: propPanel.selType === "room"

                    PropLabel { text: "Pièce Maison" }
                    ComboBox {
                        id: roomCombo
                        Layout.fillWidth: true
                        Layout.preferredHeight: 30
                        model: propPanel.roomChoices
                        textRole: "name"
                        valueRole: "id"
                        onActivated: propPanel.linkRoom(currentValue)
                    }

                    PropLabel { text: "Épaisseur des murs" }
                    PropInput {
                        id: fieldWall
                        Layout.preferredWidth: 70
                        placeholderText: "8"
                        onEditingFinished: commitWallThickness()
                    }

                    // ── Équipements de cette pièce ──
                    PropLabel {
                        text: "Équipements de la pièce"
                        visible: (propPanel.props.roomId || "").length > 0
                    }
                    Rectangle {
                        visible: (propPanel.props.roomId || "").length > 0 &&
                                 propPanel.roomDevices.length > 0
                        Layout.fillWidth: true
                        Layout.preferredHeight: 30
                        radius: Theme.radiusSmall
                        color: propPanel.unplacedCount > 0
                               ? (placeAllMa.containsMouse ? Theme.accentHover : Theme.accent)
                               : Theme.bgInput
                        border.color: Theme.accent
                        border.width: 1

                        Text {
                            anchors.centerIn: parent
                            width: parent.width - Theme.spacing8
                            horizontalAlignment: Text.AlignHCenter
                            elide: Text.ElideRight
                            text: propPanel.unplacedCount > 0
                                  ? ("＋ Placer tout (" + propPanel.unplacedCount + ")")
                                  : "✓ Tous placés"
                            font.pixelSize: Theme.fontMicro
                            font.weight: Font.DemiBold
                            color: propPanel.unplacedCount > 0 ? "#FFFFFF" : Theme.textSecondary
                        }
                        MouseArea {
                            id: placeAllMa
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: propPanel.unplacedCount > 0 ? Qt.PointingHandCursor : Qt.ArrowCursor
                            onClicked: {
                                if (propPanel.unplacedCount > 0)
                                    propPanel.placeAllRoomDevices()
                            }
                        }
                    }
                    Text {
                        visible: (propPanel.props.roomId || "").length > 0 &&
                                 propPanel.roomDevices.length === 0
                        text: "Aucun équipement dans cette pièce Maison."
                        font.pixelSize: Theme.fontTiny
                        color: Theme.textMuted
                        wrapMode: Text.WordWrap
                        Layout.fillWidth: true
                    }
                    Repeater {
                        model: propPanel.roomDevices.length > 0 ? propPanel.roomDevices : []

                        Rectangle {
                            required property var modelData
                            Layout.fillWidth: true
                            Layout.preferredHeight: 28
                            radius: Theme.radiusSmall
                            color: addDevMa.containsMouse ? Theme.bgHover : Theme.bgInput

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: Theme.spacing6
                                anchors.rightMargin: Theme.spacing4
                                spacing: Theme.spacing4

                                Text {
                                    Layout.fillWidth: true
                                    text: modelData.name || modelData.id_exo
                                    font.pixelSize: Theme.fontMicro
                                    color: Theme.textPrimary
                                    elide: Text.ElideRight
                                }
                                Text {
                                    text: "＋"
                                    font.pixelSize: Theme.fontBody
                                    color: Theme.accent
                                }
                            }
                            MouseArea {
                                id: addDevMa
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: propPanel.addDeviceToRoom(modelData)
                            }
                        }
                    }
                }

                // ── Escalier ──
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spacing4
                    visible: propPanel.selType === "stairs"

                    PropLabel { text: "Étage d'arrivée" }
                    PropInput {
                        id: fieldToFloor
                        Layout.preferredWidth: 70
                        placeholderText: "1"
                        onEditingFinished: commitToFloor()
                    }
                }

                // ── Équipement Maison ──
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spacing4
                    visible: propPanel.selType === "device"

                    PropLabel { text: "Équipement Maison" }
                    ComboBox {
                        id: deviceCombo
                        Layout.fillWidth: true
                        Layout.preferredHeight: 30
                        model: propPanel.deviceChoices
                        textRole: "name"
                        valueRole: "id"
                        onActivated: propPanel.linkDevice(currentValue)
                    }
                }

                // ── Position ──
                PropLabel { text: "Position" }
                RowLayout {
                    spacing: Theme.spacing4
                    Text { text: "X"; font.pixelSize: Theme.fontTiny; color: Theme.textMuted }
                    PropInput { id: fieldX; Layout.preferredWidth: 70; onTextEdited: propPanel.queueLive("geometry"); onEditingFinished: commitGeometry() }
                    Text { text: "Y"; font.pixelSize: Theme.fontTiny; color: Theme.textMuted }
                    PropInput { id: fieldY; Layout.preferredWidth: 70; onTextEdited: propPanel.queueLive("geometry"); onEditingFinished: commitGeometry() }
                }

                // ── Taille ──
                PropLabel { text: "Taille" }
                RowLayout {
                    spacing: Theme.spacing4
                    Text { text: "L"; font.pixelSize: Theme.fontTiny; color: Theme.textMuted }
                    PropInput { id: fieldW; Layout.preferredWidth: 70; onTextEdited: propPanel.queueLive("geometry"); onEditingFinished: commitGeometry() }
                    Text { text: "H"; font.pixelSize: Theme.fontTiny; color: Theme.textMuted }
                    PropInput { id: fieldH; Layout.preferredWidth: 70; onTextEdited: propPanel.queueLive("geometry"); onEditingFinished: commitGeometry() }
                }

                // ── Rotation ──
                PropLabel { text: "Rotation (°)" }
                RowLayout {
                    spacing: Theme.spacing4
                    PropInput {
                        id: fieldRot
                        Layout.preferredWidth: 60
                        onTextEdited: propPanel.queueLive("geometry")
                        onEditingFinished: commitGeometry()
                    }
                    Repeater {
                        model: [{angle: -90, label: "−90°"}, {angle: -45, label: "−45°"},
                                {angle: 45, label: "+45°"}, {angle: 90, label: "+90°"}]
                        Rectangle {
                            required property var modelData
                            Layout.preferredWidth: 36
                            Layout.preferredHeight: 24
                            radius: Theme.radiusSmall
                            color: rotBtnMa.containsMouse ? Theme.bgHover : Theme.bgInput
                            Text {
                                anchors.centerIn: parent
                                text: modelData.label
                                font.pixelSize: Theme.fontMicro
                                color: Theme.textSecondary
                            }
                            MouseArea {
                                id: rotBtnMa
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    var cur = parseFloat(fieldRot.text) || 0
                                    if (propPanel.controller && propPanel.selectedId)
                                        propPanel.controller.applyRotation(propPanel.selectedId, cur + modelData.angle)
                                }
                            }
                        }
                    }
                }

                Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.border; Layout.topMargin: Theme.spacing4 }

                // ── Supprimer ──
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 32
                    radius: Theme.radiusMedium
                    color: delMa.containsMouse ? Theme.errorDim : "transparent"
                    border.color: Theme.error
                    border.width: 1
                    Text {
                        anchors.centerIn: parent
                        text: "⊘ Supprimer"
                        font.pixelSize: Theme.fontSmall
                        color: Theme.error
                    }
                    MouseArea {
                        id: delMa
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: { if (propPanel.controller) propPanel.controller.deleteSelected() }
                    }
                }
            }
        }

        // ── Multi-sélection ──
        ColumnLayout {
            Layout.fillWidth: true
            visible: selCount > 1
            spacing: Theme.spacing8

            Text {
                text: selCount + " éléments sélectionnés"
                font.pixelSize: Theme.fontBody
                color: Theme.textSecondary
            }

            PropLabel { text: "Rotation (°)" }
            RowLayout {
                spacing: Theme.spacing4
                Repeater {
                    model: [{angle: -90, label: "−90°"}, {angle: -45, label: "−45°"},
                            {angle: 45, label: "+45°"}, {angle: 90, label: "+90°"}]
                    Rectangle {
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.preferredHeight: 24
                        radius: Theme.radiusSmall
                        color: multiRotMa.containsMouse ? Theme.bgHover : Theme.bgInput
                        Text {
                            anchors.centerIn: parent
                            text: modelData.label
                            font.pixelSize: Theme.fontMicro
                            color: Theme.textSecondary
                        }
                        MouseArea {
                            id: multiRotMa
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: propPanel.rotateSelection(modelData.angle)
                        }
                    }
                }
            }

            PropLabel { text: "Déplacer" }
            RowLayout {
                spacing: Theme.spacing4
                Text { text: "ΔX"; font.pixelSize: Theme.fontTiny; color: Theme.textMuted }
                PropInput { id: multiDx; Layout.preferredWidth: 55; placeholderText: "0" }
                Text { text: "ΔY"; font.pixelSize: Theme.fontTiny; color: Theme.textMuted }
                PropInput { id: multiDy; Layout.preferredWidth: 55; placeholderText: "0" }
                Rectangle {
                    Layout.preferredWidth: 70
                    Layout.preferredHeight: 24
                    radius: Theme.radiusSmall
                    color: multiMoveMa.containsMouse ? Theme.accentHover : Theme.accent
                    Text {
                        anchors.centerIn: parent
                        text: "Appliquer"
                        font.pixelSize: Theme.fontMicro
                        font.weight: Font.DemiBold
                        color: "#FFFFFF"
                    }
                    MouseArea {
                        id: multiMoveMa
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: propPanel.moveSelection(parseFloat(multiDx.text) || 0,
                                                           parseFloat(multiDy.text) || 0)
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 32
                radius: Theme.radiusMedium
                color: delMultiMa.containsMouse ? Theme.errorDim : "transparent"
                border.color: Theme.error
                border.width: 1
                Text {
                    anchors.centerIn: parent
                    text: "⊘ Supprimer la sélection"
                    font.pixelSize: Theme.fontSmall
                    color: Theme.error
                }
                MouseArea {
                    id: delMultiMa
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: { if (propPanel.controller) propPanel.controller.deleteSelected() }
                }
            }
        }
    }

    component PropLabel: Text {
        font.pixelSize: Theme.fontLabel
        color: Theme.textSecondary
    }

    component PropInput: TextInput {
        property string placeholderText: ""
        font.pixelSize: Theme.fontSmall
        font.family: Theme.fontMono
        color: Theme.textPrimary
        selectionColor: Theme.accent

        Text {
            visible: parent.text.length === 0 && !parent.activeFocus
            text: parent.placeholderText
            font: parent.font
            color: Theme.textMuted
        }

        Rectangle {
            anchors.fill: parent
            anchors.margins: -3
            color: "transparent"
            border.color: parent.activeFocus ? Theme.borderFocus : Theme.border
            border.width: 1
            radius: 3
            z: -1
        }
    }
}
