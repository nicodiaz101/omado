import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OmaDo.Theme 1.0
import OmaDo.Models 1.0
import OmaDo.Sync 1.0
import OmaDo.Updater 1.0
import OmaDo.Weather 1.0
import "components"

ApplicationWindow {
    id: window
    width: 960
    height: 620
    minimumWidth: 640
    minimumHeight: 460
    visible: true
    title: "OmaDo"

    color: Theme.background

    onActiveChanged: {
        Weather.setWindowActive(window.active)
        TimelineModel.setWindowActive(window.active)
    }

    ShortcutHelpOverlay {
        id: helpOverlay
    }

    QuickAddGuideDialog {
        id: quickAddGuideDialog
    }

    UpdateDialog {
        id: updateDialog
    }

    MeshPairingDialog {
        id: meshPairingDialog
    }

    SettingsDialog {
        id: settingsDialog
        onOpenMeshRequested: meshPairingDialog.open()
        onOpenUpdatesRequested: {
            updateDialog.open()
            Updater.checkForUpdates(true)
        }
    }

    Rectangle {
        anchors.fill: parent
        color: Theme.background
        clip: true

        RowLayout {
            anchors.fill: parent
            spacing: 0

            SidePanel {
                Layout.fillHeight: true
                Layout.preferredWidth: 240
                onRequestUpdates: updateDialog.open()
                onRequestMeshPairing: meshPairingDialog.open()
                onRequestSettings: settingsDialog.open()
            }

            Rectangle {
                Layout.fillHeight: true
                Layout.preferredWidth: 1
                color: Theme.border
                opacity: 0.6
            }

            TaskView {
                id: taskView
                Layout.fillHeight: true
                Layout.fillWidth: true
                onOpenQuickAddGuide: quickAddGuideDialog.open()
            }
        }
    }

    function isTextEntryFocused() {
        if (helpOverlay.visible || quickAddGuideDialog.visible ||
            updateDialog.visible || meshPairingDialog.visible ||
            settingsDialog.visible) {
            return true
        }
        if (!window.activeFocusItem) return false
        return (window.activeFocusItem instanceof TextInput) ||
               (window.activeFocusItem instanceof TextEdit)
    }

    // Keyboard Shortcuts for full productivity
    Shortcut {
        sequence: "Ctrl+R"
        onActivated: SyncEngine.syncNow()
    }

    Shortcut {
        sequence: "Ctrl+,"
        onActivated: settingsDialog.open()
    }

    Shortcut {
        sequence: "Ctrl+Q"
        onActivated: Qt.quit()
    }

    Shortcut {
        sequence: "N"
        enabled: !window.isTextEntryFocused()
        onActivated: taskView.inputBar.focusInput()
    }

    Shortcut {
        sequence: "Escape"
        onActivated: {
            if (helpOverlay.visible) {
                helpOverlay.close()
                return
            }
            if (quickAddGuideDialog.visible) {
                quickAddGuideDialog.close()
                return
            }
            if (updateDialog.visible) {
                updateDialog.close()
                return
            }
            if (meshPairingDialog.visible) {
                meshPairingDialog.close()
                return
            }
            if (settingsDialog.visible) {
                settingsDialog.close()
                return
            }
            if (TaskModel.selectedIndex >= 0) {
                TaskModel.selectedIndex = -1
            }
        }
    }

    Shortcut {
        sequence: "Delete"
        enabled: !window.isTextEntryFocused()
        onActivated: {
            if (TaskModel.selectedIndex >= 0) {
                TaskModel.deleteTask(TaskModel.selectedIndex)
            }
        }
    }

    Shortcut {
        sequence: "Space"
        enabled: !window.isTextEntryFocused()
        onActivated: {
            if (TaskModel.selectedIndex >= 0) {
                TaskModel.toggleTaskCompletion(TaskModel.selectedIndex)
            }
        }
    }

    Shortcut {
        sequence: "Down"
        enabled: !window.isTextEntryFocused()
        onActivated: {
            if (TaskModel.count > 0) {
                if (TaskModel.selectedIndex < TaskModel.count - 1) {
                    TaskModel.selectedIndex++
                } else if (TaskModel.selectedIndex < 0) {
                    TaskModel.selectedIndex = 0
                }
            }
        }
    }

    Shortcut {
        sequence: "J"
        enabled: !window.isTextEntryFocused()
        onActivated: {
            if (TaskModel.count > 0) {
                if (TaskModel.selectedIndex < TaskModel.count - 1) {
                    TaskModel.selectedIndex++
                } else if (TaskModel.selectedIndex < 0) {
                    TaskModel.selectedIndex = 0
                }
            }
        }
    }

    Shortcut {
        sequence: "Up"
        enabled: !window.isTextEntryFocused()
        onActivated: {
            if (TaskModel.count > 0) {
                if (TaskModel.selectedIndex > 0) {
                    TaskModel.selectedIndex--
                }
            }
        }
    }

    Shortcut {
        sequence: "K"
        enabled: !window.isTextEntryFocused()
        onActivated: {
            if (TaskModel.count > 0) {
                if (TaskModel.selectedIndex > 0) {
                    TaskModel.selectedIndex--
                }
            }
        }
    }

    Shortcut {
        sequence: "Ctrl+1"
        onActivated: TaskModel.currentListId = "special-myday"
    }

    Shortcut {
        sequence: "Ctrl+2"
        onActivated: TaskModel.currentListId = "special-schedule"
    }

    Shortcut {
        sequence: "Ctrl+3"
        onActivated: TaskModel.currentListId = "special-tasks"
    }

    Shortcut {
        sequence: "?"
        enabled: !window.isTextEntryFocused()
        onActivated: helpOverlay.open()
    }
}
