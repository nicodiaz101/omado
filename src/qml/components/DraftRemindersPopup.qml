import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OmaDo.Theme 1.0
import "."

Popup {
    id: root
    width: 300
    height: Math.min(360, contentCol.implicitHeight + padding * 2)
    padding: 12
    modal: false
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    property var draftReminders: []
    property string draftDueTime: ""
    property bool hasDueTime: false
    property string parsedDueTimeHint: ""
    property bool atDueOptOut: false
    readonly property bool hasExplicitZeroOffset: {
        if (!root.draftReminders) return false
        for (let i = 0; i < root.draftReminders.length; i++) {
            if (root.draftReminders[i].reminderType === "offset" && root.draftReminders[i].offsetMinutes === 0) return true
        }
        return false
    }
    readonly property bool autoAtDueVisible: Boolean(root.hasDueTime && !root.atDueOptOut && !root.hasExplicitZeroOffset)
    readonly property var displayReminders: {
        const base = root.draftReminders ? root.draftReminders.slice() : []
        if (root.autoAtDueVisible) {
            base.unshift({
                reminderType: "offset",
                offsetMinutes: 0,
                absoluteAt: "",
                label: qsTr("At due"),
                isAutoDefault: true
            })
        }
        return base
    }

    signal remindersChanged(var newReminders)
    signal dueTimeChanged(string hhmm)
    signal atDueOptOutToggled(bool optOut)

    onAboutToShow: {
        dueTimeInput.text = root.draftDueTime !== "" ? root.draftDueTime : root.parsedDueTimeHint
    }

    function localIsoToUtcIso(localIso) {
        const parts = localIso.split(/[-T:]/)
        if (parts.length < 5) return ""
        const dt = new Date(parseInt(parts[0], 10), parseInt(parts[1], 10) - 1, parseInt(parts[2], 10),
                            parseInt(parts[3], 10), parseInt(parts[4], 10), 0)
        if (isNaN(dt.getTime())) return ""
        return dt.toISOString()
    }

    function formatOffsetLabel(offsetMinutes) {
        if (offsetMinutes <= 0) return qsTr("At due")
        if (offsetMinutes % 1440 === 0) return qsTr("%1d before").arg(offsetMinutes / 1440)
        if (offsetMinutes % 60 === 0) return qsTr("%1h before").arg(offsetMinutes / 60)
        return qsTr("%1m before").arg(offsetMinutes)
    }

    function addOffsetReminder(offsetMinutes) {
        const arr = root.draftReminders ? root.draftReminders.slice() : []
        for (let i = 0; i < arr.length; i++) {
            if (arr[i].reminderType === "offset" && arr[i].offsetMinutes === offsetMinutes) {
                return
            }
        }
        arr.push({
            reminderType: "offset",
            offsetMinutes: offsetMinutes,
            absoluteAt: "",
            label: formatOffsetLabel(offsetMinutes)
        })
        root.draftReminders = arr
        root.remindersChanged(arr)
    }

    function hasOffset(offsetMinutes) {
        if (offsetMinutes === 0 && root.autoAtDueVisible) return true
        if (!root.draftReminders) return false
        for (let i = 0; i < root.draftReminders.length; i++) {
            if (root.draftReminders[i].reminderType === "offset" && root.draftReminders[i].offsetMinutes === offsetMinutes) {
                return true
            }
        }
        return false
    }

    function toggleOffsetReminder(offsetMinutes) {
        if (offsetMinutes === 0 && root.autoAtDueVisible) {
            root.atDueOptOutToggled(true)
            return
        }
        if (offsetMinutes === 0 && root.atDueOptOut && root.hasDueTime && !root.hasExplicitZeroOffset) {
            root.atDueOptOutToggled(false)
            return
        }
        const arr = root.draftReminders ? root.draftReminders.slice() : []
        for (let i = 0; i < arr.length; i++) {
            if (arr[i].reminderType === "offset" && arr[i].offsetMinutes === offsetMinutes) {
                arr.splice(i, 1)
                root.draftReminders = arr
                root.remindersChanged(arr)
                if (offsetMinutes === 0 && root.hasDueTime) {
                    root.atDueOptOutToggled(true)
                }
                return
            }
        }
        addOffsetReminder(offsetMinutes)
    }

    function addAbsoluteReminder(localIso) {
        const utcIso = localIsoToUtcIso(localIso)
        if (utcIso === "") return
        const arr = root.draftReminders ? root.draftReminders.slice() : []
        for (let i = 0; i < arr.length; i++) {
            if (arr[i].reminderType === "absolute" && arr[i].absoluteAt === utcIso) {
                return
            }
        }
        const displayLabel = localIso.replace("T", " ").substring(0, 16)
        arr.push({
            reminderType: "absolute",
            offsetMinutes: 0,
            absoluteAt: utcIso,
            label: displayLabel
        })
        root.draftReminders = arr
        root.remindersChanged(arr)
    }

    function removeReminder(idx) {
        const item = root.displayReminders[idx]
        if (item && item.isAutoDefault) {
            root.atDueOptOutToggled(true)
            return
        }
        const realIdx = root.autoAtDueVisible ? (idx - 1) : idx
        if (realIdx < 0) return
        const arr = root.draftReminders ? root.draftReminders.slice() : []
        const removed = arr[realIdx]
        arr.splice(realIdx, 1)
        root.draftReminders = arr
        root.remindersChanged(arr)
        if (removed && removed.reminderType === "offset" && removed.offsetMinutes === 0 && root.hasDueTime) {
            root.atDueOptOutToggled(true)
        }
    }

    function commitDueTime(rawValue) {
        const trimmed = rawValue.trim()
        if (trimmed === "") {
            root.dueTimeChanged("")
            return
        }
        if (/^([01]\d|2[0-3]):([0-5]\d)$/.test(trimmed)) {
            root.dueTimeChanged(trimmed)
        }
    }

    background: Rectangle {
        radius: 8
        color: Theme.surface
        border.color: Theme.border
        border.width: 1
    }

    ColumnLayout {
        id: contentCol
        width: parent.width
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: qsTr("Reminders") + " (" + root.displayReminders.length + ")"
                color: Theme.foreground
                font.family: "iA Writer Mono"
                font.pixelSize: 12
                font.bold: true
            }

            Text {
                visible: root.displayReminders.length > 0
                text: qsTr("Clear all")
                color: Theme.error
                font.family: "iA Writer Mono"
                font.pixelSize: 10

                MouseArea {
                    anchors.fill: parent
                    anchors.margins: -3
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        root.draftReminders = []
                        root.remindersChanged([])
                        if (root.hasDueTime) {
                            root.atDueOptOutToggled(true)
                        }
                    }
                }
            }
        }

        // Due time input (enables advance/offset reminders right at creation time)
        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Text {
                text: qsTr("Due time")
                color: Theme.subtext
                font.family: "iA Writer Mono"
                font.pixelSize: 11
            }

            Rectangle {
                Layout.preferredWidth: 68
                Layout.preferredHeight: 26
                radius: 4
                color: Theme.background
                border.color: dueTimeInput.activeFocus ? Theme.accent : Theme.border
                border.width: 1

                TextInput {
                    id: dueTimeInput
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    verticalAlignment: TextInput.AlignVCenter
                    horizontalAlignment: TextInput.AlignHCenter
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 11
                    selectByMouse: true
                    maximumLength: 5

                    Text {
                        anchors.centerIn: parent
                        text: "HH:mm"
                        color: Theme.subtext
                        opacity: 0.45
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                        visible: dueTimeInput.text.length === 0
                    }

                    onAccepted: root.commitDueTime(text)
                }
            }

            Rectangle {
                Layout.preferredHeight: 26
                Layout.preferredWidth: setBtnTxt.implicitWidth + 14
                radius: 4
                color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.14)
                border.color: Theme.accent
                border.width: 1

                Text {
                    id: setBtnTxt
                    anchors.centerIn: parent
                    text: qsTr("Set")
                    color: Theme.accent
                    font.family: "iA Writer Mono"
                    font.pixelSize: 10
                    font.bold: true
                }

                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.commitDueTime(dueTimeInput.text)
                }
            }

            Rectangle {
                visible: root.draftDueTime !== ""
                Layout.preferredHeight: 26
                Layout.preferredWidth: 26
                radius: 4
                color: clearTimeArea.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08) : "transparent"

                AppIcon {
                    anchors.centerIn: parent
                    name: "close"
                    size: 11
                    color: Theme.subtext
                }

                MouseArea {
                    id: clearTimeArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        dueTimeInput.text = ""
                        root.commitDueTime("")
                    }
                }
            }

            Item { Layout.fillWidth: true }
        }

        SectionSeparator { Layout.fillWidth: true }

        // Advance / offset reminder chips
        Text {
            text: qsTr("Before due time")
            color: Theme.subtext
            font.family: "iA Writer Mono"
            font.pixelSize: 10
        }

        Flow {
            Layout.fillWidth: true
            spacing: 6

            Repeater {
                model: [
                    { label: qsTr("At due"), offset: 0 },
                    { label: "5m", offset: 5 },
                    { label: "15m", offset: 15 },
                    { label: "30m", offset: 30 },
                    { label: "1h", offset: 60 },
                    { label: "1d", offset: 1440 }
                ]

                delegate: Rectangle {
                    required property var modelData
                    readonly property bool selected: root.hasOffset(modelData.offset)
                    readonly property bool canSelect: root.hasDueTime
                    height: 24
                    width: offTxt.implicitWidth + 14
                    radius: 12
                    opacity: canSelect ? 1.0 : 0.4
                    color: selected
                           ? Theme.accent
                           : (offArea.containsMouse && canSelect
                              ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.2)
                              : Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.06))
                    border.color: selected ? Theme.accent : Theme.border
                    border.width: 1

                    Text {
                        id: offTxt
                        anchors.centerIn: parent
                        text: modelData.label
                        textFormat: Text.PlainText
                        color: selected ? Theme.background : Theme.foreground
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                        font.bold: selected
                    }

                    MouseArea {
                        id: offArea
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: parent.canSelect
                        cursorShape: parent.canSelect ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: root.toggleOffsetReminder(modelData.offset)
                    }
                }
            }
        }

        Text {
            visible: !root.hasDueTime
            Layout.fillWidth: true
            text: qsTr("Set a due time to enable offsets")
            color: Theme.subtext
            font.family: "iA Writer Mono"
            font.pixelSize: 9
            wrapMode: Text.WordWrap
        }

        // Active drafted reminders list (removable)
        Flow {
            Layout.fillWidth: true
            spacing: 6
            visible: root.displayReminders.length > 0

            Repeater {
                model: root.displayReminders

                delegate: Rectangle {
                    required property var modelData
                    required property int index
                    height: 22
                    width: remChipRow.implicitWidth + 14
                    radius: 11
                    color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.14)
                    border.color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.45)
                    border.width: 1

                    Row {
                        id: remChipRow
                        anchors.centerIn: parent
                        spacing: 5

                        AppIcon {
                            name: "alarm"
                            size: 10
                            color: Theme.accent
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        Text {
                            text: modelData.label || ""
                            textFormat: Text.PlainText
                            color: Theme.accent
                            font.family: "iA Writer Mono"
                            font.pixelSize: 10
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        Text {
                            text: "✕"
                            color: Theme.subtext
                            font.pixelSize: 9
                            anchors.verticalCenter: parent.verticalCenter

                            MouseArea {
                                anchors.fill: parent
                                anchors.margins: -3
                                cursorShape: Qt.PointingHandCursor
                                onClicked: root.removeReminder(index)
                            }
                        }
                    }
                }
            }
        }

        SectionSeparator { Layout.fillWidth: true }

        // Add absolute date/time reminder button
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 28
            radius: 5
            color: absBtnArea.containsMouse
                   ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.2)
                   : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.1)
            border.color: Theme.accent
            border.width: 1

            Text {
                anchors.centerIn: parent
                text: qsTr("Specific date/time...")
                color: Theme.accent
                font.family: "iA Writer Mono"
                font.pixelSize: 11
            }

            MouseArea {
                id: absBtnArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: absTimePicker.open()
            }

            TimePickerPopup {
                id: absTimePicker
                x: parent.width - width
                y: -height - 6
                onTimeSelected: function(iso) {
                    root.addAbsoluteReminder(iso)
                }
            }
        }
    }
}
