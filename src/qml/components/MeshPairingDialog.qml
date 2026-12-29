import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Models 1.0
import OmaDo.Sync 1.0
import OmaDo.Settings 1.0
import "."

Dialog {
    id: dialog
    parent: Overlay.overlay
    width: Math.min(480, parent ? parent.width - 40 : 480)
    implicitHeight: Math.min(620, contentCol.implicitHeight + 92)
    anchors.centerIn: parent
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    property bool confirmLeave: false
    property bool copiedUri: false
    property bool showManualUri: false
    property string localError: ""
    property bool copiedFirewallCmd: false
    readonly property color warningColor: "#E5A50A"
    readonly property color successColor: "#4CAF50"

    onOpened: {
        dialog.confirmLeave = false
        dialog.showManualUri = false
        dialog.localError = ""
        dialog.copiedFirewallCmd = false
        deviceNameInput.text = SyncEngine.deviceName !== "" ? SyncEngine.deviceName : Settings.deviceName
        SyncEngine.refreshMeshStatus()
    }

    onClosed: {
        if (SyncEngine.isPairingActive) {
            SyncEngine.stopReversePairing()
        }
    }

    Connections {
        target: SyncEngine
        function onReversePairingCompleted(inviterDeviceName) {
            dialog.localError = ""
            dialog.showManualUri = false
        }
    }

    Timer {
        id: resetCopyTimer
        interval: 1400
        onTriggered: dialog.copiedUri = false
    }

    Timer {
        id: resetFirewallCopyTimer
        interval: 1600
        onTriggered: dialog.copiedFirewallCmd = false
    }

    Overlay.modal: Rectangle {
        color: Qt.rgba(0, 0, 0, 0.55)
    }

    background: Rectangle {
        color: Theme.surface
        border.color: Theme.border
        border.width: 1
        radius: 10
    }

    header: Rectangle {
        height: 52
        color: "transparent"

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 18
            anchors.rightMargin: 16
            spacing: 10

            AppIcon {
                name: "qr-code"
                size: 18
                color: SyncEngine.isLinked ? Theme.accent : Theme.foreground
            }

            Text {
                Layout.fillWidth: true
                text: qsTr("P2P Mesh Sync")
                color: Theme.foreground
                font.family: "iA Writer Mono"
                font.pixelSize: 14
                font.bold: true
                elide: Text.ElideRight
            }

            Rectangle {
                Layout.preferredWidth: 24
                Layout.preferredHeight: 24
                radius: 12
                color: closeArea.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.1) : "transparent"

                Text {
                    anchors.centerIn: parent
                    text: "✕"
                    color: Theme.subtext
                    font.pixelSize: 13
                }

                MouseArea {
                    id: closeArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: dialog.close()
                }
            }
        }
    }

    contentItem: ScrollView {
        clip: true
        contentWidth: availableWidth

        ColumnLayout {
            id: contentCol
            width: parent.width
            spacing: 14

            // Error banner
            Rectangle {
                visible: dialog.localError !== "" || SyncEngine.meshError !== ""
                Layout.fillWidth: true
                Layout.preferredHeight: errTxt.implicitHeight + 16
                radius: 6
                color: Qt.rgba(Theme.error.r, Theme.error.g, Theme.error.b, 0.12)
                border.color: Theme.error
                border.width: 1

                Text {
                    id: errTxt
                    anchors.fill: parent
                    anchors.margins: 8
                    text: dialog.localError !== "" ? dialog.localError : SyncEngine.meshError
                    textFormat: Text.PlainText
                    color: Theme.error
                    font.family: "iA Writer Mono"
                    font.pixelSize: 11
                    wrapMode: Text.WordWrap
                }
            }

            // Live UFW firewall warning banner
            Rectangle {
                visible: SyncEngine.firewallBlocking
                Layout.fillWidth: true
                Layout.preferredHeight: fwBannerCol.implicitHeight + 20
                radius: 6
                color: Qt.rgba(dialog.warningColor.r, dialog.warningColor.g, dialog.warningColor.b, 0.12)
                border.color: dialog.warningColor
                border.width: 1

                ColumnLayout {
                    id: fwBannerCol
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 8

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6

                        AppIcon {
                            name: "alert-triangle"
                            size: 15
                            color: dialog.warningColor
                        }

                        Text {
                            Layout.fillWidth: true
                            text: qsTr("Firewall (UFW) is blocking port %1/tcp").arg(SyncEngine.firewallPort)
                            textFormat: Text.PlainText
                            color: dialog.warningColor
                            font.family: "iA Writer Mono"
                            font.pixelSize: 11
                            font.bold: true
                            wrapMode: Text.WordWrap
                        }
                    }

                    Text {
                        Layout.fillWidth: true
                        text: qsTr("Other devices on your LAN won't be able to pair or sync until you allow this port. Run this command in a terminal:")
                        color: Theme.subtext
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                        wrapMode: Text.WordWrap
                        lineHeight: 1.3
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: fwCmdTxt.implicitHeight + 12
                        radius: 4
                        color: Theme.background
                        border.color: Theme.border
                        border.width: 1

                        Text {
                            id: fwCmdTxt
                            anchors.fill: parent
                            anchors.margins: 6
                            text: SyncEngine.firewallFixCommand
                            textFormat: Text.PlainText
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 9
                            wrapMode: Text.WrapAnywhere
                        }
                    }

                    RowLayout {
                        spacing: 8

                        Rectangle {
                            Layout.preferredHeight: 28
                            Layout.preferredWidth: copyFwRow.implicitWidth + 16
                            radius: 6
                            color: {
                                var c = dialog.copiedFirewallCmd ? dialog.successColor : dialog.warningColor
                                return copyFwArea.containsMouse
                                       ? Qt.rgba(c.r, c.g, c.b, 0.24)
                                       : Qt.rgba(c.r, c.g, c.b, 0.14)
                            }
                            border.color: dialog.copiedFirewallCmd ? dialog.successColor : dialog.warningColor
                            border.width: 1

                            Row {
                                id: copyFwRow
                                anchors.centerIn: parent
                                spacing: 5

                                AppIcon {
                                    name: "copy"
                                    size: 12
                                    color: dialog.warningColor
                                    visible: !dialog.copiedFirewallCmd
                                    anchors.verticalCenter: parent.verticalCenter
                                }

                                Text {
                                    text: dialog.copiedFirewallCmd ? qsTr("✓ Copied") : qsTr("Copy command")
                                    color: dialog.copiedFirewallCmd ? dialog.successColor : dialog.warningColor
                                    font.family: "iA Writer Mono"
                                    font.pixelSize: 11
                                    font.bold: true
                                    anchors.verticalCenter: parent.verticalCenter
                                }
                            }

                            MouseArea {
                                id: copyFwArea
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    TaskModel.copyToClipboard(SyncEngine.firewallFixCommand)
                                    dialog.copiedFirewallCmd = true
                                    resetFirewallCopyTimer.restart()
                                }
                            }
                        }

                        Rectangle {
                            Layout.preferredHeight: 28
                            Layout.preferredWidth: recheckFwTxt.implicitWidth + 16
                            radius: 6
                            color: recheckFwArea.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08) : "transparent"
                            border.color: Theme.border
                            border.width: 1

                            Text {
                                id: recheckFwTxt
                                anchors.centerIn: parent
                                text: qsTr("Recheck")
                                color: Theme.foreground
                                font.family: "iA Writer Mono"
                                font.pixelSize: 11
                            }

                            MouseArea {
                                id: recheckFwArea
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: SyncEngine.refreshFirewallStatus()
                            }
                        }
                    }
                }
            }

            // === UNLINKED VIEW ===
            ColumnLayout {
                visible: !SyncEngine.isLinked
                Layout.fillWidth: true
                spacing: 12

                Text {
                    Layout.fillWidth: true
                    text: qsTr("Link your devices over LAN with end-to-end encryption. No cloud accounts required.")
                    color: Theme.subtext
                    font.family: "iA Writer Mono"
                    font.pixelSize: 11
                    wrapMode: Text.WordWrap
                    lineHeight: 1.35
                }

                // Device name input
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 4

                    Text {
                        text: qsTr("This device name")
                        color: Theme.foreground
                        font.family: "iA Writer Mono"
                        font.pixelSize: 11
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 34
                        radius: 6
                        color: Theme.background
                        border.color: deviceNameInput.activeFocus ? Theme.accent : Theme.border
                        border.width: 1

                        TextInput {
                            id: deviceNameInput
                            anchors.fill: parent
                            anchors.leftMargin: 10
                            anchors.rightMargin: 10
                            verticalAlignment: TextInput.AlignVCenter
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 12
                            selectByMouse: true
                            maximumLength: 64
                        }
                    }
                }

                // Create New Mesh button
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    radius: 6
                    color: createArea.containsMouse ? Qt.darker(Theme.accent, 1.1) : Theme.accent

                    Text {
                        anchors.centerIn: parent
                        text: qsTr("Create New E2E Mesh")
                        color: Theme.background
                        font.family: "iA Writer Mono"
                        font.pixelSize: 12
                        font.bold: true
                    }

                    MouseArea {
                        id: createArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            dialog.localError = ""
                            var name = deviceNameInput.text.trim()
                            if (name !== "") Settings.setSetting("device_name", name)
                            SyncEngine.createMeshGroup(name)
                        }
                    }
                }

                SectionSeparator { Layout.fillWidth: true }

                // Join Existing Mesh section
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Text {
                        text: qsTr("Join Existing Mesh")
                        color: Theme.foreground
                        font.family: "iA Writer Mono"
                        font.pixelSize: 12
                        font.bold: true
                    }

                    // Primary: Reverse QR Pairing (PC displays temporary QR -> Phone scans & invites PC)
                    Text {
                        visible: !SyncEngine.isPairingActive
                        Layout.fillWidth: true
                        text: qsTr("Generate a temporary QR code on this PC and scan it from a paired device (e.g. your phone) on the same LAN.")
                        color: Theme.subtext
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                        wrapMode: Text.WordWrap
                        lineHeight: 1.3
                    }

                    Rectangle {
                        visible: !SyncEngine.isPairingActive
                        Layout.fillWidth: true
                        Layout.preferredHeight: 36
                        radius: 6
                        color: showPairQrArea.containsMouse
                               ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.22)
                               : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
                        border.color: Theme.accent
                        border.width: 1

                        Row {
                            anchors.centerIn: parent
                            spacing: 6

                            AppIcon {
                                name: "qr-code"
                                size: 14
                                color: Theme.accent
                                anchors.verticalCenter: parent.verticalCenter
                            }

                            Text {
                                text: qsTr("Show QR to Join Mesh")
                                color: Theme.accent
                                font.family: "iA Writer Mono"
                                font.pixelSize: 12
                                font.bold: true
                                anchors.verticalCenter: parent.verticalCenter
                            }
                        }

                        MouseArea {
                            id: showPairQrArea
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                dialog.localError = ""
                                var name = deviceNameInput.text.trim()
                                if (name !== "") Settings.setSetting("device_name", name)
                                SyncEngine.startReversePairing(name)
                            }
                        }
                    }

                    // Active Reverse Pairing QR Card
                    Rectangle {
                        visible: SyncEngine.isPairingActive
                        Layout.fillWidth: true
                        Layout.preferredHeight: pairQrCol.implicitHeight + 24
                        radius: 8
                        color: Theme.background
                        border.color: Theme.accent
                        border.width: 1

                        ColumnLayout {
                            id: pairQrCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 8

                            Text {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignHCenter
                                text: qsTr("Scan this QR from a paired device")
                                color: Theme.foreground
                                font.family: "iA Writer Mono"
                                font.pixelSize: 12
                                font.bold: true
                            }

                            Image {
                                Layout.alignment: Qt.AlignHCenter
                                Layout.preferredWidth: 196
                                Layout.preferredHeight: 196
                                source: SyncEngine.isPairingActive ? ("image://meshqr/pair?v=" + SyncEngine.pairQrVersion) : ""
                                cache: false
                                fillMode: Image.PreserveAspectFit
                                smooth: false
                            }

                            Text {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignHCenter
                                text: qsTr("Waiting for encrypted LAN invite... (%1s)").arg(SyncEngine.pairingSecondsLeft)
                                textFormat: Text.PlainText
                                color: Theme.accent
                                font.family: "iA Writer Mono"
                                font.pixelSize: 10
                            }

                            RowLayout {
                                Layout.alignment: Qt.AlignHCenter
                                spacing: 8

                                Rectangle {
                                    Layout.preferredHeight: 28
                                    Layout.preferredWidth: regenTxt.implicitWidth + 18
                                    radius: 6
                                    color: regenArea.containsMouse
                                           ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.22)
                                           : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
                                    border.color: Theme.accent
                                    border.width: 1

                                    Text {
                                        id: regenTxt
                                        anchors.centerIn: parent
                                        text: qsTr("Regenerate")
                                        color: Theme.accent
                                        font.family: "iA Writer Mono"
                                        font.pixelSize: 11
                                    }

                                    MouseArea {
                                        id: regenArea
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            dialog.localError = ""
                                            var name = deviceNameInput.text.trim()
                                            if (name !== "") Settings.setSetting("device_name", name)
                                            SyncEngine.startReversePairing(name)
                                        }
                                    }
                                }

                                Rectangle {
                                    Layout.preferredHeight: 28
                                    Layout.preferredWidth: cancelPairTxt.implicitWidth + 18
                                    radius: 6
                                    color: cancelPairArea.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08) : "transparent"
                                    border.color: Theme.border
                                    border.width: 1

                                    Text {
                                        id: cancelPairTxt
                                        anchors.centerIn: parent
                                        text: qsTr("Cancel")
                                        color: Theme.foreground
                                        font.family: "iA Writer Mono"
                                        font.pixelSize: 11
                                    }

                                    MouseArea {
                                        id: cancelPairArea
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: SyncEngine.stopReversePairing()
                                    }
                                }
                            }
                        }
                    }

                    // Secondary fallback: manual URI paste (e.g. PC-to-PC)
                    Text {
                        text: (dialog.showManualUri ? "▾ " : "▸ ") + qsTr("Or paste pairing URI manually")
                        color: Theme.subtext
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10

                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -3
                            cursorShape: Qt.PointingHandCursor
                            onClicked: dialog.showManualUri = !dialog.showManualUri
                        }
                    }

                    ColumnLayout {
                        visible: dialog.showManualUri
                        Layout.fillWidth: true
                        spacing: 8

                        Text {
                            Layout.fillWidth: true
                            text: qsTr("Paste an omado-mesh://join?... URI, or scan a QR code on screen with 'omarchy capture qr' and paste it here.")
                            color: Theme.subtext
                            font.family: "iA Writer Mono"
                            font.pixelSize: 10
                            wrapMode: Text.WordWrap
                            lineHeight: 1.3
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6

                            Rectangle {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 34
                                radius: 6
                                color: Theme.background
                                border.color: joinUriInput.activeFocus ? Theme.accent : Theme.border
                                border.width: 1

                                TextInput {
                                    id: joinUriInput
                                    anchors.fill: parent
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 10
                                    verticalAlignment: TextInput.AlignVCenter
                                    color: Theme.foreground
                                    font.family: "iA Writer Mono"
                                    font.pixelSize: 11
                                    selectByMouse: true
                                    clip: true

                                    Text {
                                        anchors.verticalCenter: parent.verticalCenter
                                        text: "omado-mesh://join?v=1&..."
                                        color: Theme.subtext
                                        opacity: 0.45
                                        font.family: "iA Writer Mono"
                                        font.pixelSize: 11
                                        visible: joinUriInput.text.length === 0
                                    }
                                }
                            }

                            Rectangle {
                                Layout.preferredHeight: 34
                                Layout.preferredWidth: pasteTxt.implicitWidth + 16
                                radius: 6
                                color: pasteArea.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08) : "transparent"
                                border.color: Theme.border
                                border.width: 1

                                Text {
                                    id: pasteTxt
                                    anchors.centerIn: parent
                                    text: qsTr("Paste")
                                    color: Theme.foreground
                                    font.family: "iA Writer Mono"
                                    font.pixelSize: 11
                                }

                                MouseArea {
                                    id: pasteArea
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        var clip = SyncEngine.readClipboardText().trim()
                                        if (clip !== "") {
                                            joinUriInput.text = clip
                                            dialog.localError = ""
                                        }
                                    }
                                }
                            }
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 34
                            radius: 6
                            color: joinArea.containsMouse
                                   ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.22)
                                   : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
                            border.color: Theme.accent
                            border.width: 1

                            Text {
                                anchors.centerIn: parent
                                text: qsTr("Join Mesh")
                                color: Theme.accent
                                font.family: "iA Writer Mono"
                                font.pixelSize: 12
                                font.bold: true
                            }

                            MouseArea {
                                id: joinArea
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    var uri = joinUriInput.text.trim()
                                    if (uri === "") {
                                        dialog.localError = qsTr("Paste a valid omado-mesh:// URI first.")
                                        return
                                    }
                                    dialog.localError = ""
                                    if (SyncEngine.joinMesh(uri)) {
                                        joinUriInput.text = ""
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // === LINKED VIEW ===
            ColumnLayout {
                visible: SyncEngine.isLinked
                Layout.fillWidth: true
                spacing: 12

                // QR pairing card
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: qrCardCol.implicitHeight + 24
                    radius: 8
                    color: Theme.background
                    border.color: Theme.border
                    border.width: 1

                    ColumnLayout {
                        id: qrCardCol
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 8

                        Text {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            text: qsTr("Add another device (Scan QR)")
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 12
                            font.bold: true
                        }

                        Image {
                            Layout.alignment: Qt.AlignHCenter
                            Layout.preferredWidth: 196
                            Layout.preferredHeight: 196
                            source: SyncEngine.isLinked ? ("image://meshqr/join?v=" + SyncEngine.qrVersion) : ""
                            cache: false
                            fillMode: Image.PreserveAspectFit
                            smooth: false
                        }

                        Text {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            text: qsTr("Group: %1").arg(SyncEngine.meshGroupId.substring(0, 12))
                            textFormat: Text.PlainText
                            color: Theme.subtext
                            font.family: "iA Writer Mono"
                            font.pixelSize: 10
                        }

                        Rectangle {
                            Layout.alignment: Qt.AlignHCenter
                            Layout.preferredHeight: 28
                            Layout.preferredWidth: copyUriTxt.implicitWidth + 20
                            radius: 6
                            color: copyUriArea.containsMouse
                                   ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.22)
                                   : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
                            border.color: Theme.accent
                            border.width: 1

                            Text {
                                id: copyUriTxt
                                anchors.centerIn: parent
                                text: dialog.copiedUri ? qsTr("✓ Copied") : qsTr("Copy pairing URI")
                                color: Theme.accent
                                font.family: "iA Writer Mono"
                                font.pixelSize: 11
                            }

                            MouseArea {
                                id: copyUriArea
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    var uri = SyncEngine.generateJoinUri()
                                    if (uri !== "") {
                                        TaskModel.copyToClipboard(uri)
                                        dialog.copiedUri = true
                                        resetCopyTimer.restart()
                                    }
                                }
                            }
                        }
                    }
                }

                // Known peers list
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 6

                    RowLayout {
                        Layout.fillWidth: true

                        Text {
                            Layout.fillWidth: true
                            text: qsTr("Known peers (%1)").arg(SyncEngine.peers.length)
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 11
                            font.bold: true
                        }

                        Text {
                            text: SyncEngine.discoveryAvailable ? qsTr("mDNS active") : qsTr("mDNS offline")
                            color: SyncEngine.discoveryAvailable ? "#4CAF50" : Theme.subtext
                            font.family: "iA Writer Mono"
                            font.pixelSize: 10
                        }
                    }

                    Text {
                        visible: SyncEngine.peers.length === 0
                        Layout.fillWidth: true
                        text: qsTr("No peers paired yet. Scan the QR code from another OmaDo device on the same LAN.")
                        color: Theme.subtext
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                        wrapMode: Text.WordWrap
                    }

                    Repeater {
                        model: SyncEngine.peers

                        delegate: Rectangle {
                            required property var modelData
                            Layout.fillWidth: true
                            Layout.preferredHeight: 44
                            radius: 6
                            color: Theme.background
                            border.color: modelData.isRevoked ? Theme.error : Theme.border
                            border.width: 1

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 10
                                anchors.rightMargin: 8
                                spacing: 8

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 1

                                    Text {
                                        text: modelData.deviceName + (modelData.isRevoked ? " (" + qsTr("revoked") + ")" : "")
                                        textFormat: Text.PlainText
                                        color: modelData.isRevoked ? Theme.error : Theme.foreground
                                        font.family: "iA Writer Mono"
                                        font.pixelSize: 11
                                        font.bold: true
                                        elide: Text.ElideRight
                                    }

                                    Text {
                                        text: (modelData.deviceType || "peer")
                                              + (modelData.lastSyncAt ? " · " + modelData.lastSyncAt : "")
                                        textFormat: Text.PlainText
                                        color: Theme.subtext
                                        font.family: "iA Writer Mono"
                                        font.pixelSize: 9
                                        elide: Text.ElideRight
                                    }
                                }

                                Rectangle {
                                    Layout.preferredHeight: 24
                                    Layout.preferredWidth: revTxt.implicitWidth + 12
                                    radius: 4
                                    color: modelData.isRevoked
                                           ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.14)
                                           : Qt.rgba(Theme.error.r, Theme.error.g, Theme.error.b, 0.12)

                                    Text {
                                        id: revTxt
                                        anchors.centerIn: parent
                                        text: modelData.isRevoked ? qsTr("Restore") : qsTr("Revoke")
                                        color: modelData.isRevoked ? Theme.accent : Theme.error
                                        font.family: "iA Writer Mono"
                                        font.pixelSize: 10
                                    }

                                    MouseArea {
                                        anchors.fill: parent
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: SyncEngine.revokePeer(modelData.deviceId, !modelData.isRevoked)
                                    }
                                }
                            }
                        }
                    }
                }

                SectionSeparator { Layout.fillWidth: true }

                // Leave mesh with inline confirmation (no native blocking dialog)
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Text {
                        visible: dialog.confirmLeave
                        Layout.fillWidth: true
                        text: qsTr("Disconnect this device from the mesh?")
                        color: Theme.error
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                        wrapMode: Text.WordWrap
                    }

                    Item { visible: !dialog.confirmLeave; Layout.fillWidth: true }

                    Rectangle {
                        visible: dialog.confirmLeave
                        Layout.preferredHeight: 30
                        Layout.preferredWidth: cancelLeaveTxt.implicitWidth + 16
                        radius: 6
                        color: "transparent"
                        border.color: Theme.border
                        border.width: 1

                        Text {
                            id: cancelLeaveTxt
                            anchors.centerIn: parent
                            text: qsTr("Cancel")
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 11
                        }

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: dialog.confirmLeave = false
                        }
                    }

                    Rectangle {
                        Layout.preferredHeight: 30
                        Layout.preferredWidth: leaveTxt.implicitWidth + 18
                        radius: 6
                        color: dialog.confirmLeave
                               ? Theme.error
                               : Qt.rgba(Theme.error.r, Theme.error.g, Theme.error.b, 0.12)

                        Text {
                            id: leaveTxt
                            anchors.centerIn: parent
                            text: dialog.confirmLeave ? qsTr("Confirm leave") : qsTr("Leave mesh")
                            color: dialog.confirmLeave ? Theme.background : Theme.error
                            font.family: "iA Writer Mono"
                            font.pixelSize: 11
                            font.bold: dialog.confirmLeave
                        }

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                if (!dialog.confirmLeave) {
                                    dialog.confirmLeave = true
                                } else {
                                    dialog.confirmLeave = false
                                    SyncEngine.leaveMeshGroup()
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
