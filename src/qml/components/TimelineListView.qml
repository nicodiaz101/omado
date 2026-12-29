import QtQuick
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Models 1.0
import OmaDo.Weather 1.0
import "."

ListView {
    id: root
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    spacing: 0
    model: TimelineModel

    delegate: Item {
        id: rowItem
        width: root.width

        required property string entryKind
        required property string entryId
        required property string dayIso
        required property string dayLabel
        required property string timeSlotLabel
        required property string endTimeLabel
        required property bool isAllDay
        required property string title
        required property string subtitleOrLocation
        required property string calendarName
        required property string calendarColor
        required property bool isCompleted
        required property string importance
        required property string snoozedUntilLabel
        required property var remindersSummary
        required property var smartEntities
        required property var weatherSummary
        required property string meetingUrl
        required property string location
        required property bool hasSteps
        required property int stepsCount
        required property int completedStepsCount
        required property string recurrence
        required property bool isOverdue

        height: {
            if (rowItem.entryKind === "day_header") return 34
            if (rowItem.entryKind === "now_marker") return 24
            if (rowItem.entryKind === "calendar_event") return eventLoader.height
            return taskLoader.height
        }

        // Day header with optional daily weather summary
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            visible: rowItem.entryKind === "day_header"
            spacing: 8

            Text {
                Layout.fillWidth: true
                text: rowItem.dayLabel
                textFormat: Text.PlainText
                color: Theme.subtext
                font.family: "iA Writer Mono"
                font.pixelSize: 11
                font.bold: true
                elide: Text.ElideRight
            }

            Row {
                visible: Boolean(Weather.enabled && rowItem.weatherSummary && rowItem.weatherSummary.available === true)
                spacing: 5
                Layout.alignment: Qt.AlignVCenter

                AppIcon {
                    name: (rowItem.weatherSummary && rowItem.weatherSummary.iconName)
                          ? rowItem.weatherSummary.iconName
                          : "weather-cloud"
                    size: 13
                    color: Theme.accent
                    anchors.verticalCenter: parent.verticalCenter
                }

                Text {
                    text: {
                        if (!rowItem.weatherSummary || !rowItem.weatherSummary.available) return ""
                        var unit = rowItem.weatherSummary.unit || "°C"
                        var cur = rowItem.weatherSummary.tempCurrent
                        var hi = rowItem.weatherSummary.tempMax
                        var lo = rowItem.weatherSummary.tempMin
                        if (rowItem.weatherSummary.isToday) {
                            return cur + unit + " (" + hi + "° / " + lo + "°)"
                        }
                        return hi + "° / " + lo + "°"
                    }
                    textFormat: Text.PlainText
                    color: Theme.subtext
                    font.family: "iA Writer Mono"
                    font.pixelSize: 10
                    anchors.verticalCenter: parent.verticalCenter
                }
            }
        }

        // "Now" marker
        Item {
            anchors.fill: parent
            visible: rowItem.entryKind === "now_marker"

            Text {
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                width: 56
                horizontalAlignment: Text.AlignRight
                text: rowItem.timeSlotLabel
                textFormat: Text.PlainText
                color: Theme.accent
                font.family: "iA Writer Mono"
                font.pixelSize: 10
                font.bold: true
            }

            Rectangle {
                anchors.left: parent.left
                anchors.leftMargin: 64
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                width: 1.5
                color: Theme.border
                opacity: 0.75
            }

            Rectangle {
                anchors.left: parent.left
                anchors.leftMargin: 60.75
                anchors.verticalCenter: parent.verticalCenter
                width: 8
                height: 8
                radius: 4
                color: Theme.accent
            }

            Rectangle {
                anchors.left: parent.left
                anchors.leftMargin: 72
                anchors.right: nowBadge.left
                anchors.rightMargin: 6
                anchors.verticalCenter: parent.verticalCenter
                height: 1
                color: Theme.accent
            }

            Text {
                id: nowBadge
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("NOW")
                textFormat: Text.PlainText
                color: Theme.accent
                font.family: "iA Writer Mono"
                font.pixelSize: 9
                font.bold: true
            }
        }

        // Calendar Event Delegate
        Loader {
            id: eventLoader
            active: rowItem.entryKind === "calendar_event"
            anchors.left: parent.left
            anchors.right: parent.right
            height: item ? (item as Item).implicitHeight : 0
            sourceComponent: Component {
                TimelineEventDelegate {
                    entryId: rowItem.entryId
                    timeSlotLabel: rowItem.timeSlotLabel
                    endTimeLabel: rowItem.endTimeLabel
                    isAllDay: rowItem.isAllDay
                    title: rowItem.title
                    subtitleOrLocation: rowItem.subtitleOrLocation
                    calendarName: rowItem.calendarName
                    calendarColor: rowItem.calendarColor
                    meetingUrl: rowItem.meetingUrl
                    location: rowItem.location
                }
            }
        }

        // Task Delegate
        Loader {
            id: taskLoader
            active: rowItem.entryKind === "task"
            anchors.left: parent.left
            anchors.right: parent.right
            height: item ? (item as Item).implicitHeight : 0
            sourceComponent: Component {
                TimelineTaskDelegate {
                    entryId: rowItem.entryId
                    timeSlotLabel: rowItem.timeSlotLabel
                    isAllDay: rowItem.isAllDay
                    title: rowItem.title
                    isCompleted: rowItem.isCompleted
                    importance: rowItem.importance
                    snoozedUntilLabel: rowItem.snoozedUntilLabel
                    remindersSummary: rowItem.remindersSummary
                    smartEntities: rowItem.smartEntities
                    hasSteps: rowItem.hasSteps
                    stepsCount: rowItem.stepsCount
                    completedStepsCount: rowItem.completedStepsCount
                    recurrence: rowItem.recurrence
                    isOverdue: rowItem.isOverdue
                }
            }
        }
    }

    footer: Item {
        width: root.width
        height: (!TimelineModel.loading && TimelineModel.taskCount === 0 && TimelineModel.eventCount === 0) ? 100 : 12

        Column {
            anchors.centerIn: parent
            spacing: 6
            visible: !TimelineModel.loading && TimelineModel.taskCount === 0 && TimelineModel.eventCount === 0

            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("No pending tasks")
                color: Theme.foreground
                opacity: 0.4
                font.family: "iA Writer Mono"
                font.pixelSize: 13
            }

            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Type below or press N to create one")
                color: Theme.foreground
                opacity: 0.25
                font.family: "iA Writer Mono"
                font.pixelSize: 11
            }
        }
    }
}
