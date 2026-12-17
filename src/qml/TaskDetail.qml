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
            var cleanTitle = titleInput.text.trim()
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
                        width: 24
                        height: 24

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
                        width: 24
                        height: 24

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

                // Due Date Button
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
                            text: (root.task && root.task.dueDate !== "") ? (qsTr("Due: ") + root.task.dueDate) : qsTr("Add due date")
                            color: (root.task && root.task.dueDate !== "") ? Theme.accent : Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 12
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
                            TaskModel.updateTaskDueDate(root.selectedIndex, isoDate)
                        }
                    }
                }

                // Reminder Button
                Rectangle {
                    id: reminderBtn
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
                            name: "alarm"
                            size: 15
                            color: (root.task && root.task.reminderAt !== "") ? Theme.accent : Theme.foreground
                            opacity: 0.7
                        }

                        Text {
                            Layout.fillWidth: true
                            text: (root.task && root.task.reminderAt !== "") ? (qsTr("Remind: ") + root.task.reminderAt) : qsTr("Remind me")
                            color: (root.task && root.task.reminderAt !== "") ? Theme.accent : Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 12
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: detailTimePicker.open()
                    }

                    TimePickerPopup {
                        id: detailTimePicker
                        x: parent.width - width
                        y: parent.height + 4
                        onTimeSelected: function(isoTime) {
                            TaskModel.updateTaskReminder(root.selectedIndex, isoTime)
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

                property var detectedUrls: {
                    var combined = (titleInput.text || "") + "\n" + (bodyArea.text || "")
                    var matches = combined.match(/https?:\/\/[^\s]+/g)
                    return matches ? matches : []
                }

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
                            onClicked: Qt.openUrlExternally(modelData)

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
