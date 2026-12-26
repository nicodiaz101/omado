import QtQuick
import QtQuick.Controls
import OmaDo.Theme 1.0
import OmaDo.Models 1.0
import "."

Flow {
    id: root
    property var entities: []
    property int maxVisible: 0 // 0 = show all
    property int chipHeight: 18
    property int maxChipWidth: 220

    readonly property var visibleEntities: {
        if (!root.entities || root.entities.length === 0) return []
        if (root.maxVisible > 0 && root.entities.length > root.maxVisible) {
            return root.entities.slice(0, root.maxVisible)
        }
        return root.entities
    }
    readonly property int overflowCount: {
        if (!root.entities || root.maxVisible <= 0) return 0
        return Math.max(0, root.entities.length - root.maxVisible)
    }

    spacing: 4
    visible: Boolean(root.entities && root.entities.length > 0)

    Repeater {
        model: root.visibleEntities

        delegate: Rectangle {
            id: chip
            required property var modelData
            property bool copied: false

            height: root.chipHeight
            width: Math.min(root.maxChipWidth, chipRow.implicitWidth + 12)
            radius: root.chipHeight / 2
            color: chip.copied
                   ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.24)
                   : (copyArea.containsMouse
                      ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.18)
                      : Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.06))
            border.color: (chip.copied || modelData.canOpen)
                          ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.5)
                          : Theme.border
            border.width: 1

            Timer {
                id: resetCopyTimer
                interval: 1400
                onTriggered: chip.copied = false
            }

            Row {
                id: chipRow
                anchors.centerIn: parent
                spacing: 4

                AppIcon {
                    name: chip.copied ? "copy" : (modelData.iconName || "copy")
                    size: Math.max(9, root.chipHeight - 8)
                    color: (chip.copied || modelData.canOpen) ? Theme.accent : Theme.subtext
                    anchors.verticalCenter: parent.verticalCenter
                }

                Text {
                    text: chip.copied ? qsTr("✓ Copied") : (modelData.displayText || modelData.value || "")
                    textFormat: Text.PlainText
                    color: (chip.copied || modelData.canOpen) ? Theme.accent : Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: root.chipHeight >= 22 ? 10 : 9
                    elide: Text.ElideRight
                    width: Math.min(root.maxChipWidth - (modelData.canOpen ? 46 : 30), implicitWidth)
                    anchors.verticalCenter: parent.verticalCenter
                }

                Text {
                    visible: Boolean(modelData.canOpen === true)
                    text: "↗"
                    textFormat: Text.PlainText
                    color: Theme.accent
                    font.family: "iA Writer Mono"
                    font.pixelSize: root.chipHeight >= 22 ? 10 : 9
                    anchors.verticalCenter: parent.verticalCenter

                    MouseArea {
                        anchors.fill: parent
                        anchors.margins: -3
                        cursorShape: Qt.PointingHandCursor
                        onClicked: (mouse) => {
                            mouse.accepted = true
                            TaskModel.openExternalUrl(modelData.value || "")
                        }
                    }
                }
            }

            MouseArea {
                id: copyArea
                anchors.fill: parent
                anchors.rightMargin: modelData.canOpen ? 16 : 0
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: (mouse) => {
                    mouse.accepted = true
                    TaskModel.copyToClipboard(modelData.value || "")
                    chip.copied = true
                    resetCopyTimer.restart()
                }
            }

            ToolTip {
                id: chipTip
                visible: copyArea.containsMouse && !chip.copied
                delay: 350
                text: modelData.value || ""
                contentItem: Text {
                    text: chipTip.text
                    textFormat: Text.PlainText
                    font.family: "iA Writer Mono"
                    font.pixelSize: 10
                    color: Theme.foreground
                }
                background: Rectangle {
                    color: Theme.surface
                    border.color: Theme.border
                    border.width: 1
                    radius: 4
                }
            }
        }
    }

    Rectangle {
        visible: root.overflowCount > 0
        height: root.chipHeight
        width: overflowTxt.implicitWidth + 10
        radius: root.chipHeight / 2
        color: Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.06)
        border.color: Theme.border
        border.width: 1

        Text {
            id: overflowTxt
            anchors.centerIn: parent
            text: "+" + root.overflowCount
            textFormat: Text.PlainText
            color: Theme.subtext
            font.family: "iA Writer Mono"
            font.pixelSize: 9
        }
    }
}
