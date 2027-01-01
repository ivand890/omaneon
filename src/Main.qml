import QtQuick
import Omaneon 1.0
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1160
    height: 800
    minimumWidth: 640
    minimumHeight: 460
    visible: true
    title: qsTr("Omaneon")
    color: theme.background
    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.background: theme.background
    Material.foreground: theme.foreground
    Material.accent: theme.accent
    Material.roundedScale: theme.radius

    property string page: "lights"
    property string compactTab: "effects"
    property string setupDeviceId: ""
    property bool conflictsDismissed: false
    property bool helpVisible: false
    readonly property bool typing: activeFocusItem instanceof TextInput
    // A committed field keeps the focus, but Ctrl shortcuts belong to the window again.
    readonly property bool editing: !!activeFocusItem?.dirty
    readonly property bool compact: width < 820 || height < 560

    readonly property var selectedDevice: {
        if (!editor.selected)
            return null
        for (let i = 0; i < daemonClient.devices.length; ++i) {
            if (daemonClient.devices[i].id === editor.selected)
                return daemonClient.devices[i]
        }
        return null
    }

    function dynamicText(source) {
        const language = translator.language
        return translator.dynamic(source || "")
    }
    function errorText(source) {
        const parts = translator.displayError(source || "")
        const message = dynamicText(parts.message)
        return parts.file ? qsTr("%1 (%2:%3)").arg(message).arg(parts.file).arg(parts.line) : message
    }
    function deviceStateText(state) {
        const language = translator.language
        if (state === "running")
            return qsTr("Running")
        if (state === "starting")
            return qsTr("Starting")
        if (state === "absent")
            return qsTr("Device off (receiver connected)")
        if (state === "failed")
            return qsTr("Failed")
        return state || ""
    }
    function hasOutputOverrides(deviceId) {
        const map = (daemonClient.output.devices ?? {})[deviceId] ?? {}
        return Object.keys(map).length > 0
    }

    Binding {
        target: daemonClient
        property: "previewEnabled"
        value: win.visible && win.visibility !== Window.Minimized
    }

    Shortcut {
        sequence: "Ctrl+P"
        enabled: !win.editing && daemonClient.connected && !win.helpVisible && !profiles.menuVisible
        onActivated: profiles.openMenu()
    }
    Shortcut {
        sequences: ["?", "Shift+?"]
        enabled: !win.typing && !profiles.menuVisible
        onActivated: win.helpVisible = !win.helpVisible
    }
    Shortcut {
        sequence: "Q"
        enabled: !win.typing && !profiles.menuVisible
        onActivated: Qt.quit()
    }
    Shortcut {
        sequence: "Ctrl+G"
        enabled: !win.editing && !profiles.menuVisible && !win.helpVisible && win.page === "lights" && editor.canGroup
        onActivated: editor.group()
    }
    Shortcut {
        sequence: "Ctrl+Shift+G"
        enabled: !win.editing && !profiles.menuVisible && !win.helpVisible && win.page === "lights" && editor.canUngroup
        onActivated: editor.ungroup()
    }
    Shortcut {
        sequence: "G"
        enabled: !win.typing && !profiles.menuVisible && !win.helpVisible
                 && daemonClient.connected && win.page === "lights"
        onActivated: editor.listView = editor.listView === "groups" ? "devices" : "groups"
    }
    Shortcut {
        sequence: "V"
        autoRepeat: false
        enabled: !win.typing && !profiles.menuVisible && !win.helpVisible
                 && daemonClient.connected && win.page === "lights" && editor.canToggleVisibility
        onActivated: editor.toggleSelectionVisibility()
    }
    Shortcut {
        sequence: "Shift+V"
        autoRepeat: false
        enabled: !win.typing && !profiles.menuVisible && !win.helpVisible
                 && daemonClient.connected && win.page === "lights" && editor.hasHidden
        onActivated: editor.showAll()
    }
    Shortcut {
        sequence: "L"
        autoRepeat: false
        enabled: !win.typing && !profiles.menuVisible && !win.helpVisible
                 && daemonClient.connected && win.page === "lights" && editor.canIdentify
        onActivated: editor.identifySelection()
    }
    Shortcut {
        sequences: ["Meta+C", "Ctrl+C"]
        autoRepeat: false
        enabled: !win.typing && !profiles.menuVisible && !win.helpVisible
                 && daemonClient.connected && win.page === "lights" && editor.canCopySize
        onActivated: editor.copySize()
    }
    Shortcut {
        sequences: ["Meta+V", "Ctrl+V"]
        autoRepeat: false
        enabled: !win.typing && !profiles.menuVisible && !win.helpVisible
                 && daemonClient.connected && win.page === "lights" && editor.canPasteSize
        onActivated: editor.pasteSize(false)
    }
    Shortcut {
        sequences: ["Meta+Shift+V", "Ctrl+Shift+V"]
        autoRepeat: false
        enabled: !win.typing && !profiles.menuVisible && !win.helpVisible
                 && daemonClient.connected && win.page === "lights" && editor.canPasteShape
        onActivated: editor.pasteSize(true)
    }
    Shortcut {
        sequence: "Ctrl+Z"
        enabled: !win.editing && !profiles.menuVisible && !win.helpVisible
        onActivated: daemonClient.undoLayout()
    }
    Shortcut {
        sequence: "Ctrl+Shift+Z"
        enabled: !win.editing && !profiles.menuVisible && !win.helpVisible
        onActivated: daemonClient.redoLayout()
    }
    Shortcut {
        sequence: "Escape"
        enabled: win.helpVisible
        onActivated: win.helpVisible = false
    }
    Shortcut {
        sequence: "Escape"
        enabled: !win.typing && !profiles.menuVisible && !win.helpVisible && win.page === "lights" && editor.selected.length > 0
        onActivated: editor.selected = ""
    }

    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            Rectangle {
                objectName: "headerBar"
                Layout.fillWidth: true
                Layout.preferredHeight: win.compact ? 42 : 52
                color: theme.background

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: win.compact ? 12 : 18
                    anchors.rightMargin: win.compact ? 12 : 18
                    spacing: win.compact ? 10 : 18

                    Label {
                        text: qsTr("Omaneon")
                        color: theme.foreground
                        font.pixelSize: win.compact ? 16 : 19
                        font.bold: true
                    }

                    RowLayout {
                        visible: daemonClient.connected
                        Layout.fillHeight: true
                        spacing: 2
                        Repeater {
                            model: [
                                {id: "lights", name: "navLights", label: qsTr("Lights")},
                                {id: "devices", name: "navDevices", label: qsTr("Devices")}
                            ]
                            Button {
                                required property var modelData
                                readonly property bool active: win.page === modelData.id
                                objectName: modelData.name
                                flat: true
                                topInset: 0
                                bottomInset: 0
                                leftInset: 0
                                rightInset: 0
                                topPadding: 0
                                bottomPadding: 0
                                leftPadding: win.compact ? 10 : 14
                                rightPadding: win.compact ? 10 : 14
                                Layout.fillHeight: true
                                text: modelData.label
                                Accessible.role: Accessible.PageTab
                                Accessible.name: modelData.label
                                onClicked: win.page = modelData.id
                                background: Rectangle {
                                    color: parent.hovered ? theme.surface : "transparent"
                                    border.width: parent.visualFocus ? 2 : 0
                                    border.color: theme.accent
                                    Rectangle {
                                        visible: parent.parent.active
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.bottom: parent.bottom
                                        height: 2
                                        color: theme.accent
                                    }
                                }
                                contentItem: Label {
                                    text: parent.text
                                    color: parent.active ? theme.foreground : theme.secondaryText
                                    font.bold: parent.active
                                    font.pixelSize: win.compact ? 13 : 14
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                            }
                        }
                    }

                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        ProfileMenu {
                            id: profiles
                            anchors.centerIn: parent
                            width: Math.min(parent.width, implicitWidth)
                            compact: win.compact
                            errorText: win.errorText
                        }
                    }

                    RowLayout {
                        spacing: 7
                        Accessible.name: daemonClient.connected
                            ? qsTr("Daemon is running") : qsTr("Daemon is not running")
                        Rectangle {
                            objectName: "daemonStatusDot"
                            width: 8
                            height: 8
                            radius: 4
                            color: daemonClient.connected ? theme.accent : theme.secondaryText
                        }
                        Label {
                            objectName: "daemonStatus"
                            visible: !win.compact
                            text: daemonClient.connected
                                ? qsTr("Daemon is running") : qsTr("Daemon is not running")
                            color: daemonClient.connected ? theme.accentText : theme.secondaryText
                            font.pixelSize: 13
                        }
                    }

                    Button {
                        objectName: "shortcutsButton"
                        flat: true
                        focusPolicy: Qt.TabFocus
                        topInset: 0
                        bottomInset: 0
                        leftInset: 0
                        rightInset: 0
                        topPadding: 5
                        bottomPadding: 5
                        leftPadding: 10
                        rightPadding: 10
                        text: qsTr("Shortcuts")
                        Accessible.name: qsTr("Shortcuts")
                        onClicked: win.helpVisible = !win.helpVisible
                        background: Rectangle {
                            radius: Math.max(4, theme.radius)
                            color: parent.hovered || parent.visualFocus ? theme.surface : "transparent"
                            border.width: parent.visualFocus ? 2 : 0
                            border.color: theme.accent
                        }
                        contentItem: Label {
                            text: parent.text
                            color: theme.secondaryText
                            font.pixelSize: win.compact ? 12 : 13
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 1
                    color: theme.border
                }
            }

            // Competing-programs warning banner
            Rectangle {
                objectName: "conflictsBanner"
                visible: daemonClient.connected && !win.conflictsDismissed
                         && (daemonClient.status.conflicts || []).length > 0
                Layout.fillWidth: true
                implicitHeight: conflictsRow.implicitHeight + 12
                color: theme.surface
                RowLayout {
                    id: conflictsRow
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: win.compact ? 12 : 18
                    anchors.rightMargin: win.compact ? 12 : 18
                    spacing: 12
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: theme.warning
                        font.pixelSize: win.compact ? 12 : 13
                        text: qsTr("Competing RGB programs: %1. Stop them to avoid corrupted lighting.")
                            .arg((daemonClient.status.conflicts || []).map(c => c.name).join(", "))
                    }
                    Button {
                        flat: true
                        topInset: 0
                        bottomInset: 0
                        leftInset: 0
                        rightInset: 0
                        topPadding: 4
                        bottomPadding: 4
                        leftPadding: 10
                        rightPadding: 10
                        text: qsTr("Dismiss")
                        Accessible.name: qsTr("Dismiss")
                        onClicked: win.conflictsDismissed = true
                        background: Rectangle {
                            radius: Math.max(4, theme.radius)
                            color: parent.visualFocus || parent.hovered ? theme.selection : "transparent"
                            border.width: 1
                            border.color: parent.visualFocus ? theme.accent : theme.warning
                        }
                        contentItem: Label {
                            text: parent.text
                            color: theme.warning
                            font.pixelSize: 12
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }
                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 1
                    color: theme.border
                }
            }

            // Daemon error banner (kept instantiated so tests can inspect daemonError).
            Rectangle {
                objectName: "daemonErrorBanner"
                visible: daemonClient.connected && daemonClient.error.length > 0
                Layout.fillWidth: true
                implicitHeight: daemonErrorLabel.implicitHeight + 12
                color: theme.surface
                Label {
                    id: daemonErrorLabel
                    objectName: "daemonError"
                    visible: daemonClient.connected && daemonClient.error.length > 0
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: win.compact ? 12 : 18
                    anchors.rightMargin: win.compact ? 12 : 18
                    text: win.errorText(daemonClient.error)
                    color: theme.error
                    font.pixelSize: win.compact ? 12 : 13
                    wrapMode: Text.Wrap
                }
                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 1
                    color: theme.border
                }
            }

            // Disconnected / offline view
            ColumnLayout {
                visible: !daemonClient.connected
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 12
                Item { Layout.fillHeight: true }
                Label {
                    text: qsTr("Daemon is not running")
                    color: theme.foreground
                    font.pixelSize: win.compact ? 20 : 26
                    font.bold: true
                    Layout.alignment: Qt.AlignHCenter
                }
                Label {
                    text: qsTr("Start the daemon with:\nsystemctl --user start omaneon")
                    color: theme.secondaryText
                    horizontalAlignment: Text.AlignHCenter
                    Layout.alignment: Qt.AlignHCenter
                }
                Button {
                    text: qsTr("Start daemon")
                    Accessible.name: qsTr("Start daemon")
                    Layout.alignment: Qt.AlignHCenter
                    onClicked: daemonClient.startDaemon()
                }
                Label {
                    text: win.errorText(daemonClient.error)
                    visible: text.length > 0
                    color: theme.error
                    Layout.fillWidth: true
                    Layout.leftMargin: 24
                    Layout.rightMargin: 24
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                }
                Item { Layout.fillHeight: true }
            }

            // Lights page: 3-column desktop or stacked-tabbed compact using the same
            // LayoutEditor and panels so resizing never resets state or focus.
            Item {
                id: lightsWorkspace
                objectName: "lightsPage"
                visible: daemonClient.connected && win.page === "lights"
                Layout.fillWidth: true
                Layout.fillHeight: true

                readonly property real sidebarWidth: 236
                readonly property real inspectorWidth: 292
                readonly property real effectsMaxHeight: Math.floor(height * 0.46)
                readonly property real effectsIdealHeight: effectsHeader.implicitHeight + 16
                    + effectList.contentHeight + effectsScroll.topPadding + effectsScroll.bottomPadding + 6
                readonly property real compactCanvasHeight: Math.max(150, Math.min(200, Math.round(height * 0.44)))

                // Effects panel
                Rectangle {
                    id: effectsPanel
                    objectName: "effectsPanel"
                    color: theme.background
                    visible: !win.compact || win.compactTab === "effects"
                    anchors.left: parent.left
                    anchors.top: parent.top
                    width: lightsWorkspace.sidebarWidth
                    height: Math.min(lightsWorkspace.effectsIdealHeight, lightsWorkspace.effectsMaxHeight)

                    ColumnLayout {
                        anchors.fill: parent
                        spacing: 0

                        RowLayout {
                            id: effectsHeader
                            visible: !win.compact
                            Layout.fillWidth: true
                            Layout.leftMargin: 14
                            Layout.rightMargin: 14
                            Layout.topMargin: 12
                            Layout.bottomMargin: 4
                            Label {
                                text: qsTr("Effects")
                                color: theme.secondaryText
                                font.pixelSize: 11
                                font.bold: true
                                font.capitalization: Font.AllUppercase
                                Layout.fillWidth: true
                            }
                            Label {
                                text: String(daemonClient.effects.length)
                                color: theme.secondaryText
                                font.pixelSize: 11
                            }
                        }

                        PanelScrollView {
                            id: effectsScroll
                            objectName: "effectsScroll"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            horizontalInset: 8
                            verticalInset: 4

                            // Assigned directly: a child would land inside another scrolling view.
                            contentItem: ListView {
                                id: effectList
                                objectName: "effectList"
                                // The view scrolls itself, so J and K keep the current row in sight.
                                spacing: 2
                                // Rows differ in height; creating them all keeps contentHeight exact.
                                cacheBuffer: 10000
                                model: daemonClient.effects
                                activeFocusOnTab: true
                                Keys.onPressed: event => {
                                    if (event.key === Qt.Key_J) {
                                        incrementCurrentIndex()
                                        event.accepted = true
                                    } else if (event.key === Qt.Key_K) {
                                        decrementCurrentIndex()
                                        event.accepted = true
                                    } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                        if (currentIndex >= 0 && currentIndex < model.length && !model[currentIndex].error) {
                                            editor.selected = ""
                                            daemonClient.selectEffect(model[currentIndex].id)
                                        }
                                        event.accepted = true
                                    }
                                }
                                delegate: ItemDelegate {
                                    required property var modelData
                                    required property int index
                                    width: ListView.view.width
                                    height: modelData.error ? 48 : 30
                                    padding: 0
                                    leftPadding: 10
                                    rightPadding: 10
                                    highlighted: daemonClient.effect.id === modelData.id
                                    enabled: !modelData.error
                                    Accessible.name: win.dynamicText(modelData.name)
                                    background: Rectangle {
                                        color: parent.highlighted ? theme.selection
                                            : (parent.hovered ? theme.surface : "transparent")
                                        radius: Math.max(4, theme.radius)
                                        border.width: effectList.activeFocus
                                            && effectList.currentIndex === index ? 2 : 0
                                        border.color: theme.accent
                                    }
                                    contentItem: ColumnLayout {
                                        spacing: 1
                                        Label {
                                            objectName: "effectName-" + modelData.id
                                            text: win.dynamicText(modelData.name)
                                            color: parent.parent.highlighted ? theme.accentText : theme.foreground
                                            font.bold: parent.parent.highlighted
                                            font.pixelSize: 13
                                            elide: Text.ElideRight
                                            Layout.fillWidth: true
                                        }
                                        Label {
                                            visible: !!modelData.error
                                            text: qsTr("Effect error: %1").arg(win.errorText(modelData.error))
                                            color: theme.error
                                            font.pixelSize: 11
                                            elide: Text.ElideRight
                                            maximumLineCount: 1
                                            Layout.fillWidth: true
                                        }
                                    }
                                    onClicked: {
                                        effectList.currentIndex = index
                                        editor.selected = ""
                                        daemonClient.selectEffect(modelData.id)
                                    }
                                }
                            }
                        }
                    }

                    // Bottom and right dividers in desktop mode
                    Rectangle {
                        visible: !win.compact
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 1
                        color: theme.border
                    }
                    Rectangle {
                        visible: !win.compact
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        anchors.right: parent.right
                        width: 1
                        color: theme.border
                    }
                }

                // Devices and their split zones share the remaining sidebar height.
                Rectangle {
                    id: lightsDevicesPanel
                    objectName: "lightsDevicesPanel"
                    color: theme.background
                    visible: !win.compact || win.compactTab === "devices"
                    anchors.left: parent.left
                    anchors.top: effectsPanel.bottom
                    anchors.bottom: parent.bottom
                    width: lightsWorkspace.sidebarWidth

                    property bool revealPending: false
                    function findDeviceRow(rowKey) {
                        for (let i = 0; i < lightsDevicesRepeater.count; ++i) {
                            const delegate = lightsDevicesRepeater.itemAt(i)
                            if (delegate && delegate.modelData.rowKey === rowKey)
                                return delegate
                        }
                        return null
                    }
                    function revealPendingRow() {
                        if (!revealPending || !lightsDevicesScroll.visible)
                            return
                        const target = findDeviceRow(editor.selectedRowKey())
                        if (target && target.visible)
                            lightsDevicesScroll.reveal(target)
                    }
                    function clearPendingReveal() {
                        revealPending = false
                        revealSettleTimer.stop()
                    }
                    Timer {
                        id: revealSettleTimer
                        interval: 80
                        onTriggered: {
                            // In the compact layout, keep the request until the list's tab opens.
                            if (!lightsDevicesScroll.visible)
                                return
                            lightsDevicesPanel.revealPendingRow()
                            lightsDevicesPanel.revealPending = false
                        }
                    }
                    property var removedFocusRow: null
                    Connections {
                        target: editor.rowModel
                        function onRowsAboutToBeRemoved(parent, first, last) {
                            for (let i = first; i <= last; ++i) {
                                const item = lightsDevicesRepeater.itemAt(i)
                                if (item && item.activeFocus) {
                                    lightsDevicesPanel.removedFocusRow = item.modelData
                                    break
                                }
                            }
                        }
                    }
                    Connections {
                        target: editor
                        function onRowsChanged() {
                            const removed = lightsDevicesPanel.removedFocusRow
                            if (!removed)
                                return
                            lightsDevicesPanel.removedFocusRow = null
                            for (let i = 0; i < lightsDevicesRepeater.count; ++i) {
                                const item = lightsDevicesRepeater.itemAt(i)
                                if (!item || !item.visible || !item.enabled)
                                    continue
                                if (removed.memberKeys?.includes(item.modelData.rowKey)
                                        || item.modelData.memberKeys?.includes(removed.rowKey)) {
                                    item.forceActiveFocus(Qt.TabFocusReason)
                                    break
                                }
                            }
                        }
                        function onSelectedChanged() {
                            if (!editor.selectionCount) {
                                lightsDevicesPanel.clearPendingReveal()
                                return
                            }
                            lightsDevicesPanel.revealPending = true
                            Qt.callLater(lightsDevicesPanel.revealPendingRow)
                            revealSettleTimer.restart()
                        }
                    }
                    Connections {
                        target: lightsDevicesScroll.contentItem
                        ignoreUnknownSignals: true
                        function onMovementStarted() {
                            lightsDevicesPanel.clearPendingReveal()
                        }
                    }

                    ColumnLayout {
                        anchors.fill: parent
                        spacing: 0

                        RowLayout {
                            id: lightsDevicesHeader
                            Layout.fillWidth: true
                            Layout.leftMargin: win.compact ? 16 : 14
                            Layout.rightMargin: win.compact ? 16 : 14
                            Layout.topMargin: win.compact ? 6 : 8
                            Layout.bottomMargin: 4
                            spacing: 8

                            Rectangle {
                                objectName: "lightsViewSwitch"
                                Layout.fillWidth: !win.compact
                                Layout.preferredWidth: win.compact ? 196 : 0
                                implicitHeight: 28
                                radius: Math.max(4, theme.radius)
                                color: theme.surface
                                border.width: 1
                                border.color: theme.border
                                Accessible.role: Accessible.PageTabList
                                Accessible.name: qsTr("List view")

                                RowLayout {
                                    anchors.fill: parent
                                    anchors.margins: 2
                                    spacing: 2

                                    Button {
                                        id: lightsViewDevicesButton
                                        objectName: "lightsViewDevices"
                                        readonly property bool active: editor.listView === "devices"
                                        flat: true
                                        topInset: 0
                                        bottomInset: 0
                                        leftInset: 0
                                        rightInset: 0
                                        topPadding: 0
                                        bottomPadding: 0
                                        leftPadding: 6
                                        rightPadding: 6
                                        Layout.fillWidth: true
                                        Layout.fillHeight: true
                                        text: qsTr("Devices")
                                        Accessible.role: Accessible.PageTab
                                        Accessible.name: text
                                        Accessible.checkable: true
                                        Accessible.checked: active
                                        onClicked: editor.listView = "devices"
                                        Keys.onPressed: event => {
                                            const rtl = Qt.application.layoutDirection === Qt.RightToLeft
                                            const toGroups = rtl ? Qt.Key_Left : Qt.Key_Right
                                            if (event.key === toGroups) {
                                                editor.listView = "groups"
                                                lightsViewGroupsButton.forceActiveFocus(Qt.TabFocusReason)
                                                event.accepted = true
                                            }
                                        }
                                        background: Rectangle {
                                            radius: Math.max(3, theme.radius - 1)
                                            color: parent.active ? theme.selection
                                                : (parent.hovered ? theme.background : "transparent")
                                            border.width: parent.visualFocus ? 2 : (parent.active ? 1 : 0)
                                            border.color: parent.visualFocus ? theme.accent : theme.border
                                            Rectangle {
                                                visible: parent.parent.active
                                                anchors.left: parent.left
                                                anchors.right: parent.right
                                                anchors.bottom: parent.bottom
                                                anchors.leftMargin: 6
                                                anchors.rightMargin: 6
                                                height: 2
                                                radius: 1
                                                color: theme.accent
                                            }
                                        }
                                        contentItem: Label {
                                            text: parent.text
                                            textFormat: Text.PlainText
                                            color: parent.active ? theme.foreground : theme.secondaryText
                                            font.bold: parent.active
                                            font.pixelSize: 12
                                            elide: Text.ElideRight
                                            horizontalAlignment: Text.AlignHCenter
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                    }

                                    Button {
                                        id: lightsViewGroupsButton
                                        objectName: "lightsViewGroups"
                                        readonly property bool active: editor.listView === "groups"
                                        flat: true
                                        topInset: 0
                                        bottomInset: 0
                                        leftInset: 0
                                        rightInset: 0
                                        topPadding: 0
                                        bottomPadding: 0
                                        leftPadding: 6
                                        rightPadding: 6
                                        Layout.fillWidth: true
                                        Layout.fillHeight: true
                                        text: qsTr("Groups")
                                        Accessible.role: Accessible.PageTab
                                        Accessible.name: text
                                        Accessible.checkable: true
                                        Accessible.checked: active
                                        onClicked: editor.listView = "groups"
                                        Keys.onPressed: event => {
                                            const rtl = Qt.application.layoutDirection === Qt.RightToLeft
                                            const toDevices = rtl ? Qt.Key_Right : Qt.Key_Left
                                            if (event.key === toDevices) {
                                                editor.listView = "devices"
                                                lightsViewDevicesButton.forceActiveFocus(Qt.TabFocusReason)
                                                event.accepted = true
                                            }
                                        }
                                        background: Rectangle {
                                            radius: Math.max(3, theme.radius - 1)
                                            color: parent.active ? theme.selection
                                                : (parent.hovered ? theme.background : "transparent")
                                            border.width: parent.visualFocus ? 2 : (parent.active ? 1 : 0)
                                            border.color: parent.visualFocus ? theme.accent : theme.border
                                            Rectangle {
                                                visible: parent.parent.active
                                                anchors.left: parent.left
                                                anchors.right: parent.right
                                                anchors.bottom: parent.bottom
                                                anchors.leftMargin: 6
                                                anchors.rightMargin: 6
                                                height: 2
                                                radius: 1
                                                color: theme.accent
                                            }
                                        }
                                        contentItem: Label {
                                            text: parent.text
                                            textFormat: Text.PlainText
                                            color: parent.active ? theme.foreground : theme.secondaryText
                                            font.bold: parent.active
                                            font.pixelSize: 12
                                            elide: Text.ElideRight
                                            horizontalAlignment: Text.AlignHCenter
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                    }
                                }
                            }

                            Item {
                                visible: win.compact
                                Layout.fillWidth: true
                            }

                            Label {
                                objectName: "lightsListCount"
                                text: String(editor.listView === "groups" ? editor.groupCount : editor.deviceCount)
                                color: theme.secondaryText
                                font.pixelSize: 11
                            }
                        }

                        PanelScrollView {
                            id: lightsDevicesScroll
                            objectName: "lightsDevicesScroll"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            horizontalInset: 8
                            verticalInset: 4
                            onVisibleChanged: {
                                if (visible && lightsDevicesPanel.revealPending) {
                                    Qt.callLater(lightsDevicesPanel.revealPendingRow)
                                    revealSettleTimer.restart()
                                }
                            }

                            ColumnLayout {
                                id: lightsDevicesColumn
                                width: lightsDevicesScroll.availableWidth
                                spacing: 2
                                onHeightChanged: {
                                    if (lightsDevicesPanel.revealPending)
                                        Qt.callLater(lightsDevicesPanel.revealPendingRow)
                                }

                                Label {
                                    visible: editor.deviceCount === 0
                                    text: qsTr("No devices found")
                                    color: theme.secondaryText
                                    font.pixelSize: 12
                                    leftPadding: 8
                                    topPadding: 6
                                }

                                Rectangle {
                                    id: lightsGroupsEmpty
                                    objectName: "lightsGroupsEmpty"
                                    visible: editor.listView === "groups" && editor.groupCount === 0 && editor.deviceCount > 0
                                    Layout.fillWidth: true
                                    Layout.topMargin: 2
                                    Layout.bottomMargin: 4
                                    implicitHeight: emptyGroupsColumn.implicitHeight + 16
                                    radius: Math.max(4, theme.radius)
                                    color: theme.surface
                                    border.width: 1
                                    border.color: theme.border
                                    Accessible.role: Accessible.StaticText
                                    Accessible.name: qsTr("%1 · %2").arg(emptyGroupsTitle.text).arg(emptyGroupsHint.text)

                                    ColumnLayout {
                                        id: emptyGroupsColumn
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.verticalCenter: parent.verticalCenter
                                        anchors.leftMargin: 10
                                        anchors.rightMargin: 10
                                        spacing: 3
                                        Label {
                                            id: emptyGroupsTitle
                                            text: qsTr("No groups yet")
                                            color: theme.foreground
                                            font.pixelSize: 12
                                            font.bold: true
                                            wrapMode: Text.Wrap
                                            horizontalAlignment: Text.AlignLeft
                                            Layout.fillWidth: true
                                        }
                                        Label {
                                            id: emptyGroupsHint
                                            text: qsTr("Select items on the canvas with Shift+Click or by dragging, then press Ctrl+G or click Group.")
                                            color: theme.secondaryText
                                            font.pixelSize: 11
                                            wrapMode: Text.Wrap
                                            horizontalAlignment: Text.AlignLeft
                                            Layout.fillWidth: true
                                        }
                                    }
                                }

                                Repeater {
                                    id: lightsDevicesRepeater
                                    model: editor.rowModel
                                    FocusScope {
                                        id: lightsDevItem
                                        required property var row
                                        readonly property var modelData: row ?? ({})
                                        readonly property bool rtl: Qt.application.layoutDirection === Qt.RightToLeft
                                        readonly property string kind: modelData.kind || ""
                                        readonly property bool isSection: kind === "section"
                                        readonly property bool isGroup: kind === "group"
                                        readonly property bool isMember: kind === "member"
                                        readonly property bool isZone: !!modelData.zone
                                        readonly property bool isIndented: isMember || isZone
                                        readonly property bool foldable: !!modelData.foldable
                                        readonly property bool folded: !!modelData.folded
                                        readonly property int childCount: modelData.childCount ?? 0
                                        readonly property int selectedChildCount: modelData.selectedChildCount ?? 0
                                        readonly property bool hasSelectedChild: !!modelData.hasSelectedChild
                                        readonly property bool selected: !!modelData.selected
                                        readonly property bool identifying: !!modelData.identifying
                                        readonly property bool canHide: !!modelData.canHide
                                        readonly property bool isHidden: !!modelData.hidden
                                        readonly property int hiddenChildCount: modelData.hiddenChildCount ?? 0
                                        readonly property bool hasHiddenBadge: hiddenChildCount > 0
                                        readonly property string hiddenBadgeText: isHidden
                                            ? qsTr("Hidden")
                                            : qsTr("%n hidden", "", hiddenChildCount)
                                        readonly property string baseLabel: isGroup
                                            ? (modelData.name || "")
                                            : (modelData.customName || win.dynamicText(modelData.name))
                                        readonly property string controllerLabel: win.dynamicText(modelData.deviceName)
                                        readonly property string label: isMember && isZone
                                            ? qsTr("%1 · %2").arg(baseLabel).arg(controllerLabel)
                                            : baseLabel
                                        readonly property bool hasError: (modelData.error || "").length > 0
                                        readonly property bool showStatusLine: !isSection && !isGroup
                                            && (!isZone || (isMember && (!modelData.connected || hasError || modelData.state === "absent")))
                                        readonly property string countText: isGroup
                                            ? qsTr("%n members", "", childCount)
                                            : qsTr("%n zones", "", childCount)
                                        readonly property string selectedChildText: qsTr("%n selected", "", selectedChildCount)
                                        readonly property string accessibleRowName: {
                                            if (isSection)
                                                return qsTr("Not grouped")
                                            let base = label
                                            if (isGroup) {
                                                base = folded && hasSelectedChild && !selected
                                                    ? qsTr("%1 · %2 · %3").arg(label).arg(countText).arg(selectedChildText)
                                                    : qsTr("%1 · %2").arg(label).arg(countText)
                                            } else if (foldable && folded) {
                                                base = hasSelectedChild
                                                    ? qsTr("%1 · %2 · %3").arg(label).arg(countText).arg(selectedChildText)
                                                    : qsTr("%1 · %2").arg(label).arg(countText)
                                            } else if (modelData.group) {
                                                base = qsTr("%1 · %2").arg(label).arg(modelData.group)
                                            } else if (modelData.empty && modelData.connected) {
                                                base = qsTr("%1 (empty)").arg(label)
                                            } else if (!modelData.connected) {
                                                base = qsTr("%1 · %2").arg(label).arg(qsTr("Not connected"))
                                            }
                                            if (hasHiddenBadge)
                                                base = qsTr("%1 · %2").arg(base).arg(hiddenBadgeText)
                                            return identifying ? qsTr("%1 · %2").arg(base).arg(qsTr("Identifying")) : base
                                        }
                                        objectName: isSection ? "lightsSection-ungrouped"
                                                  : isGroup ? "lightsGroup-" + modelData.groupId
                                                  : isZone ? "lightsZone-" + modelData.id + "-" + modelData.zone
                                                  : "lightsDevice-" + modelData.id
                                        // Newly inserted delegates have no geometry until the next layout pass.
                                        // Keep their controls from catching a second click on the parent arrow.
                                        clip: true
                                        enabled: !isSection && (modelData.selectable || canHide)
                                        opacity: !isSection && !isGroup && modelData.state === "absent" ? 0.6 : 1.0
                                        Layout.fillWidth: true
                                        Layout.leftMargin: isIndented ? 18 : 0
                                        implicitHeight: isSection ? sectionHeader.implicitHeight : rowFrame.implicitHeight
                                        Accessible.role: isSection ? Accessible.Heading : Accessible.ListItem
                                        Accessible.name: accessibleRowName
                                        onVisibleChanged: {
                                            if (visible && lightsDevicesPanel.revealPending)
                                                Qt.callLater(lightsDevicesPanel.revealPendingRow)
                                        }
                                        onYChanged: {
                                            if (lightsDevicesPanel.revealPending)
                                                Qt.callLater(lightsDevicesPanel.revealPendingRow)
                                        }
                                        onHeightChanged: {
                                            if (lightsDevicesPanel.revealPending)
                                                Qt.callLater(lightsDevicesPanel.revealPendingRow)
                                        }

                                        ColumnLayout {
                                            id: sectionHeader
                                            visible: lightsDevItem.isSection
                                            anchors.left: parent.left
                                            anchors.right: parent.right
                                            spacing: 6

                                            Rectangle {
                                                visible: editor.groupCount > 0
                                                Layout.fillWidth: true
                                                Layout.topMargin: 6
                                                height: 1
                                                color: theme.border
                                            }

                                            Label {
                                                text: qsTr("Not grouped")
                                                textFormat: Text.PlainText
                                                color: theme.secondaryText
                                                font.pixelSize: 11
                                                font.bold: true
                                                font.capitalization: Font.AllUppercase
                                                horizontalAlignment: Text.AlignLeft
                                                Layout.fillWidth: true
                                                Layout.leftMargin: 6
                                                Layout.rightMargin: 6
                                                Layout.topMargin: editor.groupCount > 0 ? 0 : 4
                                                Layout.bottomMargin: 2
                                            }
                                        }

                                        Rectangle {
                                            id: rowFrame
                                            visible: !lightsDevItem.isSection
                                            anchors.fill: parent
                                            implicitHeight: devItemRow.implicitHeight
                                            radius: Math.max(4, theme.radius)
                                            color: lightsDevItem.selected ? theme.selection
                                                : (lightsDevItem.folded && lightsDevItem.hasSelectedChild
                                                    ? Qt.alpha(theme.selection, 0.55)
                                                    : (mainRowButton.hovered ? theme.surface : "transparent"))
                                            border.width: mainRowButton.visualFocus ? 2
                                                : (lightsDevItem.folded && lightsDevItem.hasSelectedChild)
                                                    || (lightsDevItem.isGroup && lightsDevItem.selected)
                                                    || (editor.selectionCount > 1 && !lightsDevItem.isGroup
                                                        && editor.selected === lightsDevItem.modelData.id
                                                        && editor.selectedZone === lightsDevItem.modelData.zone) ? 1 : 0
                                            border.color: theme.accent

                                            // The arrow is shorter than the row; the strip below it still selects.
                                            // Right-click anywhere on a selectable row identifies without changing selection.
                                            MouseArea {
                                                anchors.fill: parent
                                                acceptedButtons: Qt.LeftButton | Qt.RightButton
                                                enabled: mainRowButton.enabled
                                                onPressed: mouse => {
                                                    if (mouse.button === Qt.RightButton) {
                                                        if (lightsDevItem.isGroup)
                                                            editor.identifyGroup(lightsDevItem.modelData.groupId)
                                                        else if (lightsDevItem.isMember)
                                                            editor.identifyMember(lightsDevItem.modelData.id, lightsDevItem.modelData.zone)
                                                        else
                                                            editor.identify(lightsDevItem.modelData.id, lightsDevItem.modelData.zone)
                                                        mouse.accepted = true
                                                    }
                                                }
                                                onClicked: mouse => {
                                                    if (mouse.button === Qt.LeftButton)
                                                        mainRowButton.click()
                                                }
                                            }

                                            // Keep the fold arrow and the row button as sibling controls so fast
                                            // repeated clicks on the arrow never leak double-clicks to row selection.
                                            RowLayout {
                                                id: devItemRow
                                                anchors.left: parent.left
                                                anchors.right: parent.right
                                                spacing: 0

                                                Button {
                                                    id: foldButton
                                                    objectName: lightsDevItem.isGroup
                                                        ? "lightsFoldGroup-" + lightsDevItem.modelData.groupId
                                                        : "lightsFold-" + lightsDevItem.modelData.id
                                                    visible: lightsDevItem.foldable
                                                    flat: true
                                                    focusPolicy: Qt.NoFocus
                                                    topInset: 0
                                                    bottomInset: 0
                                                    leftInset: 0
                                                    rightInset: 0
                                                    padding: 0
                                                    implicitWidth: win.compact ? 28 : 24
                                                    implicitHeight: win.compact ? 28 : 24
                                                    Layout.alignment: Qt.AlignTop
                                                    Layout.topMargin: 3
                                                    Layout.leftMargin: 3
                                                    Accessible.role: Accessible.Button
                                                    Accessible.name: lightsDevItem.isGroup
                                                        ? (lightsDevItem.folded
                                                            ? qsTr("Show members for %1").arg(lightsDevItem.label)
                                                            : qsTr("Hide members for %1").arg(lightsDevItem.label))
                                                        : (lightsDevItem.folded
                                                            ? qsTr("Show zones for %1").arg(lightsDevItem.label)
                                                            : qsTr("Hide zones for %1").arg(lightsDevItem.label))
                                                    onClicked: {
                                                        lightsDevicesPanel.clearPendingReveal()
                                                        mainRowButton.forceActiveFocus(Qt.MouseFocusReason)
                                                        editor.toggleFolded(lightsDevItem.modelData.foldKey)
                                                    }
                                                    background: Rectangle {
                                                        radius: Math.max(4, theme.radius)
                                                        color: foldButton.hovered ? theme.selection : "transparent"
                                                    }
                                                    contentItem: Label {
                                                        text: !lightsDevItem.folded ? qsTr("▾")
                                                            : (lightsDevItem.rtl ? qsTr("◂") : qsTr("▸"))
                                                        color: lightsDevItem.selected || (lightsDevItem.folded && lightsDevItem.hasSelectedChild)
                                                            ? theme.accentText : theme.secondaryText
                                                        font.pixelSize: win.compact ? 20 : 18
                                                        horizontalAlignment: Text.AlignHCenter
                                                        verticalAlignment: Text.AlignVCenter
                                                    }
                                                }

                                                Button {
                                                    id: mainRowButton
                                                    visible: !lightsDevItem.isSection
                                                    enabled: lightsDevItem.modelData.selectable
                                                    focus: enabled && visible
                                                    flat: true
                                                    Layout.fillWidth: true
                                                    topInset: 0
                                                    bottomInset: 0
                                                    leftInset: 0
                                                    rightInset: 0
                                                    topPadding: 6
                                                    bottomPadding: 6
                                                    // Physical paddings do not mirror in Controls, so tighten adjacent control edges explicitly.
                                                    leftPadding: (lightsDevItem.rtl ? lightsDevItem.canHide : lightsDevItem.foldable) ? 4 : 10
                                                    rightPadding: (lightsDevItem.rtl ? lightsDevItem.foldable : lightsDevItem.canHide) ? 4 : 10
                                                    Accessible.name: lightsDevItem.accessibleRowName
                                                    onClicked: {
                                                        if (lightsDevItem.isGroup)
                                                            editor.selectGroup(lightsDevItem.modelData.groupId)
                                                        else if (lightsDevItem.isMember)
                                                            editor.selectMember(lightsDevItem.modelData.id, lightsDevItem.modelData.zone)
                                                        else
                                                            editor.select(lightsDevItem.modelData.id, lightsDevItem.modelData.zone)
                                                        if (win.compact)
                                                            win.compactTab = "inspector"
                                                    }
                                                    Keys.onPressed: event => {
                                                        const expandKey = lightsDevItem.rtl ? Qt.Key_Left : Qt.Key_Right
                                                        const collapseKey = lightsDevItem.rtl ? Qt.Key_Right : Qt.Key_Left
                                                        if (lightsDevItem.foldable && event.key === expandKey) {
                                                            lightsDevicesPanel.clearPendingReveal()
                                                            if (lightsDevItem.folded)
                                                                editor.setFolded(lightsDevItem.modelData.foldKey, false)
                                                            event.accepted = true
                                                        } else if (lightsDevItem.foldable && event.key === collapseKey) {
                                                            lightsDevicesPanel.clearPendingReveal()
                                                            if (!lightsDevItem.folded)
                                                                editor.setFolded(lightsDevItem.modelData.foldKey, true)
                                                            event.accepted = true
                                                        } else if (lightsDevItem.modelData.parentFoldKey && event.key === collapseKey) {
                                                            const parentRow = lightsDevicesPanel.findDeviceRow(lightsDevItem.modelData.parentFoldKey)
                                                            if (parentRow)
                                                                parentRow.forceActiveFocus(Qt.TabFocusReason)
                                                            event.accepted = true
                                                        }
                                                    }
                                                    background: Item {}
                                                    contentItem: RowLayout {
                                                        spacing: 6
                                                        ColumnLayout {
                                                            Layout.fillWidth: true
                                                            spacing: 1
                                                            Label {
                                                                text: lightsDevItem.label
                                                                textFormat: Text.PlainText
                                                                color: lightsDevItem.selected ? theme.accentText
                                                                    : (lightsDevItem.isHidden ? theme.secondaryText : theme.foreground)
                                                                font.bold: lightsDevItem.selected
                                                                font.pixelSize: 13
                                                                elide: Text.ElideRight
                                                                horizontalAlignment: Text.AlignLeft
                                                                Layout.fillWidth: true
                                                            }
                                                            Label {
                                                                visible: !!lightsDevItem.modelData.group
                                                                textFormat: Text.PlainText
                                                                text: qsTr("Group · %1").arg(lightsDevItem.modelData.group ?? "")
                                                                color: theme.secondaryText
                                                                font.pixelSize: 11
                                                                elide: Text.ElideRight
                                                                horizontalAlignment: Text.AlignLeft
                                                                Layout.fillWidth: true
                                                            }
                                                            Label {
                                                                visible: lightsDevItem.showStatusLine
                                                                textFormat: Text.PlainText
                                                                text: !lightsDevItem.modelData.connected ? qsTr("Not connected")
                                                                    : lightsDevItem.hasError
                                                                    ? qsTr("Device error: %1").arg(win.errorText(lightsDevItem.modelData.error))
                                                                    : win.deviceStateText(lightsDevItem.modelData.state)
                                                                color: lightsDevItem.hasError ? theme.error : theme.secondaryText
                                                                font.pixelSize: 11
                                                                elide: Text.ElideRight
                                                                horizontalAlignment: Text.AlignLeft
                                                                Layout.fillWidth: true
                                                            }
                                                            RowLayout {
                                                                visible: lightsDevItem.isGroup || (lightsDevItem.foldable && lightsDevItem.folded)
                                                                         || lightsDevItem.hasHiddenBadge || lightsDevItem.identifying
                                                                Layout.fillWidth: true
                                                                Layout.topMargin: 2
                                                                spacing: 4
                                                                Label {
                                                                    objectName: lightsDevItem.isGroup
                                                                        ? "lightsFoldCountGroup-" + lightsDevItem.modelData.groupId
                                                                        : "lightsFoldCount-" + lightsDevItem.modelData.id
                                                                    visible: lightsDevItem.isGroup || (lightsDevItem.foldable && lightsDevItem.folded)
                                                                    text: lightsDevItem.countText
                                                                    textFormat: Text.PlainText
                                                                    color: theme.secondaryText
                                                                    font.pixelSize: 11
                                                                    elide: Text.ElideRight
                                                                    horizontalAlignment: Text.AlignLeft
                                                                    Layout.minimumWidth: 0
                                                                    Layout.fillWidth: !(lightsDevItem.folded && lightsDevItem.hasSelectedChild)
                                                                                      && !lightsDevItem.hasHiddenBadge
                                                                                      && !lightsDevItem.identifying
                                                                }
                                                                Rectangle {
                                                                    objectName: lightsDevItem.isGroup
                                                                        ? "lightsFoldSelectedGroup-" + lightsDevItem.modelData.groupId
                                                                        : "lightsFoldSelected-" + lightsDevItem.modelData.id
                                                                    visible: lightsDevItem.folded && lightsDevItem.hasSelectedChild
                                                                    radius: Math.max(4, theme.radius)
                                                                    color: theme.selection
                                                                    border.width: 1
                                                                    border.color: theme.accent
                                                                    implicitWidth: foldSelectedLabel.implicitWidth + 10
                                                                    implicitHeight: foldSelectedLabel.implicitHeight + 2
                                                                    Label {
                                                                        id: foldSelectedLabel
                                                                        anchors.centerIn: parent
                                                                        text: lightsDevItem.selectedChildText
                                                                        textFormat: Text.PlainText
                                                                        color: theme.accentText
                                                                        font.pixelSize: 10
                                                                        font.bold: true
                                                                    }
                                                                }
                                                                Rectangle {
                                                                    objectName: lightsDevItem.isGroup
                                                                        ? "lightsHiddenBadgeGroup-" + lightsDevItem.modelData.groupId
                                                                        : lightsDevItem.isZone
                                                                            ? "lightsHiddenBadge-" + lightsDevItem.modelData.id + "-" + lightsDevItem.modelData.zone
                                                                            : "lightsHiddenBadge-" + lightsDevItem.modelData.id
                                                                    visible: lightsDevItem.hasHiddenBadge
                                                                    radius: Math.max(4, theme.radius)
                                                                    color: theme.surface
                                                                    border.width: 1
                                                                    border.color: theme.border
                                                                    implicitWidth: hiddenBadgeLabel.implicitWidth + 10
                                                                    implicitHeight: hiddenBadgeLabel.implicitHeight + 2
                                                                    Label {
                                                                        id: hiddenBadgeLabel
                                                                        anchors.centerIn: parent
                                                                        text: lightsDevItem.hiddenBadgeText
                                                                        textFormat: Text.PlainText
                                                                        color: theme.secondaryText
                                                                        font.pixelSize: 10
                                                                        font.bold: true
                                                                    }
                                                                }
                                                                Rectangle {
                                                                    objectName: lightsDevItem.isGroup
                                                                        ? "lightsIdentifyingBadgeGroup-" + lightsDevItem.modelData.groupId
                                                                        : lightsDevItem.isZone
                                                                            ? "lightsIdentifyingBadge-" + lightsDevItem.modelData.id + "-" + lightsDevItem.modelData.zone
                                                                            : "lightsIdentifyingBadge-" + lightsDevItem.modelData.id
                                                                    visible: lightsDevItem.identifying
                                                                    radius: Math.max(4, theme.radius)
                                                                    color: theme.accent
                                                                    implicitWidth: identifyingBadgeLabel.implicitWidth + 10
                                                                    implicitHeight: identifyingBadgeLabel.implicitHeight + 2
                                                                    Label {
                                                                        id: identifyingBadgeLabel
                                                                        anchors.centerIn: parent
                                                                        text: qsTr("Identifying")
                                                                        textFormat: Text.PlainText
                                                                        color: theme.accentForeground
                                                                        font.pixelSize: 10
                                                                        font.bold: true
                                                                    }
                                                                }
                                                                Item {
                                                                    visible: (lightsDevItem.folded && lightsDevItem.hasSelectedChild)
                                                                             || lightsDevItem.hasHiddenBadge
                                                                             || lightsDevItem.identifying
                                                                    Layout.fillWidth: true
                                                                }
                                                            }
                                                        }
                                                        Label {
                                                            visible: !!lightsDevItem.modelData.empty && lightsDevItem.modelData.connected
                                                            text: qsTr("Empty")
                                                            color: theme.secondaryText
                                                            font.pixelSize: 11
                                                        }
                                                        Rectangle {
                                                            width: 6
                                                            height: 6
                                                            radius: 3
                                                            color: theme.accent
                                                            visible: !lightsDevItem.isZone && !lightsDevItem.isGroup
                                                                && win.hasOutputOverrides(lightsDevItem.modelData.id)
                                                            Accessible.name: qsTr("Customized output")
                                                        }
                                                    }
                                                }

                                                Button {
                                                    id: visibilityButton
                                                    objectName: lightsDevItem.isGroup
                                                        ? "lightsHideGroup-" + lightsDevItem.modelData.groupId
                                                        : lightsDevItem.isZone
                                                            ? "lightsHide-" + lightsDevItem.modelData.id + "-" + lightsDevItem.modelData.zone
                                                            : "lightsHide-" + lightsDevItem.modelData.id
                                                    visible: lightsDevItem.canHide
                                                    flat: true
                                                    focusPolicy: Qt.StrongFocus
                                                    topInset: 0
                                                    bottomInset: 0
                                                    leftInset: 0
                                                    rightInset: 0
                                                    padding: 0
                                                    implicitWidth: win.compact ? 28 : 24
                                                    implicitHeight: win.compact ? 28 : 24
                                                    Layout.alignment: Qt.AlignTop
                                                    Layout.topMargin: 3
                                                    Layout.rightMargin: 3
                                                    Accessible.role: Accessible.Button
                                                    Accessible.name: lightsDevItem.isHidden
                                                        ? qsTr("Show %1 on canvas").arg(lightsDevItem.label)
                                                        : qsTr("Hide %1 on canvas").arg(lightsDevItem.label)
                                                    onClicked: {
                                                        lightsDevicesPanel.clearPendingReveal()
                                                        editor.toggleRowVisibility(lightsDevItem.modelData.rowKey)
                                                    }
                                                    background: Rectangle {
                                                        radius: Math.max(4, theme.radius)
                                                        color: visibilityButton.hovered ? theme.selection
                                                            : (lightsDevItem.isHidden ? theme.surface : "transparent")
                                                        border.width: visibilityButton.visualFocus ? 2
                                                            : (lightsDevItem.isHidden ? 1 : 0)
                                                        border.color: visibilityButton.visualFocus ? theme.accent : theme.border
                                                    }
                                                    contentItem: Item {
                                                        implicitWidth: 16
                                                        implicitHeight: 16
                                                        readonly property bool crossed: lightsDevItem.isHidden
                                                        readonly property color strokeColor: lightsDevItem.selected
                                                            ? theme.accentText
                                                            : (lightsDevItem.isHidden ? theme.foreground : theme.secondaryText)
                                                        readonly property color cutColor: visibilityButton.hovered ? theme.selection
                                                            : (lightsDevItem.isHidden ? theme.surface
                                                               : (lightsDevItem.selected ? theme.selection : theme.background))

                                                        // Eye outline
                                                        Rectangle {
                                                            anchors.centerIn: parent
                                                            width: 14
                                                            height: 9
                                                            radius: 4.5
                                                            color: "transparent"
                                                            border.width: 1.5
                                                            border.color: parent.strokeColor
                                                            antialiasing: true
                                                        }
                                                        // Pupil
                                                        Rectangle {
                                                            anchors.centerIn: parent
                                                            width: 4
                                                            height: 4
                                                            radius: 2
                                                            color: parent.crossed ? "transparent" : parent.strokeColor
                                                            border.width: parent.crossed ? 1.2 : 0
                                                            border.color: parent.strokeColor
                                                            antialiasing: true
                                                        }
                                                        // Slash cutout and diagonal stroke when hidden
                                                        Rectangle {
                                                            visible: parent.crossed
                                                            anchors.centerIn: parent
                                                            width: 15
                                                            height: 3.6
                                                            radius: 1.8
                                                            color: parent.cutColor
                                                            rotation: -45
                                                            antialiasing: true
                                                        }
                                                        Rectangle {
                                                            visible: parent.crossed
                                                            anchors.centerIn: parent
                                                            width: 15
                                                            height: 1.6
                                                            radius: 0.8
                                                            color: parent.strokeColor
                                                            rotation: -45
                                                            antialiasing: true
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }

                    Rectangle {
                        visible: !win.compact
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        anchors.right: parent.right
                        width: 1
                        color: theme.border
                    }
                }

                // Center canvas workspace
                ColumnLayout {
                    id: canvasPanel
                    objectName: "canvasPanel"
                    spacing: 0
                    anchors.left: effectsPanel.right
                    anchors.right: inspectorPanel.left
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom

                    Rectangle {
                        id: stage
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        color: theme.surface
                        clip: true

                        // Clicking empty workspace outside the canvas deselects.
                        MouseArea {
                            anchors.fill: parent
                            onClicked: editor.selected = ""
                        }

                        Item {
                            readonly property real pad: win.compact ? 8 : 22
                            readonly property real availW: Math.max(80, stage.width - pad * 2)
                            readonly property real availH: Math.max(50, stage.height - pad * 2)
                            width: Math.min(availW, availH * 320 / 200)
                            height: width * 200 / 320
                            anchors.centerIn: parent

                            LayoutEditor {
                                id: editor
                                objectName: "layoutEditor"
                                anchors.fill: parent
                                client: daemonClient
                                textTranslator: translator
                                accent: theme.accent
                                compact: win.compact
                                activeFocusOnTab: true
                                focus: true
                                onActiveFocusChanged: if (!activeFocus) spaceHeld = false
                                Keys.onReleased: event => {
                                    if (event.key === Qt.Key_Space && !event.isAutoRepeat) {
                                        editor.spaceHeld = false
                                        event.accepted = true
                                    }
                                }
                                ToolTip {
                                    id: deviceTip
                                    objectName: "deviceToolTip"
                                    text: editor.hoverName
                                    visible: text.length > 0
                                    delay: 350
                                    exit: Transition {}
                                    width: Math.min(implicitWidth, win.width - 32)
                                    contentItem: Text {
                                        text: deviceTip.text
                                        textFormat: Text.PlainText
                                        wrapMode: Text.Wrap
                                        color: theme.foreground
                                    }
                                    background: Rectangle {
                                        color: theme.surface
                                        radius: 4
                                        border.color: theme.border
                                    }
                                }
                                LayoutMirroring.enabled: false
                                LayoutMirroring.childrenInherit: true
                                onSelectedChanged: {
                                    if (win.compact && selected.length > 0)
                                        win.compactTab = "inspector"
                                }
                                Keys.onPressed: event => {
                                    const alt = (event.modifiers & Qt.AltModifier) !== 0
                                    const shift = (event.modifiers & Qt.ShiftModifier) !== 0
                                    const control = (event.modifiers & Qt.ControlModifier) !== 0
                                    if (control && (event.key === Qt.Key_Tab || event.key === Qt.Key_Backtab)) {
                                        editor.nextItemInFocusChain(!shift).forceActiveFocus(Qt.TabFocusReason)
                                        event.accepted = true
                                        return
                                    }
                                    if (control && event.key === Qt.Key_Z) {
                                        if (shift) daemonClient.redoLayout()
                                        else daemonClient.undoLayout()
                                        event.accepted = true
                                        return
                                    }
                                    if (control) {
                                        event.accepted = true
                                        switch (event.key) {
                                        case Qt.Key_Plus: case Qt.Key_Equal: editor.zoom(1.2); return
                                        case Qt.Key_Minus: editor.zoom(1 / 1.2); return
                                        case Qt.Key_Left: editor.pan(-40, 0); return
                                        case Qt.Key_Right: editor.pan(40, 0); return
                                        case Qt.Key_Up: editor.pan(0, -40); return
                                        case Qt.Key_Down: editor.pan(0, 40); return
                                        case Qt.Key_BracketRight:
                                            if (shift) editor.bringToFront()
                                            else editor.bringForward()
                                            return
                                        case Qt.Key_BraceRight:
                                            editor.bringToFront(); return
                                        case Qt.Key_BracketLeft:
                                            if (shift) editor.sendToBack()
                                            else editor.sendBackward()
                                            return
                                        case Qt.Key_BraceLeft:
                                            editor.sendToBack(); return
                                        }
                                        // Other chords must not run the plain key's edit, such as Ctrl+0 resetting.
                                        event.accepted = false
                                        return
                                    }
                                    const step = alt ? 0.0025 : shift ? 0.125 : 0.025
                                    event.accepted = true
                                    switch (event.key) {
                                    case Qt.Key_N: editor.extend(shift); break
                                    case Qt.Key_I: editor.isolate(); break
                                    case Qt.Key_F: editor.fit(); break
                                    case Qt.Key_A:
                                        if (alt || shift || (event.modifiers & Qt.MetaModifier)
                                                || win.typing || win.helpVisible || profiles.menuVisible) {
                                            event.accepted = false
                                            break
                                        }
                                        if (!event.isAutoRepeat) editor.arrange()
                                        break
                                    case Qt.Key_F2:
                                        if (editor.selectionCount === 1 && editor.selectedZone
                                                && editor.placement.width !== undefined) {
                                            if (win.compact) win.compactTab = "inspector"
                                            inspectorPanel.editZoneName()
                                        }
                                        break
                                    case Qt.Key_S:
                                        if (!event.isAutoRepeat) editor.toggleSplit()
                                        break
                                    case Qt.Key_Space: editor.spaceHeld = true; break
                                    case Qt.Key_Tab: editor.cycle(shift ? -1 : 1); break
                                    case Qt.Key_Backtab: editor.cycle(-1); break
                                    case Qt.Key_Escape: editor.selected = ""; break
                                    case Qt.Key_Left: editor.manipulate("move", -step, 0, !alt); break
                                    case Qt.Key_Right: editor.manipulate("move", step, 0, !alt); break
                                    case Qt.Key_Up: editor.manipulate("move", 0, -step, !alt); break
                                    case Qt.Key_Down: editor.manipulate("move", 0, step, !alt); break
                                    case Qt.Key_Plus: case Qt.Key_Equal:
                                        editor.manipulate("scale", 1.05, 0, !alt); break
                                    case Qt.Key_Minus: editor.manipulate("scale", 1 / 1.05, 0, !alt); break
                                    case Qt.Key_BracketLeft:
                                        editor.manipulate("rotate", alt ? -1 : -15, 0, !alt); break
                                    case Qt.Key_BracketRight:
                                        editor.manipulate("rotate", alt ? 1 : 15, 0, !alt); break
                                    case Qt.Key_W:
                                        editor.manipulate("resize", shift ? step : -step, 0, !alt); break
                                    case Qt.Key_H:
                                        editor.manipulate("resize", 0, shift ? step : -step, !alt); break
                                    case Qt.Key_0: editor.resetSelection(); break
                                    default: event.accepted = false
                                    }
                                }
                            }

                            Rectangle {
                                anchors.fill: parent
                                color: "transparent"
                                border.width: editor.activeFocus ? 2 : 1
                                border.color: editor.activeFocus ? theme.accent : theme.border
                            }
                        }
                    }

                    // Keep the canvas actions visible when the hint and render timing elide.
                    Rectangle {
                        objectName: "canvasBar"
                        Layout.fillWidth: true
                        Layout.preferredHeight: win.compact ? 28 : 34
                        color: theme.background
                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            height: 1
                            color: theme.border
                        }
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: win.compact ? 10 : 14
                            anchors.rightMargin: win.compact ? 10 : 14
                            spacing: win.compact ? 6 : 8
                            Label {
                                visible: !win.compact
                                text: editor.selected.length === 0
                                    ? qsTr("Select a device to place it")
                                    : qsTr("Click empty canvas or press Esc for effect settings")
                                color: theme.secondaryText
                                font.pixelSize: 12
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                            Label {
                                objectName: "renderMeta"
                                text: qsTr("320 × 200 · %1 · %2 ms")
                                    .arg(daemonClient.status.renderBackend ?? "")
                                    .arg(Number(daemonClient.status.renderMs ?? 0).toFixed(2))
                                color: theme.secondaryText
                                font.pixelSize: win.compact ? 11 : 12
                                Layout.fillWidth: win.compact
                                Layout.minimumWidth: 0
                                elide: Text.ElideRight
                            }
                            component CanvasButton: Button {
                                flat: true
                                topInset: 0
                                bottomInset: 0
                                leftInset: 0
                                rightInset: 0
                                topPadding: 3
                                bottomPadding: 3
                                leftPadding: win.compact ? 8 : 10
                                rightPadding: win.compact ? 8 : 10
                                Accessible.name: text
                                background: Rectangle {
                                    radius: Math.max(4, theme.radius)
                                    color: parent.enabled && (parent.hovered || parent.visualFocus)
                                        ? theme.surface : "transparent"
                                    border.width: 1
                                    border.color: parent.visualFocus ? theme.accent : theme.border
                                    opacity: parent.enabled ? 1.0 : 0.55
                                }
                                contentItem: Label {
                                    text: parent.text
                                    color: parent.enabled ? theme.foreground : theme.secondaryText
                                    font.pixelSize: win.compact ? 11 : 12
                                    verticalAlignment: Text.AlignVCenter
                                }
                            }
                            CanvasButton {
                                objectName: "showAllButton"
                                visible: editor.hasHidden
                                text: qsTr("Show all")
                                onClicked: {
                                    editor.showAll()
                                    editor.forceActiveFocus()
                                }
                            }
                            CanvasButton {
                                objectName: "fitCanvasButton"
                                text: qsTr("Fit")
                                onClicked: {
                                    editor.fit()
                                    editor.forceActiveFocus()
                                }
                            }
                            CanvasButton {
                                objectName: "arrangeCanvasButton"
                                text: qsTr("Arrange")
                                enabled: editor.canArrange
                                onClicked: {
                                    editor.arrange()
                                    editor.forceActiveFocus()
                                }
                            }
                            CanvasButton {
                                objectName: "resetAllPlacementButton"
                                text: qsTr("Reset all")
                                onClicked: daemonClient.resetPlacement()
                            }
                        }
                    }
                }

                // Compact tab bar below canvas
                Rectangle {
                    id: compactTabBar
                    objectName: "compactTabs"
                    visible: win.compact
                    color: theme.background
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: canvasPanel.bottom
                    height: 34

                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        height: 1
                        color: theme.border
                    }
                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 1
                        color: theme.border
                    }
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 8
                        spacing: 4
                        Repeater {
                            model: [
                                {id: "effects", name: "compactTabEffects", label: qsTr("Effects")},
                                {id: "devices", name: "compactTabDevices", label: qsTr("Devices")},
                                {id: "inspector", name: "compactTabInspector",
                                 label: editor.selectionCount > 1 ? qsTr("Selection")
                                     : editor.selectedZone.length > 0 ? qsTr("Selected zone")
                                     : editor.selected.length > 0 ? qsTr("Selected device") : qsTr("Effect")}
                            ]
                            Button {
                                required property var modelData
                                readonly property bool active: win.compactTab === modelData.id
                                objectName: modelData.name
                                flat: true
                                topInset: 0
                                bottomInset: 0
                                leftInset: 0
                                rightInset: 0
                                topPadding: 0
                                bottomPadding: 0
                                leftPadding: 12
                                rightPadding: 12
                                Layout.fillHeight: true
                                text: modelData.label
                                Accessible.role: Accessible.PageTab
                                Accessible.name: modelData.label
                                onClicked: win.compactTab = modelData.id
                                background: Rectangle {
                                    color: parent.hovered ? theme.surface : "transparent"
                                    border.width: parent.visualFocus ? 2 : 0
                                    border.color: theme.accent
                                    Rectangle {
                                        visible: parent.parent.active
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.bottom: parent.bottom
                                        height: 2
                                        color: theme.accent
                                    }
                                }
                                contentItem: Label {
                                    text: parent.text
                                    color: parent.active ? theme.foreground : theme.secondaryText
                                    font.bold: parent.active
                                    font.pixelSize: 12
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                            }
                        }
                        Item { Layout.fillWidth: true }
                    }
                }

                // Right contextual inspector
                InspectorPanel {
                    id: inspectorPanel
                    objectName: "inspectorPanel"
                    editor: editor
                    compact: win.compact
                    selectedDeviceId: editor.selected
                    selectedDevice: win.selectedDevice
                    visible: !win.compact || win.compactTab === "inspector"
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    width: lightsWorkspace.inspectorWidth
                    onOpenDeviceSetup: deviceId => {
                        win.setupDeviceId = deviceId
                        win.page = "devices"
                    }

                    Rectangle {
                        visible: !win.compact
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        anchors.left: parent.left
                        width: 1
                        color: theme.border
                    }
                }

                states: State {
                    name: "compact"
                    when: win.compact
                    AnchorChanges {
                        target: canvasPanel
                        anchors.left: lightsWorkspace.left
                        anchors.right: lightsWorkspace.right
                        anchors.top: lightsWorkspace.top
                        anchors.bottom: undefined
                    }
                    PropertyChanges {
                        target: canvasPanel
                        height: lightsWorkspace.compactCanvasHeight
                    }
                    AnchorChanges {
                        target: effectsPanel
                        anchors.left: lightsWorkspace.left
                        anchors.right: lightsWorkspace.right
                        anchors.top: compactTabBar.bottom
                        anchors.bottom: lightsWorkspace.bottom
                    }
                    AnchorChanges {
                        target: lightsDevicesPanel
                        anchors.left: lightsWorkspace.left
                        anchors.right: lightsWorkspace.right
                        anchors.top: compactTabBar.bottom
                        anchors.bottom: lightsWorkspace.bottom
                    }
                    AnchorChanges {
                        target: inspectorPanel
                        anchors.left: lightsWorkspace.left
                        anchors.right: lightsWorkspace.right
                        anchors.top: compactTabBar.bottom
                        anchors.bottom: lightsWorkspace.bottom
                    }
                }
            }

            // Separate Devices page (master-detail, All devices first)
            DevicesPage {
                id: devicesPage
                objectName: "devicesPage"
                visible: daemonClient.connected && win.page === "devices"
                Layout.fillWidth: true
                Layout.fillHeight: true
                compact: win.compact
                selectedDeviceId: win.setupDeviceId
                onSelectDevice: deviceId => win.setupDeviceId = deviceId
            }
        }

        // Shortcuts overlay
        ShortcutsOverlay {
            open: win.helpVisible
            compact: win.compact
            onCloseRequested: win.helpVisible = false
        }
    }
}
