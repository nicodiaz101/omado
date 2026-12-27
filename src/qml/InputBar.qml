import QtQuick
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Models 1.0
import "components"

Rectangle {
    id: root
    height: 46
    color: Theme.surface

    property alias text: taskInput.text
    property bool showActionButtons: true
    property bool popupsOpenUpwards: true
    readonly property bool isAnyPopupOpen: (datePicker.visible || remindersPopup.visible || recurrencePopup.visible || draftStepsPopup.visible)
    property string draftDueDate: ""
    property string draftDueTime: ""
    property string draftReminderAt: ""
    property var draftReminders: []
    property bool draftAtDueOptOut: false
    property string draftRecurrence: "none"
    property var draftSteps: []
    property var parsedDraft: null
    readonly property bool effectiveHasDueTime: Boolean(root.draftDueTime !== "" || (root.parsedDraft !== null && root.parsedDraft !== undefined && root.parsedDraft.dueHasTime === true))
    readonly property bool defaultAtDueActive: Boolean(root.effectiveHasDueTime && !root.draftAtDueOptOut)
    readonly property bool draftHasZeroOffset: {
        for (let i = 0; i < root.draftReminders.length; i++) {
            if (root.draftReminders[i].reminderType === "offset" && root.draftReminders[i].offsetMinutes === 0) return true
        }
        return false
    }
    readonly property int effectiveReminderCount: root.draftReminders.length + ((root.defaultAtDueActive && !root.draftHasZeroOffset) ? 1 : 0)

    signal taskAdded()

    Timer {
        id: parseDebounceTimer
        interval: 100
        repeat: false
        onTriggered: {
            if (taskInput.text.trim().length > 0) {
                root.parsedDraft = TaskModel.parseInput(taskInput.text)
            } else {
                root.parsedDraft = null
            }
        }
    }

    function focusInput() {
        taskInput.forceActiveFocus()
        taskInput.cursorPosition = taskInput.text.length
    }

    Rectangle {
        width: parent.width
        height: 1
        color: Theme.border
        opacity: 0.7
        anchors.top: parent.top
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 14
        anchors.rightMargin: 14
        spacing: 10

        CheckCircle {
            checked: false
            size: 18
        }

        TextInput {
            id: taskInput
            Layout.fillWidth: true
            color: Theme.foreground
            font.family: "iA Writer Mono"
            font.pixelSize: 13
            verticalAlignment: TextInput.AlignVCenter
            selectByMouse: true

            Text {
                text: root.showActionButtons ? qsTr("Add a task...") : qsTr("Add task with natural language (e.g. Tomorrow 6pm #Work !)...")
                color: Theme.foreground
                opacity: 0.4
                font.family: "iA Writer Mono"
                font.pixelSize: 13
                visible: taskInput.text.length === 0
                anchors.verticalCenter: parent.verticalCenter
            }

            onTextChanged: {
                if (text.trim().length === 0) {
                    parseDebounceTimer.stop()
                    root.parsedDraft = null
                } else {
                    parseDebounceTimer.restart()
                }
            }

            onAccepted: {
                parseDebounceTimer.stop()
                root.parsedDraft = null
                if (text.trim().length > 0) {
                    TaskModel.addTaskWithDetails(
                        text.trim(),
                        root.draftDueDate,
                        root.draftDueTime,
                        root.draftReminderAt,
                        root.draftRecurrence,
                        root.draftSteps,
                        root.draftReminders,
                        root.draftAtDueOptOut
                    )
                    text = ""
                    root.draftDueDate = ""
                    root.draftDueTime = ""
                    root.draftReminderAt = ""
                    root.draftReminders = []
                    root.draftAtDueOptOut = false
                    root.draftRecurrence = "none"
                    root.draftSteps = []
                    draftStepsPopup.draftSteps = []
                    remindersPopup.draftReminders = []
                    root.taskAdded()
                }
            }
        }

        // Active filters/draft badges preview
        Row {
            spacing: 6
            visible: root.draftDueDate !== "" || root.draftDueTime !== "" || root.draftReminderAt !== "" || root.draftReminders.length > 0 || root.draftRecurrence !== "none" || root.draftSteps.length > 0 || (root.parsedDraft !== null && root.parsedDraft !== undefined && (root.parsedDraft.hasDueDate || root.parsedDraft.hasReminder || root.parsedDraft.hasImportance || root.parsedDraft.hasTargetList || root.parsedDraft.hasRecurrence))

            // Due date/time badge (manual)
            Rectangle {
                visible: root.draftDueDate !== "" || root.draftDueTime !== ""
                height: 20
                width: badgeDateText.implicitWidth + 12
                radius: 10
                color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.15)

                Text {
                    id: badgeDateText
                    anchors.centerIn: parent
                    text: {
                        const dateStr = root.draftDueDate !== ""
                                        ? root.draftDueDate
                                        : ((root.parsedDraft && root.parsedDraft.hasDueDate && root.parsedDraft.dueDate) ? root.parsedDraft.dueDate : "")
                        const timeStr = root.draftDueTime !== ""
                                        ? root.draftDueTime
                                        : ((root.parsedDraft && root.parsedDraft.dueTime) ? root.parsedDraft.dueTime : "")
                        if (dateStr !== "" && timeStr !== "") return dateStr + " " + timeStr
                        if (dateStr !== "") return dateStr
                        return timeStr
                    }
                    textFormat: Text.PlainText
                    color: Theme.accent
                    font.family: "iA Writer Mono"
                    font.pixelSize: 10
                }
            }

            // Effective reminders badge (includes automatic "At due" when a due time exists)
            Rectangle {
                visible: root.draftReminderAt === "" && root.effectiveReminderCount > 0
                height: 20
                width: badgeMultiRemRow.implicitWidth + 12
                radius: 10
                color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.15)

                Row {
                    id: badgeMultiRemRow
                    anchors.centerIn: parent
                    spacing: 4
                    AppIcon {
                        name: "alarm"
                        size: 11
                        color: Theme.accent
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    Text {
                        text: {
                            if (root.effectiveReminderCount === 1) {
                                if (root.defaultAtDueActive && root.draftReminders.length === 0) return qsTr("At due")
                                return root.draftReminders[0].label || ""
                            }
                            return root.effectiveReminderCount + " " + qsTr("reminders")
                        }
                        textFormat: Text.PlainText
                        color: Theme.accent
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                        anchors.verticalCenter: parent.verticalCenter
                    }
                }
            }

            // Reminder badge (legacy single)
            Rectangle {
                visible: root.draftReminders.length === 0 && root.draftReminderAt !== ""
                height: 20
                width: badgeReminderText.implicitWidth + 12
                radius: 10
                color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.15)

                Text {
                    id: badgeReminderText
                    anchors.centerIn: parent
                    text: root.draftReminderAt
                    color: Theme.accent
                    font.family: "iA Writer Mono"
                    font.pixelSize: 10
                }
            }

            // Live parsed due date/time badge (when no manual due date/time is set)
            Rectangle {
                visible: root.draftDueDate === "" && root.draftDueTime === "" && root.parsedDraft !== null && root.parsedDraft !== undefined && root.parsedDraft.hasDueDate
                height: 20
                width: parsedDateRow.implicitWidth + 12
                radius: 10
                color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.15)

                Row {
                    id: parsedDateRow
                    anchors.centerIn: parent
                    spacing: 4
                    AppIcon {
                        name: "calendar"
                        size: 11
                        color: Theme.accent
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    Text {
                        text: {
                            if (!root.parsedDraft || !root.parsedDraft.dueDate) return ""
                            if (root.parsedDraft.dueHasTime && root.parsedDraft.dueTime) {
                                return root.parsedDraft.dueDate + " " + root.parsedDraft.dueTime
                            }
                            return root.parsedDraft.dueDate
                        }
                        textFormat: Text.PlainText
                        color: Theme.accent
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                        anchors.verticalCenter: parent.verticalCenter
                    }
                }
            }

            // Recurrence badge
            Rectangle {
                visible: root.draftRecurrence !== "none"
                height: 20
                width: badgeRecurrenceText.implicitWidth + 12
                radius: 10
                color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.15)

                Text {
                    id: badgeRecurrenceText
                    anchors.centerIn: parent
                    text: {
                        if (root.draftRecurrence === "daily") return qsTr("Daily")
                        if (root.draftRecurrence === "workdays") return qsTr("Weekdays")
                        if (root.draftRecurrence === "weekly") return qsTr("Weekly")
                        if (root.draftRecurrence === "monthly") return qsTr("Monthly")
                        if (root.draftRecurrence === "yearly") return qsTr("Yearly")
                        return ""
                    }
                    color: Theme.accent
                    font.family: "iA Writer Mono"
                    font.pixelSize: 10
                }
            }

            // Subtasks count badge
            Rectangle {
                visible: root.draftSteps.length > 0
                height: 20
                width: badgeStepsText.implicitWidth + 12
                radius: 10
                color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.15)

                Text {
                    id: badgeStepsText
                    anchors.centerIn: parent
                    text: root.draftSteps.length + (root.draftSteps.length === 1 ? " " + qsTr("subtask") : " " + qsTr("subtasks"))
                    color: Theme.accent
                    font.family: "iA Writer Mono"
                    font.pixelSize: 10
                }
            }

            // Live parsed importance badge (!)
            Rectangle {
                visible: root.parsedDraft !== null && root.parsedDraft !== undefined && root.parsedDraft.hasImportance
                height: 20
                width: parsedImportanceRow.implicitWidth + 12
                radius: 10
                color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.25)

                Row {
                    id: parsedImportanceRow
                    anchors.centerIn: parent
                    spacing: 4
                    AppIcon {
                        name: "star-filled"
                        size: 11
                        color: Theme.accent
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    Text {
                        text: qsTr("High")
                        color: Theme.accent
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                        font.bold: true
                        anchors.verticalCenter: parent.verticalCenter
                    }
                }
            }

            // Live parsed target list badge (#Lista)
            Rectangle {
                visible: root.parsedDraft !== null && root.parsedDraft !== undefined && root.parsedDraft.hasTargetList
                height: 20
                width: parsedListRow.implicitWidth + 12
                radius: 10
                color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.15)

                Row {
                    id: parsedListRow
                    anchors.centerIn: parent
                    spacing: 4
                    AppIcon {
                        name: "folder"
                        size: 11
                        color: Theme.accent
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    Text {
                        text: {
                            if (!root.parsedDraft || !root.parsedDraft.targetListName) return ""
                            const n = root.parsedDraft.targetListName
                            return TaskListModel.hasListNamed(n) ? n : ("+ " + n)
                        }
                        textFormat: Text.PlainText
                        color: Theme.accent
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                        anchors.verticalCenter: parent.verticalCenter
                    }
                }
            }

            // Live parsed recurrence badge
            Rectangle {
                visible: root.draftRecurrence === "none" && root.parsedDraft !== null && root.parsedDraft !== undefined && root.parsedDraft.hasRecurrence
                height: 20
                width: parsedRecurrenceRow.implicitWidth + 12
                radius: 10
                color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.15)

                Row {
                    id: parsedRecurrenceRow
                    anchors.centerIn: parent
                    spacing: 4
                    AppIcon {
                        name: "repeat"
                        size: 11
                        color: Theme.accent
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    Text {
                        text: {
                            if (!root.parsedDraft) return ""
                            if (root.parsedDraft.recurrence === "daily") return qsTr("Daily")
                            if (root.parsedDraft.recurrence === "weekly") return qsTr("Weekly")
                            if (root.parsedDraft.recurrence === "monthly") return qsTr("Monthly")
                            if (root.parsedDraft.recurrence === "yearly") return qsTr("Yearly")
                            return root.parsedDraft.recurrence
                        }
                        color: Theme.accent
                        font.family: "iA Writer Mono"
                        font.pixelSize: 10
                        anchors.verticalCenter: parent.verticalCenter
                    }
                }
            }
        }

        // 4 Action Buttons with crisp SVG vector icons
        Row {
            visible: root.showActionButtons
            spacing: 14

            // 1. Due Date (Calendar)
            Item {
                width: 22
                height: 22

                AppIcon {
                    anchors.centerIn: parent
                    name: "calendar"
                    size: 16
                    color: root.draftDueDate !== "" ? Theme.accent : Theme.foreground
                    opacity: root.draftDueDate !== "" ? 1.0 : (mouseDate.containsMouse ? 0.9 : 0.45)
                }

                MouseArea {
                    id: mouseDate
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        remindersPopup.close()
                        recurrencePopup.close()
                        draftStepsPopup.close()
                        datePicker.open()
                    }
                }

                DatePickerPopup {
                    id: datePicker
                    x: -width + parent.width
                    y: root.popupsOpenUpwards ? (-height - 8) : (parent.height + 8)
                    showTimeInput: true
                    dueTime: root.draftDueTime !== "" ? root.draftDueTime : ((root.parsedDraft && root.parsedDraft.dueTime) ? root.parsedDraft.dueTime : "")
                    onDateSelected: function(iso) {
                        root.draftDueDate = iso
                    }
                    onDueTimeSelected: function(hhmm) {
                        root.draftDueTime = hhmm
                    }
                }
            }

            // 2. Multiple Reminders & Due Time (Alarm)
            Item {
                width: 22
                height: 22

                AppIcon {
                    anchors.centerIn: parent
                    name: "alarm"
                    size: 16
                    color: (root.effectiveReminderCount > 0 || root.draftDueTime !== "" || root.draftReminderAt !== "") ? Theme.accent : Theme.foreground
                    opacity: (root.effectiveReminderCount > 0 || root.draftDueTime !== "" || root.draftReminderAt !== "") ? 1.0 : (mouseAlarm.containsMouse ? 0.9 : 0.45)
                }

                MouseArea {
                    id: mouseAlarm
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        datePicker.close()
                        recurrencePopup.close()
                        draftStepsPopup.close()
                        remindersPopup.open()
                    }
                }

                DraftRemindersPopup {
                    id: remindersPopup
                    x: -width + parent.width
                    y: root.popupsOpenUpwards ? (-height - 8) : (parent.height + 8)
                    draftDueTime: root.draftDueTime
                    hasDueTime: root.effectiveHasDueTime
                    atDueOptOut: root.draftAtDueOptOut
                    parsedDueTimeHint: (root.parsedDraft && root.parsedDraft.dueTime) ? root.parsedDraft.dueTime : ""
                    onDueTimeChanged: function(hhmm) {
                        root.draftDueTime = hhmm
                    }
                    onRemindersChanged: function(newReminders) {
                        root.draftReminders = newReminders
                    }
                    onAtDueOptOutToggled: function(optOut) {
                        root.draftAtDueOptOut = optOut
                    }
                }
            }

            // 3. Recurrence (Repeat)
            Item {
                width: 22
                height: 22

                AppIcon {
                    anchors.centerIn: parent
                    name: "repeat"
                    size: 16
                    color: root.draftRecurrence !== "none" ? Theme.accent : Theme.foreground
                    opacity: root.draftRecurrence !== "none" ? 1.0 : (mouseRepeat.containsMouse ? 0.9 : 0.45)
                }

                MouseArea {
                    id: mouseRepeat
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        datePicker.close()
                        remindersPopup.close()
                        draftStepsPopup.close()
                        recurrencePopup.open()
                    }
                }

                RecurrencePopup {
                    id: recurrencePopup
                    x: -width + parent.width
                    y: root.popupsOpenUpwards ? (-height - 8) : (parent.height + 8)
                    onRecurrenceSelected: function(rec) {
                        root.draftRecurrence = rec
                    }
                }
            }

            // 4. Subtasks (Steps)
            Item {
                width: 22
                height: 22

                AppIcon {
                    anchors.centerIn: parent
                    name: "steps"
                    size: 16
                    color: root.draftSteps.length > 0 ? Theme.accent : Theme.foreground
                    opacity: root.draftSteps.length > 0 ? 1.0 : (mouseSteps.containsMouse ? 0.9 : 0.45)
                }

                MouseArea {
                    id: mouseSteps
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        datePicker.close()
                        remindersPopup.close()
                        recurrencePopup.close()
                        draftStepsPopup.open()
                    }
                }

                DraftStepsPopup {
                    id: draftStepsPopup
                    x: -width + parent.width
                    y: root.popupsOpenUpwards ? (-height - 8) : (parent.height + 8)
                    onStepsChanged: function(newSteps) {
                        root.draftSteps = newSteps
                    }
                }
            }
        }
    }
}
