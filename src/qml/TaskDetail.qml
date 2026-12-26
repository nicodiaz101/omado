import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Models 1.0
import "components"

Rectangle {
    id: root
    width: 320
    color: Theme.surface
    border.color: Theme.border
    border.width: 1
    radius: 6

    property var task: TaskModel.selectedTask
    property int selectedIndex: TaskModel.selectedIndex
    property bool isOpen: selectedIndex >= 0 && task && task.id !== undefined
    property string loadedTaskId: ""
    property bool titleDirty: false
    property bool bodyDirty: false
    property bool isSyncingFields: false

    function flushPendingEdits() {
        bodySaveTimer.stop()
        if (loadedTaskId === "") return
        if (titleDirty) {
            const cleanTitle = titleInput.text.trim()
            if (cleanTitle.length > 0) {
                TaskModel.updateTaskTitleById(loadedTaskId, cleanTitle)
            }
            titleDirty = false
        }
        if (bodyDirty) {
            TaskModel.updateTaskBodyById(loadedTaskId, bodyArea.text)
            bodyDirty = false
        }
    }

    function syncFromSelectedTask() {
        var newId = (root.task && root.task.id !== undefined) ? root.task.id : ""
        var newTitle = (root.task && root.task.title !== undefined) ? root.task.title : ""
        var newBody = (root.task && root.task.body !== undefined) ? root.task.body : ""

        if (newId !== loadedTaskId) {
            flushPendingEdits()
            loadedTaskId = newId
            isSyncingFields = true
            titleInput.text = newTitle
            bodyArea.text = newBody
            isSyncingFields = false
            titleDirty = false
            bodyDirty = false
        } else if (newId !== "") {
            isSyncingFields = true
            if (!titleInput.activeFocus && !titleDirty && titleInput.text !== newTitle) {
                titleInput.text = newTitle
            }
            if (!bodyArea.activeFocus && !bodyDirty && bodyArea.text !== newBody) {
                bodyArea.text = newBody
            }
            isSyncingFields = false
        }
    }

    function getRecurrenceLabel(rec) {
        if (rec === "daily") return qsTr("Daily")
        if (rec === "workdays") return qsTr("Weekdays (Mon-Fri)")
        if (rec === "weekly") return qsTr("Weekly")
        if (rec === "monthly") return qsTr("Monthly")
        if (rec === "yearly") return qsTr("Yearly")
        return qsTr("Repeat")
    }

    function localIsoToUtcIso(localIso) {
        var parts = localIso.split(/[-T:]/)
        if (parts.length < 5) return ""
        var dt = new Date(parseInt(parts[0], 10), parseInt(parts[1], 10) - 1, parseInt(parts[2], 10),
                          parseInt(parts[3], 10), parseInt(parts[4], 10), 0)
        if (isNaN(dt.getTime())) return ""
        return dt.toISOString()
    }

    function applyDueDateWithOptionalTime(isoDate, keepTime) {
        if (!root.loadedTaskId) return
        if (!isoDate || isoDate === "") {
            TaskModel.updateTaskDueAtById(root.loadedTaskId, "", false)
            return
        }
        if (keepTime && root.task && root.task.dueHasTime && root.task.dueTimeLabel !== "") {
            const utc = localIsoToUtcIso(isoDate + "T" + root.task.dueTimeLabel + ":00")
            if (utc !== "") {
                TaskModel.updateTaskDueAtById(root.loadedTaskId, utc, true)
                return
            }
        }
        TaskModel.updateTaskDueAtById(root.loadedTaskId, isoDate, false)
    }

    function applyDueTime(hhmm) {
        if (!root.loadedTaskId || !root.task) return
        var baseDate = (root.task.dueDate && root.task.dueDate !== "")
                       ? root.task.dueDate
                       : Qt.formatDate(new Date(), "yyyy-MM-dd")
        var trimmed = hhmm.trim()
        if (trimmed === "") {
            TaskModel.updateTaskDueAtById(root.loadedTaskId, baseDate, false)
            return
        }
        if (!/^([01]\d|2[0-3]):([0-5]\d)$/.test(trimmed)) return
        var utc = localIsoToUtcIso(baseDate + "T" + trimmed + ":00")
        if (utc !== "") {
            TaskModel.updateTaskDueAtById(root.loadedTaskId, utc, true)
        }
    }

    onTaskChanged: syncFromSelectedTask()
    Component.onCompleted: syncFromSelectedTask()
    Component.onDestruction: flushPendingEdits()

    Timer {
        id: bodySaveTimer
        interval: 500
        repeat: false
        onTriggered: {
            if (root.loadedTaskId !== "" && root.bodyDirty) {
                TaskModel.updateTaskBodyById(root.loadedTaskId, bodyArea.text)
                root.bodyDirty = false
            }
        }
    }

    visible: opacity > 0
    opacity: isOpen ? 1 : 0
    Behavior on opacity { NumberAnimation { duration: 150 } }

    ScrollView {
        anchors.fill: parent
        contentWidth: availableWidth
        clip: true

        ColumnLayout {
            width: parent.width
            spacing: 12

            // Top Header: Complete + Title + Star + Close
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.max(50, titleInput.implicitHeight + 20)
                color: "transparent"

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 10

                    CheckCircle {
                        checked: (root.task && root.task.isCompleted !== undefined) ? root.task.isCompleted : false
                        size: 20

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: TaskModel.toggleTaskCompletion(root.selectedIndex)
                        }
                    }

                    TextInput {
                        id: titleInput
                        Layout.fillWidth: true
                        color: Theme.foreground
                        font.family: "iA Writer Mono"
                        font.pixelSize: 14
                        font.bold: true
                        wrapMode: TextInput.Wrap
                        selectByMouse: true

                        onTextEdited: {
                            if (!root.isSyncingFields && root.loadedTaskId !== "") {
                                root.titleDirty = true
                            }
                        }

                        onEditingFinished: {
                            if (root.loadedTaskId !== "" && root.titleDirty && text.trim().length > 0) {
                                TaskModel.updateTaskTitleById(root.loadedTaskId, text.trim())
                                root.titleDirty = false
                            }
                        }
                    }

                    // Star / Importance
                    Item {
                        Layout.preferredWidth: 24
                        Layout.preferredHeight: 24

                        AppIcon {
                            anchors.centerIn: parent
                            name: (root.task && root.task.importance === "high") ? "star-filled" : "star"
                            size: 18
                            color: (root.task && root.task.importance === "high") ? Theme.accent : Theme.border
                            opacity: (root.task && root.task.importance === "high") ? 1.0 : 0.4
                        }

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: TaskModel.toggleTaskImportance(root.selectedIndex)
                        }
                    }

                    // Close Button
                    Item {
                        Layout.preferredWidth: 24
                        Layout.preferredHeight: 24

                        AppIcon {
                            anchors.centerIn: parent
                            name: "close"
                            size: 14
                            color: Theme.foreground
                            opacity: 0.6
                        }

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                root.flushPendingEdits()
                                TaskModel.selectedIndex = -1
                            }
                        }
                    }
                }
            }

            SectionSeparator { Layout.fillWidth: true }

            // Subtasks (Steps) Section
            ColumnLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 12
                Layout.rightMargin: 12
                spacing: 6

                Text {
                    text: qsTr("Steps")
                    color: Theme.foreground
                    opacity: 0.5
                    font.family: "iA Writer Mono"
                    font.pixelSize: 11
                }

                // Existing steps list
                Repeater {
                    model: root.task ? root.task.steps : []

                    delegate: Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 30
                        color: "transparent"

                        RowLayout {
                            anchors.fill: parent
                            spacing: 8

                            CheckCircle {
                                checked: modelData.isCompleted
                                size: 14

                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: TaskModel.toggleStep(root.selectedIndex, index)
                                }
                            }

                            Text {
                                Layout.fillWidth: true
                                text: modelData.title
                                textFormat: Text.PlainText
                                color: modelData.isCompleted ? Theme.border : Theme.foreground
                                font.family: "iA Writer Mono"
                                font.pixelSize: 12
                                font.strikeout: modelData.isCompleted
                                elide: Text.ElideRight
                            }

                            AppIcon {
                                name: "close"
                                size: 12
                                color: Theme.foreground
                                opacity: 0.3

                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: TaskModel.deleteStep(root.selectedIndex, index)
                                }
                            }
                        }
                    }
                }

                // Add step input
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    AppIcon {
                        name: "plus"
                        size: 13
                        color: Theme.accent
                    }

                    TextInput {
                        id: newStepInput
                        Layout.fillWidth: true
                        color: Theme.foreground
                        font.family: "iA Writer Mono"
                        font.pixelSize: 12
                        selectByMouse: true

                        Text {
                            text: qsTr("Add step...")
                            color: Theme.foreground
                            opacity: 0.35
                            font.family: "iA Writer Mono"
                            font.pixelSize: 12
                            visible: newStepInput.text.length === 0
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        onAccepted: {
                            if (text.trim().length > 0 && root.selectedIndex >= 0) {
                                TaskModel.addStep(root.selectedIndex, text.trim())
                                text = ""
                            }
                        }
                    }
                }
            }

            SectionSeparator { Layout.fillWidth: true }

            // Metadata Options: My Day, Due Date, Reminder
            ColumnLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 12
                Layout.rightMargin: 12
                spacing: 8

                // Toggle My Day
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 34
                    radius: 4
                    color: (root.task && root.task.isMyDay) ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.1) : Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.03)

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 10

                        AppIcon {
                            name: "sun"
                            size: 15
                            color: (root.task && root.task.isMyDay) ? Theme.accent : Theme.foreground
                            opacity: (root.task && root.task.isMyDay) ? 1.0 : 0.6
                        }

                        Text {
                            Layout.fillWidth: true
                            text: (root.task && root.task.isMyDay) ? qsTr("Added to My Day") : qsTr("Add to My Day")
                            color: (root.task && root.task.isMyDay) ? Theme.accent : Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 12
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: TaskModel.toggleTaskMyDay(root.selectedIndex)
                    }
                }

                // Active Snooze Banner (never alters due_at)
                Rectangle {
                    visible: Boolean(root.task && root.task.snoozedActive === true)
                    Layout.fillWidth: true
                    Layout.preferredHeight: snoozeRow.implicitHeight + 12
                    radius: 4
                    color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.10)
                    border.color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.45)
                    border.width: 1

                    RowLayout {
                        id: snoozeRow
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 8
                        spacing: 8

                        AppIcon {
                            name: "alarm"
                            size: 14
                            color: Theme.accent
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 1

                            Text {
                                text: qsTr("Snoozed until %1").arg(root.task && root.task.snoozedUntilLabel ? root.task.snoozedUntilLabel : "")
                                textFormat: Text.PlainText
                                color: Theme.accent
                                font.family: "iA Writer Mono"
                                font.pixelSize: 11
                                font.bold: true
                            }

                            Text {
                                text: qsTr("Original due time unchanged")
                                color: Theme.subtext
                                font.family: "iA Writer Mono"
                                font.pixelSize: 9
                            }
                        }

                        Rectangle {
                            Layout.preferredWidth: 20
                            Layout.preferredHeight: 20
                            radius: 10
                            color: clearSnzArea.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.1) : "transparent"

                            AppIcon {
                                anchors.centerIn: parent
                                name: "close"
                                size: 10
                                color: Theme.subtext
                            }

                            MouseArea {
                                id: clearSnzArea
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: TaskModel.clearTaskSnoozeById(root.loadedTaskId)
                            }
                        }
                    }
                }

                // Due Date Button (date + optional due_has_time)
                Rectangle {
                    id: dueDateBtn
                    Layout.fillWidth: true
                    Layout.preferredHeight: 34
                    radius: 4
                    color: Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.03)

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 10

                        AppIcon {
                            name: "calendar"
                            size: 15
                            color: (root.task && root.task.dueDate !== "") ? Theme.accent : Theme.foreground
                            opacity: 0.7
                        }

                        Text {
                            Layout.fillWidth: true
                            text: {
                                if (!root.task || root.task.dueDate === "") return qsTr("Add due date")
                                if (root.task.dueHasTime && root.task.dueTimeLabel !== "") {
                                    return qsTr("Due: ") + root.task.dueDate + " " + root.task.dueTimeLabel
                                }
                                return qsTr("Due: ") + root.task.dueDate
                            }
                            textFormat: Text.PlainText
                            color: (root.task && root.task.dueDate !== "") ? Theme.accent : Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 12
                            elide: Text.ElideRight
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: detailDatePicker.open()
                    }

                    DatePickerPopup {
                        id: detailDatePicker
                        x: parent.width - width
                        y: parent.height + 4
                        onDateSelected: function(isoDate) {
                            root.applyDueDateWithOptionalTime(isoDate, true)
                        }
                    }
                }

                // Optional Due Time Row (visible when a due date is set)
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    visible: Boolean(root.task && root.task.dueDate !== undefined && root.task.dueDate !== "")

                    Text {
                        text: qsTr("Time")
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
                            text: (root.task && root.task.dueHasTime && root.task.dueTimeLabel) ? root.task.dueTimeLabel : ""

                            Text {
                                anchors.centerIn: parent
                                text: "HH:mm"
                                color: Theme.subtext
                                opacity: 0.45
                                font.family: "iA Writer Mono"
                                font.pixelSize: 10
                                visible: dueTimeInput.text.length === 0
                            }

                            onAccepted: root.applyDueTime(text)
                            onEditingFinished: {
                                if (!root.isSyncingFields && text.trim() !== "") root.applyDueTime(text)
                            }
                        }
                    }

                    Rectangle {
                        Layout.preferredHeight: 26
                        Layout.preferredWidth: applyTimeTxt.implicitWidth + 14
                        radius: 4
                        color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.14)
                        border.color: Theme.accent
                        border.width: 1

                        Text {
                            id: applyTimeTxt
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
                            onClicked: root.applyDueTime(dueTimeInput.text)
                        }
                    }

                    Rectangle {
                        visible: Boolean(root.task && root.task.dueHasTime === true)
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
                                root.applyDueTime("")
                            }
                        }
                    }

                    Item { Layout.fillWidth: true }
                }

                // Multiple Reminders Section (task_reminders)
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 4

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6

                        AppIcon {
                            name: "alarm"
                            size: 14
                            color: (root.task && root.task.reminders && root.task.reminders.length > 0) ? Theme.accent : Theme.foreground
                            opacity: 0.7
                        }

                        Text {
                            Layout.fillWidth: true
                            text: qsTr("Reminders")
                            color: Theme.foreground
                            opacity: 0.75
                            font.family: "iA Writer Mono"
                            font.pixelSize: 11
                        }

                        Rectangle {
                            id: addReminderBtn
                            Layout.preferredHeight: 22
                            Layout.preferredWidth: addRemTxt.implicitWidth + 14
                            radius: 11
                            color: addRemArea.containsMouse
                                   ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.22)
                                   : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
                            border.color: Theme.accent
                            border.width: 1

                            Text {
                                id: addRemTxt
                                anchors.centerIn: parent
                                text: qsTr("+ Add")
                                color: Theme.accent
                                font.family: "iA Writer Mono"
                                font.pixelSize: 10
                                font.bold: true
                            }

                            MouseArea {
                                id: addRemArea
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: reminderMenuPopup.open()
                            }

                            Popup {
                                id: reminderMenuPopup
                                x: parent.width - width
                                y: parent.height + 4
                                width: 196
                                padding: 6
                                modal: false
                                focus: true
                                closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

                                background: Rectangle {
                                    radius: 8
                                    color: Theme.surface
                                    border.color: Theme.border
                                    border.width: 1
                                }

                                ColumnLayout {
                                    width: parent.width
                                    spacing: 2

                                    Repeater {
                                        model: [
                                            { label: qsTr("At due"), offset: 0 },
                                            { label: qsTr("5m before"), offset: 5 },
                                            { label: qsTr("15m before"), offset: 15 },
                                            { label: qsTr("30m before"), offset: 30 },
                                            { label: qsTr("1h before"), offset: 60 },
                                            { label: qsTr("1d before"), offset: 1440 }
                                        ]

                                        delegate: Rectangle {
                                            required property var modelData
                                            readonly property bool offsetEnabled: Boolean(root.task && root.task.dueHasTime === true)
                                            Layout.fillWidth: true
                                            Layout.preferredHeight: 26
                                            radius: 4
                                            opacity: offsetEnabled ? 1.0 : 0.4
                                            color: presetArea.containsMouse && offsetEnabled
                                                   ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08)
                                                   : "transparent"

                                            Text {
                                                anchors.left: parent.left
                                                anchors.leftMargin: 8
                                                anchors.verticalCenter: parent.verticalCenter
                                                text: modelData.label
                                                color: Theme.foreground
                                                font.family: "iA Writer Mono"
                                                font.pixelSize: 11
                                            }

                                            MouseArea {
                                                id: presetArea
                                                anchors.fill: parent
                                                hoverEnabled: true
                                                enabled: parent.offsetEnabled
                                                cursorShape: parent.offsetEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                                                onClicked: {
                                                    TaskModel.addTaskReminderById(root.loadedTaskId, "offset", modelData.offset)
                                                    reminderMenuPopup.close()
                                                }
                                            }
                                        }
                                    }

                                    Text {
                                        visible: !(root.task && root.task.dueHasTime === true)
                                        Layout.fillWidth: true
                                        Layout.leftMargin: 8
                                        Layout.rightMargin: 8
                                        text: qsTr("Set a due time to enable offsets")
                                        color: Theme.subtext
                                        font.family: "iA Writer Mono"
                                        font.pixelSize: 9
                                        wrapMode: Text.WordWrap
                                    }

                                    SectionSeparator { Layout.fillWidth: true }

                                    Rectangle {
                                        Layout.fillWidth: true
                                        Layout.preferredHeight: 28
                                        radius: 4
                                        color: absRemArea.containsMouse
                                               ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.14)
                                               : "transparent"

                                        Text {
                                            anchors.left: parent.left
                                            anchors.leftMargin: 8
                                            anchors.verticalCenter: parent.verticalCenter
                                            text: qsTr("Specific date/time...")
                                            color: Theme.accent
                                            font.family: "iA Writer Mono"
                                            font.pixelSize: 11
                                        }

                                        MouseArea {
                                            id: absRemArea
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: {
                                                reminderMenuPopup.close()
                                                detailTimePicker.open()
                                            }
                                        }
                                    }
                                }
                            }

                            TimePickerPopup {
                                id: detailTimePicker
                                x: parent.width - width
                                y: parent.height + 4
                                onTimeSelected: function(isoTime) {
                                    var utc = root.localIsoToUtcIso(isoTime)
                                    if (utc !== "") {
                                        TaskModel.addTaskReminderById(root.loadedTaskId, "absolute", 0, utc)
                                    }
                                }
                            }
                        }
                    }

                    Flow {
                        Layout.fillWidth: true
                        spacing: 6
                        visible: Boolean(root.task && root.task.reminders && root.task.reminders.length > 0)

                        Repeater {
                            model: (root.task && root.task.reminders) ? root.task.reminders : []

                            delegate: Rectangle {
                                required property var modelData
                                height: 22
                                width: remChipRow.implicitWidth + 14
                                radius: 11
                                color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
                                border.color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.4)
                                border.width: 1

                                Row {
                                    id: remChipRow
                                    anchors.centerIn: parent
                                    spacing: 5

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
                                            onClicked: TaskModel.deleteTaskReminderById(root.loadedTaskId, modelData.id)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // Recurrence Button
                Rectangle {
                    id: recurrenceBtn
                    Layout.fillWidth: true
                    Layout.preferredHeight: 34
                    radius: 4
                    color: Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.03)

                    property bool hasRecurrence: root.task && root.task.recurrence !== undefined && root.task.recurrence !== "" && root.task.recurrence !== "none"

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 10

                        AppIcon {
                            name: "repeat"
                            size: 15
                            color: recurrenceBtn.hasRecurrence ? Theme.accent : Theme.foreground
                            opacity: 0.7
                        }

                        Text {
                            Layout.fillWidth: true
                            text: recurrenceBtn.hasRecurrence ? root.getRecurrenceLabel(root.task.recurrence) : qsTr("Repeat")
                            color: recurrenceBtn.hasRecurrence ? Theme.accent : Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 12
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: detailRecurrencePicker.open()
                    }

                    RecurrencePopup {
                        id: detailRecurrencePicker
                        x: parent.width - width
                        y: parent.height + 4
                        onRecurrenceSelected: function(rec) {
                            TaskModel.updateTaskRecurrence(root.selectedIndex, rec)
                        }
                    }
                }
            }

            SectionSeparator { Layout.fillWidth: true }

            // Notes / Body Section
            ColumnLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 12
                Layout.rightMargin: 12
                spacing: 6

                Text {
                    text: qsTr("Notes")
                    color: Theme.foreground
                    opacity: 0.5
                    font.family: "iA Writer Mono"
                    font.pixelSize: 11
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 100
                    radius: 4
                    color: Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.03)
                    border.color: Theme.border
                    border.width: 1

                    ScrollView {
                        anchors.fill: parent
                        anchors.margins: 8

                        TextArea {
                            id: bodyArea
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 12
                            wrapMode: TextArea.Wrap
                            selectByMouse: true

                            Text {
                                text: qsTr("Add a note...")
                                color: Theme.foreground
                                opacity: 0.3
                                font.family: "iA Writer Mono"
                                font.pixelSize: 12
                                visible: bodyArea.text.length === 0
                            }

                            onTextChanged: {
                                if (!root.isSyncingFields && root.loadedTaskId !== "") {
                                    root.bodyDirty = true
                                    bodySaveTimer.restart()
                                }
                            }

                            onActiveFocusChanged: {
                                if (!activeFocus && root.bodyDirty && root.loadedTaskId !== "") {
                                    bodySaveTimer.stop()
                                    TaskModel.updateTaskBodyById(root.loadedTaskId, text)
                                    root.bodyDirty = false
                                }
                            }
                        }
                    }
                }
            }

            // Clickable URL chips detected in title or body note
            Flow {
                Layout.fillWidth: true
                Layout.leftMargin: 12
                Layout.rightMargin: 12
                spacing: 6
                visible: detectedUrls.length > 0

                property var detectedUrls: TaskModel.extractSafeUrls((titleInput.text || "") + "\n" + (bodyArea.text || ""))

                Repeater {
                    model: parent.detectedUrls

                    delegate: Rectangle {
                        height: 24
                        width: Math.min(296, urlChipRow.implicitWidth + 16)
                        radius: 12
                        color: urlChipArea.containsMouse
                               ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.25)
                               : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
                        border.color: Theme.accent
                        border.width: 1

                        Row {
                            id: urlChipRow
                            anchors.centerIn: parent
                            spacing: 4

                            AppIcon {
                                name: "list"
                                size: 11
                                color: Theme.accent
                                anchors.verticalCenter: parent.verticalCenter
                            }

                            Text {
                                text: modelData
                                textFormat: Text.PlainText
                                color: Theme.accent
                                font.family: "iA Writer Mono"
                                font.pixelSize: 10
                                elide: Text.ElideRight
                                width: Math.min(260, implicitWidth)
                                anchors.verticalCenter: parent.verticalCenter
                            }
                        }

                        MouseArea {
                            id: urlChipArea
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: TaskModel.openExternalUrl(modelData)

                            ToolTip.visible: containsMouse
                            ToolTip.text: modelData
                            ToolTip.delay: 300
                        }
                    }
                }
            }

            Item { Layout.fillHeight: true; Layout.preferredHeight: 20 }

            // Bottom Bar: Delete Task Button
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 44
                color: "transparent"

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12

                    Item {
                        Layout.fillWidth: true
                    }

                    Rectangle {
                        Layout.preferredWidth: 120
                        Layout.preferredHeight: 30
                        radius: 4
                        color: Qt.rgba(Theme.error.r, Theme.error.g, Theme.error.b, 0.1)

                        RowLayout {
                            anchors.centerIn: parent
                            spacing: 6

                            AppIcon {
                                name: "trash"
                                size: 14
                                color: Theme.error
                            }

                            Text {
                                text: qsTr("Delete")
                                color: Theme.error
                                font.family: "iA Writer Mono"
                                font.pixelSize: 12
                                font.bold: true
                            }
                        }

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                TaskModel.deleteTask(root.selectedIndex)
                            }
                        }
                    }
                }
            }
        }
    }
}
