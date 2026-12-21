import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RaspberryAssistant
import "../theme"
import "../components"

// ═══════════════════════════════════════════════════════
//  FloorPlanPage — Plan 2D par étage (vue + éditeur)
//
//  • Mode vue (par défaut) : affiche le plan de l'étage
//    sélectionné en lecture seule.
//  • Mode édition : activé par le bouton « Modifier ».
//    Murs, pièces rectangulaires, portes, fenêtres,
//    escaliers, mobilier et équipements Maison.
//
//  Chaque élément porte properties.floor (étage).
//  Une pièce porte properties.roomId (pièce Maison) et
//  properties.wallThickness. Un escalier porte
//  properties.toFloor (étage d'arrivée).
// ═══════════════════════════════════════════════════════

Rectangle {
    id: root
    color: Theme.bgPrimary

    // ── Modèle C++ injecté ──
    property var floorModel: null

    // ── Données Maison (HomeGraph) ──
    property var rooms: []
    property var devices: []

    // ── Modes et étages ──
    property bool editMode: false
    property bool paletteOpen: false
    property bool planDirty: false
    property bool leaveConfirmOpen: false
    property int currentFloor: 0
    property int dataRevision: 0

    // ── Contrôleur ──
    FloorPlanController {
        id: controller
        model: floorModel
    }

    // ── Viewport ──
    property real zoom: 1.0
    property real panX: 0
    property real panY: 0

    // ── Alias ──
    property string currentTool: controller.currentTool
    property var selectedIds: controller.selectedIds

    readonly property var toolShortcuts: ({
        v: "select", w: "wall", d: "door", n: "window", r: "room",
        t: "stairs", f: "furniture", e: "device", c: "camera",
        s: "sensor", x: "eraser"
    })

    // ── États d'interaction ──
    property bool rubberBanding: false
    property real rubberX0: 0
    property real rubberY0: 0
    property real rubberX1: 0
    property real rubberY1: 0

    property bool drawing: false
    property real drawX0: 0
    property real drawY0: 0

    property bool draggingItems: false
    property real dragStartX: 0
    property real dragStartY: 0
    property var dragStartPositions: ({})
    property var dragFollowers: []
    property var resizeFollowersOrig: []

    property bool panning: false
    property real panStartX: 0
    property real panStartY: 0
    property real panStartPanX: 0
    property real panStartPanY: 0

    property string rotatingId: ""

    property string resizingId: ""
    property int resizeCorner: 0
    property var resizeOrig: null

    property var alignGuides: ({hLines: [], vLines: []})

    onRoomsChanged: canvas.requestPaint()
    onDevicesChanged: canvas.requestPaint()

    Connections {
        target: floorModel
        function onItemAdded()   { root.dataRevision++; canvas.requestPaint() }
        function onItemRemoved() { root.dataRevision++; canvas.requestPaint() }
        function onItemUpdated() { root.dataRevision++; canvas.requestPaint() }
        function onModelReset()  { root.dataRevision++; controller.deselectAll(); canvas.requestPaint() }
    }

    // ══════════════════════════════════════════════
    //  ÉTAGES
    // ══════════════════════════════════════════════

    function itemFloor(d) {
        if (!d || !d.properties || d.properties.floor === undefined || d.properties.floor === null)
            return 0
        return Number(d.properties.floor)
    }

    function itemToFloor(d) {
        if (!d || !d.properties || d.properties.toFloor === undefined || d.properties.toFloor === null)
            return -1
        return Number(d.properties.toFloor)
    }

    function itemOnFloor(d, floor) {
        if (!d) return false
        if (root.itemFloor(d) === floor) return true
        return String(d.type || "").toLowerCase() === "stairs" && root.itemToFloor(d) === floor
    }

    function floorLabel(f) {
        if (f === 0) return "Rez-de-chaussée"
        if (f < 0) return "Sous-sol " + (-f)
        return "Étage " + f
    }

    readonly property var floorList: {
        var rev = root.dataRevision
        var seen = {}
        seen[0] = true
        seen[Math.max(0, root.currentFloor)] = true
        if (root.floorModel) {
            var ids = root.floorModel.getItemIds()
            for (var i = 0; i < ids.length; i++) {
                var d = root.floorModel.getItemData(ids[i])
                if (!d) continue
                var f = root.itemFloor(d)
                if (f >= 0) seen[f] = true
                if (String(d.type || "").toLowerCase() === "stairs") {
                    var tf = root.itemToFloor(d)
                    if (tf >= 0) seen[tf] = true
                }
            }
        }
        var out = []
        for (var k in seen) out.push(Number(k))
        out.sort(function(a, b) { return a - b })
        return out
    }

    readonly property var floorStats: {
        var rev = root.dataRevision
        var roomsN = 0
        var devicesN = 0
        var total = 0
        if (root.floorModel) {
            var ids = root.floorModel.getItemIds()
            for (var i = 0; i < ids.length; i++) {
                var d = root.floorModel.getItemData(ids[i])
                if (!d || !root.itemOnFloor(d, root.currentFloor)) continue
                var t = String(d.type || "").toLowerCase()
                total++
                if (t === "room") roomsN++
                else if (t === "device") devicesN++
            }
        }
        return { rooms: roomsN, devices: devicesN, total: total }
    }

    function resetTool() {
        controller.deselectAll()
        controller.setTool("select")
        root.cancelInteractions()
    }

    function setFloor(f) {
        if (root.currentFloor === f) return
        root.resetTool()
        root.currentFloor = f
        canvas.requestPaint()
    }

    function addFloor() {
        var maxF = 0
        for (var i = 0; i < root.floorList.length; i++)
            if (root.floorList[i] > maxF) maxF = root.floorList[i]
        root.setFloor(maxF + 1)
    }

    function cancelInteractions() {
        drawing = false
        rubberBanding = false
        panning = false
        draggingItems = false
        rotatingId = ""
        resizingId = ""
        resizeOrig = null
        dragFollowers = []
        resizeFollowersOrig = []
        alignGuides = {hLines: [], vLines: []}
    }

    // ══════════════════════════════════════════════
    //  MODES
    // ══════════════════════════════════════════════

    function enterEditMode() {
        root.editMode = true
        root.paletteOpen = false
        root.leaveConfirmOpen = false
        root.planDirty = false
        canvas.requestPaint()
    }

    function savePlan() {
        controller.savePlan("")
        root.planDirty = false
    }

    function leaveEditMode() {
        if (root.planDirty) {
            root.leaveConfirmOpen = true
            return
        }
        root.finishLeaveEditMode()
    }

    function finishLeaveEditMode() {
        root.resetTool()
        root.paletteOpen = false
        root.leaveConfirmOpen = false
        root.editMode = false
        canvas.requestPaint()
    }

    function leaveWithoutSaving() {
        controller.openPlan("config/floorplan.json")
        root.planDirty = false
        root.finishLeaveEditMode()
    }

    // ══════════════════════════════════════════════
    //  ÉLÉMENTS VISIBLES
    // ══════════════════════════════════════════════

    function visibleItems() {
        var out = []
        if (!root.floorModel) return out
        var ids = root.floorModel.getItemIds()
        for (var i = 0; i < ids.length; i++) {
            var d = root.floorModel.getItemData(ids[i])
            if (d && d.id && root.itemOnFloor(d, root.currentFloor))
                out.push(d)
        }
        return out
    }

    function itemPriority(d) {
        var t = String(d && d.type || "").toLowerCase()
        if (t === "room") return 0
        if (t === "wall") return 1
        if (t === "furniture") return 2
        if (t === "stairs") return 3
        if (t === "door" || t === "window") return 4
        return 5
    }

    function visibleItemsOrdered() {
        var list = root.visibleItems()
        list.sort(function(a, b) { return root.itemPriority(a) - root.itemPriority(b) })
        return list
    }

    // ══════════════════════════════════════════════
    //  COORDONNÉES / HIT TEST
    // ══════════════════════════════════════════════

    function screenToWorld(sx, sy) {
        return Qt.point((sx - panX) / zoom, (sy - panY) / zoom)
    }

    function snapPoint(p, w, h) {
        if (!floorModel) return p
        var snapped = floorModel.snapToGrid(p)
        if (floorModel.snapEnabled)
            snapped = floorModel.snapToObjectAxis(snapped,
                Qt.size(root.num(w, 10), root.num(h, 10)))
        return snapped
    }

    // Mur le plus proche du curseur (pour poser portes et fenêtres dessus)
    function wallAt(wx, wy) {
        if (!floorModel) return null
        var items = root.visibleItems()
        var tol = 12
        var best = null
        var bestDist = tol
        for (var i = 0; i < items.length; ++i) {
            var d = items[i]
            if (!d || String(d.type || "").toLowerCase() !== "wall") continue
            var x = root.num(d.x, 0), y = root.num(d.y, 0)
            var w = Math.max(1, root.num(d.width, 1))
            var h = Math.max(1, root.num(d.height, 1))
            var dx = Math.max(x - wx, 0, wx - (x + w))
            var dy = Math.max(y - wy, 0, wy - (y + h))
            var dist = Math.sqrt(dx * dx + dy * dy)
            if (dist <= bestDist) {
                bestDist = dist
                best = d
            }
        }
        return best
    }

    function zoomAt(factor, px, py) {
        var newZoom = Math.max(0.2, Math.min(4.0, zoom * factor))
        if (!isFinite(newZoom)) return
        var wx = (px - panX) / zoom
        var wy = (py - panY) / zoom
        zoom = newZoom
        panX = px - wx * zoom
        panY = py - wy * zoom
        canvas.requestPaint()
    }

    function zoomBy(factor) {
        root.zoomAt(factor, canvas.width / 2, canvas.height / 2)
    }

    function hitTest(wx, wy) {
        var items = root.visibleItems()
        for (var i = items.length - 1; i >= 0; --i) {
            var d = items[i]
            var ix = d.x || 0, iy = d.y || 0
            var iw = d.width || 10, ih = d.height || 10
            if (wx >= ix && wx <= ix + iw && wy >= iy && wy <= iy + ih)
                return d.id
        }
        return ""
    }

    function cornerPoints(d) {
        var x = d.x || 0, y = d.y || 0
        var w = d.width || 10, h = d.height || 10
        return [
            { x: x,     y: y },
            { x: x + w, y: y },
            { x: x,     y: y + h },
            { x: x + w, y: y + h }
        ]
    }

    function itemRect(d) {
        return {
            x: d.x || 0, y: d.y || 0,
            width: d.width || 10, height: d.height || 10
        }
    }

    // Différence entre l'état courant d'un élément et son état d'origine.
    function changedUpdate(id, orig, withSize) {
        if (!root.floorModel) return null
        var d = root.floorModel.getItemData(id)
        if (!d) return null
        var x = d.x || 0, y = d.y || 0
        var w = d.width || 0, h = d.height || 0
        if (Math.abs(x - orig.x) <= 0.01 && Math.abs(y - orig.y) <= 0.01 &&
            (!withSize || (Math.abs(w - orig.width) <= 0.01 && Math.abs(h - orig.height) <= 0.01)))
            return null
        return withSize
            ? { id: id, data: { x: x, y: y, width: w, height: h } }
            : { id: id, data: { x: x, y: y } }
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
        var t = root.num(rp.wallThickness, 8)
        var w = Math.max(0, root.num(room && room.width, 0))
        var h = Math.max(0, root.num(room && room.height, 0))
        return Math.max(0, Math.min(Math.max(2, t), w / 4, h / 4))
    }

    function roomInner(room) {
        var m = root.roomMargin(room)
        var rx = root.num(room && room.x, 0)
        var ry = root.num(room && room.y, 0)
        var rw = Math.max(1, root.num(room && room.width, 1))
        var rh = Math.max(1, root.num(room && room.height, 1))
        return {
            x: rx + m, y: ry + m,
            width: Math.max(1, rw - 2 * m),
            height: Math.max(1, rh - 2 * m)
        }
    }

    function clampInsideRoom(rect, room) {
        var inner = root.roomInner(room)
        var w = Math.min(Math.max(1, root.num(rect && rect.width, 1)), inner.width)
        var h = Math.min(Math.max(1, root.num(rect && rect.height, 1)), inner.height)
        var x = Math.min(Math.max(root.num(rect && rect.x, inner.x), inner.x),
                         inner.x + inner.width - w)
        var y = Math.min(Math.max(root.num(rect && rect.y, inner.y), inner.y),
                         inner.y + inner.height - h)
        return { x: x, y: y, width: w, height: h }
    }

    function scaledFollower(f, origRoom, newRoom) {
        var ow = Math.max(1, root.num(origRoom && origRoom.width, 1))
        var oh = Math.max(1, root.num(origRoom && origRoom.height, 1))
        var sx = Math.max(0, root.num(newRoom && newRoom.width, 0)) / ow
        var sy = Math.max(0, root.num(newRoom && newRoom.height, 0)) / oh
        var fx = root.num(f && f.x, 0)
        var fy = root.num(f && f.y, 0)
        var fw = Math.max(1, root.num(f && f.width, 10))
        var fh = Math.max(1, root.num(f && f.height, 10))
        var rect = {
            x: root.num(newRoom && newRoom.x, 0) +
               (fx - root.num(origRoom && origRoom.x, 0)) * sx,
            y: root.num(newRoom && newRoom.y, 0) +
               (fy - root.num(origRoom && origRoom.y, 0)) * sy,
            width: Math.max(10, fw * sx),
            height: Math.max(10, fh * sy)
        }
        return root.clampInsideRoom(rect, newRoom)
    }

    function movedFollower(f, dx, dy, newRoom) {
        return root.clampInsideRoom({
            x: root.num(f && f.x, 0) + root.num(dx, 0),
            y: root.num(f && f.y, 0) + root.num(dy, 0),
            width: Math.max(1, root.num(f && f.width, 10)),
            height: Math.max(1, root.num(f && f.height, 10))
        }, newRoom)
    }

    function roomFollowers(room, excludeIds) {
        var out = []
        if (!room || !floorModel) return out
        var rp = room.properties || {}
        var roomId = String(rp.roomId || "")
        var floorF = root.itemFloor(room)
        var rx = root.num(room.x, 0), ry = root.num(room.y, 0)
        var rw = Math.max(1, root.num(room.width, 10))
        var rh = Math.max(1, root.num(room.height, 10))
        var ids = floorModel.getItemIds()
        for (var i = 0; i < ids.length; i++) {
            var id = ids[i]
            if (id === room.id) continue
            if (excludeIds && excludeIds.indexOf(id) >= 0) continue
            var d = floorModel.getItemData(id)
            if (!d) continue
            var t = String(d.type || "").toLowerCase()
            if (t !== "device" && t !== "camera" && t !== "sensor") continue
            var dp = d.properties || {}
            var linked = roomId.length > 0 && String(dp.roomId || "") === roomId
            var sameFloor = root.itemFloor(d) === floorF
            var cx = root.num(d.x, 0) + Math.max(1, root.num(d.width, 10)) / 2
            var cy = root.num(d.y, 0) + Math.max(1, root.num(d.height, 10)) / 2
            var inside = cx >= rx && cx <= rx + rw && cy >= ry && cy <= ry + rh
            if (linked || (sameFloor && inside))
                out.push(d)
        }
        return out
    }

    function selectAll() {
        controller.deselectAll()
        var items = root.visibleItems()
        for (var i = 0; i < items.length; i++)
            controller.selectItem(items[i].id, true)
        canvas.requestPaint()
    }

    function deleteSelected() {
        controller.deleteSelected()
        canvas.requestPaint()
    }

    function centerView() {
        panX = canvas.width / 2
        panY = canvas.height / 2
        zoom = 1.0
        canvas.requestPaint()
    }

    // ══════════════════════════════════════════════
    //  CRÉATION D'ÉLÉMENTS

    // ══════════════════════════════════════════════

    function defaultSizeForType(type) {
        switch (type) {
        case "wall":      return {w: 100, h: 8}
        case "door":      return {w: 40,  h: 8}
        case "window":    return {w: 50,  h: 8}
        case "stairs":    return {w: 100, h: 32}
        case "room":      return {w: 200, h: 150}
        case "furniture": return {w: 40,  h: 40}
        case "device":    return {w: 28,  h: 28}
        case "camera":    return {w: 24,  h: 24}
        case "sensor":    return {w: 20,  h: 20}
        default:          return {w: 30,  h: 30}
        }
    }

    function createPointItem(tool, wp) {
        if (!root.floorModel) return ""
        var sz = root.defaultSizeForType(tool)
        var props = { floor: root.currentFloor }
        var posX = wp.x
        var posY = wp.y

        if (tool === "stairs") {
            props.toFloor = root.currentFloor + 1
            props.name = "Escalier"
        } else if (tool === "door" || tool === "window") {
            props.name = (tool === "door") ? "Porte" : "Fenêtre"
            var openingLen = (tool === "door") ? 40 : 50
            var wall = root.wallAt(wp.x, wp.y)
            if (wall) {
                var ww = Math.max(1, root.num(wall.width, 10))
                var wh = Math.max(1, root.num(wall.height, 10))
                var vertical = wh > ww
                sz = vertical ? { w: Math.min(ww, 10), h: openingLen }
                              : { w: openingLen, h: Math.min(wh, 10) }
                // Centrer sur l'épaisseur du mur et rester dans sa longueur
                var cx = vertical ? root.num(wall.x, 0) + ww / 2 : wp.x
                var cy = vertical ? wp.y : root.num(wall.y, 0) + wh / 2
                if (vertical && wh >= openingLen)
                    cy = Math.max(root.num(wall.y, 0) + openingLen / 2,
                                  Math.min(cy, root.num(wall.y, 0) + wh - openingLen / 2))
                if (!vertical && ww >= openingLen)
                    cx = Math.max(root.num(wall.x, 0) + openingLen / 2,
                                  Math.min(cx, root.num(wall.x, 0) + ww - openingLen / 2))
                if (root.floorModel.snapEnabled) {
                    var snapCenter = root.floorModel.snapToGrid(Qt.point(cx, cy))
                    if (vertical) cy = snapCenter.y
                    else cx = snapCenter.x
                }
                posX = cx - sz.w / 2
                posY = cy - sz.h / 2
            } else {
                // Centre sur le clic, puis aimante le coin de l'élément
                posX = wp.x - sz.w / 2
                posY = wp.y - sz.h / 2
                if (root.floorModel.snapEnabled) {
                    var snappedOpening = root.snapPoint(Qt.point(posX, posY), sz.w, sz.h)
                    posX = snappedOpening.x
                    posY = snappedOpening.y
                }
            }
        } else {
            var snapped = root.snapPoint(Qt.point(posX, posY), sz.w, sz.h)
            posX = snapped.x
            posY = snapped.y
        }

        var id = controller.createItemWithUndo(tool, {
            x: posX, y: posY,
            width: sz.w, height: sz.h,
            rotation: 0, properties: props
        })
        controller.selectItem(id, false)
        canvas.requestPaint()
        return id
    }

    // Déplacement aux flèches (groupe pièce + équipements, undo unique)
    function nudgeSelected(dx, dy) {
        if (!root.floorModel) return
        var sel = controller.selectedIds
        if (!sel || sel.length === 0) return
        var updates = []
        var seen = {}
        var movable = []
        for (var i = 0; i < sel.length; ++i) {
            var d = root.floorModel.getItemData(sel[i])
            if (!d || !root.itemOnFloor(d, root.currentFloor)) continue
            if (seen[d.id]) continue
            seen[d.id] = true
            movable.push(d)
            updates.push({ id: d.id, data: {
                x: root.num(d.x, 0) + dx,
                y: root.num(d.y, 0) + dy
            } })
        }
        for (var r = 0; r < movable.length; ++r) {
            var room = movable[r]
            if (!root.isRoom(room)) continue
            var followers = root.roomFollowers(room, sel)
            var newRoom = {
                x: root.num(room.x, 0) + dx,
                y: root.num(room.y, 0) + dy,
                width: root.num(room.width, 10),
                height: root.num(room.height, 10),
                properties: room.properties || {}
            }
            for (var f = 0; f < followers.length; ++f) {
                var fd = followers[f]
                if (seen[fd.id]) continue
                seen[fd.id] = true
                var target = root.movedFollower(fd, dx, dy, newRoom)
                var cx = root.num(fd.x, 0), cy = root.num(fd.y, 0)
                var cw = Math.max(1, root.num(fd.width, 10))
                var ch = Math.max(1, root.num(fd.height, 10))
                if (Math.abs(target.x - cx) > 0.01 || Math.abs(target.y - cy) > 0.01 ||
                    Math.abs(target.width - cw) > 0.01 || Math.abs(target.height - ch) > 0.01) {
                    updates.push({ id: fd.id, data: target })
                }
            }
        }
        if (updates.length > 0) {
            controller.updateItemsWithUndo(updates)
            canvas.requestPaint()
        }
    }

    // ══════════════════════════════════════════════
    //  CLAVIER
    // ══════════════════════════════════════════════

    focus: true

    Keys.onPressed: function(event) {
        if (!root.editMode) return
        if (event.modifiers & Qt.ControlModifier) {
            if (event.key === Qt.Key_Z) {
                controller.undo(); canvas.requestPaint(); event.accepted = true
            } else if (event.key === Qt.Key_Y) {
                controller.redo(); canvas.requestPaint(); event.accepted = true
            } else if (event.key === Qt.Key_A) {
                root.selectAll(); event.accepted = true
            } else if (event.key === Qt.Key_D) {
                controller.deselectAll(); canvas.requestPaint(); event.accepted = true
            } else if (event.key === Qt.Key_S) {
                root.savePlan(); event.accepted = true
            } else if (event.key === Qt.Key_Plus || event.key === Qt.Key_Equal) {
                root.zoomBy(1.25); event.accepted = true
            } else if (event.key === Qt.Key_Minus) {
                root.zoomBy(1 / 1.25); event.accepted = true
            }
            return
        }
        if (event.modifiers & (Qt.AltModifier | Qt.MetaModifier)) return

        // Flèches : déplacer la sélection (pas de grille, pas d'aimant)
        var step = (root.floorModel && root.floorModel.snapEnabled)
                   ? Math.max(1, root.num(root.floorModel.gridSize, 10)) : 1
        if (event.modifiers & Qt.ShiftModifier) step *= 5
        if (event.key === Qt.Key_Left) {
            root.nudgeSelected(-step, 0); event.accepted = true; return
        } else if (event.key === Qt.Key_Right) {
            root.nudgeSelected(step, 0); event.accepted = true; return
        } else if (event.key === Qt.Key_Up) {
            root.nudgeSelected(0, -step); event.accepted = true; return
        } else if (event.key === Qt.Key_Down) {
            root.nudgeSelected(0, step); event.accepted = true; return
        } else if (event.key === Qt.Key_Home) {
            root.centerView(); event.accepted = true; return
        }

        if (event.key === Qt.Key_Delete || event.key === Qt.Key_Backspace) {
            root.deleteSelected()
            event.accepted = true
            return
        } else if (event.key === Qt.Key_Escape) {
            if (root.leaveConfirmOpen) {
                root.leaveConfirmOpen = false
                event.accepted = true
                return
            }
            root.resetTool()
            furniturePalettePopup.cancelDrag()
            root.paletteOpen = false
            canvas.requestPaint()
            event.accepted = true
            return
        }

        // Raccourcis d'outils et grille
        var key = String.fromCharCode(event.key).toLowerCase()
        var keyTool = root.toolShortcuts[key]
        if (keyTool) {
            controller.setTool(keyTool)
            root.cancelInteractions()
            if (keyTool === "furniture") root.paletteOpen = true
            canvas.requestPaint()
            event.accepted = true
        } else if (key === "g") {
            if (root.floorModel) root.floorModel.snapEnabled = !root.floorModel.snapEnabled
            canvas.requestPaint()
            event.accepted = true
        }
    }

    // ══════════════════════════════════════════════
    //  UI
    // ══════════════════════════════════════════════

    component BarButton: Rectangle {
        id: bb

        property string label: ""
        property bool active: false
        property bool primary: false

        signal clicked()

        Layout.preferredHeight: 28
        implicitWidth: labelText.implicitWidth + Theme.spacing16
        radius: Theme.radiusLarge
        color: bb.primary ? (bbMa.containsMouse ? Theme.accentHover : Theme.accent)
             : bb.active ? Theme.accentActive
             : bbMa.containsMouse ? Theme.bgHover : Theme.bgElevated
        border.color: bb.active || bb.primary ? Theme.accent : Theme.border
        border.width: 1

        Text {
            id: labelText
            anchors.centerIn: parent
            text: bb.label
            font.pixelSize: Theme.fontSmall
            font.weight: bb.primary ? Font.DemiBold : Font.Normal
            color: bb.primary ? "#FFFFFF" : (bb.active ? Theme.accent : Theme.textPrimary)
        }

        MouseArea {
            id: bbMa
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: bb.clicked()
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // ── Barre supérieure : titre, étages, mode ──
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 46
            color: Theme.bgSecondary
            border.color: Theme.border
            border.width: 1

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.spacing12
                anchors.rightMargin: Theme.spacing12
                spacing: Theme.spacing8

                Text {
                    text: "📐  Plan 2D"
                    font.pixelSize: Theme.fontH2
                    font.weight: Font.Bold
                    color: Theme.textPrimary
                }

                Repeater {
                    model: root.floorList

                    BarButton {
                        required property int modelData
                        label: root.floorLabel(modelData)
                        active: root.currentFloor === modelData
                        onClicked: root.setFloor(modelData)
                    }
                }

                BarButton {
                    visible: root.editMode
                    label: "＋ Étage"
                    onClicked: root.addFloor()
                }

                Item { Layout.fillWidth: true }

                Text {
                    text: root.floorStats.rooms + (root.floorStats.rooms > 1 ? " pièces" : " pièce")
                          + " · " + root.floorStats.devices
                          + (root.floorStats.devices > 1 ? " équipements" : " équipement")
                    font.pixelSize: Theme.fontSmall
                    color: Theme.textSecondary
                }

                Text {
                    visible: root.editMode && root.planDirty
                    text: "● Non enregistré"
                    font.pixelSize: Theme.fontSmall
                    color: Theme.warning
                }

                BarButton {
                    visible: root.editMode
                    label: "💾 Enregistrer"
                    onClicked: root.savePlan()
                }

                BarButton {
                    visible: root.editMode
                    label: "👁 Aperçu"
                    onClicked: root.leaveEditMode()
                }

                BarButton {
                    visible: !root.editMode
                    primary: true
                    label: "✏ Modifier"
                    onClicked: root.enterEditMode()
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            // ── Barre d'outils (édition uniquement) ──
            FloorPlanTools {
                id: toolBar
                visible: root.editMode
                Layout.preferredWidth: root.editMode ? 54 : 0
                Layout.fillHeight: true
                controller: controller
                floorModel: root.floorModel

                onZoomIn:  root.zoomBy(1.25)
                onZoomOut: root.zoomBy(1 / 1.25)
                onCenterView: root.centerView()
                onToolRequested: function(tool) {
                    if (tool === "furniture") root.paletteOpen = !root.paletteOpen
                    else root.paletteOpen = false
                }
            }

            // ── Zone canvas ──
            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                color: Theme.bgPrimary
                clip: true

                Canvas {
                    id: canvas
                    anchors.fill: parent

                    property real canvasMouseX: 0
                    property real canvasMouseY: 0

                    onPaint: {
                        var ctx = getContext("2d")
                        ctx.reset()
                        ctx.clearRect(0, 0, width, height)

                        ctx.fillStyle = "#1A1A1A"
                        ctx.fillRect(0, 0, width, height)

                        ctx.save()
                        ctx.translate(panX, panY)
                        ctx.scale(zoom, zoom)

                        if (root.editMode && floorModel && floorModel.snapEnabled)
                            drawGrid(ctx)

                        var items = root.visibleItemsOrdered()
                        for (var i = 0; i < items.length; ++i) {
                            var d = items[i]
                            drawItem(ctx, d, root.editMode && selectedIds.indexOf(d.id) >= 0)
                        }

                        if (root.editMode && drawing && (currentTool === "wall" || currentTool === "room")) {
                            var wp = screenToWorld(drawX0, drawY0)
                            var wm = screenToWorld(canvasMouseX, canvasMouseY)
                            ctx.strokeStyle = Theme.accent
                            ctx.lineWidth = 1.5 / zoom
                            ctx.setLineDash([6, 4])
                            ctx.strokeRect(Math.min(wp.x, wm.x), Math.min(wp.y, wm.y),
                                           Math.abs(wm.x - wp.x), Math.abs(wm.y - wp.y))
                            ctx.setLineDash([])
                        }

                        ctx.restore()

                        if (root.editMode && draggingItems && alignGuides) {
                            ctx.save()
                            ctx.setLineDash([4, 4])
                            ctx.lineWidth = 1
                            if (alignGuides.vLines) {
                                ctx.strokeStyle = "#FF6B6B"
                                for (var vi = 0; vi < alignGuides.vLines.length; ++vi) {
                                    var vx = alignGuides.vLines[vi] * zoom + panX
                                    ctx.beginPath()
                                    ctx.moveTo(vx, 0)
                                    ctx.lineTo(vx, canvas.height)
                                    ctx.stroke()
                                }
                            }
                            if (alignGuides.hLines) {
                                ctx.strokeStyle = "#4EC9B0"
                                for (var hi = 0; hi < alignGuides.hLines.length; ++hi) {
                                    var hy = alignGuides.hLines[hi] * zoom + panY
                                    ctx.beginPath()
                                    ctx.moveTo(0, hy)
                                    ctx.lineTo(canvas.width, hy)
                                    ctx.stroke()
                                }
                            }
                            ctx.setLineDash([])
                            ctx.restore()
                        }

                        if (root.editMode && rubberBanding) {
                            ctx.save()
                            ctx.strokeStyle = Theme.accent
                            ctx.lineWidth = 1
                            ctx.setLineDash([4, 3])
                            ctx.fillStyle = Qt.rgba(0, 0.47, 0.83, 0.08)
                            var rx = Math.min(rubberX0, rubberX1)
                            var ry = Math.min(rubberY0, rubberY1)
                            var rw = Math.abs(rubberX1 - rubberX0)
                            var rh = Math.abs(rubberY1 - rubberY0)
                            ctx.fillRect(rx, ry, rw, rh)
                            ctx.strokeRect(rx, ry, rw, rh)
                            ctx.setLineDash([])
                            ctx.restore()
                        }
                    }

                    function drawGrid(ctx) {
                        var gs = floorModel.gridSize
                        if (gs <= 0) return

                        var tl = root.screenToWorld(0, 0)
                        var br = root.screenToWorld(canvas.width, canvas.height)
                        var startX = Math.floor(tl.x / gs) * gs
                        var startY = Math.floor(tl.y / gs) * gs

                        ctx.strokeStyle = "#2A2A2A"
                        ctx.lineWidth = 0.5
                        ctx.beginPath()
                        for (var x = startX; x <= br.x; x += gs) {
                            ctx.moveTo(x, tl.y)
                            ctx.lineTo(x, br.y)
                        }
                        for (var y = startY; y <= br.y; y += gs) {
                            ctx.moveTo(tl.x, y)
                            ctx.lineTo(br.x, y)
                        }
                        ctx.stroke()

                        var major = gs * 10
                        startX = Math.floor(tl.x / major) * major
                        startY = Math.floor(tl.y / major) * major
                        ctx.strokeStyle = "#333333"
                        ctx.lineWidth = 1
                        ctx.beginPath()
                        for (x = startX; x <= br.x; x += major) {
                            ctx.moveTo(x, tl.y)
                            ctx.lineTo(x, br.y)
                        }
                        for (y = startY; y <= br.y; y += major) {
                            ctx.moveTo(tl.x, y)
                            ctx.lineTo(br.x, y)
                        }
                        ctx.stroke()
                    }

                    function deviceIcon(type) {
                        var icons = {
                            "light": "💡", "plug": "🔌", "switch": "🔌", "shutter": "🪟",
                            "camera": "📷", "speaker": "🔊", "soundbar": "🔊", "tv": "📺",
                            "sensor": "📡", "heater": "🔥", "litter": "🐈", "bridge": "🔗"
                        }
                        return icons[String(type || "").toLowerCase()] || "💡"
                    }

                    function drawDeviceLabel(ctx, d, x, y, w, h) {
                        var props = d.properties || {}
                        var name = props.name || ""
                        if (!name) return
                        ctx.fillStyle = "#B0B0B0"
                        ctx.font = "9px Inter, sans-serif"
                        ctx.textAlign = "center"
                        ctx.textBaseline = "top"
                        ctx.fillText(name, x + w / 2, y + h + 4, 90)
                    }

                    function drawItem(ctx, d, isSelected) {
                        var x = d.x || 0, y = d.y || 0
                        var w = d.width || 10, h = d.height || 10
                        var rot = d.rotation || 0
                        var type = String(d.type || "furniture").toLowerCase()
                        var props = d.properties || {}

                        ctx.save()
                        if (rot !== 0) {
                            ctx.translate(x + w / 2, y + h / 2)
                            ctx.rotate(rot * Math.PI / 180)
                            ctx.translate(-(x + w / 2), -(y + h / 2))
                        }

                        switch (type) {
                        case "wall":
                            ctx.fillStyle = "#8B8B8B"
                            ctx.fillRect(x, y, w, h)
                            ctx.strokeStyle = "#606060"
                            ctx.lineWidth = 1
                            ctx.strokeRect(x, y, w, h)
                            break

                        case "door":
                            ctx.fillStyle = "#1A1A1A"
                            ctx.fillRect(x, y, w, h)
                            ctx.strokeStyle = "#4EC9B0"
                            ctx.lineWidth = 2
                            ctx.beginPath()
                            ctx.arc(x, y + h, w, -Math.PI / 2, 0)
                            ctx.stroke()
                            ctx.setLineDash([3, 2])
                            ctx.beginPath()
                            ctx.moveTo(x, y + h)
                            ctx.lineTo(x + w, y + h)
                            ctx.stroke()
                            ctx.setLineDash([])
                            break

                        case "window":
                            ctx.fillStyle = "#2A4A6A"
                            ctx.fillRect(x, y, w, h)
                            ctx.strokeStyle = "#569CD6"
                            ctx.lineWidth = 2
                            ctx.strokeRect(x, y, w, h)
                            ctx.beginPath()
                            ctx.moveTo(x + w / 2, y)
                            ctx.lineTo(x + w / 2, y + h)
                            ctx.stroke()
                            break

                        case "room": {
                            var t = Number(props.wallThickness || 8)
                            ctx.fillStyle = "rgba(45, 82, 115, 0.22)"
                            ctx.fillRect(x, y, w, h)
                            ctx.strokeStyle = "#8B8B8B"
                            ctx.lineWidth = t
                            ctx.strokeRect(x + t / 2, y + t / 2,
                                           Math.max(0, w - t), Math.max(0, h - t))
                            var label = props.name ? props.name : "Pièce"
                            ctx.textAlign = "center"
                            ctx.textBaseline = "middle"
                            ctx.fillStyle = "#E0E0E0"
                            ctx.font = "bold 13px Inter, sans-serif"
                            ctx.fillText(label, x + w / 2, y + h / 2 - (props.roomId ? 7 : 0),
                                         Math.max(20, w - 20))
                            if (props.roomId) {
                                ctx.fillStyle = "#3A96DD"
                                ctx.font = "10px Inter, sans-serif"
                                ctx.fillText("Maison · " + props.roomId, x + w / 2, y + h / 2 + 9,
                                             Math.max(20, w - 20))
                            }
                            break
                        }

                        case "stairs": {
                            ctx.fillStyle = "#3A3A3A"
                            ctx.fillRect(x, y, w, h)
                            ctx.strokeStyle = "#B0B0B0"
                            ctx.lineWidth = 1
                            ctx.strokeRect(x, y, w, h)
                            ctx.strokeStyle = "#707070"
                            if (w >= h) {
                                for (var sx = x + 8; sx < x + w - 4; sx += 8) {
                                    ctx.beginPath()
                                    ctx.moveTo(sx, y + 2)
                                    ctx.lineTo(sx, y + h - 2)
                                    ctx.stroke()
                                }
                            } else {
                                for (var sy = y + 8; sy < y + h - 4; sy += 8) {
                                    ctx.beginPath()
                                    ctx.moveTo(x + 2, sy)
                                    ctx.lineTo(x + w - 2, sy)
                                    ctx.stroke()
                                }
                            }
                            ctx.fillStyle = "#E0E0E0"
                            ctx.font = "10px Inter, sans-serif"
                            ctx.textAlign = "center"
                            ctx.textBaseline = "middle"
                            ctx.fillText(props.name || "Escalier", x + w / 2, y + h / 2, Math.max(20, w - 10))
                            break
                        }

                        case "furniture": {
                            ctx.fillStyle = "#5A4A3A"
                            ctx.fillRect(x, y, w, h)
                            ctx.strokeStyle = "#8A7A6A"
                            ctx.lineWidth = 1
                            ctx.strokeRect(x, y, w, h)
                            if (props.icon) {
                                ctx.font = "16px sans-serif"
                                ctx.textAlign = "center"
                                ctx.textBaseline = "middle"
                                ctx.fillText(props.icon, x + w / 2, y + h / 2)
                            }
                            break
                        }

                        case "device": {
                            ctx.fillStyle = "#2D4A3A"
                            ctx.fillRect(x, y, w, h)
                            ctx.strokeStyle = "#4EC9B0"
                            ctx.lineWidth = 1.5
                            ctx.strokeRect(x, y, w, h)
                            ctx.font = Math.round(Math.min(w, h) * 0.6) + "px sans-serif"
                            ctx.textAlign = "center"
                            ctx.textBaseline = "middle"
                            ctx.fillStyle = "#E0E0E0"
                            ctx.fillText(deviceIcon(props.deviceType), x + w / 2, y + h / 2)
                            drawDeviceLabel(ctx, d, x, y, w, h)
                            break
                        }

                        case "camera": {
                            ctx.fillStyle = "#4A3A5A"
                            ctx.fillRect(x, y, w, h)
                            ctx.strokeStyle = "#C586C0"
                            ctx.lineWidth = 1.5
                            ctx.strokeRect(x, y, w, h)
                            ctx.font = Math.round(Math.min(w, h) * 0.6) + "px sans-serif"
                            ctx.textAlign = "center"
                            ctx.textBaseline = "middle"
                            ctx.fillText("📷", x + w / 2, y + h / 2)
                            drawDeviceLabel(ctx, d, x, y, w, h)
                            break
                        }

                        case "sensor": {
                            var scx = x + w / 2, scy = y + h / 2
                            var sr = Math.min(w, h) / 2
                            ctx.fillStyle = "#2D5273"
                            ctx.beginPath()
                            ctx.arc(scx, scy, sr, 0, 2 * Math.PI)
                            ctx.fill()
                            ctx.strokeStyle = "#569CD6"
                            ctx.lineWidth = 1.5
                            ctx.stroke()
                            for (var ring = 1; ring <= 2; ++ring) {
                                ctx.strokeStyle = Qt.rgba(0.34, 0.61, 0.84, 0.3 / ring)
                                ctx.lineWidth = 1
                                ctx.beginPath()
                                ctx.arc(scx, scy, sr + ring * 8, 0, 2 * Math.PI)
                                ctx.stroke()
                            }
                            drawDeviceLabel(ctx, d, x, y, w, h)
                            break
                        }

                        default:
                            ctx.fillStyle = "#3C3C3C"
                            ctx.fillRect(x, y, w, h)
                            ctx.strokeStyle = "#505050"
                            ctx.lineWidth = 1
                            ctx.strokeRect(x, y, w, h)
                            break
                        }

                        if (isSelected) {
                            ctx.strokeStyle = Theme.accent
                            ctx.lineWidth = 2
                            ctx.setLineDash([])
                            ctx.strokeRect(x - 2, y - 2, w + 4, h + 4)

                            var handleSize = 7
                            ctx.fillStyle = Theme.accent
                            var corners = root.cornerPoints(d)
                            for (var ci = 0; ci < corners.length; ++ci)
                                ctx.fillRect(corners[ci].x - handleSize / 2,
                                              corners[ci].y - handleSize / 2,
                                              handleSize, handleSize)

                            // Poignée de rotation (haut centre)
                            ctx.beginPath()
                            ctx.arc(x + w / 2, y - 16, 5, 0, 2 * Math.PI)
                            ctx.fillStyle = "#C586C0"
                            ctx.fill()
                            ctx.strokeStyle = "#E0E0E0"
                            ctx.lineWidth = 1
                            ctx.stroke()
                            ctx.beginPath()
                            ctx.moveTo(x + w / 2, y)
                            ctx.lineTo(x + w / 2, y - 11)
                            ctx.strokeStyle = "#C586C0"
                            ctx.stroke()
                        }

                        if (d.linkedDeviceId && d.linkedDeviceId.length > 0) {
                            ctx.fillStyle = "#4EC9B0"
                            ctx.beginPath()
                            ctx.arc(x + w - 3, y + 3, 4, 0, 2 * Math.PI)
                            ctx.fill()
                        }

                        ctx.restore()
                    }
                }

                // Texte d'accueil quand l'étage est vide
                ColumnLayout {
                    anchors.centerIn: parent
                    visible: root.floorStats.total === 0
                    spacing: Theme.spacing6

                    Text {
                        Layout.alignment: Qt.AlignHCenter
                        text: "Aucun élément sur " + root.floorLabel(root.currentFloor).toLowerCase()
                        font.pixelSize: Theme.fontH3
                        color: Theme.textSecondary
                    }
                    Text {
                        Layout.alignment: Qt.AlignHCenter
                        text: root.editMode
                              ? "Utilisez l'outil Pièce pour dessiner une pièce, puis reliez-la à une pièce Maison."
                              : "Passez en mode édition avec « Modifier » pour créer les pièces et placer les équipements."
                        font.pixelSize: Theme.fontSmall
                        color: Theme.textMuted
                    }
                }

                MouseArea {
                    id: interactionArea
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton

                    onPressed: function(mouse) {
                        root.forceActiveFocus()

                        // Mode vue : glisser = déplacer la vue
                        if (!root.editMode) {
                            if (mouse.button === Qt.LeftButton || mouse.button === Qt.MiddleButton) {
                                panning = true
                                panStartX = mouse.x
                                panStartY = mouse.y
                                panStartPanX = panX
                                panStartPanY = panY
                            }
                            return
                        }

                        if (mouse.button === Qt.MiddleButton) {
                            panning = true
                            panStartX = mouse.x
                            panStartY = mouse.y
                            panStartPanX = panX
                            panStartPanY = panY
                            return
                        }
                        if (mouse.button === Qt.RightButton)
                            return

                        canvas.canvasMouseX = mouse.x
                        canvas.canvasMouseY = mouse.y

                        var wp = root.screenToWorld(mouse.x, mouse.y)

                        if (currentTool === "eraser") {
                            var erasedId = root.hitTest(wp.x, wp.y)
                            if (erasedId) {
                                controller.deleteItemWithUndo(erasedId)
                                controller.deselectItem(erasedId)
                                canvas.requestPaint()
                            }
                            return
                        }

                        if (currentTool === "wall" || currentTool === "room") {
                            drawing = true
                            drawX0 = mouse.x
                            drawY0 = mouse.y
                            return
                        }

                        if (currentTool !== "select" && root.floorModel) {
                            root.createPointItem(currentTool, wp)
                            return
                        }

                        // ── Outil sélection ──
                        var hitId = root.hitTest(wp.x, wp.y)

                        if (selectedIds.length === 1) {
                            var selD = root.floorModel ? root.floorModel.getItemData(selectedIds[0]) : null
                            if (selD && root.itemOnFloor(selD, root.currentFloor)) {
                                // Poignée de rotation
                                var hx = (selD.x || 0) + (selD.width || 10) / 2
                                var hy = (selD.y || 0) - 16
                                if (hitId === "" &&
                                        Math.abs(wp.x - hx) < 10 / zoom &&
                                        Math.abs(wp.y - hy) < 10 / zoom) {
                                    rotatingId = selectedIds[0]
                                    return
                                }
                                // Poignées de redimensionnement
                                var corners = root.cornerPoints(selD)
                                var tol = 9 / zoom
                                for (var ci = 0; ci < corners.length; ci++) {
                                    if (Math.abs(wp.x - corners[ci].x) < tol &&
                                        Math.abs(wp.y - corners[ci].y) < tol) {
                                        resizingId = selectedIds[0]
                                        resizeCorner = ci
                                        resizeOrig = root.itemRect(selD)
                                        resizeFollowersOrig = []
                                        if (root.isRoom(selD)) {
                                            var rfolls = root.roomFollowers(selD, [selD.id])
                                            for (var rfi = 0; rfi < rfolls.length; rfi++) {
                                                var rfd = root.itemRect(rfolls[rfi])
                                                rfd.id = rfolls[rfi].id
                                                resizeFollowersOrig.push(rfd)
                                            }
                                        }
                                        return
                                    }
                                }
                            }
                        }

                        if (hitId) {
                            var shiftHeld = (mouse.modifiers & Qt.ShiftModifier)
                            controller.selectItem(hitId, shiftHeld)
                            draggingItems = true
                            dragStartX = mouse.x
                            dragStartY = mouse.y
                            dragStartPositions = {}
                            dragFollowers = []
                            var curSel = controller.selectedIds
                            for (var di = 0; di < curSel.length; ++di) {
                                var dd = root.floorModel ? root.floorModel.getItemData(curSel[di]) : null
                                if (dd && root.itemOnFloor(dd, root.currentFloor))
                                    dragStartPositions[curSel[di]] = {x: dd.x || 0, y: dd.y || 0}
                            }
                            // Équipements des pièces sélectionnées (hors sélection)
                            var seenFollowers = {}
                            for (var rj = 0; rj < curSel.length; ++rj) {
                                var selRoom = root.floorModel ? root.floorModel.getItemData(curSel[rj]) : null
                                if (!selRoom || !root.itemOnFloor(selRoom, root.currentFloor) || !root.isRoom(selRoom))
                                    continue
                                var dragFolls = root.roomFollowers(selRoom, curSel)
                                for (var fj = 0; fj < dragFolls.length; ++fj) {
                                    var dfd = dragFolls[fj]
                                    if (seenFollowers[dfd.id]) continue
                                    seenFollowers[dfd.id] = true
                                    var dfr = root.itemRect(dfd)
                                    dfr.id = dfd.id
                                    dfr.roomId = selRoom.id
                                    dragFollowers.push(dfr)
                                }
                            }
                        } else {
                            if (!(mouse.modifiers & Qt.ShiftModifier))
                                controller.deselectAll()
                            rubberBanding = true
                            rubberX0 = mouse.x
                            rubberY0 = mouse.y
                            rubberX1 = mouse.x
                            rubberY1 = mouse.y
                        }
                        canvas.requestPaint()
                    }

                    onPositionChanged: function(mouse) {
                        canvas.canvasMouseX = mouse.x
                        canvas.canvasMouseY = mouse.y

                        if (panning) {
                            panX = panStartPanX + (mouse.x - panStartX)
                            panY = panStartPanY + (mouse.y - panStartY)
                            canvas.requestPaint()
                            return
                        }

                        if (!root.editMode)
                            return

                        if (rubberBanding) {
                            rubberX1 = mouse.x
                            rubberY1 = mouse.y
                            canvas.requestPaint()
                            return
                        }

                        if (resizingId !== "" && root.floorModel && resizeOrig) {
                            var rwp = root.screenToWorld(mouse.x, mouse.y)
                            if (root.floorModel.snapEnabled)
                                rwp = root.floorModel.snapToGrid(rwp)
                            var ox = resizeOrig.x, oy = resizeOrig.y
                            var ow = resizeOrig.width, oh = resizeOrig.height
                            var right = ox + ow, bottom = oy + oh
                            var minS = 10
                            var nx = ox, ny = oy, nw = ow, nh = oh
                            if (resizeCorner === 1 || resizeCorner === 3) {
                                nw = Math.max(minS, rwp.x - ox)
                            } else {
                                nx = Math.min(rwp.x, right - minS)
                                nw = right - nx
                            }
                            if (resizeCorner === 2 || resizeCorner === 3) {
                                nh = Math.max(minS, rwp.y - oy)
                            } else {
                                ny = Math.min(rwp.y, bottom - minS)
                                nh = bottom - ny
                            }
                            var resizingRoom = root.floorModel.getItemData(resizingId)
                            root.floorModel.setItemData(resizingId,
                                {x: nx, y: ny, width: nw, height: nh})
                            if (root.isRoom(resizingRoom) && resizeFollowersOrig.length > 0) {
                                var newRoomRect = {
                                    x: nx, y: ny, width: nw, height: nh,
                                    properties: resizingRoom.properties || {}
                                }
                                for (var rfk = 0; rfk < resizeFollowersOrig.length; ++rfk) {
                                    var rfo = resizeFollowersOrig[rfk]
                                    var rft = root.scaledFollower(rfo, resizeOrig, newRoomRect)
                                    root.floorModel.setItemData(rfo.id, rft)
                                }
                            }
                            canvas.requestPaint()
                            return
                        }

                        if (draggingItems && selectedIds.length > 0) {
                            var wNow = root.screenToWorld(mouse.x, mouse.y)
                            var wStart = root.screenToWorld(dragStartX, dragStartY)
                            var dx = wNow.x - wStart.x
                            var dy = wNow.y - wStart.y
                            for (var i = 0; i < selectedIds.length; ++i) {
                                var sid = selectedIds[i]
                                var sp = dragStartPositions[sid]
                                if (!sp) continue
                                var newPos = Qt.point(sp.x + dx, sp.y + dy)
                                var dd = root.floorModel ? root.floorModel.getItemData(sid) : null
                                var iw = dd ? (dd.width || 10) : 10
                                var ih = dd ? (dd.height || 10) : 10
                                if (root.floorModel && root.floorModel.snapEnabled) {
                                    newPos = root.floorModel.snapToGrid(newPos)
                                    newPos = root.floorModel.snapToObjectAxis(newPos, Qt.size(iw, ih), sid)
                                    alignGuides = root.floorModel.findGuides(newPos, Qt.size(iw, ih), sid)
                                } else {
                                    alignGuides = {hLines: [], vLines: []}
                                }
                                root.floorModel.moveItem(sid, newPos.x, newPos.y)
                            }
                            // Déplacer les équipements avec leur pièce
                            for (var fk = 0; fk < dragFollowers.length; ++fk) {
                                var fl = dragFollowers[fk]
                                var rsp = dragStartPositions[fl.roomId]
                                var roomNow = root.floorModel ? root.floorModel.getItemData(fl.roomId) : null
                                if (!rsp || !roomNow) continue
                                var rdx = (roomNow.x || 0) - rsp.x
                                var rdy = (roomNow.y || 0) - rsp.y
                                root.floorModel.setItemData(fl.id,
                                    root.movedFollower(fl, rdx, rdy, roomNow))
                            }
                            canvas.requestPaint()
                            return
                        }

                        if (drawing)
                            canvas.requestPaint()
                    }

                    onReleased: function(mouse) {
                        if (panning) {
                            panning = false
                            return
                        }
                        if (!root.editMode)
                            return

                        if (rotatingId !== "") {
                            var wp2 = root.screenToWorld(mouse.x, mouse.y)
                            var rd = root.floorModel ? root.floorModel.getItemData(rotatingId) : null
                            if (rd && root.floorModel) {
                                var rcx = (rd.x || 0) + (rd.width || 10) / 2
                                var rcy = (rd.y || 0) + (rd.height || 10) / 2
                                var angle = Math.atan2(wp2.y - rcy, wp2.x - rcx) * 180 / Math.PI + 90
                                angle = Math.round(angle / 15) * 15
                                controller.rotateItemWithUndo(rotatingId, angle)
                            }
                            rotatingId = ""
                            canvas.requestPaint()
                            return
                        }

                        if (resizingId !== "" && root.floorModel && resizeOrig) {
                            var orig = resizeOrig
                            var fOrig = resizeFollowersOrig
                            var resizeUpdates = []
                            var roomUpdate = root.changedUpdate(resizingId, orig, true)
                            if (roomUpdate) {
                                resizeUpdates.push(roomUpdate)
                                for (var fr = 0; fr < fOrig.length; ++fr) {
                                    var followerUpdate = root.changedUpdate(fOrig[fr].id, fOrig[fr], true)
                                    if (followerUpdate) resizeUpdates.push(followerUpdate)
                                }
                            }
                            // Restaurer l'état d'origine puis appliquer en une action undo
                            root.floorModel.setItemData(resizingId, orig)
                            for (var fr2 = 0; fr2 < fOrig.length; ++fr2)
                                root.floorModel.setItemData(fOrig[fr2].id, {
                                    x: fOrig[fr2].x, y: fOrig[fr2].y,
                                    width: fOrig[fr2].width, height: fOrig[fr2].height
                                })
                            if (resizeUpdates.length > 0)
                                controller.updateItemsWithUndo(resizeUpdates)
                            resizingId = ""
                            resizeOrig = null
                            resizeFollowersOrig = []
                            canvas.requestPaint()
                            return
                        }

                        if (draggingItems) {
                            draggingItems = false
                            alignGuides = {hLines: [], vLines: []}
                            var curIds = controller.selectedIds
                            var dragUpdates = []
                            var movedIds = []
                            for (var mi = 0; mi < curIds.length; ++mi) {
                                var mid = curIds[mi]
                                var sp2 = dragStartPositions[mid]
                                var moveUpdate = sp2 ? root.changedUpdate(mid, sp2, false) : null
                                if (moveUpdate) {
                                    dragUpdates.push(moveUpdate)
                                    movedIds.push(mid)
                                }
                            }
                            var followersMoved = []
                            for (var mf = 0; mf < dragFollowers.length; ++mf) {
                                var mfd = dragFollowers[mf]
                                var followerMove = root.changedUpdate(mfd.id, mfd, true)
                                if (followerMove) {
                                    dragUpdates.push(followerMove)
                                    followersMoved.push(mfd)
                                }
                            }
                            // Remettre à l'état d'origine puis pousser l'action undo
                            for (var mr = 0; mr < movedIds.length; ++mr) {
                                var rsp2 = dragStartPositions[movedIds[mr]]
                                root.floorModel.setItemData(movedIds[mr], { x: rsp2.x, y: rsp2.y })
                            }
                            for (var fr3 = 0; fr3 < followersMoved.length; ++fr3) {
                                var fo3 = followersMoved[fr3]
                                root.floorModel.setItemData(fo3.id, {
                                    x: fo3.x, y: fo3.y, width: fo3.width, height: fo3.height
                                })
                            }
                            if (dragUpdates.length > 0)
                                controller.updateItemsWithUndo(dragUpdates)
                            dragStartPositions = {}
                            dragFollowers = []
                            canvas.requestPaint()
                            return
                        }

                        if (drawing) {
                            drawing = false
                            if (root.floorModel) {
                                var wp0 = root.screenToWorld(drawX0, drawY0)
                                var wp1 = root.screenToWorld(mouse.x, mouse.y)
                                var rx = Math.min(wp0.x, wp1.x)
                                var ry = Math.min(wp0.y, wp1.y)
                                var rw = Math.abs(wp1.x - wp0.x)
                                var rh = Math.abs(wp1.y - wp0.y)
                                // Un mur peut être horizontal ou vertical
                                if (currentTool === "wall" && (rw > 3 || rh > 3)) {
                                    if (rw > rh) rh = Math.max(rh, 6)
                                    else rw = Math.max(rw, 6)
                                }
                                if (rw > 3 && rh > 3) {
                                    if (root.floorModel.snapEnabled) {
                                        var a = root.floorModel.snapToGrid(Qt.point(rx, ry))
                                        var b = root.floorModel.snapToGrid(Qt.point(rx + rw, ry + rh))
                                        rx = a.x
                                        ry = a.y
                                        rw = Math.max(10, b.x - rx)
                                        rh = Math.max(10, b.y - ry)
                                    }
                                    var props = { floor: root.currentFloor }
                                    if (currentTool === "room") {
                                        props.wallThickness = 8
                                        props.name = ""
                                    }
                                    var drawnId = controller.createItemWithUndo(currentTool, {
                                        x: rx, y: ry, width: rw, height: rh,
                                        rotation: 0, properties: props
                                    })
                                    controller.selectItem(drawnId, false)
                                }
                            }
                            canvas.requestPaint()
                            return
                        }

                        if (rubberBanding) {
                            rubberBanding = false
                            if (root.floorModel) {
                                var rbtl = root.screenToWorld(Math.min(rubberX0, rubberX1), Math.min(rubberY0, rubberY1))
                                var rbbr = root.screenToWorld(Math.max(rubberX0, rubberX1), Math.max(rubberY0, rubberY1))
                                var rubberW = rbbr.x - rbtl.x
                                var rubberH = rbbr.y - rbtl.y
                                var already = controller.selectedIds
                                if (rubberW > 2 && rubberH > 2) {
                                    var inRect = root.floorModel.itemsInRect(rbtl.x, rbtl.y, rubberW, rubberH)
                                    var wanted = already.slice()
                                    for (var ri = 0; ri < inRect.length; ri++) {
                                        var rid = inRect[ri]
                                        var rdata = root.floorModel.getItemData(rid)
                                        if (rdata && root.itemOnFloor(rdata, root.currentFloor) && wanted.indexOf(rid) < 0)
                                            wanted.push(rid)
                                    }
                                    controller.selectedIds = wanted
                                }
                            }
                            canvas.requestPaint()
                        }
                    }

                    onWheel: function(wheel) {
                        root.zoomAt(wheel.angleDelta.y > 0 ? 1.1 : (1.0 / 1.1), wheel.x, wheel.y)
                    }
                }
            }

            // ── Panneau de propriétés (édition uniquement) ──
            FloorPlanProperties {
                id: propertyPanel
                visible: root.editMode && selectedIds.length > 0
                Layout.preferredWidth: visible ? 260 : 0
                Layout.fillHeight: true
                controller: controller
                floorModel: root.floorModel
                rooms: root.rooms
                devices: root.devices

                Behavior on Layout.preferredWidth {
                    NumberAnimation { duration: Theme.animNormal; easing.type: Easing.OutCubic }
                }
            }
        }
    }

    // ── Dépôt d'un meuble glissé depuis la palette ──
    // Vrai si le point (coordonnées fenêtre) est un dépôt valide sur le canvas
    function paletteDropValid(sceneX, sceneY) {
        if (!root.editMode || !root.floorModel) return false
        // Refusé sur la palette
        if (furniturePalettePopup.contains(
                furniturePalettePopup.mapFromItem(null, sceneX, sceneY)))
            return false
        return canvas.contains(canvas.mapFromItem(null, sceneX, sceneY))
    }

    function placePaletteItem(item) {
        if (!root.paletteDropValid(item.x, item.y)) return
        var cp = canvas.mapFromItem(null, item.x, item.y)
        // Centrer le meuble sur le pointeur
        var wp = root.screenToWorld(cp.x, cp.y)
        var ix = wp.x - item.w / 2
        var iy = wp.y - item.h / 2
        if (root.floorModel.snapEnabled) {
            var s = root.floorModel.snapToGrid(Qt.point(ix, iy))
            ix = s.x
            iy = s.y
        }
        furniturePalettePopup.createItem(item.label, item.icon, item.w, item.h, ix, iy)
    }

    // ── Confirmation avant de quitter l'édition ──
    Rectangle {
        visible: root.leaveConfirmOpen
        z: 300
        anchors.centerIn: parent
        width: 440
        height: 150
        radius: Theme.radiusMedium
        color: Theme.bgElevated
        border.color: Theme.borderLight
        border.width: 1

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: Theme.spacing16
            spacing: Theme.spacing12

            Text {
                Layout.fillWidth: true
                text: "Modifications non enregistrées"
                font.pixelSize: Theme.fontH3
                font.weight: Font.DemiBold
                color: Theme.textPrimary
            }
            Text {
                Layout.fillWidth: true
                text: "Voulez-vous enregistrer le plan avant de quitter l'édition ?"
                font.pixelSize: Theme.fontSmall
                color: Theme.textSecondary
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spacing8
                Item { Layout.fillWidth: true }
                ConfirmBtn { label: "Annuler"; onClicked: root.leaveConfirmOpen = false }
                ConfirmBtn { label: "Quitter sans enregistrer"; onClicked: root.leaveWithoutSaving() }
                ConfirmBtn {
                    label: "Enregistrer et quitter"
                    primary: true
                    onClicked: { root.savePlan(); root.finishLeaveEditMode() }
                }
            }
        }
    }

    // ── Palette mobilier (édition) ──
    FurniturePalette {
        id: furniturePalettePopup
        visible: root.editMode && root.paletteOpen
        width: 420
        height: 380
        x: 60
        y: 80
        z: 100
        controller: controller
        targetFloor: root.currentFloor
        dropX: root.screenToWorld(canvas.width / 2, canvas.height / 2).x - 60
        dropY: root.screenToWorld(canvas.width / 2, canvas.height / 2).y - 40

        onClosed: root.paletteOpen = false
        onItemDropped: function(item) { root.placePaletteItem(item) }
    }

    // ── Aperçu pendant le glisser depuis la palette ──
    Rectangle {
        id: dragPreview
        readonly property var drag: furniturePalettePopup.dragItem
        readonly property bool dropValid: drag ? root.paletteDropValid(drag.x, drag.y) : false
        visible: drag !== null
        z: 200
        width: drag ? Math.max(24, Math.min(140, drag.w * root.zoom)) : 0
        height: drag ? Math.max(24, Math.min(140, drag.h * root.zoom)) : 0
        x: drag ? root.mapFromItem(null, drag.x, drag.y).x - width / 2 : 0
        y: drag ? root.mapFromItem(null, drag.x, drag.y).y - height / 2 : 0
        color: dropValid ? Qt.rgba(0.12, 0.5, 0.78, 0.25) : Qt.rgba(0.86, 0.2, 0.2, 0.25)
        border.color: dropValid ? Theme.accent : Theme.error
        border.width: 1
        radius: 4
        Text {
            anchors.centerIn: parent
            text: dragPreview.drag ? dragPreview.drag.icon : ""
            font.pixelSize: 20
        }
    }

    Connections {
        target: root.floorModel
        function onItemAdded(id) { root.planDirty = true }
        function onItemRemoved(id) { root.planDirty = true }
        function onItemUpdated(id) { root.planDirty = true }
    }

    component ConfirmBtn: Rectangle {
        id: confirmBtn
        property string label: ""
        property bool primary: false
        signal clicked()
        Layout.preferredWidth: confirmLabel.width + Theme.spacing16
        Layout.preferredHeight: 28
        radius: Theme.radiusSmall
        color: primary ? (confirmMa.containsMouse ? Theme.accentHover : Theme.accent)
                       : (confirmMa.containsMouse ? Theme.bgHover : Theme.bgInput)
        border.color: primary ? Theme.accent : Theme.border
        border.width: 1
        Text {
            id: confirmLabel
            anchors.centerIn: parent
            text: confirmBtn.label
            font.pixelSize: Theme.fontSmall
            color: confirmBtn.primary ? "#FFFFFF" : Theme.textSecondary
        }
        MouseArea {
            id: confirmMa
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: confirmBtn.clicked()
        }
    }

    Component.onCompleted: {
        controller.openPlan("config/floorplan.json")
        Qt.callLater(root.centerView)
    }
}
