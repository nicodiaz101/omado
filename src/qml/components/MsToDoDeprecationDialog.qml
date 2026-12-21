import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Auth 1.0
import "."

Dialog {
    id: dialog

    // "startup" = first launch post-update notice; "login" = Microsoft To Do sign-in warning screen
    property string mode: "startup"

    parent: Overlay.overlay
    width: Math.min(500, parent ? parent.width - 40 : 500)
    implicitHeight: contentCol.implicitHeight + 106
    anchors.centerIn: parent
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    onClosed: {
        if (dialog.mode === "startup") {
            AuthManager.dismissMsToDoDeprecationNotice()
        }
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
                name: "alert-triangle"
                size: 18
                color: dialog.mode === "login" ? Theme.error : Theme.accent
            }

            Text {
                Layout.fillWidth: true
                text: dialog.mode === "login"
                      ? qsTr("Sign in with Microsoft To Do")
                      : qsTr("Important Update Notice")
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
        spacing: 14

        // Prominent deprecation warning card
        Rectangle {
            Layout.fillWidth: true
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            implicitHeight: warningInnerCol.implicitHeight + 28
            radius: 8
            color: dialog.mode === "login"
                   ? Qt.rgba(Theme.error.r, Theme.error.g, Theme.error.b, 0.10)
                   : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.10)
            border.color: dialog.mode === "login"
                          ? Qt.rgba(Theme.error.r, Theme.error.g, Theme.error.b, 0.65)
                          : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.65)
            border.width: 1

            ColumnLayout {
                id: warningInnerCol
                anchors.fill: parent
                anchors.margins: 14
                spacing: 10

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    AppIcon {
                        name: "alert-triangle"
                        size: 15
                        color: dialog.mode === "login" ? Theme.error : Theme.accent
                    }

                    Text {
                        Layout.fillWidth: true
                        text: qsTr("Deprecation Warning — July 2027")
                        color: dialog.mode === "login" ? Theme.error : Theme.accent
                        font.family: "iA Writer Mono"
                        font.pixelSize: 12
                        font.bold: true
                        wrapMode: Text.WordWrap
                    }
                }

                Text {
                    Layout.fillWidth: true
                    text: qsTr("Microsoft To Do synchronization will be discontinued in the next major OmaDo update, as Microsoft To Do will be completely shut down starting July 2027.")
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                    lineHeight: 1.35
                }

                Text {
                    Layout.fillWidth: true
                    text: qsTr("We are actively working on our own native OmaDo sync engine to provide a faster, private, and seamless multi-device experience. All your local tasks remain safe on your device.")
                    color: Theme.foreground
                    opacity: 0.85
                    font.family: "iA Writer Mono"
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                    lineHeight: 1.35
                }
            }
        }

        // Extra sign-in context in login mode
        Text {
            visible: dialog.mode === "login"
            Layout.fillWidth: true
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            text: qsTr("You can still sign in during OmaDo v2.0.2 to sync your current lists and tasks through your web browser.")
            color: Theme.subtext
            font.family: "iA Writer Mono"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
            lineHeight: 1.3
        }

        // Action Buttons
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 6
            Layout.rightMargin: 6
            Layout.topMargin: 2
            spacing: 10

            Item { Layout.fillWidth: true }

            // Cancel button (login mode only)
            Rectangle {
                visible: dialog.mode === "login"
                implicitHeight: 34
                implicitWidth: Math.max(92, cancelText.implicitWidth + 24)
                radius: 6
                color: cancelArea.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08) : "transparent"
                border.color: Theme.border
                border.width: 1

                Text {
                    id: cancelText
                    anchors.centerIn: parent
                    text: qsTr("Cancel")
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 12
                }

                MouseArea {
                    id: cancelArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: dialog.close()
                }
            }

            // Primary action button: "Understood" (startup) or "Continue with Microsoft" (login)
            Rectangle {
                implicitHeight: 34
                implicitWidth: Math.max(120, primaryText.implicitWidth + 28)
                radius: 6
                color: primaryArea.containsMouse ? Qt.darker(Theme.accent, 1.1) : Theme.accent

                Text {
                    id: primaryText
                    anchors.centerIn: parent
                    text: dialog.mode === "login" ? qsTr("Continue with Microsoft") : qsTr("Understood")
                    color: Theme.background
                    font.family: "iA Writer Mono"
                    font.pixelSize: 12
                    font.bold: true
                }

                MouseArea {
                    id: primaryArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        AuthManager.dismissMsToDoDeprecationNotice()
                        dialog.close()
                        if (dialog.mode === "login") {
                            AuthManager.startLogin()
                        }
                    }
                }
            }
        }
    }
}
