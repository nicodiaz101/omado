import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Settings 1.0
import OmaDo.Weather 1.0
import OmaDo.Updater 1.0
import "."

Dialog {
    id: dialog
    parent: Overlay.overlay
    width: Math.min(460, parent ? parent.width - 40 : 460)
    implicitHeight: Math.min(580, contentCol.implicitHeight + 92)
    anchors.centerIn: parent
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    signal openMeshRequested()
    signal openUpdatesRequested()

    onOpened: {
        Settings.reload()
        morningTimeInput.text = Settings.planningMorningTime
        eveningTimeInput.text = Settings.planningEveningTime
    }

    function commitTimeSetting(key, rawValue) {
        var trimmed = rawValue.trim()
        if (/^([01]\d|2[0-3]):([0-5]\d)$/.test(trimmed)) {
            Settings.setSetting(key, trimmed)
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
                name: "settings"
                size: 18
                color: Theme.accent
            }

            Text {
                Layout.fillWidth: true
                text: qsTr("Settings")
                color: Theme.foreground
                font.family: "iA Writer Mono"
                font.pixelSize: 14
                font.bold: true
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

            // === Section 1: Daily Planning Reminders ===
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8

                Text {
                    text: qsTr("Daily Planning Reminders")
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 12
                    font.bold: true
                }

                // Morning toggle + time
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    Rectangle {
                        Layout.preferredWidth: 16
                        Layout.preferredHeight: 16
                        radius: 4
                        color: Settings.planningMorningEnabled ? Theme.accent : "transparent"
                        border.color: Settings.planningMorningEnabled ? Theme.accent : Theme.border
                        border.width: 1

                        Text {
                            anchors.centerIn: parent
                            visible: Settings.planningMorningEnabled
                            text: "✓"
                            color: Theme.background
                            font.pixelSize: 10
                            font.bold: true
                        }

                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -4
                            cursorShape: Qt.PointingHandCursor
                            onClicked: Settings.setSetting("planning_morning_enabled", Settings.planningMorningEnabled ? "false" : "true")
                        }
                    }

                    Text {
                        Layout.fillWidth: true
                        text: qsTr("Morning planning")
                        color: Theme.foreground
                        font.family: "iA Writer Mono"
                        font.pixelSize: 11
                    }

                    Rectangle {
                        Layout.preferredWidth: 68
                        Layout.preferredHeight: 28
                        radius: 5
                        color: Theme.background
                        border.color: morningTimeInput.activeFocus ? Theme.accent : Theme.border
                        border.width: 1
                        opacity: Settings.planningMorningEnabled ? 1.0 : 0.5

                        TextInput {
                            id: morningTimeInput
                            anchors.fill: parent
                            horizontalAlignment: TextInput.AlignHCenter
                            verticalAlignment: TextInput.AlignVCenter
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 11
                            maximumLength: 5
                            selectByMouse: true
                            text: Settings.planningMorningTime
                            onEditingFinished: dialog.commitTimeSetting("planning_morning_time", text)
                            onAccepted: dialog.commitTimeSetting("planning_morning_time", text)
                        }
                    }
                }

                // Evening toggle + time
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    Rectangle {
                        Layout.preferredWidth: 16
                        Layout.preferredHeight: 16
                        radius: 4
                        color: Settings.planningEveningEnabled ? Theme.accent : "transparent"
                        border.color: Settings.planningEveningEnabled ? Theme.accent : Theme.border
                        border.width: 1

                        Text {
                            anchors.centerIn: parent
                            visible: Settings.planningEveningEnabled
                            text: "✓"
                            color: Theme.background
                            font.pixelSize: 10
                            font.bold: true
                        }

                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -4
                            cursorShape: Qt.PointingHandCursor
                            onClicked: Settings.setSetting("planning_evening_enabled", Settings.planningEveningEnabled ? "false" : "true")
                        }
                    }

                    Text {
                        Layout.fillWidth: true
                        text: qsTr("Evening review")
                        color: Theme.foreground
                        font.family: "iA Writer Mono"
                        font.pixelSize: 11
                    }

                    Rectangle {
                        Layout.preferredWidth: 68
                        Layout.preferredHeight: 28
                        radius: 5
                        color: Theme.background
                        border.color: eveningTimeInput.activeFocus ? Theme.accent : Theme.border
                        border.width: 1
                        opacity: Settings.planningEveningEnabled ? 1.0 : 0.5

                        TextInput {
                            id: eveningTimeInput
                            anchors.fill: parent
                            horizontalAlignment: TextInput.AlignHCenter
                            verticalAlignment: TextInput.AlignVCenter
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 11
                            maximumLength: 5
                            selectByMouse: true
                            text: Settings.planningEveningTime
                            onEditingFinished: dialog.commitTimeSetting("planning_evening_time", text)
                            onAccepted: dialog.commitTimeSetting("planning_evening_time", text)
                        }
                    }
                }
            }

            SectionSeparator { Layout.fillWidth: true }

            // === Section 2: Weather ===
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8

                Text {
                    text: qsTr("Weather")
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 12
                    font.bold: true
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    Rectangle {
                        Layout.preferredWidth: 16
                        Layout.preferredHeight: 16
                        radius: 4
                        color: Weather.enabled ? Theme.accent : "transparent"
                        border.color: Weather.enabled ? Theme.accent : Theme.border
                        border.width: 1

                        Text {
                            anchors.centerIn: parent
                            visible: Weather.enabled
                            text: "✓"
                            color: Theme.background
                            font.pixelSize: 10
                            font.bold: true
                        }

                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -4
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                var next = !Weather.enabled
                                Weather.enabled = next
                                Settings.setSetting("weather_enabled", next ? "true" : "false")
                            }
                        }
                    }

                    Text {
                        Layout.fillWidth: true
                        text: qsTr("Show weather in My Day and Timeline")
                        color: Theme.foreground
                        font.family: "iA Writer Mono"
                        font.pixelSize: 11
                    }
                }

                // Unit selector: Auto / °C / °F
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Text {
                        Layout.fillWidth: true
                        text: qsTr("Units")
                        color: Theme.subtext
                        font.family: "iA Writer Mono"
                        font.pixelSize: 11
                    }

                    Repeater {
                        model: [
                            { id: "auto", label: qsTr("Auto") },
                            { id: "c", label: "°C" },
                            { id: "f", label: "°F" }
                        ]

                        delegate: Rectangle {
                            required property var modelData
                            readonly property bool active: Weather.unitPreference === modelData.id
                            Layout.preferredHeight: 26
                            Layout.preferredWidth: Math.max(44, unitLbl.implicitWidth + 16)
                            radius: 5
                            color: active
                                   ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.18)
                                   : "transparent"
                            border.color: active ? Theme.accent : Theme.border
                            border.width: 1

                            Text {
                                id: unitLbl
                                anchors.centerIn: parent
                                text: modelData.label
                                color: active ? Theme.accent : Theme.foreground
                                font.family: "iA Writer Mono"
                                font.pixelSize: 11
                                font.bold: active
                            }

                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    Weather.unitPreference = modelData.id
                                    Settings.setSetting("weather_unit", modelData.id)
                                }
                            }
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: Weather.enabled

                    Text {
                        Layout.fillWidth: true
                        text: Weather.available
                              ? (Weather.locationName !== "" ? Weather.locationName : qsTr("Current location")) + " · " + Weather.tempCurrent + Weather.effectiveUnit
                              : qsTr("Weather data unavailable offline")
                        textFormat: Text.PlainText
                        color: Theme.subtext
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                        elide: Text.ElideRight
                    }

                    Rectangle {
                        Layout.preferredHeight: 24
                        Layout.preferredWidth: refreshWTxt.implicitWidth + 14
                        radius: 4
                        color: "transparent"
                        border.color: Theme.border
                        border.width: 1

                        Text {
                            id: refreshWTxt
                            anchors.centerIn: parent
                            text: qsTr("Refresh")
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 10
                        }

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: Weather.refresh(true)
                        }
                    }
                }
            }

            SectionSeparator { Layout.fillWidth: true }

            // === Section 3: Mesh & Updates ===
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8

                Text {
                    text: qsTr("Updates & Sync")
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 12
                    font.bold: true
                }

                RowLayout {
                    Layout.fillWidth: true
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

                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -4
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                var next = !Updater.autoCheckEnabled
                                Updater.autoCheckEnabled = next
                                Settings.setSetting("autoupdate_enabled", next ? "true" : "false")
                            }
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

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 32
                        radius: 6
                        color: meshBtnArea.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08) : "transparent"
                        border.color: Theme.border
                        border.width: 1

                        Text {
                            anchors.centerIn: parent
                            text: qsTr("Manage P2P Mesh")
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 11
                        }

                        MouseArea {
                            id: meshBtnArea
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                dialog.close()
                                dialog.openMeshRequested()
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 32
                        radius: 6
                        color: updBtnArea.containsMouse
                               ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.22)
                               : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
                        border.color: Theme.accent
                        border.width: 1

                        Text {
                            anchors.centerIn: parent
                            text: Updater.updateAvailable
                                  ? qsTr("Update to v%1").arg(Updater.latestVersion)
                                  : qsTr("Check for updates")
                            textFormat: Text.PlainText
                            color: Theme.accent
                            font.family: "iA Writer Mono"
                            font.pixelSize: 11
                        }

                        MouseArea {
                            id: updBtnArea
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                dialog.close()
                                dialog.openUpdatesRequested()
                            }
                        }
                    }
                }
            }
        }
    }
}
