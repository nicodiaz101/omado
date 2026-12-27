import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Updater 1.0
import "."

Dialog {
    id: dialog

    readonly property bool isBusy: Updater.state === "checking"
                                   || Updater.state === "downloading"
                                   || Updater.state === "verifying"
                                   || Updater.state === "applying"

    parent: Overlay.overlay
    width: Math.min(500, parent ? parent.width - 40 : 500)
    implicitHeight: contentCol.implicitHeight + 106
    anchors.centerIn: parent
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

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
                name: (Updater.state === "error" || Updater.requiresMajorConfirmation)
                      ? "alert-triangle"
                      : "arrow-down-up"
                size: 18
                color: Updater.state === "error" ? Theme.error : Theme.accent
            }

            Text {
                Layout.fillWidth: true
                text: qsTr("OmaDo Updates")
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

    contentItem: ColumnLayout {
        id: contentCol
        spacing: 12

        // Version & status card
        Rectangle {
            Layout.fillWidth: true
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            Layout.preferredHeight: statusInnerCol.implicitHeight + 28
            radius: 8
            color: Updater.state === "error"
                   ? Qt.rgba(Theme.error.r, Theme.error.g, Theme.error.b, 0.10)
                   : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.08)
            border.color: Updater.state === "error"
                          ? Qt.rgba(Theme.error.r, Theme.error.g, Theme.error.b, 0.65)
                          : (Updater.updateAvailable || Updater.state === "installed_restart_required"
                             ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.65)
                             : Theme.border)
            border.width: 1

            ColumnLayout {
                id: statusInnerCol
                anchors.fill: parent
                anchors.margins: 14
                spacing: 8

                Text {
                    Layout.fillWidth: true
                    text: (Updater.updateAvailable && Updater.latestVersion !== "")
                          ? qsTr("v%1 -> v%2").arg(Updater.currentVersion).arg(Updater.latestVersion)
                          : qsTr("OmaDo v%1").arg(Updater.currentVersion)
                    textFormat: Text.PlainText
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 13
                    font.bold: true
                }

                Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: {
                        switch (Updater.state) {
                        case "checking":
                            return qsTr("Checking for updates...")
                        case "available":
                            return qsTr("A signed update is available.")
                        case "downloading":
                            return qsTr("Downloading update... %1%").arg(Updater.downloadProgress)
                        case "verifying":
                            return qsTr("Verifying Ed25519 signature and SHA-256 checksum...")
                        case "applying":
                            return qsTr("Installing update...")
                        case "installed_restart_required":
                            return qsTr("Update installed. Restart OmaDo to finish.")
                        case "error":
                            return Updater.errorMessage !== ""
                                   ? Updater.errorMessage
                                   : qsTr("Could not complete update check.")
                        default:
                            return qsTr("You are running the latest version.")
                        }
                    }
                    color: Updater.state === "error" ? Theme.error : Theme.subtext
                    font.family: "iA Writer Mono"
                    font.pixelSize: 11
                    wrapMode: Text.WordWrap
                    lineHeight: 1.35
                }

                // Download progress bar
                Rectangle {
                    visible: Updater.state === "downloading"
                             || Updater.state === "verifying"
                             || Updater.state === "applying"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 6
                    radius: 3
                    color: Qt.rgba(Theme.border.r, Theme.border.g, Theme.border.b, 0.5)

                    Rectangle {
                        height: parent.height
                        radius: 3
                        width: (Updater.state === "verifying" || Updater.state === "applying")
                               ? parent.width
                               : Math.max(0, Math.min(1, Updater.downloadProgress / 100.0)) * parent.width
                        color: Theme.accent
                    }
                }
            }
        }

        // Major-version confirmation notice (e.g. 2.x -> 3.0)
        Rectangle {
            visible: Updater.updateAvailable && Updater.requiresMajorConfirmation
            Layout.fillWidth: true
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            Layout.preferredHeight: majorInnerCol.implicitHeight + 24
            radius: 8
            color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
            border.color: Theme.accent
            border.width: 1

            ColumnLayout {
                id: majorInnerCol
                anchors.fill: parent
                anchors.margins: 12
                spacing: 6

                Text {
                    Layout.fillWidth: true
                    text: qsTr("Major version upgrade — confirmation required")
                    color: Theme.accent
                    font.family: "iA Writer Mono"
                    font.pixelSize: 11
                    font.bold: true
                    wrapMode: Text.WordWrap
                }

                Text {
                    Layout.fillWidth: true
                    text: qsTr("This release changes the major version and may include breaking changes or data migrations. Review the release notes before installing.")
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 11
                    wrapMode: Text.WordWrap
                    lineHeight: 1.3
                }
            }
        }

        // Dev build safety notice
        Text {
            visible: Updater.installKind === "dev"
            Layout.fillWidth: true
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            text: qsTr("Development build detected. Automatic binary replacement is disabled.")
            color: Theme.subtext
            font.family: "iA Writer Mono"
            font.pixelSize: 10
            wrapMode: Text.WordWrap
        }

        // Update channel selector (LTSC 2.x vs Latest)
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            spacing: 8

            Text {
                Layout.fillWidth: true
                text: qsTr("Update channel")
                color: Theme.foreground
                font.family: "iA Writer Mono"
                font.pixelSize: 11
            }

            Row {
                spacing: 6

                Repeater {
                    model: [
                        { id: "ltsc", label: qsTr("LTSC (2.x)") },
                        { id: "latest", label: qsTr("Latest (v3+)") }
                    ]

                    delegate: Rectangle {
                        required property var modelData
                        readonly property bool active: Updater.channel === modelData.id
                        height: 26
                        width: chLabel.implicitWidth + 16
                        radius: 6
                        color: active
                               ? Theme.accent
                               : (chArea.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08) : "transparent")
                        border.color: active ? Theme.accent : Theme.border
                        border.width: 1

                        Text {
                            id: chLabel
                            anchors.centerIn: parent
                            text: modelData.label
                            textFormat: Text.PlainText
                            color: active ? Theme.background : Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 10
                            font.bold: active
                        }

                        MouseArea {
                            id: chArea
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: !dialog.isBusy
                            cursorShape: dialog.isBusy ? Qt.ArrowCursor : Qt.PointingHandCursor
                            onClicked: {
                                if (Updater.channel !== modelData.id) {
                                    Updater.channel = modelData.id
                                    Updater.checkForUpdates(true)
                                }
                            }
                        }
                    }
                }
            }
        }

        // Auto-check toggle
        Rectangle {
            Layout.fillWidth: true
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            Layout.preferredHeight: 34
            radius: 6
            color: autoCheckArea.containsMouse
                   ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.05)
                   : "transparent"

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                spacing: 10

                Rectangle {
                    Layout.preferredWidth: 16
                    Layout.preferredHeight: 16
                    radius: 4
                    color: Updater.autoCheckEnabled ? Theme.accent : "transparent"
                    border.color: Updater.autoCheckEnabled ? Theme.accent : Theme.border
                    border.width: 1

                    Text {
                        anchors.centerIn: parent
                        visible: Updater.autoCheckEnabled
                        text: "✓"
                        color: Theme.background
                        font.pixelSize: 10
                        font.bold: true
                    }
                }

                Text {
                    Layout.fillWidth: true
                    text: qsTr("Check for updates automatically")
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 11
                }
            }

            MouseArea {
                id: autoCheckArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: Updater.autoCheckEnabled = !Updater.autoCheckEnabled
            }
        }

        // Action buttons
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            Layout.topMargin: 2
            spacing: 8

            // Release notes link button
            Rectangle {
                visible: Updater.releaseNotesUrl !== ""
                Layout.preferredHeight: 34
                Layout.preferredWidth: notesText.implicitWidth + 20
                radius: 6
                color: notesArea.containsMouse
                       ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08)
                       : "transparent"
                border.color: Theme.border
                border.width: 1

                Text {
                    id: notesText
                    anchors.centerIn: parent
                    text: qsTr("Release notes")
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 11
                }

                MouseArea {
                    id: notesArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: Updater.openReleaseNotes()
                }
            }

            Item { Layout.fillWidth: true }

            // Check now secondary button
            Rectangle {
                visible: !dialog.isBusy && Updater.state !== "installed_restart_required"
                Layout.preferredHeight: 34
                Layout.preferredWidth: Math.max(92, checkText.implicitWidth + 20)
                radius: 6
                color: checkArea.containsMouse
                       ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08)
                       : "transparent"
                border.color: Theme.border
                border.width: 1

                Text {
                    id: checkText
                    anchors.centerIn: parent
                    text: qsTr("Check now")
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 11
                }

                MouseArea {
                    id: checkArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: Updater.checkForUpdates(true)
                }
            }

            // Primary action button
            Rectangle {
                Layout.preferredHeight: 34
                Layout.preferredWidth: Math.max(96, primaryText.implicitWidth + 24)
                radius: 6
                opacity: dialog.isBusy ? 0.55 : 1.0
                color: primaryArea.containsMouse && !dialog.isBusy
                       ? Qt.darker(Theme.accent, 1.1)
                       : Theme.accent

                Text {
                    id: primaryText
                    anchors.centerIn: parent
                    textFormat: Text.PlainText
                    text: {
                        if (Updater.state === "installed_restart_required") {
                            return qsTr("Restart OmaDo")
                        }
                        if (Updater.updateAvailable && Updater.installKind !== "dev" && !dialog.isBusy) {
                            return qsTr("Update now")
                        }
                        return qsTr("Close")
                    }
                    color: Theme.background
                    font.family: "iA Writer Mono"
                    font.pixelSize: 11
                    font.bold: true
                }

                MouseArea {
                    id: primaryArea
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: !dialog.isBusy
                    cursorShape: dialog.isBusy ? Qt.ArrowCursor : Qt.PointingHandCursor
                    onClicked: {
                        if (Updater.state === "installed_restart_required") {
                            Updater.restartApp()
                        } else if (Updater.updateAvailable && Updater.installKind !== "dev") {
                            Updater.downloadAndApply()
                        } else {
                            dialog.close()
                        }
                    }
                }
            }
        }
    }
}
