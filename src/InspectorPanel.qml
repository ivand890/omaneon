import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: root
    property var editor: null
    property bool compact: false
    property string selectedDeviceId: ""
    property var selectedDevice: null
    signal openDeviceSetup(string deviceId)

    color: theme.background

    function editZoneName() {
        zoneField.forceActiveFocus()
        zoneField.selectAll()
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

    readonly property bool multiple: !!editor && editor.selectionCount > 1
    readonly property bool hasSelection: selectedDeviceId.length > 0
    readonly property var activeEffect: {
        const id = daemonClient.effect.id ?? ""
        for (let i = 0; i < daemonClient.effects.length; ++i) {
            if (daemonClient.effects[i].id === id)
                return daemonClient.effects[i]
        }
        return null
    }
    readonly property string selectedName: {
        if (!hasSelection)
            return activeEffect ? dynamicText(activeEffect.name) : dynamicText(daemonClient.effect.id ?? "")
        if (multiple)
            return qsTr("%1 items selected").arg(editor.selectionCount)
        return editor ? editor.selectedName : selectedDeviceId
    }
    readonly property bool zoneSelected: !!editor && editor.selectedZone.length > 0
    readonly property bool showPlacement: hasSelection && editor.placement.width !== undefined
        && (multiple ? !!editor.groupName : zoneSelected || !editor.split)
    readonly property bool showShape: !multiple && hasSelection && (!!editor?.canShape || !!editor?.unsplitZoned)
    readonly property string shapeType: editor?.shape.type ?? "line"
    readonly property bool showOrder: multiple || showPlacement
    readonly property bool selectedHasError: hasSelection && selectedDevice !== null
        && (selectedDevice.error || "").length > 0
    readonly property string subtitleText: {
        if (!hasSelection)
            return activeEffect ? dynamicText(activeEffect.description) : ""
        if (multiple)
            return ""
        if (selectedHasError && selectedDevice)
            return qsTr("Device error: %1").arg(errorText(selectedDevice.error))
        if (!selectedDevice || (editor && editor.absent))
            return qsTr("Not connected")
        if (editor?.groupName)
            return qsTr("Group · %1").arg(editor.groupName)
        return deviceStateText(selectedDevice.state)
    }
    readonly property var deviceOverrides: (daemonClient.output.devices ?? {})[selectedDeviceId] ?? {}
    readonly property bool brightnessInherited: deviceOverrides.brightness === undefined
    readonly property real effectiveDeviceBrightness: brightnessInherited
        ? (daemonClient.output.brightness ?? 1.0)
        : deviceOverrides.brightness

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Inspector header stays visible in both desktop and compact layouts so the
        // selected device's full name (or active effect name) is always shown.
        Rectangle {
            objectName: "inspectorHeader"
            Layout.fillWidth: true
            implicitHeight: headerContent.implicitHeight + (root.compact ? 14 : 22)
            color: theme.background
            ColumnLayout {
                id: headerContent
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: root.compact ? 14 : 16
                anchors.rightMargin: root.compact ? 14 : 16
                spacing: 3
                Label {
                    objectName: "inspectorTitle"
                    text: root.selectedName
                    textFormat: Text.PlainText
                    color: theme.foreground
                    font.pixelSize: root.compact ? 14 : 16
                    font.bold: true
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }
                Label {
                    objectName: "inspectorSubtitle"
                    visible: text.length > 0
                    text: root.subtitleText
                    textFormat: Text.PlainText
                    color: root.selectedHasError ? theme.error : theme.secondaryText
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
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

        PanelScrollView {
            id: inspectorScroll
            objectName: "inspectorScroll"
            Layout.fillWidth: true
            Layout.fillHeight: true
            horizontalInset: root.compact ? 14 : 16
            verticalInset: root.compact ? 10 : 14

            ColumnLayout {
                width: inspectorScroll.availableWidth
                spacing: 14

                // Nothing selected: active effect parameters + global brightness.
                ColumnLayout {
                    objectName: "inspectorEffectSection"
                    visible: !root.hasSelection
                    Layout.fillWidth: true
                    spacing: 12

                    Repeater {
                        model: (daemonClient.effect.parameters ?? []).length
                        ParameterControl {
                            required property int index
                            spec: daemonClient.effect.parameters[index]
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        height: 1
                        color: theme.border
                    }

                    Label {
                        text: qsTr("Output")
                        color: theme.secondaryText
                        font.pixelSize: 11
                        font.bold: true
                        font.capitalization: Font.AllUppercase
                        Layout.fillWidth: true
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        RowLayout {
                            Layout.fillWidth: true
                            Label {
                                text: qsTr("Global brightness")
                                color: theme.foreground
                                font.pixelSize: 13
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                            }
                            Label {
                                text: Number(daemonClient.output.brightness ?? 1.0).toFixed(2)
                                color: theme.secondaryText
                                font.pixelSize: 12
                            }
                        }
                        Slider {
                            objectName: "inspectorGlobalBrightness"
                            Layout.fillWidth: true
                            from: 0
                            to: 1
                            stepSize: 0.01
                            value: daemonClient.output.brightness ?? 1.0
                            Accessible.name: qsTr("Global brightness")
                            onMoved: daemonClient.setOutput("", "brightness", value)
                        }
                    }
                }

                component ActionToolTip: ToolTip {
                    id: tip
                    visible: parent.hovered && tip.text.length > 0
                    delay: 500
                    exit: Transition {}
                    contentItem: Text {
                        text: tip.text
                        textFormat: Text.PlainText
                        color: theme.foreground
                    }
                    background: Rectangle {
                        color: theme.surface
                        radius: 4
                        border.color: theme.border
                    }
                }

                component PlacementButton: Button {
                    Accessible.name: text
                    flat: true
                    topInset: 0
                    bottomInset: 0
                    leftInset: 0
                    rightInset: 0
                    topPadding: 6
                    bottomPadding: 6
                    leftPadding: 12
                    rightPadding: 12
                    background: Rectangle {
                        radius: Math.max(4, theme.radius)
                        color: parent.enabled && (parent.visualFocus || parent.hovered) ? theme.selection : "transparent"
                        border.width: parent.visualFocus ? 2 : 1
                        border.color: parent.visualFocus ? theme.accent : theme.border
                    }
                    contentItem: Label {
                        text: parent.text
                        color: parent.enabled ? theme.foreground : theme.secondaryText
                        font.pixelSize: 13
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }

                Rectangle {
                    objectName: "inspectorHiddenNotice"
                    visible: root.hasSelection && !!root.editor?.selectionAnyHidden
                    Layout.fillWidth: true
                    implicitHeight: hiddenNoticeRow.implicitHeight + 16
                    radius: Math.max(4, theme.radius)
                    color: theme.surface
                    border.width: 1
                    border.color: theme.border

                    RowLayout {
                        id: hiddenNoticeRow
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 8

                        Label {
                            objectName: "inspectorHiddenLabel"
                            text: root.editor?.selectionAllHidden
                                ? qsTr("Hidden on canvas")
                                : qsTr("Some items hidden on canvas")
                            textFormat: Text.PlainText
                            color: theme.foreground
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            horizontalAlignment: Text.AlignLeft
                            Layout.fillWidth: true
                        }

                        PlacementButton {
                            objectName: "inspectorShowButton"
                            topPadding: 4
                            bottomPadding: 4
                            leftPadding: 10
                            rightPadding: 10
                            text: qsTr("Show")
                            onClicked: {
                                root.editor.setSelectionHidden(false)
                                root.editor.forceActiveFocus()
                            }
                        }
                    }
                }

                PlacementButton {
                    id: identifyButton
                    objectName: "identifyButton"
                    readonly property bool active: !!root.editor?.selectionIdentifying
                    Layout.fillWidth: true
                    visible: root.hasSelection
                    enabled: !!root.editor?.canIdentify
                    checkable: true
                    checked: active
                    text: active ? qsTr("Stop identifying") : qsTr("Identify")
                    Accessible.name: active ? qsTr("Stop identifying") : qsTr("Identify selection")
                    background: Rectangle {
                        radius: Math.max(4, theme.radius)
                        color: parent.checked ? theme.accent
                            : (parent.enabled && (parent.visualFocus || parent.hovered)
                               ? theme.selection : "transparent")
                        border.width: parent.visualFocus ? 2 : 1
                        border.color: parent.visualFocus
                            ? (parent.checked ? theme.foreground : theme.accent)
                            : (parent.checked ? theme.accent : theme.border)
                    }
                    contentItem: Label {
                        text: parent.text
                        color: parent.checked ? theme.accentForeground
                            : (parent.enabled ? theme.foreground : theme.secondaryText)
                        font.bold: parent.checked
                        font.pixelSize: 13
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    onClicked: {
                        identifyButton.checked = Qt.binding(() => identifyButton.active)
                        root.editor.identifySelection()
                        root.editor.forceActiveFocus()
                    }
                }

                GridLayout {
                    visible: root.multiple
                    Layout.fillWidth: true
                    columns: root.compact ? 3 : 1
                    rowSpacing: 8
                    columnSpacing: 8

                    Label {
                        visible: groupField.visible
                        text: qsTr("Group name")
                        color: theme.secondaryText
                        font.pixelSize: 12
                    }
                    ModelTextField {
                        id: groupField
                        objectName: "groupName"
                        Layout.fillWidth: true
                        implicitHeight: 36
                        visible: modelText.length > 0
                        modelText: root.editor?.groupName ?? ""
                        Accessible.name: qsTr("Group name")
                        onCommitted: value => root.editor.renameGroup(value)
                        Connections {
                            target: root.editor
                            function onSelectedChanged() { groupField.synchronize() }
                        }
                    }

                    GridLayout {
                        Layout.fillWidth: !root.compact || !groupField.visible
                        columns: root.compact ? 4 : 2
                        columnSpacing: 8
                        rowSpacing: 8
                        PlacementButton {
                            objectName: "hideSelectionButton"
                            Layout.fillWidth: !root.compact
                            visible: !!root.editor?.canToggleVisibility && !root.editor?.selectionAllHidden
                            text: qsTr("Hide")
                            onClicked: {
                                root.editor.setSelectionHidden(true)
                                root.editor.forceActiveFocus()
                            }
                        }
                        PlacementButton {
                            objectName: "groupButton"
                            Layout.fillWidth: !root.compact
                            visible: !!root.editor?.canGroup || !!root.editor?.addingToGroup
                            enabled: !!root.editor?.canGroup
                            text: root.editor?.addingToGroup ? qsTr("Add to group") : qsTr("Group")
                            onClicked: {
                                root.editor.group()
                                root.editor.forceActiveFocus()
                            }
                        }
                        PlacementButton {
                            objectName: "ungroupButton"
                            Layout.fillWidth: !root.compact
                            visible: !!root.editor?.canUngroup
                            text: qsTr("Ungroup")
                            onClicked: {
                                root.editor.ungroup()
                                root.editor.forceActiveFocus()
                            }
                        }
                        PlacementButton {
                            objectName: "resetSelectionButton"
                            Layout.fillWidth: !root.compact
                            Layout.columnSpan: !root.compact && groupField.visible ? 2 : 1
                            text: qsTr("Reset placements")
                            onClicked: root.editor.resetSelection()
                        }
                    }
                }

                // Device selected: placement + device brightness + shortcut to Devices page.
                ColumnLayout {
                    objectName: "inspectorDeviceSection"
                    visible: root.hasSelection && !root.multiple
                    Layout.fillWidth: true
                    spacing: 12

                    PlacementButton {
                        objectName: "removeFromGroupButton"
                        visible: !!root.editor?.canUngroup
                        text: qsTr("Remove from group")
                        onClicked: {
                            root.editor.ungroup()
                            root.editor.forceActiveFocus()
                        }
                    }

                    ColumnLayout {
                        visible: root.zoneSelected && root.showPlacement
                        Layout.fillWidth: true
                        spacing: 3
                        Label {
                            id: zoneLabel
                            text: qsTr("Zone name (%1)").arg(root.dynamicText(root.editor?.pluginZoneName))
                            textFormat: Text.PlainText
                            color: theme.secondaryText
                            font.pixelSize: 12
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                        }
                        ModelTextField {
                            id: zoneField
                            objectName: "zoneName"
                            Layout.fillWidth: true
                            implicitHeight: 36
                            modelText: root.editor?.customZoneName ?? ""
                            Accessible.name: zoneLabel.text
                            onCommitted: value => {
                                root.editor.renameZone(value)
                                if (activeFocus)
                                    root.editor.forceActiveFocus()
                            }
                            Connections {
                                target: root.editor
                                function onSelectedChanged() { zoneField.synchronize() }
                            }
                        }
                    }

                    PlacementButton {
                        objectName: "splitButton"
                        visible: root.hasSelection && root.editor.canSplit
                        text: root.editor && root.editor.split ? qsTr("Rejoin") : qsTr("Split into zones")
                        onClicked: {
                            root.editor.toggleSplit()
                            root.editor.forceActiveFocus()
                        }
                    }
                }

                ColumnLayout {
                    visible: root.showPlacement
                    Layout.fillWidth: true
                    spacing: 8
                    Label {
                        text: qsTr("Placement")
                        color: theme.secondaryText
                        font.pixelSize: 11
                        font.bold: true
                        font.capitalization: Font.AllUppercase
                        Layout.fillWidth: true
                    }

                    GridLayout {
                        columns: root.compact && root.multiple ? 5 : 2
                        columnSpacing: 10
                        rowSpacing: 8
                        Layout.fillWidth: true
                        Repeater {
                            model: !root.showPlacement ? [] : [
                                {field: "x", label: qsTr("X")},
                                {field: "y", label: qsTr("Y")},
                                {field: "width", label: qsTr("Width")},
                                {field: "height", label: qsTr("Height")},
                                {field: "rotation", label: qsTr("Rotation")}
                            ]
                            ColumnLayout {
                                required property var modelData
                                Layout.fillWidth: true
                                spacing: 3
                                Label {
                                    text: modelData.label
                                    color: theme.secondaryText
                                    font.pixelSize: 12
                                    Layout.fillWidth: true
                                }
                                ModelTextField {
                                    id: field
                                    Layout.fillWidth: true
                                    implicitHeight: 36
                                    enabled: root.hasSelection
                                    objectName: "placement-" + modelData.field
                                    readonly property real number: root.editor?.placement[modelData.field] ?? 0
                                    // Zones can be tiny, so keep significant digits instead of fixed decimals.
                                    modelText: root.zoneSelected ? String(Number(number.toPrecision(5))) : number.toFixed(4)
                                    Connections {
                                        target: root.editor
                                        function onSelectedChanged() { field.synchronize() }
                                    }
                                    validator: DoubleValidator { locale: "C" }
                                    onCommitted: value => {
                                        if (root.editor)
                                            root.editor.edit(modelData.field, Number(value))
                                    }
                                    Accessible.name: modelData.label
                                }
                            }
                        }
                    }
                }

                GridLayout {
                    objectName: "copyPasteSizeGrid"
                    readonly property bool canReset: root.hasSelection && !root.multiple
                        && (!root.zoneSelected || root.showPlacement)
                    visible: canReset || (!root.multiple && root.showPlacement)
                        || (!!root.editor?.hasCopiedSize && (root.multiple || root.showPlacement))
                    Layout.fillWidth: true
                    columns: root.compact ? 3 : 2
                    columnSpacing: 8
                    rowSpacing: 8

                    PlacementButton {
                        objectName: "copySizeButton"
                        Layout.fillWidth: !root.compact
                        Layout.preferredWidth: root.compact ? -1 : 1
                        visible: !root.multiple && root.showPlacement
                        enabled: !!root.editor?.canCopySize
                        text: qsTr("Copy size")
                        onClicked: {
                            root.editor.copySize()
                            root.editor.forceActiveFocus()
                        }
                        ActionToolTip {
                            text: qsTr("Copy size, rotation and shape (Super+C / Ctrl+C)")
                        }
                    }
                    PlacementButton {
                        objectName: "pasteSizeButton"
                        Layout.fillWidth: !root.compact
                        Layout.preferredWidth: root.compact ? -1 : 1
                        Layout.columnSpan: !root.compact && root.multiple ? 2 : 1
                        visible: !!root.editor?.hasCopiedSize && (root.multiple || root.showPlacement)
                        enabled: !!root.editor?.canPasteSize
                        text: qsTr("Paste size")
                        onClicked: {
                            root.editor.pasteSize(false)
                            root.editor.forceActiveFocus()
                        }
                        ActionToolTip {
                            text: qsTr("Paste size and rotation (Super+V / Ctrl+V)")
                        }
                    }
                    PlacementButton {
                        objectName: "pasteSizeAndShapeButton"
                        Layout.fillWidth: !root.compact
                        Layout.preferredWidth: root.compact ? -1 : 1
                        Layout.columnSpan: !root.compact ? 2 : 1
                        visible: !!root.editor?.hasCopiedSize && (root.multiple || root.showPlacement)
                        enabled: !!root.editor?.canPasteShape
                        text: qsTr("Paste size and shape")
                        onClicked: {
                            root.editor.pasteSize(true)
                            root.editor.forceActiveFocus()
                        }
                        ActionToolTip {
                            text: qsTr("Paste size, rotation and shape (Super+Shift+V / Ctrl+Shift+V)")
                        }
                    }
                    // Shares the copy row so the whole panel still fits the default window height.
                    PlacementButton {
                        objectName: "resetPlacementButton"
                        Layout.fillWidth: !root.compact
                        Layout.preferredWidth: root.compact ? -1 : 1
                        leftPadding: 8
                        rightPadding: 8
                        text: root.zoneSelected ? qsTr("Reset zone")
                            : root.editor && root.editor.split ? qsTr("Reset device") : qsTr("Reset placement")
                        visible: parent.canReset
                        onClicked: root.editor.resetSelection()
                    }
                }

                ColumnLayout {
                    visible: root.hasSelection && !root.multiple
                    Layout.fillWidth: true
                    spacing: 12
                    ColumnLayout {
                        objectName: "inspectorShapeSection"
                        visible: root.showShape
                        Layout.fillWidth: true
                        spacing: 8

                        Label {
                            text: qsTr("Shape")
                            color: theme.secondaryText
                            font.pixelSize: 11
                            font.bold: true
                            font.capitalization: Font.AllUppercase
                            Layout.fillWidth: true
                        }

                        Label {
                            objectName: "shapeUnsplitNote"
                            visible: !!root.editor?.unsplitZoned
                            text: qsTr("Shapes are set per zone after splitting.")
                            color: theme.secondaryText
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                        }

                        GridLayout {
                            objectName: "shapeKindGrid"
                            visible: !!root.editor?.canShape
                            columns: root.compact ? 4 : 2
                            columnSpacing: 8
                            rowSpacing: 8
                            Layout.fillWidth: true

                            Repeater {
                                model: [
                                    {id: "line", label: qsTr("Line")},
                                    {id: "ring", label: qsTr("Ring")},
                                    {id: "frame", label: qsTr("Frame")},
                                    {id: "matrix", label: qsTr("Matrix")}
                                ]
                                PlacementButton {
                                    id: shapeButton
                                    required property var modelData
                                    readonly property bool active: root.shapeType === modelData.id
                                    objectName: "shapeKind-" + modelData.id
                                    Layout.fillWidth: true
                                    Layout.preferredWidth: 1
                                    leftPadding: 8
                                    rightPadding: 8
                                    checkable: true
                                    checked: active
                                    text: modelData.label
                                    Accessible.role: Accessible.RadioButton
                                    Accessible.name: modelData.label
                                    background: Rectangle {
                                        radius: Math.max(4, theme.radius)
                                        color: parent.checked ? theme.accent
                                            : (parent.enabled && (parent.visualFocus || parent.hovered)
                                               ? theme.selection : "transparent")
                                        border.width: parent.visualFocus ? 2 : 1
                                        border.color: parent.visualFocus
                                            ? (parent.checked ? theme.foreground : theme.accent)
                                            : (parent.checked ? theme.accent : theme.border)
                                    }
                                    contentItem: Label {
                                        text: parent.text
                                        color: parent.checked ? theme.accentForeground
                                            : (parent.enabled ? theme.foreground : theme.secondaryText)
                                        font.bold: parent.checked
                                        font.pixelSize: 13
                                        elide: Text.ElideRight
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    onClicked: {
                                        shapeButton.checked = Qt.binding(() => shapeButton.active)
                                        root.editor.setShapeKind(modelData.id)
                                    }
                                }
                            }
                        }

                        ColumnLayout {
                            visible: !!root.editor?.canShape && root.shapeType === "matrix"
                            Layout.fillWidth: true
                            spacing: 3
                            Label {
                                text: qsTr("Columns")
                                color: theme.secondaryText
                                font.pixelSize: 12
                                Layout.fillWidth: true
                            }
                            ModelTextField {
                                id: shapeColumnsField
                                objectName: "shapeColumns"
                                Layout.fillWidth: true
                                implicitHeight: 36
                                modelText: String(root.editor?.shape.columns ?? 1)
                                validator: IntValidator { id: columnsValidator; bottom: 1; top: 8192 }
                                Accessible.name: qsTr("Columns")
                                onCommitted: value => {
                                    if (root.editor)
                                        root.editor.setShapeOption("columns",
                                            Number.fromLocaleString(Qt.locale(columnsValidator.locale), value))
                                }
                                onVisibleChanged: {
                                    if (!visible)
                                        synchronize()
                                }
                                Connections {
                                    target: root.editor
                                    function onSelectedChanged() { shapeColumnsField.synchronize() }
                                }
                            }
                        }

                        RowLayout {
                            visible: !!root.editor?.canShape && root.shapeType === "matrix"
                            Layout.fillWidth: true
                            spacing: 8
                            Label {
                                text: qsTr("Zigzag")
                                color: theme.foreground
                                font.pixelSize: 13
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                            }
                            Switch {
                                objectName: "shapeZigzag"
                                checked: !!root.editor?.shape.zigzag
                                Accessible.name: qsTr("Zigzag")
                                onToggled: root.editor.setShapeOption("zigzag", checked)
                            }
                        }

                        RowLayout {
                            visible: !!root.editor?.canShape && root.shapeType !== "line"
                            Layout.fillWidth: true
                            spacing: 8
                            Label {
                                text: qsTr("Reversed")
                                color: theme.foreground
                                font.pixelSize: 13
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                            }
                            Switch {
                                objectName: "shapeReverse"
                                checked: !!root.editor?.shape.reverse
                                Accessible.name: qsTr("Reversed")
                                onToggled: root.editor.setShapeOption("reverse", checked)
                            }
                        }
                    }
                }

                ColumnLayout {
                    objectName: "inspectorOrderSection"
                    visible: root.showOrder
                    Layout.fillWidth: true
                    spacing: 8

                    Label {
                        text: qsTr("Order")
                        color: theme.secondaryText
                        font.pixelSize: 11
                        font.bold: true
                        font.capitalization: Font.AllUppercase
                        Layout.fillWidth: true
                    }

                    GridLayout {
                        columns: root.compact ? 4 : 2
                        columnSpacing: 8
                        rowSpacing: 8
                        Layout.fillWidth: true

                        PlacementButton {
                            objectName: "bringToFrontButton"
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftPadding: 8
                            rightPadding: 8
                            text: qsTr("Bring to front")
                            enabled: !!root.editor?.canBringToFront
                            onClicked: {
                                root.editor.bringToFront()
                                root.editor.forceActiveFocus()
                            }
                        }
                        PlacementButton {
                            objectName: "bringForwardButton"
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftPadding: 8
                            rightPadding: 8
                            text: qsTr("Bring forward")
                            enabled: !!root.editor?.canBringForward
                            onClicked: {
                                root.editor.bringForward()
                                root.editor.forceActiveFocus()
                            }
                        }
                        PlacementButton {
                            objectName: "sendBackwardButton"
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftPadding: 8
                            rightPadding: 8
                            text: qsTr("Send backward")
                            enabled: !!root.editor?.canSendBackward
                            onClicked: {
                                root.editor.sendBackward()
                                root.editor.forceActiveFocus()
                            }
                        }
                        PlacementButton {
                            objectName: "sendToBackButton"
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            leftPadding: 8
                            rightPadding: 8
                            text: qsTr("Send to back")
                            enabled: !!root.editor?.canSendToBack
                            onClicked: {
                                root.editor.sendToBack()
                                root.editor.forceActiveFocus()
                            }
                        }
                    }
                }

                ColumnLayout {
                    visible: root.hasSelection && !root.multiple && root.selectedDevice !== null
                    Layout.fillWidth: true
                    spacing: 12

                    Rectangle {
                        Layout.fillWidth: true
                        height: 1
                        color: theme.border
                    }

                    ColumnLayout {
                        visible: root.selectedDevice !== null
                        Layout.fillWidth: true
                        spacing: 4
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            Label {
                                text: qsTr("Device brightness")
                                color: theme.foreground
                                font.pixelSize: 13
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                            }
                            Label {
                                objectName: "deviceBrightnessValue"
                                text: Number(root.effectiveDeviceBrightness).toFixed(2)
                                color: theme.secondaryText
                                font.pixelSize: 12
                            }
                            Rectangle {
                                objectName: "deviceBrightnessInherited"
                                visible: root.brightnessInherited
                                radius: Math.max(4, theme.radius)
                                color: theme.selection
                                implicitWidth: inheritedLabel.implicitWidth + 10
                                implicitHeight: inheritedLabel.implicitHeight + 4
                                Label {
                                    id: inheritedLabel
                                    anchors.centerIn: parent
                                    text: qsTr("Inherited")
                                    color: theme.secondaryText
                                    font.pixelSize: 11
                                }
                            }
                            Button {
                                objectName: "deviceBrightnessInheritButton"
                                visible: !root.brightnessInherited
                                flat: true
                                topInset: 0
                                bottomInset: 0
                                leftInset: 0
                                rightInset: 0
                                topPadding: 3
                                bottomPadding: 3
                                leftPadding: 7
                                rightPadding: 7
                                text: qsTr("Inherit")
                                Accessible.name: qsTr("Inherit device brightness")
                                onClicked: daemonClient.setOutput(root.selectedDeviceId, "brightness", null)
                                background: Rectangle {
                                    radius: Math.max(4, theme.radius)
                                    color: parent.visualFocus || parent.hovered ? theme.selection : "transparent"
                                    border.width: parent.visualFocus ? 2 : 0
                                    border.color: theme.accent
                                }
                                contentItem: Label {
                                    text: parent.text
                                    color: theme.accentText
                                    font.pixelSize: 11
                                    font.bold: true
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                            }
                        }
                        Slider {
                            objectName: "inspectorDeviceBrightness"
                            Layout.fillWidth: true
                            from: 0
                            to: 1
                            stepSize: 0.01
                            value: root.effectiveDeviceBrightness
                            Accessible.name: qsTr("Device brightness")
                            onMoved: daemonClient.setOutput(root.selectedDeviceId, "brightness", value)
                        }
                    }

                    Rectangle {
                        visible: root.selectedDevice !== null
                        Layout.fillWidth: true
                        height: 1
                        color: theme.border
                    }

                    Button {
                        objectName: "setupDeviceButton"
                        visible: root.selectedDevice !== null
                        flat: true
                        topInset: 0
                        bottomInset: 0
                        leftInset: 0
                        rightInset: 0
                        topPadding: 8
                        bottomPadding: 8
                        leftPadding: 12
                        rightPadding: 12
                        Layout.fillWidth: true
                        text: qsTr("Set up device")
                        Accessible.name: qsTr("Set up device")
                        onClicked: root.openDeviceSetup(root.selectedDeviceId)
                        background: Rectangle {
                            radius: Math.max(4, theme.radius)
                            color: parent.visualFocus || parent.hovered ? theme.selection : theme.surface
                            border.width: parent.visualFocus ? 2 : 1
                            border.color: parent.visualFocus ? theme.accent : theme.border
                        }
                        contentItem: RowLayout {
                            spacing: 8
                            Label {
                                text: parent.parent.text
                                color: theme.foreground
                                font.pixelSize: 13
                                Layout.fillWidth: true
                            }
                            Label {
                                text: Qt.application.layoutDirection === Qt.RightToLeft ? "←" : "→"
                                color: theme.secondaryText
                                font.pixelSize: 14
                            }
                        }
                    }
                }
            }
        }
    }
}
