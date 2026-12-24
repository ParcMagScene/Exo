import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtMultimedia
import "../theme"
import "../core"

// ═══════════════════════════════════════════════════════
//  CamerasPage — Vidéo-surveillance (caméras EZVIZ)
//  Flux direct, photo, enregistrement, audio, PTZ,
//  détection intelligente et surveillance armée/désarmée.
// ═══════════════════════════════════════════════════════

Item {
    id: root

    // ── Données injectées par MainWindow (réponses service camera) ──
    property var cameras: []
    property var recordings: []
    property var events: []
    property bool ezvizConfigured: false
    property bool armed: false
    property string statusMessage: ""
    property bool statusIsError: false
    property bool refreshing: false
    property bool streamLoading: false
    property real videoHeight: 340

    // ── État local de la page ──
    property string selectedId: ""
    property string snapshotImage: ""
    property string streamUrl: ""
    property bool muted: true
    property var recordingIds: ({})
    property string pendingPtzStop: ""

    signal cameraRequested(string action, var params)

    readonly property var selectedCamera: {
        for (var i = 0; i < cameras.length; i++) {
            if (cameras[i].id === selectedId)
                return cameras[i]
        }
        return cameras.length > 0 ? cameras[0] : null
    }

    component CamBtn: Rectangle {
        id: btn
        property string label: ""
        property color baseColor: Theme.bgElevated
        property color labelColor: Theme.textPrimary
        signal clicked()
        implicitWidth: Math.max(54, btnText.implicitWidth + 20)
        implicitHeight: 30
        radius: Theme.radiusSmall
        color: !enabled ? Theme.bgSecondary
                        : (btnMouse.containsMouse ? Theme.bgHover : baseColor)
        border.width: 1
        border.color: Theme.border
        opacity: enabled ? 1.0 : 0.45
        Text {
            id: btnText
            anchors.centerIn: parent
            text: btn.label
            font.pixelSize: Theme.fontXS
            color: btn.labelColor
        }
        MouseArea {
            id: btnMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: btn.clicked()
        }
    }

    // ── Utilitaires ──

    function setStatus(message, isError) {
        root.statusMessage = message || ""
        root.statusIsError = isError === true
    }

    function refresh() {
        if (root.refreshing)
            return
        root.refreshing = true
        root.cameraRequested("state", {})
    }

    function openLive() {
        if (root.streamLoading)
            return
        root.streamLoading = true
        root.setStatus("Ouverture du direct…", false)
        root.sendToSelected("get_stream_url", { quality: 2 })
    }

    function startLiveFor(cam) {
        if (cam && root.canCommand(cam) && root.streamUrl === "")
            root.openLive()
    }

    function selectCamera(cam) {
        if (!cam)
            return
        if (root.selectedId !== cam.id) {
            root.selectedId = cam.id
            root.snapshotImage = ""
            root.streamUrl = ""
            root.streamLoading = false
            root.pendingPtzStop = ""
        }
        root.startLiveFor(cam)
    }

    function canCommand(cam) {
        return cam !== null && cam !== undefined && cam.serial !== ""
    }

    function swOn(name) {
        var cam = root.selectedCamera
        return cam !== null && cam.switches ? cam.switches[name] === true : false
    }

    function cameraLabel(cam) {
        return cam ? (cam.display_name || cam.name || cam.serial || "") : ""
    }

    function cameraChannel(cam) {
        return cam && cam.channel ? cam.channel : 1
    }

    function isRecordingSelected() {
        var cam = root.selectedCamera
        return cam !== null && cam.serial !== "" && root.recordingIds[cam.id] === true
    }

    function sendToSelected(action, params) {
        var cam = root.selectedCamera
        if (!cam)
            return
        if (!root.canCommand(cam)) {
            root.setStatus("Caméra hors compte EZVIZ : commande indisponible", true)
            return
        }
        var p = params || {}
        p.serial = cam.serial
        p.channel = root.cameraChannel(cam)
        root.cameraRequested(action, p)
    }

    function ptzPulse(command) {
        var cam = root.selectedCamera
        root.pendingPtzStop = command
        ptzStopTimer.serial = cam ? cam.serial : ""
        ptzStopTimer.channel = root.cameraChannel(cam)
        root.sendToSelected("ptz", { command: command, action: "START" })
    }

    function formatSize(bytes) {
        var n = Number(bytes) || 0
        if (n >= 1048576)
            return (n / 1048576).toFixed(1) + " Mo"
        if (n >= 1024)
            return Math.round(n / 1024) + " Ko"
        return n + " o"
    }

    function applyState(result) {
        root.cameras = result.cameras || []
        root.recordings = result.recordings || []
        root.events = result.events || []
        root.ezvizConfigured = result.configured === true
        if (result.surveillance) {
            root.armed = result.surveillance.armed === true
        }
        var rec = {}
        for (var i = 0; i < root.cameras.length; i++) {
            if (root.cameras[i].recording)
                rec[root.cameras[i].id] = true
        }
        root.recordingIds = rec
        var found = false
        for (var j = 0; j < root.cameras.length; j++) {
            if (root.cameras[j].id === root.selectedId)
                found = true
        }
        if (!found) {
            if (root.cameras.length > 0)
                root.selectCamera(root.cameras[0])
            else
                root.selectedId = ""
        }
        if (result.error)
            root.setStatus(result.error, true)
    }

    // Appelée par MainWindow à chaque réponse du service camera.
    function handleResult(result) {
        if (!result)
            return
        var action = result.action || ""
        if (result.status === "error") {
            root.pendingPtzStop = ""
            if (action === "state")
                root.refreshing = false
            if (action === "get_stream_url")
                root.streamLoading = false
            root.setStatus(result.message || "Erreur caméra", true)
            return
        }
        if (action === "state") {
            root.refreshing = false
            root.applyState(result)
            if (!result.error)
                root.setStatus("", false)
            return
        }
        if (action === "set_surveillance") {
            root.applyState(result)
            root.setStatus(root.armed ? "Surveillance armée" : "Surveillance désarmée", false)
            if (result.failures && result.failures.length > 0)
                root.setStatus("Surveillance partielle : " + result.failures.length + " caméra(s) en échec", true)
            return
        }
        if (action === "get_snapshot") {
            root.snapshotImage = result.image || ""
            root.streamUrl = ""
            root.setStatus(root.snapshotImage !== "" ? "Photo prise" : "Photo vide", root.snapshotImage === "")
            return
        }
        if (action === "get_stream_url") {
            root.snapshotImage = ""
            root.streamLoading = false
            root.streamUrl = result.url || ""
            root.setStatus(root.streamUrl !== "" ? "Lecture du direct" : "Flux direct indisponible",
                           root.streamUrl === "")
            return
        }
        if (action === "record_start") {
            root.setStatus("Enregistrement lancé : " + (result.name || ""), false)
            root.refresh()
            return
        }
        if (action === "record_stop") {
            root.setStatus("Arrêt de l'enregistrement demandé", false)
            root.refresh()
            return
        }
        if (action === "get_events") {
            root.events = result.events || []
            return
        }
        if (action === "ptz") {
            if (root.pendingPtzStop !== "") {
                var cmd = root.pendingPtzStop
                root.pendingPtzStop = ""
                ptzStopTimer.command = cmd
                ptzStopTimer.restart()
            }
            return
        }
        if (action === "set_switch" || action === "set_defence" || action === "delete_recording") {
            root.refresh()
            return
        }
    }

    Timer {
        id: refreshTimer
        interval: 30000
        repeat: true
        running: root.visible && !root.refreshing
        onTriggered: root.refresh()
    }

    Timer {
        id: ptzStopTimer
        interval: 250
        property string command: ""
        property string serial: ""
        property int channel: 1
        onTriggered: {
            if (serial !== "") {
                root.cameraRequested("ptz", { serial: serial, channel: channel,
                                             command: command, action: "STOP" })
            }
        }
    }

    Timer {
        id: sirenStopTimer
        interval: 5000
        property string serial: ""
        onTriggered: {
            if (serial !== "") {
                root.cameraRequested("set_switch", { serial: serial, switch: "siren", enabled: false })
            }
        }
    }

    onVisibleChanged: {
        if (visible)
            refresh()
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.spacing12
        spacing: Theme.spacing8

        // ── En-tête ──
        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.spacing8

            Text {
                text: "🎥  Vidéo-surveillance"
                font.pixelSize: Theme.fontXL
                font.weight: Font.Bold
                color: Theme.textPrimary
            }

            Rectangle {
                implicitWidth: accountText.implicitWidth + 16
                implicitHeight: 24
                radius: Theme.radiusSmall
                color: Theme.bgElevated
                border.width: 1
                border.color: Theme.border
                Text {
                    id: accountText
                    anchors.centerIn: parent
                    text: root.ezvizConfigured ? "Compte EZVIZ connecté"
                                               : "Compte EZVIZ non configuré (.env)"
                    font.pixelSize: Theme.fontXS
                    color: root.ezvizConfigured ? Theme.success : Theme.warning
                }
            }

            Item { Layout.fillWidth: true }

            CamBtn {
                label: "Actualiser"
                enabled: !root.refreshing
                onClicked: root.refresh()
            }

            CamBtn {
                label: root.armed ? "Désarmer la surveillance" : "Armer la surveillance"
                baseColor: root.armed ? Theme.errorDim : Theme.accent
                labelColor: "#FFFFFF"
                enabled: root.ezvizConfigured
                onClicked: root.cameraRequested("set_surveillance", { armed: !root.armed })
            }
        }

        Text {
            Layout.fillWidth: true
            visible: root.statusMessage !== ""
            text: root.statusMessage
            font.pixelSize: Theme.fontXS
            color: root.statusIsError ? Theme.error : Theme.textSecondary
            elide: Text.ElideRight
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: Theme.spacing12

            // ── Liste des caméras ──
            Rectangle {
                Layout.preferredWidth: 320
                Layout.fillHeight: true
                color: Theme.bgSecondary
                radius: Theme.radius8
                border.width: 1
                border.color: Theme.border

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: Theme.spacing8
                    spacing: Theme.spacing6

                    Text {
                        text: "Caméras (" + root.cameras.length + ")"
                        font.pixelSize: Theme.fontLabel
                        font.bold: true
                        color: Theme.textSecondary
                    }

                    Text {
                        visible: root.cameras.length === 0
                        text: "Aucune caméra détectée"
                        font.pixelSize: Theme.fontSmall
                        color: Theme.textMuted
                    }

                    ListView {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        spacing: Theme.spacing6
                        model: root.cameras
                        delegate: Rectangle {
                            required property var modelData
                            width: ListView.view.width
                            height: 86
                            radius: Theme.radiusSmall
                            color: root.selectedCamera && modelData.id === root.selectedCamera.id
                                   ? Theme.accentActive
                                   : (camMouse.containsMouse ? Theme.bgHover : Theme.bgElevated)
                            border.width: 1
                            border.color: root.selectedCamera && modelData.id === root.selectedCamera.id
                                          ? Theme.accent : Theme.border

                            ColumnLayout {
                                anchors.fill: parent
                                anchors.margins: 8
                                spacing: 2

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6
                                    Rectangle {
                                        width: 8; height: 8; radius: 4
                                        color: modelData.online ? Theme.success : Theme.error
                                    }
                                    Text {
                                        text: root.cameraLabel(modelData)
                                        font.pixelSize: Theme.fontSmall
                                        font.weight: Font.DemiBold
                                        color: Theme.textPrimary
                                        elide: Text.ElideRight
                                        Layout.fillWidth: true
                                    }
                                }
                                Text {
                                    text: modelData.cloud
                                          ? ("EZVIZ" + (modelData.model ? " · " + modelData.model : ""))
                                          : (modelData.model || "Réseau")
                                    font.pixelSize: Theme.fontMicro
                                    color: Theme.textSecondary
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }
                                Text {
                                    text: (modelData.ip || "IP —")
                                    font.pixelSize: Theme.fontMicro
                                    color: Theme.textMuted
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }
                                Text {
                                    visible: modelData.last_alarm !== undefined
                                             && modelData.last_alarm.type !== ""
                                    text: "Alerte : " + (modelData.last_alarm ? modelData.last_alarm.type : "")
                                    font.pixelSize: Theme.fontMicro
                                    color: Theme.warning
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }
                            }

                            MouseArea {
                                id: camMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: root.selectCamera(modelData)
                            }
                        }
                    }
                }
            }

            // ── Détail caméra ──
            ColumnLayout {
                id: detailColumn
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: Theme.spacing8

                // Zone vidéo / photo
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: root.videoHeight
                    Layout.minimumHeight: 160
                    color: "#000000"
                    radius: Theme.radius8
                    border.width: 1
                    border.color: Theme.border
                    clip: true

                    Video {
                        id: player
                        anchors.fill: parent
                        visible: root.streamUrl !== ""
                        source: root.streamUrl
                        autoPlay: true
                        muted: root.muted
                        loops: root.streamUrl.indexOf("file:") === 0 ? 1 : MediaPlayer.Infinite
                        fillMode: VideoOutput.PreserveAspectFit
                    }

                    Image {
                        anchors.fill: parent
                        visible: root.streamUrl === "" && root.snapshotImage !== ""
                        source: root.snapshotImage
                        fillMode: Image.PreserveAspectFit
                        asynchronous: true
                    }

                    ColumnLayout {
                        anchors.centerIn: parent
                        visible: root.streamUrl === "" && root.snapshotImage === ""
                        spacing: 6
                        Text {
                            Layout.alignment: Qt.AlignHCenter
                            text: "📷"
                            font.pixelSize: 40
                        }
                        Text {
                            Layout.alignment: Qt.AlignHCenter
                            text: root.selectedCamera
                                  ? (root.streamLoading ? "Ouverture du direct…"
                                     : "Choisis « Direct » pour le flux ou « Photo » pour un instantané")
                                  : "Sélectionne une caméra"
                            font.pixelSize: Theme.fontSmall
                            color: Theme.textSecondary
                        }
                    }

                    Text {
                        anchors.left: parent.left
                        anchors.bottom: parent.bottom
                        anchors.margins: 8
                        visible: root.streamUrl !== "" && player.errorString !== ""
                        text: "Flux : " + player.errorString
                        font.pixelSize: Theme.fontXS
                        color: Theme.error
                    }
                }

                // Poignée de redimensionnement de la vue (glisser vertical).
                Rectangle {
                    id: videoResizeHandle
                    Layout.fillWidth: true
                    Layout.preferredHeight: 10
                    radius: 3
                    color: handleMouse.containsMouse || handleMouse.pressed
                           ? Theme.accentActive : Theme.bgSecondary
                    border.width: 1
                    border.color: Theme.border

                    Rectangle {
                        anchors.centerIn: parent
                        width: 56
                        height: 3
                        radius: 1.5
                        color: Theme.textMuted
                    }

                    MouseArea {
                        id: handleMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.SizeVerCursor
                        property real startY: 0
                        property real startHeight: 0
                        onPressed: function(mouse) {
                            startY = mapToItem(root, mouse.x, mouse.y).y
                            startHeight = root.videoHeight
                        }
                        onPositionChanged: function(mouse) {
                            if (!pressed)
                                return
                            var dy = mapToItem(root, mouse.x, mouse.y).y - startY
                            var maxHeight = Math.max(220, detailColumn.height - 300)
                            root.videoHeight = Math.max(160, Math.min(maxHeight, startHeight + dy))
                        }
                        onDoubleClicked: root.videoHeight = 340
                    }
                }

                // Titre + état de la caméra sélectionnée
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spacing8
                    visible: root.selectedCamera !== null

                    Text {
                        text: root.cameraLabel(root.selectedCamera)
                        font.pixelSize: Theme.fontMD
                        font.weight: Font.DemiBold
                        color: Theme.textPrimary
                    }
                    Text {
                        Layout.fillWidth: true
                        text: root.selectedCamera
                              ? ((root.selectedCamera.online ? "En ligne" : "Hors ligne")
                                 + (root.selectedCamera.ip ? " · " + root.selectedCamera.ip : "")
                                 + (root.selectedCamera.serial ? " · " + root.selectedCamera.serial : ""))
                              : ""
                        font.pixelSize: Theme.fontXS
                        color: root.selectedCamera && root.selectedCamera.online
                               ? Theme.success : Theme.textSecondary
                        elide: Text.ElideRight
                    }
                }

                // Ligne 1 : direct, photo, enregistrement, son
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spacing6
                    visible: root.selectedCamera !== null

                    CamBtn {
                        label: root.streamUrl !== "" ? "Arrêter le direct" : "Direct"
                        baseColor: root.streamUrl !== "" ? Theme.accentActive : Theme.bgElevated
                        enabled: root.canCommand(root.selectedCamera)
                        onClicked: {
                            if (root.streamUrl !== "") {
                                root.streamUrl = ""
                                root.streamLoading = false
                                root.setStatus("Direct arrêté", false)
                            } else {
                                root.openLive()
                            }
                        }
                    }
                    CamBtn {
                        label: "Photo"
                        enabled: root.canCommand(root.selectedCamera)
                        onClicked: {
                            root.setStatus("Photo en cours…", false)
                            root.sendToSelected("get_snapshot", {})
                        }
                    }
                    CamBtn {
                        label: root.isRecordingSelected() ? "Stop enregistrement" : "Clip 30 s"
                        baseColor: root.isRecordingSelected() ? Theme.errorDim : Theme.bgElevated
                        labelColor: root.isRecordingSelected() ? "#FFFFFF" : Theme.textPrimary
                        enabled: root.canCommand(root.selectedCamera)
                        onClicked: {
                            if (root.isRecordingSelected()) {
                                root.sendToSelected("record_stop", {})
                            } else {
                                root.sendToSelected("record_start", { duration: 30 })
                            }
                        }
                    }
                    CamBtn {
                        label: root.muted ? "Son coupé" : "Son actif"
                        baseColor: root.muted ? Theme.bgElevated : Theme.accentActive
                        enabled: root.streamUrl !== ""
                        onClicked: root.muted = !root.muted
                    }
                }

                // Ligne 2 : détection intelligente, audio, sirène, PTZ
                Flow {
                    Layout.fillWidth: true
                    spacing: Theme.spacing6
                    visible: root.selectedCamera !== null

                    CamBtn {
                        label: "Détection : " + (root.swOn("detection") ? "ON" : "OFF")
                        baseColor: root.swOn("detection") ? Theme.successDim : Theme.bgElevated
                        enabled: root.canCommand(root.selectedCamera)
                        onClicked: root.sendToSelected("set_switch",
                                                       { switch: "detection", enabled: !root.swOn("detection") })
                    }
                    CamBtn {
                        label: "Suivi : " + (root.swOn("tracking") ? "ON" : "OFF")
                        baseColor: root.swOn("tracking") ? Theme.successDim : Theme.bgElevated
                        enabled: root.canCommand(root.selectedCamera)
                        onClicked: root.sendToSelected("set_switch",
                                                       { switch: "tracking", enabled: !root.swOn("tracking") })
                    }
                    CamBtn {
                        label: "Audio caméra : " + (root.swOn("audio") ? "ON" : "OFF")
                        baseColor: root.swOn("audio") ? Theme.successDim : Theme.bgElevated
                        enabled: root.canCommand(root.selectedCamera)
                        onClicked: root.sendToSelected("set_switch",
                                                       { switch: "audio", enabled: !root.swOn("audio") })
                    }
                    CamBtn {
                        label: "Lumière : " + (root.swOn("light") ? "ON" : "OFF")
                        baseColor: root.swOn("light") ? Theme.successDim : Theme.bgElevated
                        enabled: root.canCommand(root.selectedCamera)
                        onClicked: root.sendToSelected("set_switch",
                                                       { switch: "light", enabled: !root.swOn("light") })
                    }
                    CamBtn {
                        label: "Sirène 5 s"
                        baseColor: Theme.errorDim
                        labelColor: "#FFFFFF"
                        enabled: root.canCommand(root.selectedCamera)
                        onClicked: {
                            sirenStopTimer.serial = root.selectedCamera.serial
                            sirenStopTimer.restart()
                            root.sendToSelected("set_switch", { switch: "siren", enabled: true })
                        }
                    }
                    CamBtn {
                        label: "◀"
                        enabled: root.canCommand(root.selectedCamera)
                        onClicked: root.ptzPulse("LEFT")
                    }
                    CamBtn {
                        label: "▲"
                        enabled: root.canCommand(root.selectedCamera)
                        onClicked: root.ptzPulse("UP")
                    }
                    CamBtn {
                        label: "▼"
                        enabled: root.canCommand(root.selectedCamera)
                        onClicked: root.ptzPulse("DOWN")
                    }
                    CamBtn {
                        label: "▶"
                        enabled: root.canCommand(root.selectedCamera)
                        onClicked: root.ptzPulse("RIGHT")
                    }
                }

                // ── Enregistrements + événements ──
                RowLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: Theme.spacing12

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        color: Theme.bgSecondary
                        radius: Theme.radius8
                        border.width: 1
                        border.color: Theme.border

                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: Theme.spacing8
                            spacing: Theme.spacing4

                            Text {
                                text: "Enregistrements (" + root.recordings.length + ")"
                                font.pixelSize: Theme.fontLabel
                                font.bold: true
                                color: Theme.textSecondary
                            }
                            Text {
                                visible: root.recordings.length === 0
                                text: "Aucun clip enregistré"
                                font.pixelSize: Theme.fontXS
                                color: Theme.textMuted
                            }
                            ListView {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                clip: true
                                spacing: Theme.spacing4
                                model: root.recordings
                                delegate: RowLayout {
                                    required property var modelData
                                    width: ListView.view.width
                                    spacing: Theme.spacing6
                                    Text {
                                        Layout.fillWidth: true
                                        text: modelData.name + " · " + root.formatSize(modelData.size)
                                              + " · " + (modelData.started_at || "")
                                        font.pixelSize: Theme.fontXS
                                        color: Theme.textPrimary
                                        elide: Text.ElideMiddle
                                    }
                                    CamBtn {
                                        label: "Lire"
                                        onClicked: {
                                            root.snapshotImage = ""
                                            root.streamUrl = modelData.url
                                            root.setStatus("Lecture : " + modelData.name, false)
                                        }
                                    }
                                    CamBtn {
                                        label: "Supprimer"
                                        baseColor: Theme.errorDim
                                        labelColor: "#FFFFFF"
                                        enabled: !root.refreshing
                                        onClicked: {
                                            root.cameraRequested("delete_recording", { name: modelData.name })
                                        }
                                    }
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        color: Theme.bgSecondary
                        radius: Theme.radius8
                        border.width: 1
                        border.color: Theme.border

                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: Theme.spacing8
                            spacing: Theme.spacing4

                            Text {
                                text: "Détection intelligente (" + root.events.length + ")"
                                font.pixelSize: Theme.fontLabel
                                font.bold: true
                                color: Theme.textSecondary
                            }
                            Text {
                                visible: root.events.length === 0
                                text: "Aucune alerte récente"
                                font.pixelSize: Theme.fontXS
                                color: Theme.textMuted
                            }
                            ListView {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                clip: true
                                spacing: Theme.spacing4
                                model: root.events
                                delegate: RowLayout {
                                    required property var modelData
                                    width: ListView.view.width
                                    spacing: Theme.spacing8
                                    Text {
                                        text: modelData.time || "—"
                                        font.pixelSize: Theme.fontXS
                                        color: Theme.textMuted
                                        Layout.preferredWidth: 80
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: modelData.camera + " · " + modelData.type
                                        font.pixelSize: Theme.fontXS
                                        color: Theme.textPrimary
                                        elide: Text.ElideRight
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
