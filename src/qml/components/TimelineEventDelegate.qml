import QtQuick
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Models 1.0

Item {
    id: root

    property string entryId: ""
    property string timeSlotLabel: ""
    property string endTimeLabel: ""
    property bool isAllDay: false
    property string title: ""
    property string subtitleOrLocation: ""
    property string calendarName: ""
    property string calendarColor: ""
    property string meetingUrl: ""
    property string location: ""

    property bool copiedMeeting: false
    property bool copiedLocation: false

    implicitHeight: Math.max(38, cardCol.implicitHeight + 16)

    function relativeLuminance(c) {
        return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b
    }

    function resolvedColor() {
        if (!root.calendarColor || root.calendarColor.length !== 7) {
            return Theme.accent
        }
        var raw = Qt.color(root.calendarColor)
        var diff = Math.abs(relativeLuminance(raw) - relativeLuminance(Theme.background))
        if (diff < 0.16) {
            return Qt.rgba(
                (raw.r + Theme.accent.r) * 0.5,
                (raw.g + Theme.accent.g) * 0.5,
                (raw.b + Theme.accent.b) * 0.5,
                1.0
            )
        }
        return raw
    }

    readonly property color eventColor: resolvedColor()

    Timer {
        id: resetMeetingCopyTimer
        interval: 1400
        onTriggered: root.copiedMeeting = false
    }

    Timer {
        id: resetLocationCopyTimer
        interval: 1400
        onTriggered: root.copiedLocation = false
    }

    // Time column
    Text {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.topMargin: 11
        width: 56
        horizontalAlignment: Text.AlignRight
        text: root.isAllDay ? qsTr("All day") : root.timeSlotLabel
        textFormat: Text.PlainText
        color: Theme.subtext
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

    // Solid dot on axis
    Rectangle {
        anchors.left: parent.left
        anchors.leftMargin: 60.75
        y: 13
        width: 8
        height: 8
        radius: 4
        color: root.eventColor
    }

    // Read-only event card (no CheckCircle)
    Rectangle {
        anchors.left: parent.left
        anchors.leftMargin: 78
        anchors.right: parent.right
        anchors.rightMargin: 4
        anchors.top: parent.top
        anchors.topMargin: 3
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 3
        radius: 5
        color: Qt.rgba(root.eventColor.r, root.eventColor.g, root.eventColor.b, 0.08)
        border.color: Qt.rgba(root.eventColor.r, root.eventColor.g, root.eventColor.b, 0.25)
        border.width: 1

        // 3px left accent strip
        Rectangle {
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            width: 3
            radius: 1.5
            color: root.eventColor
        }

        ColumnLayout {
            id: cardCol
            anchors.fill: parent
            anchors.leftMargin: 12
            anchors.rightMargin: 10
            anchors.topMargin: 6
            anchors.bottomMargin: 6
            spacing: 4

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Text {
                    Layout.fillWidth: true
                    text: root.title
                    textFormat: Text.PlainText
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 12
                    font.bold: true
                    elide: Text.ElideRight
                }

                Text {
                    visible: !root.isAllDay && root.endTimeLabel !== ""
                    text: root.timeSlotLabel + "–" + root.endTimeLabel
                    textFormat: Text.PlainText
                    color: Theme.subtext
                    font.family: "iA Writer Mono"
                    font.pixelSize: 10
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                visible: root.calendarName !== "" || root.meetingUrl !== "" || root.location !== ""

                Text {
                    visible: root.calendarName !== ""
                    text: root.calendarName
                    textFormat: Text.PlainText
                    color: root.eventColor
                    font.family: "iA Writer Mono"
                    font.pixelSize: 10
                    opacity: 0.9
                    elide: Text.ElideRight
                }

                // Meeting URL copy + open chip
                Rectangle {
                    visible: root.meetingUrl !== ""
                    implicitHeight: 18
                    implicitWidth: meetRow.implicitWidth + 12
                    radius: 9
                    color: meetArea.containsMouse
                           ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.22)
                           : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
                    border.color: Theme.accent
                    border.width: 1

                    Row {
                        id: meetRow
                        anchors.centerIn: parent
                        spacing: 4

                        Text {
                            text: root.copiedMeeting ? qsTr("✓ Copied") : qsTr("Copy link")
                            textFormat: Text.PlainText
                            color: Theme.accent
                            font.family: "iA Writer Mono"
                            font.pixelSize: 9
                        }

                        Text {
                            text: "↗"
                            color: Theme.accent
                            font.family: "iA Writer Mono"
                            font.pixelSize: 9

                            MouseArea {
                                anchors.fill: parent
                                anchors.margins: -3
                                cursorShape: Qt.PointingHandCursor
                                onClicked: (mouse) => {
                                    mouse.accepted = true
                                    TaskModel.openExternalUrl(root.meetingUrl)
                                }
                            }
                        }
                    }

                    MouseArea {
                        id: meetArea
                        anchors.fill: parent
                        anchors.rightMargin: 16
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            TaskModel.copyToClipboard(root.meetingUrl)
                            root.copiedMeeting = true
                            resetMeetingCopyTimer.restart()
                        }
                    }
                }

                // Location chip
                Rectangle {
                    visible: root.location !== ""
                    implicitHeight: 18
                    implicitWidth: Math.min(180, locText.implicitWidth + 12)
                    radius: 9
                    color: locArea.containsMouse
                           ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.12)
                           : Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.06)
                    border.color: Theme.border
                    border.width: 1

                    Text {
                        id: locText
                        anchors.centerIn: parent
                        width: Math.min(164, implicitWidth)
                        text: root.copiedLocation ? qsTr("✓ Copied") : root.location
                        textFormat: Text.PlainText
                        color: Theme.subtext
                        font.family: "iA Writer Mono"
                        font.pixelSize: 9
                        elide: Text.ElideRight
                    }

                    MouseArea {
                        id: locArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            TaskModel.copyToClipboard(root.location)
                            root.copiedLocation = true
                            resetLocationCopyTimer.restart()
                        }
                    }
                }

                Item { Layout.fillWidth: true }
            }
        }
    }
}
