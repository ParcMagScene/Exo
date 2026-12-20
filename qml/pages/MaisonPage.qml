import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../theme"
import "../core"

// ═══════════════════════════════════════════════════════
//  MaisonPage — Vue Maison Connectée (Domotique v2)
//  Affiche les pièces, appareils, commandes rapides et scénarios
// ═══════════════════════════════════════════════════════

Item {
    id: root

    // ── Données injectées depuis MainWindow ──
    property var rooms: []          // [{id, name, device_ids}]
    property var devices: []        // [{id_exo, name, type, room_id, state, online, source}]
    property var scenarios: []      // [{name, description, builtin}]
    property string selectedRoom: "" // filtre pièce active ("" = toutes)
    property string selectedType: "" // filtre type actif ("" = tous)

    signal deviceCommand(string deviceId, string command, var params)
    signal refreshRequested()
    signal scenarioRequested(string name)
    signal deviceRoomRequested(string deviceId, string roomId)

    // ── Icône d'un appareil ──
    function deviceIcon(device) {
        var icons = {
            "light": "💡", "plug": "🔌", "camera": "📷",
            "tv": "📺", "soundbar": "🔊", "speaker": "🔈", "bridge": "🌉",
            "heater": "🌡️", "sensor": "📡", "router": "📶",
            "pc": "💻", "phone": "📱", "nas": "💾",
            "printer": "🖨️", "litter": "🐾", "shutter": "🪟",
            "automation": "⚙️", "switch": "🔘",
            "blinds": "🪟", "vacuum": "🧹", "lock": "🔒",
            "door": "🚪", "fan": "🌀", "irrigation": "💧",
            "iot": "📦"
        };
        var name = (device.name || device.hostname || "").toLowerCase();
        if (name.indexOf("liti") !== -1) return "🐾";
        if (name.indexOf("somfy") !== -1 || name.indexOf("volet") !== -1
                || name.indexOf("blind") !== -1 || name.indexOf("shutter") !== -1) {
            return "🪟";
        }
        return icons[device.type] || "📦";
    }

    // ── Libellé du type d'appareil ──
    function deviceTypeLabel(type) {
        var labels = {
            "light": "Lumière", "plug": "Prise", "camera": "Caméra",
            "tv": "Télévision", "soundbar": "Barre de son", "speaker": "Enceinte",
            "bridge": "Pont",
            "heater": "Chauffage", "sensor": "Capteur", "router": "Routeur",
            "pc": "Ordinateur", "phone": "Téléphone", "nas": "NAS",
            "printer": "Imprimante", "litter": "Litière", "shutter": "Volet",
            "automation": "Automatisation", "switch": "Interrupteur",
            "blinds": "Volet", "vacuum": "Aspirateur", "lock": "Serrure",
            "door": "Porte", "fan": "Ventilateur", "irrigation": "Arrosage",
            "iot": "Objet connecté", "unknown": "Inconnu"
        };
        return labels[type] || type || "Inconnu";
    }

    // ── Types présents dans les appareils (filtre type) ──
    readonly property var availableTypes: {
        var seen = {};
        var list = [];
        for (var i = 0; i < devices.length; i++) {
            var t = devices[i].type || "unknown";
            if (!seen[t]) {
                seen[t] = true;
                list.push({ id: t, label: deviceTypeLabel(t) });
            }
        }
        list.sort(function(a, b) { return a.label.localeCompare(b.label); });
        return list;
    }

    // ── Appareils visibles (filtres pièce ET type cumulés) ──
    readonly property var filteredDevices: {
        return devices.filter(function(d) {
            return (selectedRoom === "" || d.room_id === selectedRoom)
                && (selectedType === "" || (d.type || "unknown") === selectedType);
        });
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.spacing12
        spacing: Theme.spacing12

        // ── En-tête ──
        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.spacing8

            Text {
                text: "🏠  Maison"
                font.pixelSize: Theme.fontXL
                font.weight: Font.Bold
                color: Theme.textPrimary
            }

            Item { Layout.fillWidth: true }

            // Bouton refresh
            Rectangle {
                width: 36; height: 36
                radius: Theme.radius8
                color: refreshMa.containsMouse ? Theme.bgHover : "transparent"
                border.color: Theme.border
                border.width: 1

                Text {
                    anchors.centerIn: parent
                    text: "⟳"
                    font.pixelSize: 18
                    color: Theme.textSecondary
                }
                MouseArea {
                    id: refreshMa
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.refreshRequested()
                }
            }
        }

        // ── Barre de pièces (filtre) ──
        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            ScrollBar.horizontal.policy: ScrollBar.AsNeeded
            ScrollBar.vertical.policy: ScrollBar.AlwaysOff

            Row {
                spacing: Theme.spacing8

                Text {
                    text: "Pièce :"
                    anchors.verticalCenter: parent.verticalCenter
                    font.pixelSize: Theme.fontSM
                    color: Theme.textMuted
                }

                // "Tout"
                Rectangle {
                    width: labelAll.implicitWidth + 24
                    height: 32
                    radius: Theme.radius8
                    color: root.selectedRoom === "" ? Theme.accent : Theme.bgElevated
                    border.color: Theme.border

                    Text {
                        id: labelAll
                        anchors.centerIn: parent
                        text: SettingsLabels.t("common.all")
                        font.pixelSize: Theme.fontSM
                        color: root.selectedRoom === "" ? "#FFF" : Theme.textSecondary
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.selectedRoom = ""
                    }
                }

                Repeater {
                    model: root.rooms
                    delegate: Rectangle {
                        required property var modelData
                        width: labelRoom.implicitWidth + 24
                        height: 32
                        radius: Theme.radius8
                        color: root.selectedRoom === modelData.id ? Theme.accent : Theme.bgElevated
                        border.color: Theme.border

                        Text {
                            id: labelRoom
                            anchors.centerIn: parent
                            text: modelData.name
                            font.pixelSize: Theme.fontSM
                            color: root.selectedRoom === modelData.id ? "#FFF" : Theme.textSecondary
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: root.selectedRoom = modelData.id
                        }
                    }
                }
            }
        }

        // ── Barre de types (filtre, cumulable avec la pièce) ──
        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            ScrollBar.horizontal.policy: ScrollBar.AsNeeded
            ScrollBar.vertical.policy: ScrollBar.AlwaysOff

            Row {
                spacing: Theme.spacing8

                Text {
                    text: "Type :"
                    anchors.verticalCenter: parent.verticalCenter
                    font.pixelSize: Theme.fontSM
                    color: Theme.textMuted
                }

                // "Tout"
                Rectangle {
                    width: labelTypeAll.implicitWidth + 24
                    height: 32
                    radius: Theme.radius8
                    color: root.selectedType === "" ? Theme.accent : Theme.bgElevated
                    border.color: Theme.border

                    Text {
                        id: labelTypeAll
                        anchors.centerIn: parent
                        text: SettingsLabels.t("common.all")
                        font.pixelSize: Theme.fontSM
                        color: root.selectedType === "" ? "#FFF" : Theme.textSecondary
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.selectedType = ""
                    }
                }

                Repeater {
                    model: root.availableTypes
                    delegate: Rectangle {
                        required property var modelData
                        width: labelType.implicitWidth + 24
                        height: 32
                        radius: Theme.radius8
                        color: root.selectedType === modelData.id ? Theme.accent : Theme.bgElevated
                        border.color: Theme.border

                        Text {
                            id: labelType
                            anchors.centerIn: parent
                            text: modelData.label
                            font.pixelSize: Theme.fontSM
                            color: root.selectedType === modelData.id ? "#FFF" : Theme.textSecondary
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: root.selectedType = modelData.id
                        }
                    }
                }
            }
        }

        // ── Grille d'appareils ──
        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            GridLayout {
                width: Math.max(220, root.width - Theme.spacing12 * 2)
                columns: Math.max(1, Math.floor(width / 220))
                columnSpacing: Theme.spacing12
                rowSpacing: Theme.spacing12

                Repeater {
                    model: root.filteredDevices

                    delegate: Rectangle {
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.preferredHeight: 200
                        radius: Theme.radius12
                        color: Theme.bgElevated
                        border.color: modelData.online ? Theme.border : Theme.errorDim
                        border.width: 1

                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: Theme.spacing12
                            spacing: Theme.spacing4

                            // Icône + nom
                            RowLayout {
                                spacing: Theme.spacing8
                                Layout.fillWidth: true
                                Text {
                                    text: root.deviceIcon(modelData)
                                    font.pixelSize: 24
                                }
                                ColumnLayout {
                                    spacing: 0
                                    Layout.fillWidth: true
                                    Text {
                                        text: modelData.name
                                        font.pixelSize: Theme.fontMD
                                        font.weight: Font.DemiBold
                                        color: Theme.textPrimary
                                        elide: Text.ElideRight
                                        Layout.fillWidth: true
                                    }
                                    Text {
                                        text: {
                                            var r = "—";
                                            for (var i = 0; i < root.rooms.length; i++) {
                                                if (root.rooms[i].id === modelData.room_id && root.rooms[i].name) {
                                                    r = root.rooms[i].name;
                                                    break;
                                                }
                                            }
                                            return "Pièce : " + r + " · Type : " + root.deviceTypeLabel(modelData.type);
                                        }
                                        font.pixelSize: Theme.fontXS
                                        color: Theme.textSecondary
                                        elide: Text.ElideRight
                                        Layout.fillWidth: true
                                    }
                                }
                            }

                            // Fabricant / MAC / IP
                            Text {
                                text: "Fabricant : " + (modelData.vendor || "—")
                                font.pixelSize: Theme.fontXS
                                color: Theme.textSecondary
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                            Text {
                                text: "MAC : " + (modelData.mac || "—")
                                font.pixelSize: Theme.fontXS
                                color: Theme.textSecondary
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                            Text {
                                text: "IP : " + (modelData.ip || "—")
                                font.pixelSize: Theme.fontXS
                                color: Theme.textSecondary
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }

                            // État
                            Text {
                                text: {
                                    var s = modelData.state || {};
                                    var parts = [];
                                    if (s.on !== undefined) parts.push(s.on ? "Allumé" : "Éteint");
                                    if (s.brightness !== undefined) parts.push(s.brightness + "%");
                                    if (s.temperature !== undefined) parts.push(s.temperature + "°C");
                                    if (s.volume !== undefined) parts.push("Vol " + s.volume);
                                    if (s.mode !== undefined) parts.push(s.mode);
                                    return parts.join(" · ") || "—";
                                }
                                font.pixelSize: Theme.fontSM
                                color: Theme.textSecondary
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }

                            Item { Layout.fillHeight: true }

                            // Boutons rapides
                            RowLayout {
                                spacing: Theme.spacing4
                                Layout.fillWidth: true

                                // Changer la pièce
                                Rectangle {
                                    width: 56; height: 28
                                    radius: Theme.radius8
                                    color: Theme.bgActive
                                    Text {
                                        anchors.centerIn: parent
                                        text: "Pièce"
                                        font.pixelSize: Theme.fontXS
                                        color: Theme.textSecondary
                                    }
                                    MouseArea {
                                        anchors.fill: parent
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: root.openRoomPicker(
                                            modelData.id_exo, modelData.name, modelData.room_id)
                                    }
                                }

                                // Toggle ON/OFF
                                Rectangle {
                                    visible: (modelData.capabilities || []).indexOf("on_off") !== -1
                                             && modelData.online !== false
                                    width: 60; height: 28
                                    radius: Theme.radius8
                                    color: (modelData.state && modelData.state.on)
                                           ? Theme.success : Theme.bgActive
                                    Text {
                                        anchors.centerIn: parent
                                        text: (modelData.state && modelData.state.on) ? "ON" : "OFF"
                                        font.pixelSize: Theme.fontXS
                                        font.weight: Font.Bold
                                        color: "#FFF"
                                    }
                                    MouseArea {
                                        anchors.fill: parent
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            var isOn = modelData.state && modelData.state.on;
                                            root.deviceCommand(
                                                modelData.id_exo,
                                                isOn ? "turn_off" : "turn_on",
                                                {}
                                            );
                                        }
                                    }
                                }

                                // Online indicator
                                Rectangle {
                                    width: 8; height: 8
                                    radius: 4
                                    color: modelData.online ? Theme.success : Theme.error
                                    Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                                }
                            }
                        }
                    }
                }
            }
        }

        // ── Pied de page : statistiques ──
        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.spacing16

            Text {
                text: root.filteredDevices.length + " appareils"
                font.pixelSize: Theme.fontSM
                color: Theme.textMuted
            }
            Text {
                text: root.filteredDevices.filter(function(d) { return d.online; }).length + " en ligne"
                font.pixelSize: Theme.fontSM
                color: Theme.success
            }
            Text {
                text: root.rooms.length + " pièces"
                font.pixelSize: Theme.fontSM
                color: Theme.textMuted
            }
        }

        // ── v2: Scénarios rapides ──
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: scenariosCol.implicitHeight + Theme.spacing12 * 2
            radius: Theme.radius12
            color: Theme.bgElevated
            border.color: Theme.border
            visible: root.scenarios.length > 0

            ColumnLayout {
                id: scenariosCol
                anchors.fill: parent
                anchors.margins: Theme.spacing12
                spacing: Theme.spacing8

                Text {
                    text: "🎬  Scénarios"
                    font.pixelSize: Theme.fontMD
                    font.weight: Font.DemiBold
                    color: Theme.textPrimary
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: Theme.spacing8

                    Repeater {
                        model: root.scenarios
                        delegate: Rectangle {
                            required property var modelData
                            width: scenarioLabel.implicitWidth + 24
                            height: 34
                            radius: Theme.radius8
                            color: scenarioMa.containsMouse ? Theme.accent : Theme.bgActive
                            border.color: Theme.border

                            Text {
                                id: scenarioLabel
                                anchors.centerIn: parent
                                text: {
                                    var icons = {
                                        "cinema": "🎬", "nuit": "🌙", "absence": "🔒",
                                        "reveil": "☀️", "securite": "🛡️", "eco": "🌿"
                                    };
                                    return (icons[modelData.name] || "▶") + "  " + modelData.name;
                                }
                                font.pixelSize: Theme.fontSM
                                color: scenarioMa.containsMouse ? "#FFF" : Theme.textSecondary
                            }
                            MouseArea {
                                id: scenarioMa
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: root.scenarioRequested(modelData.name)
                            }

                            ToolTip.visible: scenarioMa.containsMouse
                            ToolTip.text: modelData.description || modelData.name
                        }
                    }
                }
            }
        }
    }

    // ── Sélecteur de pièce (popup partagé par toutes les cartes) ──
    function openRoomPicker(deviceId, deviceName, roomId) {
        roomPicker.deviceId = deviceId;
        roomPicker.deviceName = deviceName || "";
        roomPicker.currentRoomId = roomId || "";
        roomPicker.open();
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
                    color: modelData.id === roomPicker.currentRoomId ? Theme.accent : "transparent"
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.leftMargin: Theme.spacing8
                        text: modelData.name || modelData.id
                        font.pixelSize: Theme.fontSM
                        color: modelData.id === roomPicker.currentRoomId ? "#FFF" : Theme.textPrimary
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            var pickedRoom = modelData.id;
                            var pickedDevice = roomPicker.deviceId;
                            roomPicker.close();
                            root.deviceRoomRequested(pickedDevice, pickedRoom);
                        }
                    }
                }
            }
        }
    }
}
