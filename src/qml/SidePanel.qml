import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Models 1.0
import OmaDo.Sync 1.0
import OmaDo.Updater 1.0
import "components"

Rectangle {
    id: root
    width: 240
    color: Theme.surface

    property string inlineRenameId: ""
    property string syncFeedbackText: ""
    signal requestUpdates()
    signal requestMeshPairing()
    signal requestSettings()

    Connections {
        target: SyncEngine
        function onSyncFinished(success, message) {
            if (!SyncEngine.isLinked) {
                root.syncFeedbackText = qsTr("Local mode — no mesh linked")
            } else if (message === "No mesh peers online") {
                root.syncFeedbackText = qsTr("No mesh peers online")
            } else if (success) {
                root.syncFeedbackText = qsTr("Mesh sync complete")
            } else {
                root.syncFeedbackText = qsTr("Sync failed")
            }
            syncFeedbackTimer.restart()
        }
    }

    Timer {
        id: syncFeedbackTimer
        interval: 2600
        onTriggered: root.syncFeedbackText = ""
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Drag handle for moving window
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 16
            DragHandler {
                target: null
                onActiveChanged: if (active) window.startSystemMove()
            }
        }

        // Section 1: Special Lists (My Day, Schedule, Tasks)
        Column {
            Layout.fillWidth: true
            spacing: 2

            Repeater {
                model: [
                    { id: "special-myday", name: qsTr("My Day"), icon: "sun" },
                    { id: "special-schedule", name: qsTr("Timeline"), icon: "calendar" },
                    { id: "special-tasks", name: qsTr("Tasks"), icon: "tasks" }
                ]

                delegate: Rectangle {
                    width: root.width
                    height: 34
                    color: TaskModel.currentListId === modelData.id ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12) : "transparent"

                    Rectangle {
                        width: 3
                        height: parent.height
                        color: Theme.accent
                        visible: TaskModel.currentListId === modelData.id
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 16
                        anchors.rightMargin: 16
                        spacing: 12

                        AppIcon {
                            name: modelData.icon
                            size: 16
                            color: TaskModel.currentListId === modelData.id ? Theme.accent : Theme.foreground
                        }

                        Text {
                            Layout.fillWidth: true
                            text: {
                                if (modelData.id === "special-myday") return qsTr("My Day")
                                if (modelData.id === "special-schedule") return qsTr("Timeline")
                                if (modelData.id === "special-tasks") return qsTr("Tasks")
                                return modelData.name
                            }
                            color: TaskModel.currentListId === modelData.id ? Theme.accent : Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 13
                            font.bold: TaskModel.currentListId === modelData.id
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            TaskModel.currentListId = modelData.id
                        }
                    }
                }
            }
        }

        SectionSeparator {
            Layout.fillWidth: true
        }

        // Section 2: User Custom Lists
        ListView {
            id: userListsView
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: TaskListModel
            boundsBehavior: Flickable.StopAtBounds

            delegate: Item {
                id: listDelegateItem
                // Filter out special lists and Inbox so they only appear in Section 1
                visible: !model.isSpecial && model.id !== "00000000-0000-4000-8000-000000000001"
                width: userListsView.width
                height: visible ? 34 : 0

                Rectangle {
                    anchors.fill: parent
                    color: TaskModel.currentListId === model.id ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12) : "transparent"

                    Rectangle {
                        width: 3
                        height: parent.height
                        color: Theme.accent
                        visible: TaskModel.currentListId === model.id
                    }

                    MouseArea {
                        id: mouseAreaList
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                        cursorShape: Qt.PointingHandCursor

                        onClicked: (mouse) => {
                            if (mouse.button === Qt.RightButton) {
                                const globalP = mapToItem(Overlay.overlay, mouse.x, mouse.y)
                                listContextMenu.openAt(model.id, model.name !== "" ? model.name : model.displayName, model.icon, globalP)
                            } else {
                                TaskModel.currentListId = model.id
                            }
                        }

                        onDoubleClicked: (mouse) => {
                            if (mouse.button === Qt.LeftButton) {
                                root.inlineRenameId = model.id
                            }
                        }
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 16
                        anchors.rightMargin: 12
                        spacing: 12

                        // UNIFIED ICON: Either emoji or default 3-stripes list icon
                        Item {
                            Layout.preferredWidth: 16
                            Layout.preferredHeight: 16
                            Layout.alignment: Qt.AlignVCenter

                            Text {
                                anchors.centerIn: parent
                                visible: model.icon !== ""
                                text: model.icon
                                textFormat: Text.PlainText
                                font.pixelSize: 14
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }

                            AppIcon {
                                anchors.centerIn: parent
                                visible: model.icon === ""
                                name: "list"
                                size: 15
                                color: TaskModel.currentListId === model.id ? Theme.accent : Theme.foreground
                            }

                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    listIconPickerPopup.openForList(model.id, model.name !== "" ? model.name : model.displayName, model.icon)
                                }
                            }
                        }

                        // Display name: clean name without duplicated emoji
                        Text {
                            Layout.fillWidth: true
                            visible: root.inlineRenameId !== model.id
                            text: model.name !== "" ? model.name : (model.icon !== "" ? model.icon : model.displayName)
                            textFormat: Text.PlainText
                            color: TaskModel.currentListId === model.id ? Theme.accent : Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 13
                            elide: Text.ElideRight
                        }

                        // Inline rename input when active
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 24
                            visible: root.inlineRenameId === model.id
                            color: Theme.surface
                            border.color: Theme.accent
                            border.width: 1
                            radius: 4

                            TextInput {
                                id: inlineRenameInput
                                anchors.fill: parent
                                anchors.leftMargin: 6
                                anchors.rightMargin: 6
                                verticalAlignment: TextInput.AlignVCenter
                                text: model.name !== "" ? model.name : model.displayName
                                color: Theme.foreground
                                font.family: "iA Writer Mono"
                                font.pixelSize: 12
                                selectByMouse: true

                                onAccepted: {
                                    if (text.trim().length > 0) {
                                        TaskListModel.renameList(model.id, text.trim())
                                    }
                                    root.inlineRenameId = ""
                                }

                                Keys.onEscapePressed: {
                                    root.inlineRenameId = ""
                                }

                                Connections {
                                    target: root
                                    function onInlineRenameIdChanged() {
                                        if (root.inlineRenameId === model.id) {
                                            inlineRenameInput.text = model.name !== "" ? model.name : model.displayName
                                            inlineRenameInput.forceActiveFocus()
                                            inlineRenameInput.selectAll()
                                        }
                                    }
                                }
                            }
                        }

                        // Delete list button (hover)
                        Item {
                            z: 2
                            Layout.preferredWidth: 24
                            Layout.preferredHeight: 24
                            visible: (mouseAreaList.containsMouse || mouseAreaTrash.containsMouse) && root.inlineRenameId !== model.id

                            AppIcon {
                                anchors.centerIn: parent
                                name: "trash"
                                size: 13
                                color: mouseAreaTrash.containsMouse ? Theme.accent : Theme.foreground
                                opacity: mouseAreaTrash.containsMouse ? 1.0 : 0.6
                            }

                            MouseArea {
                                id: mouseAreaTrash
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    if (TaskModel.currentListId === model.id) {
                                        TaskModel.currentListId = "special-myday"
                                    }
                                    TaskListModel.deleteList(model.id)
                                }
                            }
                        }
                    }
                }
            }
        }

        // Add new list input
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 36
            color: "transparent"

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 10

                AppIcon {
                    name: "plus"
                    size: 14
                    color: Theme.accent
                }

                TextInput {
                    id: newListInput
                    Layout.fillWidth: true
                    color: Theme.foreground
                    font.family: "iA Writer Mono"
                    font.pixelSize: 13
                    verticalAlignment: TextInput.AlignVCenter
                    selectByMouse: true

                    Text {
                        text: qsTr("New list...")
                        color: Theme.foreground
                        opacity: 0.4
                        font.family: "iA Writer Mono"
                        font.pixelSize: 13
                        visible: newListInput.text.length === 0
                        anchors.verticalCenter: parent.verticalCenter
                    }

                    onAccepted: {
                        if (text.trim().length > 0) {
                            TaskListModel.createList(text.trim())
                            text = ""
                        }
                    }
                }
            }
        }

        // SectionSeparator before Footer
        SectionSeparator {
            Layout.fillWidth: true
        }

        // Footer: P2P Mesh status (click -> MeshPairingDialog), Update dot, Sync (Ctrl+R), Settings (Ctrl+,)
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            color: mouseAreaFooter.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.04) : "transparent"

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 10
                spacing: 6

                // Left clickable area: opens MeshPairingDialog
                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    RowLayout {
                        anchors.fill: parent
                        spacing: 8

                        Rectangle {
                            Layout.preferredWidth: 8
                            Layout.preferredHeight: 8
                            radius: 4
                            color: SyncEngine.isSyncing
                                   ? Theme.accent
                                   : (SyncEngine.activePeerCount > 0 ? "#4CAF50" : Theme.border)
                        }

                        Text {
                            Layout.fillWidth: true
                            text: {
                                if (SyncEngine.isSyncing) return qsTr("Syncing...")
                                if (!SyncEngine.isLinked) return qsTr("Link P2P mesh")
                                if (SyncEngine.activePeerCount > 0) return qsTr("Mesh: %1 active").arg(SyncEngine.activePeerCount)
                                return qsTr("Mesh linked")
                            }
                            textFormat: Text.PlainText
                            color: Theme.foreground
                            opacity: 0.85
                            font.family: "iA Writer Mono"
                            font.pixelSize: 11
                            elide: Text.ElideRight
                        }
                    }

                    MouseArea {
                        id: mouseAreaFooter
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.requestMeshPairing()
                    }

                    ToolTip {
                        id: footerTip
                        visible: mouseAreaFooter.containsMouse
                        delay: 300
                        text: qsTr("Manage P2P Mesh")
                        contentItem: Text {
                            text: footerTip.text
                            textFormat: Text.PlainText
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

                // Update dot if an update is ready
                Rectangle {
                    visible: Updater.updateAvailable
                    Layout.preferredWidth: 7
                    Layout.preferredHeight: 7
                    radius: 3.5
                    color: Theme.accent

                    MouseArea {
                        id: mouseAreaUpdateDot
                        anchors.fill: parent
                        anchors.margins: -4
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.requestUpdates()
                    }

                    ToolTip {
                        id: updateDotTip
                        visible: mouseAreaUpdateDot.containsMouse
                        delay: 200
                        text: qsTr("Update to v%1").arg(Updater.latestVersion)
                        contentItem: Text {
                            text: updateDotTip.text
                            textFormat: Text.PlainText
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

                // Sync button (Ctrl+R)
                Item {
                    Layout.preferredWidth: 22
                    Layout.preferredHeight: 22

                    AppIcon {
                        id: syncIcon
                        anchors.centerIn: parent
                        name: "repeat"
                        size: 13
                        color: (SyncEngine.isSyncing || root.syncFeedbackText !== "") ? Theme.accent : Theme.foreground
                        opacity: SyncEngine.isSyncing ? 1.0 : (mouseAreaSync.containsMouse ? 0.95 : 0.55)

                        RotationAnimator on rotation {
                            from: 0
                            to: 360
                            duration: 900
                            loops: Animation.Infinite
                            running: SyncEngine.isSyncing
                            onRunningChanged: if (!running) syncIcon.rotation = 0
                        }
                    }

                    MouseArea {
                        id: mouseAreaSync
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: SyncEngine.syncNow()
                    }

                    ToolTip {
                        id: syncTip
                        visible: mouseAreaSync.containsMouse || root.syncFeedbackText !== ""
                        delay: root.syncFeedbackText !== "" ? 0 : 300
                        text: root.syncFeedbackText !== ""
                              ? root.syncFeedbackText
                              : qsTr("Sync with mesh peers (Ctrl+R)")
                        contentItem: Text {
                            text: syncTip.text
                            textFormat: Text.PlainText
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

                // Settings button (Ctrl+,)
                Item {
                    Layout.preferredWidth: 22
                    Layout.preferredHeight: 22

                    AppIcon {
                        anchors.centerIn: parent
                        name: "settings"
                        size: 13
                        color: Theme.foreground
                        opacity: mouseAreaSettings.containsMouse ? 0.95 : 0.55
                    }

                    MouseArea {
                        id: mouseAreaSettings
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.requestSettings()
                    }

                    ToolTip {
                        id: settingsTip
                        visible: mouseAreaSettings.containsMouse
                        delay: 300
                        text: qsTr("Settings (Ctrl+,)")
                        contentItem: Text {
                            text: settingsTip.text
                            textFormat: Text.PlainText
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
        }
    }

    ListContextMenu {
        id: listContextMenu
        onRenameRequested: (listId, currentName) => {
            root.inlineRenameId = listId
        }
        onChangeIconRequested: (listId, currentName, currentIcon) => {
            listIconPickerPopup.openForList(listId, currentName, currentIcon)
        }
    }

    ListIconPickerPopup {
        id: listIconPickerPopup
    }

    Component.onCompleted: {
        TaskListModel.loadLists()
        TaskModel.currentListId = "special-myday"
    }
}
