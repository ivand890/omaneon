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
    property bool conflictsDismissed: false
    property bool helpVisible: false
    Binding {
        target: daemonClient
        property: "previewEnabled"
        value: win.visible && win.visibility !== Window.Minimized
    }
    onActiveFocusItemChanged: Qt.callLater(() => {
        const item = activeFocusItem
        const flick = page.contentItem
        if (!item || !flick.contentItem || !item.visible)
            return
        const point = item.mapToItem(flick.contentItem, 0, 0)
        if (point.y < flick.contentY)
            flick.contentY = Math.max(0, point.y)
        else if (point.y + item.height > flick.contentY + flick.height)
            flick.contentY = Math.min(flick.contentHeight - flick.height,
                                     point.y + item.height - flick.height)
    })
    Shortcut {
        sequence: "?"
        onActivated: win.helpVisible = !win.helpVisible
    }
    Shortcut {
        sequence: "Q"
        onActivated: Qt.quit()
    }
    Shortcut {
        sequence: "Ctrl+Z"
        onActivated: daemonClient.undoLayout()
    }
    Shortcut {
        sequence: "Ctrl+Shift+Z"
        onActivated: daemonClient.redoLayout()
    }
    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        ScrollView {
            id: page
            objectName: "page"
            // Material draws the bar inside the view, over the content. Give it a strip of
            // the page margin instead: the content keeps its width whether or not it scrolls.
            readonly property real barWidth: ScrollBar.vertical.width
            anchors.fill: parent
            anchors.margins: 24
            anchors.leftMargin: 24 - barWidth
            anchors.rightMargin: 24 - barWidth
            leftPadding: barWidth
            rightPadding: barWidth
            clip: true
            contentWidth: availableWidth
            ColumnLayout {
                width: page.availableWidth
                spacing: 16
                RowLayout {
                    Layout.fillWidth: true
                    Label { text: qsTr("Omaneon"); font.pixelSize: 30; font.bold: true }
                    Item { Layout.fillWidth: true }
                    Label {
                        objectName: "daemonStatus"
                        text: daemonClient.connected ? qsTr("Daemon is running") : qsTr("Daemon is not running")
                        color: daemonClient.connected ? theme.accentText : theme.secondaryText
                    }
                    Button {
                        flat: true
                        text: qsTr("Shortcuts")
                        onClicked: win.helpVisible = !win.helpVisible
                    }
                }
                ColumnLayout {
                    visible: !daemonClient.connected
                    Layout.alignment: Qt.AlignHCenter
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Item { Layout.fillHeight: true }
                    Label {
                        text: qsTr("Daemon is not running")
                        font.pixelSize: 26
                        Layout.alignment: Qt.AlignHCenter
                    }
                    Label {
                        text: qsTr("Start the daemon with:\nsystemctl --user start omaneon")
                        horizontalAlignment: Text.AlignHCenter
                        Layout.alignment: Qt.AlignHCenter
                    }
                    Button {
                        text: qsTr("Start daemon")
                        Layout.alignment: Qt.AlignHCenter
                        onClicked: daemonClient.startDaemon()
                    }
                    Label {
                        text: win.errorText(daemonClient.error)
                        visible: text.length > 0
                        color: theme.error
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                    }
                    Item { Layout.fillHeight: true }
                }
                RowLayout {
                    visible: daemonClient.connected && !win.conflictsDismissed
                             && (daemonClient.status.conflicts || []).length > 0
                    Layout.fillWidth: true
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: theme.warning
                        text: qsTr("Competing RGB programs: %1. Stop them to avoid corrupted lighting.")
                            .arg((daemonClient.status.conflicts || []).map(c => c.name).join(", "))
                    }
                    Button {
                        text: qsTr("Dismiss")
                        onClicked: win.conflictsDismissed = true
                    }
                }
                GridLayout {
                    visible: daemonClient.connected
                    columns: page.availableWidth < 900 ? 1 : 3
                    rowSpacing: 16
                    Layout.fillWidth: true
                    columnSpacing: 20
                    ColumnLayout {
                        Layout.preferredWidth: 200
                        Layout.fillWidth: page.availableWidth < 900
                        Layout.alignment: Qt.AlignTop
                        Label { text: qsTr("Effects"); font.pixelSize: 20 }
                        ListView {
                            id: effectList
                            Layout.fillWidth: true
                            Layout.preferredHeight: contentHeight
                            interactive: false
                            clip: true
                            spacing: 2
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
                                    daemonClient.selectEffect(model[currentIndex].id)
                                    event.accepted = true
                                }
                            }
                            delegate: ItemDelegate {
                                required property var modelData
                                required property int index
                                width: ListView.view.width
                                height: modelData.description || modelData.error ? 58 : 38
                                highlighted: daemonClient.effect.id === modelData.id
                                background: Rectangle {
                                    color: parent.highlighted ? theme.selection : "transparent"
                                    radius: theme.radius
                                    border.width: effectList.activeFocus
                                        && effectList.currentIndex === index ? 2 : 0
                                    border.color: theme.accent
                                }
                                enabled: !modelData.error
                                contentItem: ColumnLayout {
                                    Label { objectName: "effectName-" + modelData.id
                                        text: win.dynamicText(modelData.name); font.bold: true
                                        color: theme.foreground; Layout.fillWidth: true }
                                    Label {
                                        text: modelData.error ? qsTr("Effect error: %1").arg(win.errorText(modelData.error))
                                            : win.dynamicText(modelData.description)
                                        elide: Text.ElideRight
                                        maximumLineCount: 1
                                        Layout.fillWidth: true
                                        color: modelData.error ? theme.error : theme.secondaryText
                                    }
                                }
                                onClicked: {
                                    effectList.currentIndex = index
                                    daemonClient.selectEffect(modelData.id)
                                }
                            }
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignTop
                        Label { text: qsTr("Canvas preview"); font.pixelSize: 20 }
                        Item {
                            Layout.fillWidth: true
                            Layout.preferredHeight: width * 200 / 320
                            LayoutEditor {
                                id: editor
                                objectName: "layoutEditor"
                                anchors.fill: parent
                                client: daemonClient
                                textTranslator: translator
                                accent: theme.accent
                                activeFocusOnTab: true
                                LayoutMirroring.enabled: false
                                LayoutMirroring.childrenInherit: true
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
                                    const step = alt ? 0.0025 : shift ? 0.125 : 0.025
                                    event.accepted = true
                                    switch (event.key) {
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
                                    case Qt.Key_0:
                                        if (editor.selected.length > 0)
                                            daemonClient.resetPlacement(editor.selected)
                                        break
                                    default: event.accepted = false
                                    }
                                }
                            }
                            Rectangle {
                                anchors.fill: parent
                                color: "transparent"
                                border.width: 1
                                border.color: theme.border
                            }
                        }
                        Label {
                            text: qsTr("320 × 200 · %1 · %2 ms")
                                .arg(daemonClient.status.renderBackend ?? "")
                                .arg(Number(daemonClient.status.renderMs ?? 0).toFixed(2))
                            color: theme.secondaryText
                        }
                    }
                    ColumnLayout {
                        Layout.preferredWidth: 260
                        Layout.fillWidth: page.availableWidth < 900
                        Layout.alignment: Qt.AlignTop
                        ColumnLayout {
                            Layout.fillWidth: true
                            Label { text: qsTr("Placement"); font.pixelSize: 20 }
                            Label {
                                text: editor.selected || qsTr("Select a device on the canvas")
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                            }
                            Repeater {
                                model: editor.selected.length === 0 ? [] : [
                                    {field: "x", label: qsTr("X")},
                                    {field: "y", label: qsTr("Y")},
                                    {field: "width", label: qsTr("Width")},
                                    {field: "height", label: qsTr("Height")},
                                    {field: "rotation", label: qsTr("Rotation")}
                                ]
                                RowLayout {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    Label { text: modelData.label; Layout.preferredWidth: 85 }
                                    ModelTextField {
                                        Layout.fillWidth: true
                                        enabled: editor.selected.length > 0
                                        objectName: "placement-" + modelData.field
                                        modelText: Number(editor.placement[modelData.field] ?? 0).toFixed(4)
                                        validator: DoubleValidator { locale: "C" }
                                        onCommitted: value => editor.edit(modelData.field, Number(value))
                                        Accessible.name: modelData.label
                                    }
                                }
                            }
                            RowLayout {
                                visible: editor.selected.length > 0
                                Button {
                                    flat: true
                                    text: qsTr("Reset")
                                    enabled: editor.selected.length > 0
                                    onClicked: daemonClient.resetPlacement(editor.selected)
                                }
                                Button {
                                    flat: true
                                    text: qsTr("Reset all")
                                    onClicked: daemonClient.resetPlacement()
                                }
                            }
                            Label { text: qsTr("Output"); font.pixelSize: 20 }
                            OutputControls { }
                            Button {
                                id: whiteBalanceToggle
                                objectName: "whiteBalanceToggle"
                                text: qsTr("White balance") + (checked ? " ▾" : " ▸")
                                checkable: true
                                checked: false
                                Accessible.expanded: checked
                            }
                            ColumnLayout {
                                visible: whiteBalanceToggle.checked
                                Layout.fillWidth: true
                                OutputControls { whiteBalance: true }
                                Button {
                                    text: qsTr("Reset white balance")
                                    onClicked: daemonClient.resetWhiteBalance()
                                }
                            }
                            Button {
                                text: qsTr("Reset output defaults")
                                onClicked: daemonClient.resetOutput()
                            }
                            Label {
                                text: qsTr("Preview shows effect colors before LED correction.")
                                color: theme.secondaryText
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                font.pixelSize: 12
                            }
                            Label { text: qsTr("Effect parameters"); font.pixelSize: 20 }
                            Repeater {
                                model: (daemonClient.effect.parameters ?? []).length
                                ParameterControl {
                                    required property int index
                                    spec: daemonClient.effect.parameters[index]
                                }
                            }
                        }
                    }
                }
                Label {
                    visible: daemonClient.connected
                    text: qsTr("Devices")
                    font.pixelSize: 20
                }
                ColumnLayout {
                    visible: daemonClient.connected
                    Layout.fillWidth: true
                    GridLayout {
                        Layout.fillWidth: true
                        columns: Math.max(1, Math.floor(page.availableWidth / 360))
                        Label { visible: daemonClient.devices.length === 0; text: qsTr("No devices found") }
                        Repeater {
                            model: daemonClient.devices.length
                            Frame {
                                id: deviceFrame
                                required property int index
                                property var modelData: daemonClient.devices[index]
                                readonly property bool absent: modelData ? modelData.state === "absent" : false
                                objectName: "deviceCard-" + deviceFrame.modelData.id
                                opacity: absent ? 0.55 : 1.0
                                Material.background: theme.surface
                                Material.foreground: theme.foreground
                                background: Rectangle {
                                    radius: theme.radius
                                    color: theme.surface
                                    border.width: 1
                                    border.color: theme.border
                                }
                                Layout.fillWidth: true
                                Layout.maximumWidth: 420
                                Layout.alignment: Qt.AlignTop
                                ColumnLayout {
                                    anchors.fill: parent
                                    Label {
                                        objectName: "deviceName-" + deviceFrame.modelData.id
                                        text: qsTr("%1 · %2 · %3 LEDs").arg(win.dynamicText(modelData.name))
                                            .arg(win.deviceStateText(modelData.state))
                                            .arg(modelData.leds.length)
                                        font.bold: true
                                        Layout.fillWidth: true
                                        wrapMode: Text.Wrap
                                    }
                                    Label {
                                        visible: modelData.error.length > 0
                                        objectName: "deviceError-" + deviceFrame.modelData.id
                                        text: qsTr("Device error: %1").arg(win.errorText(modelData.error))
                                        color: theme.error
                                        Layout.fillWidth: true
                                        wrapMode: Text.Wrap
                                    }
                                    ColumnLayout {
                                        objectName: "deviceParameters-" + deviceFrame.modelData.id
                                        enabled: !deviceFrame.absent
                                        Repeater {
                                            model: deviceFrame.modelData.parameters.length
                                            ParameterControl {
                                                required property int index
                                                spec: deviceFrame.modelData.parameters[index]
                                                deviceId: deviceFrame.modelData.id
                                                Layout.preferredWidth: 240
                                            }
                                        }
                                    }
                                    Button {
                                        id: advancedToggle
                                        objectName: "advanced-" + deviceFrame.modelData.id
                                        text: qsTr("Advanced") + (checked ? " ▾" : " ▸")
                                        checkable: true
                                        checked: false
                                        Accessible.expanded: checked
                                        RowLayout {
                                            anchors.right: parent.right
                                            anchors.rightMargin: 8
                                            anchors.verticalCenter: parent.verticalCenter
                                            Rectangle {
                                                width: 6
                                                height: 6
                                                radius: 3
                                                color: theme.accent
                                                visible: Object.keys((daemonClient.output.devices ?? {})[
                                                    deviceFrame.modelData.id] ?? {}).length > 0
                                                Accessible.name: qsTr("Customized output")
                                            }
                                        }
                                    }
                                    ColumnLayout {
                                        visible: advancedToggle.checked
                                        Layout.fillWidth: true
                                        Label {
                                            text: qsTr("Match this device to the others: lower the channel that looks "
                                                + "too strong.")
                                            color: theme.secondaryText
                                            Layout.fillWidth: true
                                            wrapMode: Text.Wrap
                                            font.pixelSize: 12
                                        }
                                        OutputControls { deviceId: deviceFrame.modelData.id }
                                        Label { text: qsTr("White balance"); font.bold: true }
                                        OutputControls {
                                            deviceId: deviceFrame.modelData.id
                                            whiteBalance: true
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                Label {
                    objectName: "daemonError"
                    visible: daemonClient.error.length > 0
                    text: win.errorText(daemonClient.error)
                    color: theme.error
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                }
            }
        }
        Rectangle {
            objectName: "shortcutHelp"
            anchors.centerIn: parent
            width: Math.min(510, parent.width - 24)
            height: 400
            radius: theme.radius
            color: theme.surface
            border.color: theme.accent
            visible: win.helpVisible
            Label {
                objectName: "shortcutHelpLabel"
                anchors.centerIn: parent
                color: theme.foreground
                text: qsTr("Canvas: Tab / Shift+Tab — Cycle devices\n"
                    + "Ctrl+Tab — Leave canvas for controls\n"
                    + "Arrows — Move (Shift: ×5, Alt: fine)\n"
                    + "+ / - — Scale; [ / ] — Rotate (Alt: 1°)\n"
                    + "W / H — Shrink width / height (Shift: grow)\n"
                    + "0 — Reset; Escape — Deselect\n"
                    + "Ctrl+Z — Undo; Ctrl+Shift+Z — Redo\n"
                    + "Drag handles — Resize / rotate\n"
                    + "Alt — Disable snapping; Shift — Lock aspect ratio\n"
                    + "? — Show shortcuts; Q — Quit")
                lineHeight: 1.4
            }
        }
    }
}
