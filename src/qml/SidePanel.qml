import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Models 1.0
import OmaDo.Auth 1.0
import OmaDo.Sync 1.0
import OmaDo.Updater 1.0
import "components"

Rectangle {
    id: root
    width: 240
    color: Theme.surface

    property string inlineRenameId: ""
    signal requestMsLogin()
    signal requestDeprecationInfo()
    signal requestUpdates()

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
                    { id: "special-schedule", name: qsTr("Schedule"), icon: "calendar" },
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
                                if (modelData.id === "special-schedule") return qsTr("Schedule")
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
                // Filter out special lists so they only appear in Section 1
                visible: !model.isSpecial && model.id !== "default-tasks"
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

        // Footer: Login / Sync / User Info + always-accessible Updates button
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            color: mouseAreaFooter.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.04) : "transparent"

            MouseArea {
                id: mouseAreaFooter
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (AuthManager.isAuthenticated) {
                        userMenu.open()
                    } else if (!AuthManager.isAuthenticating) {
                        root.requestMsLogin()
                    }
                }
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 12
                spacing: 6

                // Indicator dot (Green when connected, Accent when authenticating)
                Rectangle {
                    Layout.preferredWidth: 8
                    Layout.preferredHeight: 8
                    radius: 4
                    color: AuthManager.isAuthenticated ? "#4CAF50" : (AuthManager.isAuthenticating ? Theme.accent : "transparent")
                    visible: AuthManager.isAuthenticated || AuthManager.isAuthenticating
                }

                Text {
                    Layout.fillWidth: true
                    text: {
                        if (AuthManager.isAuthenticating) {
                            return qsTr("Connecting...")
                        }
                        if (AuthManager.isAuthenticated) {
                            if (SyncEngine.isSyncing) return qsTr("Syncing...")
                            return AuthManager.userEmail !== "" ? AuthManager.userEmail : (AuthManager.userName !== "" ? AuthManager.userName : qsTr("Connected"))
                        }
                        return qsTr("Log in on MS To Do")
                    }
                    textFormat: Text.PlainText
                    color: AuthManager.isAuthenticated ? Theme.foreground : Theme.accent
                    opacity: AuthManager.isAuthenticated ? 0.8 : 1.0
                    font.family: "iA Writer Mono"
                    font.pixelSize: 11
                    font.bold: !AuthManager.isAuthenticated
                    elide: Text.ElideRight
                }

                // Always-accessible Updates / Channel button (works signed in or out)
                Item {
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 24

                    Rectangle {
                        anchors.fill: parent
                        radius: 4
                        color: mouseAreaFooterUpdates.containsMouse
                               ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.1)
                               : "transparent"
                    }

                    AppIcon {
                        anchors.centerIn: parent
                        name: "arrow-down-up"
                        size: 13
                        color: Updater.updateAvailable ? Theme.accent : Theme.foreground
                        opacity: Updater.updateAvailable ? 1.0 : (mouseAreaFooterUpdates.containsMouse ? 0.9 : 0.55)
                    }

                    Rectangle {
                        visible: Updater.updateAvailable
                        width: 6
                        height: 6
                        radius: 3
                        color: Theme.accent
                        anchors.top: parent.top
                        anchors.right: parent.right
                        anchors.topMargin: 2
                        anchors.rightMargin: 2
                    }

                    MouseArea {
                        id: mouseAreaFooterUpdates
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            root.requestUpdates()
                            Updater.checkForUpdates(true)
                        }
                    }

                    ToolTip {
                        id: footerUpdatesTip
                        visible: mouseAreaFooterUpdates.containsMouse
                        delay: 400
                        text: Updater.updateAvailable
                              ? qsTr("Update to v%1").arg(Updater.latestVersion)
                              : qsTr("Check for updates")
                        contentItem: Text {
                            text: footerUpdatesTip.text
                            textFormat: Text.PlainText
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 10
                        }
                        background: Rectangle {
                            color: Theme.surface
                            border.color: Theme.border
                            border.width: 1
                            radius: 4
                        }
                    }
                }

                // Sync button when authenticated
                Item {
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 24
                    visible: AuthManager.isAuthenticated

                    AppIcon {
                        anchors.centerIn: parent
                        name: "repeat"
                        size: 13
                        color: SyncEngine.isSyncing ? Theme.accent : Theme.foreground
                        opacity: SyncEngine.isSyncing ? 1.0 : (mouseAreaSync.containsMouse ? 0.9 : 0.5)
                    }

                    MouseArea {
                        id: mouseAreaSync
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            SyncEngine.syncNow()
                        }
                    }
                }
            }

            Popup {
                id: userMenu
                x: 8
                y: -height - 8
                width: root.width - 16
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
                    spacing: 3

                    // Header with account email
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.leftMargin: 8
                        Layout.rightMargin: 8
                        Layout.topMargin: 4
                        Layout.bottomMargin: 2
                        spacing: 2

                        Text {
                            text: qsTr("Microsoft Account")
                            color: Theme.foreground
                            opacity: 0.45
                            font.family: "iA Writer Mono"
                            font.pixelSize: 10
                            font.bold: true
                            font.capitalization: Font.AllUppercase
                        }

                        Text {
                            Layout.fillWidth: true
                            text: AuthManager.userEmail !== "" ? AuthManager.userEmail : (AuthManager.userName !== "" ? AuthManager.userName : qsTr("Connected"))
                            textFormat: Text.PlainText
                            color: Theme.foreground
                            font.family: "iA Writer Mono"
                            font.pixelSize: 12
                            font.bold: true
                            elide: Text.ElideRight
                        }
                    }

                    SectionSeparator {
                        Layout.fillWidth: true
                    }

                    // Sync now action
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 32
                        radius: 6
                        color: mouseAreaMenuSync.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08) : "transparent"

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            spacing: 8

                            AppIcon {
                                name: "repeat"
                                size: 14
                                color: Theme.accent
                            }

                            Text {
                                Layout.fillWidth: true
                                text: qsTr("Sync now")
                                color: Theme.foreground
                                font.family: "iA Writer Mono"
                                font.pixelSize: 12
                            }

                            Text {
                                text: "Ctrl+R"
                                color: Theme.foreground
                                opacity: 0.4
                                font.family: "iA Writer Mono"
                                font.pixelSize: 10
                            }
                        }

                        MouseArea {
                            id: mouseAreaMenuSync
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                userMenu.close()
                                SyncEngine.syncNow()
                            }
                        }
                    }

                    // Check for updates action
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 32
                        radius: 6
                        color: mouseAreaMenuUpdates.containsMouse ? Qt.rgba(Theme.foreground.r, Theme.foreground.g, Theme.foreground.b, 0.08) : "transparent"

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            spacing: 8

                            AppIcon {
                                name: "arrow-down-up"
                                size: 13
                                color: Updater.updateAvailable ? Theme.accent : Theme.foreground
                            }

                            Text {
                                Layout.fillWidth: true
                                text: Updater.updateAvailable
                                      ? qsTr("Update to v%1").arg(Updater.latestVersion)
                                      : qsTr("Check for updates")
                                textFormat: Text.PlainText
                                color: Updater.updateAvailable ? Theme.accent : Theme.foreground
                                font.family: "iA Writer Mono"
                                font.pixelSize: 11
                                elide: Text.ElideRight
                            }
                        }

                        MouseArea {
                            id: mouseAreaMenuUpdates
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                userMenu.close()
                                root.requestUpdates()
                                Updater.checkForUpdates(true)
                            }
                        }
                    }

                    // Deprecation notice info action
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 32
                        radius: 6
                        color: mouseAreaMenuDeprecation.containsMouse ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.10) : "transparent"

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            spacing: 8

                            AppIcon {
                                name: "alert-triangle"
                                size: 13
                                color: Theme.accent
                            }

                            Text {
                                Layout.fillWidth: true
                                text: qsTr("MS To Do deprecation info")
                                color: Theme.accent
                                font.family: "iA Writer Mono"
                                font.pixelSize: 11
                                elide: Text.ElideRight
                            }
                        }

                        MouseArea {
                            id: mouseAreaMenuDeprecation
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                userMenu.close()
                                root.requestDeprecationInfo()
                            }
                        }
                    }

                    // Log out action
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 32
                        radius: 6
                        color: mouseAreaMenuLogout.containsMouse ? Qt.rgba(Theme.error.r, Theme.error.g, Theme.error.b, 0.12) : "transparent"

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            spacing: 8

                            AppIcon {
                                name: "close"
                                size: 14
                                color: Theme.error
                            }

                            Text {
                                Layout.fillWidth: true
                                text: qsTr("Log out")
                                color: Theme.error
                                font.family: "iA Writer Mono"
                                font.pixelSize: 12
                            }
                        }

                        MouseArea {
                            id: mouseAreaMenuLogout
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                userMenu.close()
                                AuthManager.logout()
                            }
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
