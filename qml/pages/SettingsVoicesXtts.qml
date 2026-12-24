import QtQuick 2.15
import QtQuick.Controls 2.15

Page {
    id: root
    title: "Gestion des voix XTTS"

    property var voices: []
    property var candidates: []
    property string selectedFile: ""
    property string newVoiceName: ""
    property string scanStatus: ""
    property string feedback: ""

    function refreshVoices() {
        var xhr = new XMLHttpRequest()
        xhr.open("GET", "http://127.0.0.1:8767/voices/list")
        xhr.onreadystatechange = function() {
            if (xhr.readyState === XMLHttpRequest.DONE && xhr.status === 200) {
                var resp = JSON.parse(xhr.responseText)
                root.voices = resp.voices || []
                // Rafraîchit la liste globale côté C++/QML
                if (typeof voiceManager !== 'undefined' && voiceManager.fetchTTSVoices) {
                    voiceManager.fetchTTSVoices()
                }
            }
        }
        xhr.send()
    }

    function refreshCandidates() {
        root.scanStatus = "Scan en cours…"
        var xhr = new XMLHttpRequest()
        xhr.open("GET", "http://127.0.0.1:8767/voices/scan")
        xhr.onreadystatechange = function() {
            if (xhr.readyState === XMLHttpRequest.DONE && xhr.status === 200) {
                var resp = JSON.parse(xhr.responseText)
                root.candidates = resp.candidates || []
                root.scanStatus = "Scan terminé"
            }
        }
        xhr.send()
    }

    Component.onCompleted: refreshVoices()

    Column {
        spacing: 24
        anchors.fill: parent
        anchors.margins: 32

        GroupBox {
            title: "Voix existantes"
            width: parent.width
            ListView {
                id: voicesList
                width: parent.width
                height: 200
                model: root.voices
                delegate: Row {
                    spacing: 16
                    Text { text: model.name }
                    Button {
                        text: "Supprimer"
                        onClicked: {
                            var xhr = new XMLHttpRequest()
                            xhr.open("POST", "http://127.0.0.1:8767/voices/delete")
                            xhr.setRequestHeader("Content-Type", "application/x-www-form-urlencoded")
                            xhr.onreadystatechange = function() {
                                if (xhr.readyState === XMLHttpRequest.DONE) {
                                    root.refreshVoices()
                                    if (typeof voiceManager !== 'undefined' && voiceManager.fetchTTSVoices) {
                                        voiceManager.fetchTTSVoices()
                                    }
                                }
                            }
                            xhr.send("voice_id=" + encodeURIComponent(model.voice_id))
                        }
                    }
                }
            }
        }

        GroupBox {
            title: "Créer une nouvelle voix"
            width: parent.width
            Column {
                spacing: 8
                Row {
                    spacing: 8
                    TextField {
                        id: voiceNameField
                        placeholderText: "Nom de la voix"
                        width: 200
                        onTextChanged: root.newVoiceName = text
                    }
                    Button {
                        text: "Uploader un extrait audio"
                        onClicked: fileDialog.open()
                    }
                    Text { text: root.selectedFile }
                }
                Button {
                    text: "Créer la voix"
                    enabled: root.selectedFile.length > 0 && root.newVoiceName.length > 0
                    onClicked: {
                        var form = new FormData()
                        form.append("name", root.newVoiceName)
                        form.append("file", fileDialog.file)
                        var xhr = new XMLHttpRequest()
                        xhr.open("POST", "http://127.0.0.1:8767/voices/create")
                        xhr.onreadystatechange = function() {
                            if (xhr.readyState === XMLHttpRequest.DONE) {
                                var resp = JSON.parse(xhr.responseText)
                                root.feedback = resp.success ? "Voix créée !" : "Erreur"
                                root.refreshVoices()
                                if (typeof voiceManager !== 'undefined' && voiceManager.fetchTTSVoices) {
                                    voiceManager.fetchTTSVoices()
                                }
                            }
                        }
                        xhr.send(form)
                    }
                }
                Text { text: root.feedback }
            }
            FileDialog {
                id: fileDialog
                title: "Choisir un extrait audio"
                nameFilters: ["Audio (*.wav *.mp3 *.flac)"]
                onAccepted: {
                    root.selectedFile = fileDialog.file
                }
            }
        }

        GroupBox {
            title: "Scanner un dossier d’extraits"
            width: parent.width
            Column {
                spacing: 8
                Button {
                    text: "Scanner les extraits"
                    onClicked: root.refreshCandidates()
                }
                Text { text: root.scanStatus }
                ListView {
                    id: candidatesList
                    width: parent.width
                    height: 200
                    model: root.candidates
                    delegate: Row {
                        spacing: 8
                        Text { text: model.path }
                        TextField {
                            id: candidateName
                            placeholderText: "Nom de la voix"
                            width: 120
                        }
                        Button {
                            text: "Créer la voix"
                            onClicked: {
                                var form = new FormData()
                                form.append("name", candidateName.text)
                                var xhrFile = new XMLHttpRequest()
                                xhrFile.open("GET", "file:///" + model.path)
                                xhrFile.responseType = "blob"
                                xhrFile.onload = function() {
                                    form.append("file", xhrFile.response, model.path.split('/').pop())
                                    var xhr = new XMLHttpRequest()
                                    xhr.open("POST", "http://127.0.0.1:8767/voices/create")
                                    xhr.onreadystatechange = function() {
                                        if (xhr.readyState === XMLHttpRequest.DONE) {
                                            root.refreshVoices()
                                            if (typeof voiceManager !== 'undefined' && voiceManager.fetchTTSVoices) {
                                                voiceManager.fetchTTSVoices()
                                            }
                                        }
                                    }
                                    xhr.send(form)
                                }
                                xhrFile.send()
                            }
                        }
                    }
                }
            }
        }
    }
}
