import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Button {
    id: control
    objectName: "profileButton"
    required property bool compact
    required property var errorText
    readonly property bool menuVisible: menu.visible
    readonly property string activeName: daemonClient.status.activeProfile?.name ?? ""
    readonly property bool unsaved: daemonClient.status.unsavedChanges ?? false

    visible: daemonClient.connected
    enabled: daemonClient.connected
    implicitWidth: Math.min(320, Math.max(150, implicitContentWidth + 28))
    implicitHeight: compact ? 30 : 34
    verticalPadding: 0
    leftPadding: 12
    rightPadding: 12
    topInset: 0
    bottomInset: 0
    Accessible.name: activeName ? qsTr("Profiles, active: %1").arg(activeName) : qsTr("Profiles")
    Accessible.description: unsaved ? qsTr("Unsaved changes") : ""
    onClicked: openMenu()
    Keys.onReturnPressed: openMenu()
    Keys.onEnterPressed: openMenu()

    function openMenu() {
        if (enabled && !menu.visible && !daemonClient.profileBusy) {
            forceActiveFocus()
            menu.open()
        }
    }

    onVisibleChanged: {
        if (!visible)
            menu.close()
    }
    onActiveNameChanged: {
        if (menu.visible && !menu.action && !daemonClient.profileBusy)
            daemonClient.profile("list")
    }

    background: Rectangle {
        radius: Math.max(4, theme.radius)
        color: control.hovered || menu.visible ? theme.selection : theme.surface
        border.width: control.visualFocus ? 2 : 1
        border.color: control.visualFocus || menu.visible ? theme.accent : theme.border
    }
    contentItem: RowLayout {
        spacing: 8
        Label {
            objectName: "activeProfileName"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: control.activeName || qsTr("Profiles")
            textFormat: Text.PlainText
            elide: Text.ElideRight
            color: theme.foreground
            font.pixelSize: control.compact ? 12 : 13
        }
        Label {
            objectName: "profileUnsaved"
            visible: control.unsaved
            text: qsTr("Unsaved")
            color: theme.warning
            font.pixelSize: 12
            font.bold: true
        }
        Label {
            text: qsTr("▾")
            color: theme.secondaryText
        }
    }

    component ActionButton: Button {
        property bool primary: false
        property bool destructive: false
        flat: true
        verticalPadding: 0
        leftPadding: 11
        rightPadding: 11
        topInset: 0
        bottomInset: 0
        implicitHeight: 32
        enabled: !daemonClient.profileBusy && daemonClient.connected
        Accessible.name: text
        Keys.onReturnPressed: click()
        Keys.onEnterPressed: click()
        background: Rectangle {
            radius: Math.max(4, theme.radius)
            color: parent.primary ? theme.accent : parent.hovered ? theme.selection : "transparent"
            border.width: parent.visualFocus ? 2 : 1
            border.color: parent.visualFocus ? theme.foreground : parent.primary ? theme.accent : theme.border
        }
        contentItem: Label {
            text: parent.text
            color: parent.primary ? theme.accentForeground : parent.destructive ? theme.error : theme.foreground
            font.pixelSize: 13
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }

    Popup {
        id: menu
        objectName: "profileMenu"
        width: 388
        x: (control.width - width) / 2
        y: control.height + 6
        margins: 8
        padding: 16
        modal: true
        dim: false
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle {
            color: theme.background
            border.color: theme.border
            radius: Math.max(6, theme.radius)
        }

        property string action: ""
        property string targetName: ""
        property string error: ""
        readonly property string selectedName: list.model[list.currentIndex]?.name ?? ""
        readonly property bool deleting: action === "delete"

        function focusList() {
            if (list.count)
                list.forceActiveFocus(Qt.TabFocusReason)
            else
                create.forceActiveFocus(Qt.TabFocusReason)
        }

        function edit(operation) {
            error = ""
            targetName = selectedName
            action = operation
            if (deleting) {
                cancel.forceActiveFocus(Qt.TabFocusReason)
            } else {
                nameField.text = operation === "rename" ? targetName : ""
                nameField.forceActiveFocus()
                nameField.selectAll()
            }
        }

        function cancelEdit() {
            error = ""
            action = ""
            focusList()
        }

        function submit() {
            if (action === "save")
                daemonClient.profile(action, nameField.text)
            else
                daemonClient.profile(action, targetName, nameField.text)
        }

        onAboutToShow: {
            action = ""
            error = ""
            daemonClient.profile("list")
        }
        onClosed: {
            if (control.visible)
                control.forceActiveFocus(Qt.TabFocusReason)
        }

        Connections {
            target: daemonClient
            function onProfileFinished(operation, failure) {
                if (!menu.visible)
                    return
                menu.error = failure
                if (failure) {
                    if (menu.action && !menu.deleting)
                        nameField.forceActiveFocus()
                    else if (menu.deleting)
                        cancel.forceActiveFocus(Qt.TabFocusReason)
                    else
                        menu.focusList()
                    return
                }
                if (operation === "apply") {
                    menu.close()
                    return
                }
                const name = operation === "rename" || operation === "duplicate"
                    ? nameField.text.trim() : control.activeName
                menu.action = ""
                if (list.count)
                    list.currentIndex = Math.max(0, list.model.findIndex(p => p.name === name))
                // The view keeps its old offset when the index is unchanged.
                Qt.callLater(() => list.positionViewAtIndex(list.currentIndex, ListView.Contain))
                menu.focusList()
            }
        }

        contentItem: ColumnLayout {
            spacing: 12
            Keys.onEscapePressed: event => {
                if (menu.action)
                    menu.cancelEdit()
                else
                    menu.close()
            }

            RowLayout {
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    text: menu.action === "save" ? qsTr("New profile")
                        : menu.action === "rename" ? qsTr("Rename profile")
                        : menu.action === "duplicate" ? qsTr("Duplicate profile")
                        : menu.deleting ? qsTr("Delete profile?") : qsTr("Profiles")
                    color: theme.foreground
                    font.pixelSize: 16
                    font.bold: true
                }
                ActionButton {
                    id: create
                    objectName: "newProfile"
                    visible: !menu.action
                    text: qsTr("New profile")
                    onClicked: menu.edit("save")
                }
            }

            RowLayout {
                visible: !menu.action && control.unsaved
                Layout.fillWidth: true
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 3
                    Label {
                        text: qsTr("Unsaved changes")
                        color: theme.warning
                        font.bold: true
                        font.pixelSize: 13
                    }
                    Label {
                        text: qsTr("Applying a profile discards them.")
                        color: theme.secondaryText
                        font.pixelSize: 12
                    }
                }
                Item { Layout.fillWidth: true }
                ActionButton {
                    objectName: "updateProfile"
                    text: qsTr("Update")
                    primary: true
                    onClicked: daemonClient.profile("update", control.activeName)
                }
            }

            Label {
                objectName: "emptyProfiles"
                visible: !menu.action && !list.count && !menu.error && !daemonClient.profileBusy
                text: qsTr("No profiles yet. Save your current setup to get started.")
                color: theme.secondaryText
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
            PanelScrollView {
                visible: !menu.action && list.count > 0
                Layout.fillWidth: true
                Layout.leftMargin: -12
                Layout.rightMargin: -12
                Layout.preferredHeight: Math.min(list.count, control.compact ? 4 : 6) * 36
                verticalInset: 0
                contentItem: ListView {
                    id: list
                    objectName: "profileList"
                    model: daemonClient.profiles
                    activeFocusOnTab: true
                    Accessible.name: qsTr("Profiles")
                    clip: true
                    highlightMoveDuration: 0
                    // The popup settles its height only after opening in a resized window.
                    onHeightChanged: positionViewAtIndex(currentIndex, ListView.Contain)
                    Keys.onReturnPressed: apply.click()
                    Keys.onEnterPressed: apply.click()
                    delegate: ItemDelegate {
                        id: row
                        required property int index
                        required property var modelData
                        width: ListView.view.width
                        height: 36
                        padding: 0
                        horizontalPadding: 10
                        focusPolicy: Qt.NoFocus
                        highlighted: ListView.isCurrentItem
                        Accessible.name: modelData.name
                        onClicked: {
                            list.currentIndex = index
                            list.forceActiveFocus()
                        }
                        onDoubleClicked: apply.click()
                        background: Rectangle {
                            color: row.highlighted ? theme.selection : row.hovered ? theme.surface : "transparent"
                            radius: Math.max(4, theme.radius)
                            border.width: list.activeFocus && row.highlighted ? 2 : 0
                            border.color: theme.accent
                        }
                        contentItem: RowLayout {
                            Label {
                                Layout.fillWidth: true
                                text: row.modelData.name
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                font.pixelSize: 13
                                color: theme.foreground
                            }
                            Label {
                                visible: row.modelData.name === control.activeName
                                text: qsTr("Active")
                                color: theme.accentText
                                font.pixelSize: 12
                                font.bold: true
                            }
                        }
                    }
                }
            }

            Label {
                visible: menu.deleting || menu.action === "duplicate"
                text: menu.targetName
                textFormat: Text.PlainText
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.foreground
            }
            TextField {
                id: nameField
                objectName: "profileNameField"
                visible: !!menu.action && !menu.deleting
                Layout.fillWidth: true
                placeholderText: qsTr("Profile name")
                Accessible.name: placeholderText
                selectionColor: theme.accent
                selectedTextColor: theme.accentForeground
                readOnly: daemonClient.profileBusy
                onAccepted: menu.submit()
            }
            Label {
                objectName: "profileError"
                visible: !!menu.error
                text: control.errorText(menu.error)
                textFormat: Text.PlainText
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
                color: theme.error
                font.pixelSize: 13
            }
            RowLayout {
                visible: !menu.action && list.count > 0
                Layout.fillWidth: true
                ActionButton {
                    id: apply
                    objectName: "applyProfile"
                    text: qsTr("Apply")
                    primary: !control.unsaved
                    onClicked: daemonClient.profile("apply", menu.selectedName)
                }
                Item { Layout.fillWidth: true }
                ActionButton {
                    objectName: "renameProfile"
                    text: qsTr("Rename")
                    onClicked: menu.edit("rename")
                }
                ActionButton {
                    objectName: "duplicateProfile"
                    text: qsTr("Duplicate")
                    onClicked: menu.edit("duplicate")
                }
                ActionButton {
                    objectName: "deleteProfile"
                    text: qsTr("Delete")
                    destructive: true
                    onClicked: menu.edit("delete")
                }
            }
            RowLayout {
                visible: !!menu.action
                Layout.alignment: Qt.AlignRight
                ActionButton {
                    id: cancel
                    objectName: "cancelProfile"
                    text: qsTr("Cancel")
                    onClicked: menu.cancelEdit()
                }
                ActionButton {
                    objectName: "confirmProfile"
                    text: menu.deleting ? qsTr("Delete") : menu.action === "rename" ? qsTr("Rename")
                        : menu.action === "duplicate" ? qsTr("Duplicate") : qsTr("Save")
                    primary: !menu.deleting
                    destructive: menu.deleting
                    onClicked: menu.submit()
                }
            }
        }
    }
}
