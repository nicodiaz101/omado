import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Models 1.0
import OmaDo.Updater 1.0
import "components"

Item {
    id: root

    signal openQuickAddGuide()
    signal openUpdates()

    property alias inputBar: inputBar

    function getListTitle() {
        if (TaskModel.currentListId === "special-myday") return qsTr("My Day")
        if (TaskModel.currentListId === "special-schedule") return qsTr("Schedule")
        if (TaskModel.currentListId === "special-tasks") return qsTr("Tasks")
        
        var name = TaskListModel.getListName(TaskModel.currentListId)
        if (name && name !== "") return name
        return qsTr("Tasks")
    }

    function getListIcon() {
        if (TaskModel.currentListId === "special-myday") return ""
        if (TaskModel.currentListId === "special-schedule") return ""
        if (TaskModel.currentListId === "special-tasks") return ""
        
        return TaskListModel.getListIcon(TaskModel.currentListId)
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        // Main Tasks Area
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            ColumnLayout {
                anchors.fill: parent
                spacing: 0

                // Top list title header (Stable alignment)
                Item {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 52

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 20
                        anchors.rightMargin: 20
                        spacing: 8

                        Text {
                            visible: root.getListIcon() !== ""
                            text: root.getListIcon()
                            textFormat: Text.PlainText
                            font.pixelSize: 20
                            Layout.alignment: Qt.AlignVCenter
                        }

                        Text {
                            text: root.getListTitle()
                            textFormat: Text.PlainText
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 18
                            font.bold: true
                            Layout.alignment: Qt.AlignVCenter
                        }

                        Item { Layout.fillWidth: true }

                        // Overdue Suggestions Button (visible in My Day when overdueCount > 0)
                        Rectangle {
                            id: overdueBtn
                            visible: TaskModel.currentListId === "special-myday" && TaskModel.overdueCount > 0
                            implicitHeight: 24
                            implicitWidth: overdueRow.implicitWidth + 14
                            Layout.preferredHeight: implicitHeight
                            Layout.preferredWidth: implicitWidth
                            Layout.alignment: Qt.AlignVCenter
                            radius: 12
                            color: overdueArea.containsMouse
                                   ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.25)
                                   : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.15)
                            border.color: Theme.accent
                            border.width: 1

                            Row {
                                id: overdueRow
                                anchors.centerIn: parent
                                spacing: 5

                                AppIcon {
                                    name: "sparkles"
                                    size: 13
                                    color: Theme.accent
                                    anchors.verticalCenter: parent.verticalCenter
                                }

                                Text {
                                    text: TaskModel.overdueCount + " " + qsTr("suggestions")
                                    color: Theme.accent
                                    font.family: "iA Writer Mono"
                                    font.pixelSize: 11
                                    font.bold: true
                                    anchors.verticalCenter: parent.verticalCenter
                                }
                            }

                            MouseArea {
                                id: overdueArea
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: suggestionsPopup.open()
                            }

                            MyDaySuggestionsPopup {
                                id: suggestionsPopup
                                y: parent.height + 6
                                x: parent.width - width
                            }
                        }

                        // Quick Add Guide & Shortcut Button
                        Rectangle {
                            id: quickAddBtn
                            implicitHeight: 22
                            implicitWidth: quickAddRow.implicitWidth + 14
                            Layout.preferredHeight: implicitHeight
                            Layout.preferredWidth: implicitWidth
                            Layout.alignment: Qt.AlignVCenter
                            radius: 11
                            color: mouseAreaQuickAdd.containsMouse
                                   ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.22)
                                   : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
                            border.color: Theme.accent
                            border.width: 1

                            Behavior on color { ColorAnimation { duration: 120 } }

                            Row {
                                id: quickAddRow
                                anchors.centerIn: parent
                                spacing: 4

                                AppIcon {
                                    name: "sparkles"
                                    size: 11
                                    color: Theme.accent
                                    anchors.verticalCenter: parent.verticalCenter
                                }

                                Text {
                                    text: qsTr("Quick Add")
                                    color: Theme.accent
                                    font.family: "iA Writer Mono"
                                    font.pixelSize: 11
                                    font.bold: true
                                    anchors.verticalCenter: parent.verticalCenter
                                }
                            }

                            MouseArea {
                                id: mouseAreaQuickAdd
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: root.openQuickAddGuide()
                            }

                            ToolTip {
                                id: quickAddToolTip
                                visible: mouseAreaQuickAdd.containsMouse
                                delay: 300
                                text: qsTr("Quick Add syntax & Hyprland shortcut")

                                contentItem: Text {
                                    text: quickAddToolTip.text
                                    font.family: "iA Writer Mono"
                                    font.pixelSize: 11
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

                        // Sort Button: Order by due date / reminder
                        Rectangle {
                            id: sortToggleBtn
                            implicitHeight: 22
                            implicitWidth: 22
                            Layout.preferredHeight: implicitHeight
                            Layout.preferredWidth: implicitWidth
                            Layout.alignment: Qt.AlignVCenter
                            radius: 11
                            color: TaskModel.sortByDueDate
                                   ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.15)
                                   : (mouseAreaSort.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08) : Qt.rgba(Theme.border.r, Theme.border.g, Theme.border.b, 0.25))
                            border.color: TaskModel.sortByDueDate ? Theme.accent : (mouseAreaSort.containsMouse ? Theme.border : "transparent")
                            border.width: 1

                            Behavior on color { ColorAnimation { duration: 120 } }
                            Behavior on border.color { ColorAnimation { duration: 120 } }

                            AppIcon {
                                anchors.centerIn: parent
                                name: "arrow-down-up"
                                size: 13
                                color: TaskModel.sortByDueDate ? Theme.accent : Theme.foreground
                                opacity: TaskModel.sortByDueDate ? 1.0 : (mouseAreaSort.containsMouse ? 0.9 : 0.6)
                            }

                            MouseArea {
                                id: mouseAreaSort
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: TaskModel.sortByDueDate = !TaskModel.sortByDueDate
                            }

                            ToolTip {
                                id: sortToolTip
                                visible: mouseAreaSort.containsMouse
                                delay: 300
                                text: TaskModel.sortByDueDate ? qsTr("Restore default order") : qsTr("Sort by due date and reminder")

                                contentItem: Text {
                                    text: sortToolTip.text
                                    font.family: "iA Writer Mono"
                                    font.pixelSize: 11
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

                        // Filter Button: Hide / Show completed tasks
                        Rectangle {
                            id: filterToggleBtn
                            implicitHeight: 22
                            implicitWidth: 22
                            Layout.preferredHeight: implicitHeight
                            Layout.preferredWidth: implicitWidth
                            Layout.alignment: Qt.AlignVCenter
                            radius: 11
                            color: TaskModel.hideCompleted
                                   ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.15)
                                   : (mouseAreaFilter.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08) : Qt.rgba(Theme.border.r, Theme.border.g, Theme.border.b, 0.25))
                            border.color: TaskModel.hideCompleted ? Theme.accent : (mouseAreaFilter.containsMouse ? Theme.border : "transparent")
                            border.width: 1

                            Behavior on color { ColorAnimation { duration: 120 } }
                            Behavior on border.color { ColorAnimation { duration: 120 } }

                            AppIcon {
                                anchors.centerIn: parent
                                name: TaskModel.hideCompleted ? "eye-off" : "eye"
                                size: 13
                                color: TaskModel.hideCompleted ? Theme.accent : Theme.foreground
                                opacity: TaskModel.hideCompleted ? 1.0 : (mouseAreaFilter.containsMouse ? 0.9 : 0.6)
                            }

                            MouseArea {
                                id: mouseAreaFilter
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: TaskModel.hideCompleted = !TaskModel.hideCompleted
                            }

                            ToolTip {
                                id: filterToolTip
                                visible: mouseAreaFilter.containsMouse
                                delay: 300
                                text: TaskModel.hideCompleted ? qsTr("Show completed tasks") : qsTr("Hide completed tasks")

                                contentItem: Text {
                                    text: filterToolTip.text
                                    font.family: "iA Writer Mono"
                                    font.pixelSize: 11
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

                        // Count Badge
                        Rectangle {
                            Layout.preferredHeight: 22
                            Layout.preferredWidth: countText.implicitWidth + 16
                            radius: 11
                            color: Qt.rgba(Theme.border.r, Theme.border.g, Theme.border.b, 0.4)

                            Text {
                                id: countText
                                anchors.centerIn: parent
                                text: TaskModel.count + (TaskModel.count === 1 ? " " + qsTr("task") : " " + qsTr("tasks"))
                                color: Theme.foreground
                                opacity: 0.7
                                font.family: "iA Writer Mono"
                                font.pixelSize: 11
                            }
                        }

                        // Update Status Pill (clickable to open UpdateDialog)
                        Rectangle {
                            id: updateBtn
                            readonly property bool hasNotice: Updater.updateAvailable
                                                              || Updater.state === "downloading"
                                                              || Updater.state === "verifying"
                                                              || Updater.state === "applying"
                                                              || Updater.state === "installed_restart_required"
                                                              || Updater.state === "error"
                            Layout.preferredHeight: 22
                            Layout.preferredWidth: updateLabel.implicitWidth + 14
                            Layout.alignment: Qt.AlignVCenter
                            radius: 11
                            color: Updater.state === "error"
                                   ? Qt.rgba(Theme.error.r, Theme.error.g, Theme.error.b, 0.14)
                                   : (hasNotice
                                      ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, updateArea.containsMouse ? 0.25 : 0.14)
                                      : (updateArea.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08) : "transparent"))
                            border.color: Updater.state === "error"
                                          ? Theme.error
                                          : (hasNotice ? Theme.accent : (updateArea.containsMouse ? Theme.border : "transparent"))
                            border.width: 1

                            Text {
                                id: updateLabel
                                anchors.centerIn: parent
                                textFormat: Text.PlainText
                                text: {
                                    if (Updater.state === "installed_restart_required") return qsTr("↻ Restart")
                                    if (Updater.state === "downloading") return qsTr("↓ %1%").arg(Updater.downloadProgress)
                                    if (Updater.state === "verifying" || Updater.state === "applying") return "↻ ..."
                                    if (Updater.state === "error") return qsTr("! Update")
                                    if (Updater.updateAvailable) return qsTr("↑ v%1").arg(Updater.latestVersion)
                                    return "v" + Updater.currentVersion
                                }
                                color: Updater.state === "error"
                                       ? Theme.error
                                       : (updateBtn.hasNotice ? Theme.accent : Theme.foreground)
                                opacity: updateBtn.hasNotice ? 1.0 : (updateArea.containsMouse ? 0.85 : 0.45)
                                font.family: "iA Writer Mono"
                                font.pixelSize: 10
                                font.bold: updateBtn.hasNotice
                            }

                            MouseArea {
                                id: updateArea
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: root.openUpdates()
                            }

                            ToolTip {
                                id: updateToolTip
                                visible: updateArea.containsMouse
                                delay: 300
                                text: qsTr("OmaDo Updates")

                                contentItem: Text {
                                    text: updateToolTip.text
                                    font.family: "iA Writer Mono"
                                    font.pixelSize: 11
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

                    DragHandler {
                        target: null
                        onActiveChanged: if (active) window.startSystemMove()
                    }
                }

                // Tasks List
                ListView {
                    id: listView
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.leftMargin: 12
                    Layout.rightMargin: 12
                    Layout.bottomMargin: 8
                    spacing: 4
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds

                    model: TaskModel
                    delegate: TaskDelegate {}

                    section.property: TaskModel.currentListId === "special-schedule" ? "dueDate" : ""
                    section.criteria: ViewSection.FullString
                    section.delegate: Item {
                        width: listView.width
                        height: 28

                        Text {
                            anchors.left: parent.left
                            anchors.leftMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            text: {
                                var todayIso = Qt.formatDate(new Date(), "yyyy-MM-dd")
                                var tom = new Date()
                                tom.setDate(tom.getDate() + 1)
                                var tomIso = Qt.formatDate(tom, "yyyy-MM-dd")
                                if (section === todayIso) return qsTr("Today") + " — " + section
                                if (section === tomIso) return qsTr("Tomorrow") + " — " + section
                                return section
                            }
                            color: Theme.subtext
                            font.family: "iA Writer Mono"
                            font.pixelSize: 11
                            font.bold: true
                        }
                    }

                    // Empty state placeholder
                    Column {
                        anchors.centerIn: parent
                        spacing: 12
                        visible: TaskModel.count === 0

                        AppIcon {
                            anchors.horizontalCenter: parent.horizontalCenter
                            name: "tasks"
                            size: 32
                            color: Theme.border
                            opacity: 0.6
                        }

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

                // InputBar fixed at the bottom
                InputBar {
                    id: inputBar
                    Layout.fillWidth: true
                }
            }
        }

        // Slide-in Task Detail Panel
        TaskDetail {
            id: detailPanel
            Layout.fillHeight: true
            Layout.preferredWidth: isOpen ? 320 : 0
            visible: isOpen
        }
    }
}
