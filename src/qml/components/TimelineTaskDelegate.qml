import QtQuick
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Models 1.0
import "."

Item {
    id: root

    property string entryId: ""
    property string timeSlotLabel: ""
    property bool isAllDay: false
    property string title: ""
    property bool isCompleted: false
    property string importance: "normal"
    property string snoozedUntilLabel: ""
    property var remindersSummary: []
    property var smartEntities: []
    property bool hasSteps: false
    property int stepsCount: 0
    property int completedStepsCount: 0
    property string recurrence: "none"
    property bool isOverdue: false

    readonly property bool isSelected: TaskModel.selectedTask && TaskModel.selectedTask.id === root.entryId
    readonly property bool isHighImportance: root.importance === "high"
    readonly property bool hasBadges: root.hasSteps
                                      || (root.remindersSummary && root.remindersSummary.length > 0)
                                      || root.snoozedUntilLabel !== ""
                                      || (root.recurrence !== "" && root.recurrence !== "none")

    implicitHeight: Math.max(40, taskCol.implicitHeight + 16)

    // Time column
    Text {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.topMargin: 12
        width: 56
        horizontalAlignment: Text.AlignRight
        text: root.isAllDay ? qsTr("No time") : root.timeSlotLabel
        textFormat: Text.PlainText
        color: root.isOverdue ? Theme.error : Theme.subtext
        font.family: "iA Writer Mono"
        font.pixelSize: 10
        elide: Text.ElideRight
    }

    // Vertical timeline axis line
    Rectangle {
        anchors.left: parent.left
        anchors.leftMargin: 64
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 1.5
        color: Theme.border
        opacity: 0.75
    }

    // Hollow node on axis
    Rectangle {
        anchors.left: parent.left
        anchors.leftMargin: 60.75
        y: 14
        width: 8
        height: 8
        radius: 4
        color: root.isCompleted ? Theme.border : Theme.background
        border.color: root.isCompleted ? Theme.border : (root.isOverdue ? Theme.error : Theme.accent)
        border.width: 1.5
    }

    // Task card
    Rectangle {
        anchors.left: parent.left
        anchors.leftMargin: 78
        anchors.right: parent.right
        anchors.rightMargin: 4
        anchors.top: parent.top
        anchors.topMargin: 2
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 2
        radius: 5
        color: root.isSelected
               ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.10)
               : (cardArea.containsMouse
                  ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.04)
                  : "transparent")

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            spacing: 10

            // CheckCircle 18px
            Item {
                Layout.preferredWidth: 24
                Layout.preferredHeight: 24

                CheckCircle {
                    anchors.centerIn: parent
                    checked: root.isCompleted
                    size: 18
                }

                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: TaskModel.toggleTaskCompletionById(root.entryId)
                }
            }

            ColumnLayout {
                id: taskCol
                Layout.fillWidth: true
                spacing: 3

                Text {
                    Layout.fillWidth: true
                    text: root.title
                    textFormat: Text.PlainText
                    color: root.isCompleted ? Theme.border : Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 13
                    font.strikeout: root.isCompleted
                    elide: Text.ElideRight
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: 6
                    visible: root.hasBadges

                    // Steps chip
                    Row {
                        spacing: 3
                        visible: root.hasSteps

                        AppIcon {
                            name: "steps"
                            size: 11
                            color: Theme.subtext
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        Text {
                            text: root.completedStepsCount + "/" + root.stepsCount
                            textFormat: Text.PlainText
                            color: Theme.subtext
                            font.family: "iA Writer Mono"
                            font.pixelSize: 10
                            anchors.verticalCenter: parent.verticalCenter
                        }
                    }

                    // Reminder summary chips
                    Repeater {
                        model: root.remindersSummary || []

                        delegate: Rectangle {
                            required property string modelData
                            height: 17
                            width: remRow.implicitWidth + 10
                            radius: 8.5
                            color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)

                            Row {
                                id: remRow
                                anchors.centerIn: parent
                                spacing: 3

                                AppIcon {
                                    name: "alarm"
                                    size: 10
                                    color: Theme.accent
                                    anchors.verticalCenter: parent.verticalCenter
                                }

                                Text {
                                    text: modelData
                                    textFormat: Text.PlainText
                                    color: Theme.accent
                                    font.family: "iA Writer Mono"
                                    font.pixelSize: 9
                                    anchors.verticalCenter: parent.verticalCenter
                                }
                            }
                        }
                    }

                    // Active snooze chip (does NOT alter due_at position)
                    Rectangle {
                        visible: root.snoozedUntilLabel !== ""
                        height: 17
                        width: snzRow.implicitWidth + 10
                        radius: 8.5
                        color: Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08)
                        border.color: Theme.border
                        border.width: 1

                        Row {
                            id: snzRow
                            anchors.centerIn: parent
                            spacing: 3

                            AppIcon {
                                name: "alarm"
                                size: 10
                                color: Theme.subtext
                                anchors.verticalCenter: parent.verticalCenter
                            }

                            Text {
                                text: qsTr("Snoozed %1").arg(root.snoozedUntilLabel)
                                textFormat: Text.PlainText
                                color: Theme.subtext
                                font.family: "iA Writer Mono"
                                font.pixelSize: 9
                                anchors.verticalCenter: parent.verticalCenter
                            }
                        }
                    }

                    // Recurrence icon
                    AppIcon {
                        visible: root.recurrence !== "" && root.recurrence !== "none"
                        name: "repeat"
                        size: 11
                        color: Theme.subtext
                    }
                }

                // Copyable smart entity chips (max 2 + "+N")
                SmartEntityChips {
                    Layout.fillWidth: true
                    entities: root.smartEntities || []
                    maxVisible: 2
                    chipHeight: 18
                    maxChipWidth: 190
                }
            }

            // Star / Importance button
            Item {
                Layout.preferredWidth: 24
                Layout.preferredHeight: 24

                AppIcon {
                    anchors.centerIn: parent
                    name: root.isHighImportance ? "star-filled" : "star"
                    size: 16
                    color: root.isHighImportance ? Theme.accent : Theme.border
                    opacity: root.isHighImportance ? 1.0 : (starArea.containsMouse ? 0.8 : 0.3)
                }

                MouseArea {
                    id: starArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: TaskModel.toggleTaskImportanceById(root.entryId)
                }
            }
        }

        MouseArea {
            id: cardArea
            anchors.fill: parent
            hoverEnabled: true
            z: -1
            cursorShape: Qt.PointingHandCursor
            onClicked: TaskModel.selectTaskById(root.entryId)
        }
    }
}
