import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Models 1.0
import "components"

ApplicationWindow {
    id: root
    width: 420
    height: 280
    minimumWidth: 420
    maximumWidth: 420
    minimumHeight: 280
    maximumHeight: 280
    visible: true
    title: "OmaDo Snooze"

    property string taskId: ""
    property string taskTitle: ""
    property string originalDueLabel: ""
    property bool taskFound: false

    property int selectedHour: 9
    property int selectedMinute: 0
    property string selectedDayPreset: "today"
    property string customDateIso: ""

    flags: Qt.FramelessWindowHint | Qt.Dialog | Qt.WindowStaysOnTopHint
    color: "transparent"

    x: Screen.width > width ? Math.round((Screen.width - width) / 2) : 0
    y: Screen.height > height ? Math.round((Screen.height - height) / 3) : 0

    function pad2(n) {
        return (n < 10 ? "0" : "") + n
    }

    function initDefaults() {
        var snap = TaskModel.taskSnapshotForSnooze(root.taskId)
        root.taskFound = snap.found === true
        root.taskTitle = snap.found ? snap.title : qsTr("Task not found")
        root.originalDueLabel = snap.found && snap.dueLabel ? snap.dueLabel : ""

        var d = new Date(Date.now() + 60 * 60 * 1000)
        var roundedMin = Math.ceil(d.getMinutes() / 5) * 5
        if (roundedMin >= 60) {
            d.setHours(d.getHours() + 1)
            roundedMin = 0
        }
        root.selectedHour = d.getHours()
        root.selectedMinute = roundedMin

        var now = new Date()
        root.selectedDayPreset = (d.getDate() === now.getDate() && d.getMonth() === now.getMonth() && d.getFullYear() === now.getFullYear())
            ? "today" : "tomorrow"
        root.customDateIso = ""
        hourInput.text = root.pad2(root.selectedHour)
        minuteInput.text = root.pad2(root.selectedMinute)
    }

    function confirmSnoozeDate(targetDate) {
        if (!targetDate || isNaN(targetDate.getTime())) {
            return
        }
        TaskModel.setTaskSnoozedUntil(root.taskId, targetDate.toISOString())
        root.close()
    }

    function applyMinutesPreset(minutes) {
        confirmSnoozeDate(new Date(Date.now() + minutes * 60 * 1000))
    }

    function applyTomorrowMorningPreset() {
        var d = new Date()
        d.setDate(d.getDate() + 1)
        d.setHours(9, 0, 0, 0)
        confirmSnoozeDate(d)
    }

    function confirmCustom() {
        hourInput.editingFinished()
        minuteInput.editingFinished()
        var d = new Date()
        if (root.selectedDayPreset === "tomorrow") {
            d.setDate(d.getDate() + 1)
        } else if (root.selectedDayPreset === "custom" && root.customDateIso !== "") {
            const parts = root.customDateIso.split("-")
            if (parts.length === 3) {
                d = new Date(parseInt(parts[0], 10), parseInt(parts[1], 10) - 1, parseInt(parts[2], 10))
            }
        }
        d.setHours(root.selectedHour, root.selectedMinute, 0, 0)
        confirmSnoozeDate(d)
    }

    Component.onCompleted: {
        initDefaults()
        root.requestActivate()
    }

    Timer {
        interval: 40
        running: true
        repeat: false
        onTriggered: {
            root.requestActivate()
            confirmBtn.forceActiveFocus()
        }
    }

    Rectangle {
        anchors.fill: parent
        radius: 10
        color: Theme.surface
        border.color: Theme.accent
        border.width: 1.5

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 14
            spacing: 10

            // Header
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppIcon {
                    name: "alarm"
                    size: 16
                    color: Theme.accent
                }

                Text {
                    text: qsTr("Snooze Reminder")
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 13
                    font.bold: true
                    Layout.fillWidth: true
                }

                Text {
                    text: qsTr("Esc cancel")
                    color: Theme.subtext
                    font.family: "iA Writer Mono"
                    font.pixelSize: 10
                }

                Item {
                    Layout.preferredWidth: 18
                    Layout.preferredHeight: 18
                    AppIcon {
                        anchors.centerIn: parent
                        name: "close"
                        size: 12
                        color: Theme.subtext
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.close()
                    }
                }
            }

            // Task summary + original due invariant note
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3

                Text {
                    Layout.fillWidth: true
                    text: root.taskTitle
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 12
                    font.bold: true
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Text {
                        visible: root.originalDueLabel !== ""
                        text: qsTr("Due: %1").arg(root.originalDueLabel)
                        textFormat: Text.PlainText
                        color: Theme.accent
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                    }

                    Text {
                        Layout.fillWidth: true
                        text: qsTr("Original due date will not change")
                        elide: Text.ElideRight
                        color: Theme.subtext
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                    }
                }
            }

            // Quick preset chips (1..5)
            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Repeater {
                    model: [
                        { key: "1", label: "+15m", mins: 15 },
                        { key: "2", label: "+30m", mins: 30 },
                        { key: "3", label: "+1h", mins: 60 },
                        { key: "4", label: "+3h", mins: 180 },
                        { key: "5", label: qsTr("Tom 09:00"), mins: -1 }
                    ]

                    delegate: Rectangle {
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.preferredHeight: 30
                        radius: 5
                        color: presetMouse.containsMouse
                            ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.22)
                            : Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.06)
                        border.color: presetMouse.containsMouse ? Theme.accent : Theme.border
                        border.width: 1

                        Text {
                            anchors.centerIn: parent
                            text: "[" + modelData.key + "] " + modelData.label
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 10
                        }

                        MouseArea {
                            id: presetMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                if (modelData.mins > 0) {
                                    root.applyMinutesPreset(modelData.mins)
                                } else {
                                    root.applyTomorrowMorningPreset()
                                }
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: Theme.border
                opacity: 0.5
            }

            // Custom Date Selector (Today / Tomorrow / Pick date)
            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 28
                    radius: 4
                    color: root.selectedDayPreset === "today"
                        ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.2)
                        : Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.05)
                    border.color: root.selectedDayPreset === "today" ? Theme.accent : "transparent"
                    Text {
                        anchors.centerIn: parent
                        text: qsTr("Today")
                        color: root.selectedDayPreset === "today" ? Theme.accent : Theme.foreground
                        font.family: "iA Writer Mono"
                        font.pixelSize: 11
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.selectedDayPreset = "today"
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 28
                    radius: 4
                    color: root.selectedDayPreset === "tomorrow"
                        ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.2)
                        : Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.05)
                    border.color: root.selectedDayPreset === "tomorrow" ? Theme.accent : "transparent"
                    Text {
                        anchors.centerIn: parent
                        text: qsTr("Tomorrow")
                        color: root.selectedDayPreset === "tomorrow" ? Theme.accent : Theme.foreground
                        font.family: "iA Writer Mono"
                        font.pixelSize: 11
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.selectedDayPreset = "tomorrow"
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 28
                    radius: 4
                    color: root.selectedDayPreset === "custom"
                        ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.2)
                        : Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.05)
                    border.color: root.selectedDayPreset === "custom" ? Theme.accent : "transparent"

                    RowLayout {
                        anchors.centerIn: parent
                        spacing: 4
                        AppIcon {
                            name: "calendar"
                            size: 11
                            color: root.selectedDayPreset === "custom" ? Theme.accent : Theme.foreground
                        }
                        Text {
                            text: (root.selectedDayPreset === "custom" && root.customDateIso !== "")
                                ? root.customDateIso.substring(5)
                                : qsTr("Pick date")
                            color: root.selectedDayPreset === "custom" ? Theme.accent : Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 11
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: datePicker.open()
                    }
                }
            }

            // Custom HH : mm + actions row
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Rectangle {
                    Layout.preferredWidth: 52
                    Layout.preferredHeight: 34
                    radius: 4
                    color: Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.05)
                    border.color: hourInput.activeFocus ? Theme.accent : Theme.border
                    border.width: hourInput.activeFocus ? 1.5 : 1

                    TextInput {
                        id: hourInput
                        anchors.centerIn: parent
                        text: root.pad2(root.selectedHour)
                        color: Theme.foreground
                        font.family: "iA Writer Mono"
                        font.pixelSize: 15
                        font.bold: true
                        maximumLength: 2
                        selectByMouse: true
                        activeFocusOnTab: true
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: RegularExpressionValidator { regularExpression: /^([0-1]?[0-9]|2[0-3])$/ }

                        onTextEdited: {
                            var val = parseInt(text, 10)
                            if (isNaN(val)) {
                                root.selectedHour = 0
                            } else if (val > 23) {
                                text = "23"
                                root.selectedHour = 23
                            } else {
                                root.selectedHour = Math.max(0, val)
                            }
                        }
                        onEditingFinished: {
                            var val = parseInt(text, 10)
                            if (isNaN(val) || val < 0) val = 0
                            if (val > 23) val = 23
                            root.selectedHour = val
                            text = root.pad2(val)
                        }
                        Keys.onUpPressed: {
                            root.selectedHour = (root.selectedHour + 1) % 24
                            text = root.pad2(root.selectedHour)
                            selectAll()
                        }
                        Keys.onDownPressed: {
                            root.selectedHour = (root.selectedHour + 23) % 24
                            text = root.pad2(root.selectedHour)
                            selectAll()
                        }
                        Keys.onReturnPressed: root.confirmCustom()
                        Keys.onEnterPressed: root.confirmCustom()
                    }
                }

                Text {
                    text: ":"
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 16
                    font.bold: true
                }

                Rectangle {
                    Layout.preferredWidth: 52
                    Layout.preferredHeight: 34
                    radius: 4
                    color: Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.05)
                    border.color: minuteInput.activeFocus ? Theme.accent : Theme.border
                    border.width: minuteInput.activeFocus ? 1.5 : 1

                    TextInput {
                        id: minuteInput
                        anchors.centerIn: parent
                        text: root.pad2(root.selectedMinute)
                        color: Theme.foreground
                        font.family: "iA Writer Mono"
                        font.pixelSize: 15
                        font.bold: true
                        maximumLength: 2
                        selectByMouse: true
                        activeFocusOnTab: true
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: RegularExpressionValidator { regularExpression: /^[0-5]?[0-9]$/ }

                        onTextEdited: {
                            var val = parseInt(text, 10)
                            if (isNaN(val)) {
                                root.selectedMinute = 0
                            } else if (val > 59) {
                                text = "59"
                                root.selectedMinute = 59
                            } else {
                                root.selectedMinute = Math.max(0, val)
                            }
                        }
                        onEditingFinished: {
                            var val = parseInt(text, 10)
                            if (isNaN(val) || val < 0) val = 0
                            if (val > 59) val = 59
                            root.selectedMinute = val
                            text = root.pad2(val)
                        }
                        Keys.onUpPressed: {
                            root.selectedMinute = (root.selectedMinute + 1) % 60
                            text = root.pad2(root.selectedMinute)
                            selectAll()
                        }
                        Keys.onDownPressed: {
                            root.selectedMinute = (root.selectedMinute + 59) % 60
                            text = root.pad2(root.selectedMinute)
                            selectAll()
                        }
                        Keys.onReturnPressed: root.confirmCustom()
                        Keys.onEnterPressed: root.confirmCustom()
                    }
                }

                Item { Layout.fillWidth: true }

                Rectangle {
                    Layout.preferredWidth: 78
                    Layout.preferredHeight: 34
                    radius: 5
                    color: Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.06)
                    border.color: Theme.border
                    border.width: 1
                    Text {
                        anchors.centerIn: parent
                        text: qsTr("Cancel")
                        color: Theme.foreground
                        font.family: "iA Writer Mono"
                        font.pixelSize: 11
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.close()
                    }
                }

                Rectangle {
                    id: confirmBtn
                    Layout.preferredWidth: 88
                    Layout.preferredHeight: 34
                    radius: 5
                    activeFocusOnTab: true
                    color: Theme.accent
                    border.color: activeFocus ? Theme.foreground : "transparent"
                    border.width: activeFocus ? 1.5 : 0
                    Text {
                        anchors.centerIn: parent
                        text: qsTr("Snooze")
                        color: Theme.background
                        font.family: "iA Writer Mono"
                        font.pixelSize: 11
                        font.bold: true
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.confirmCustom()
                    }
                    Keys.onReturnPressed: root.confirmCustom()
                    Keys.onEnterPressed: root.confirmCustom()
                }
            }
        }
    }

    DatePickerPopup {
        id: datePicker
        compact: true
        x: Math.round((root.width - width) / 2)
        y: Math.round((root.height - height) / 2)
        onDateSelected: function(iso) {
            if (iso !== "") {
                root.customDateIso = iso
                root.selectedDayPreset = "custom"
            }
        }
    }

    Shortcut {
        sequence: "Escape"
        onActivated: {
            if (datePicker.opened) {
                datePicker.close()
            } else {
                root.close()
            }
        }
    }
    Shortcut {
        sequence: "Return"
        enabled: !datePicker.opened
        onActivated: root.confirmCustom()
    }
    Shortcut {
        sequence: "Enter"
        enabled: !datePicker.opened
        onActivated: root.confirmCustom()
    }
    Shortcut {
        sequence: "1"
        enabled: !hourInput.activeFocus && !minuteInput.activeFocus && !datePicker.opened
        onActivated: root.applyMinutesPreset(15)
    }
    Shortcut {
        sequence: "2"
        enabled: !hourInput.activeFocus && !minuteInput.activeFocus && !datePicker.opened
        onActivated: root.applyMinutesPreset(30)
    }
    Shortcut {
        sequence: "3"
        enabled: !hourInput.activeFocus && !minuteInput.activeFocus && !datePicker.opened
        onActivated: root.applyMinutesPreset(60)
    }
    Shortcut {
        sequence: "4"
        enabled: !hourInput.activeFocus && !minuteInput.activeFocus && !datePicker.opened
        onActivated: root.applyMinutesPreset(180)
    }
    Shortcut {
        sequence: "5"
        enabled: !hourInput.activeFocus && !minuteInput.activeFocus && !datePicker.opened
        onActivated: root.applyTomorrowMorningPreset()
    }
}
