import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ColumnLayout {
    id: control
    required property var spec
    property string deviceId: ""
    objectName: "parameterControl-" + control.deviceId + "-" + control.spec.property
    Layout.fillWidth: true
    spacing: 4

    readonly property bool isInteger: daemonClient.integerParameter(control.spec)
    // Effect controls are reused for the next effect, whose parameters may differ.
    readonly property string owner: control.deviceId || (daemonClient.effect.id ?? "")
    readonly property bool useSpinBox: isInteger && control.deviceId.length > 0
    readonly property bool hasAutomatic: isInteger && Number(control.spec.min ?? 0) === -1
    readonly property string automaticText: {
        const language = translator.language
        return qsTr("Automatic")
    }

    function discardTransientState() {
        // Discard pending hex input before closing so focus loss cannot submit it.
        hex.synchronize()
        picker.close()
        if (comboBox.popup)
            comboBox.popup.close()
        if (useSpinBox)
            // Assigning a plain value would stop the field from following the daemon.
            spinBox.value = Qt.binding(() => Math.round(control.spec.value ?? control.spec.default ?? 0))
    }

    onEnabledChanged: {
        if (!enabled)
            discardTransientState()
    }
    onOwnerChanged: discardTransientState()

    function dynamicText(source) {
        const language = translator.language
        return translator.dynamic(source || "")
    }

    function apply(value) {
        if (!enabled)
            return
        daemonClient.setParameter(deviceId, spec.property, value)
    }

    function formatNumber(val) {
        if (control.isInteger) {
            const rounded = Math.round(val)
            if (control.hasAutomatic && rounded === -1)
                return control.automaticText
            return String(rounded)
        }
        return Number(val).toLocaleString(Qt.locale(), 'f', 2)
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 8
        Label {
            objectName: "parameterLabel-" + control.deviceId + "-" + control.spec.property
            text: control.dynamicText(control.spec.label)
            color: control.useSpinBox ? theme.secondaryText : theme.foreground
            font.pixelSize: control.useSpinBox ? 12 : 13
            Layout.fillWidth: true
            elide: Text.ElideRight
        }
        Label {
            objectName: "parameterValue-" + control.deviceId + "-" + control.spec.property
            visible: control.spec.type === "number" && !control.useSpinBox
            text: control.formatNumber(slider.value)
            color: theme.secondaryText
            font.pixelSize: 12
        }
        Switch {
            visible: control.spec.type === "boolean"
            checked: control.spec.value ?? control.spec.default
            Accessible.name: control.dynamicText(control.spec.label)
            onToggled: control.apply(checked)
        }
    }

    Slider {
        id: slider
        visible: control.spec.type === "number" && !control.useSpinBox
        Layout.fillWidth: true
        from: control.spec.min ?? 0
        to: control.spec.max ?? 100
        stepSize: control.spec.step ?? 0
        value: control.spec.value ?? control.spec.default
        Accessible.name: control.dynamicText(control.spec.label)
        onMoved: control.apply(control.isInteger ? Math.round(value) : value)
    }

    SpinBox {
        id: spinBox
        objectName: "parameterSpin-" + control.deviceId + "-" + control.spec.property
        visible: control.useSpinBox
        Layout.fillWidth: true
        implicitWidth: 120
        implicitHeight: 34
        from: Math.round(control.spec.min ?? 0)
        to: Math.floor(control.spec.max ?? 100)
        stepSize: Math.round(control.spec.step ?? 1)
        value: Math.round(control.spec.value ?? control.spec.default ?? 0)
        editable: true
        Accessible.name: control.dynamicText(control.spec.label)
        textFromValue: function(val, locale) {
            if (control.hasAutomatic && val === -1)
                return control.automaticText
            return String(val)
        }
        valueFromText: function(text, locale) {
            const trimmed = text.trim()
            if (control.hasAutomatic
                    && (trimmed === "-1" || trimmed.toLowerCase() === control.automaticText.toLowerCase())) {
                return -1
            }
            const parsed = Number(trimmed)
            return Number.isFinite(parsed) ? Math.round(parsed) : spinBox.value
        }
        onValueModified: control.apply(value)
        background: Rectangle {
            radius: Math.max(4, theme.radius)
            color: theme.surface
            border.width: spinBox.activeFocus ? 2 : 1
            border.color: spinBox.activeFocus ? theme.accent : theme.border
        }
        contentItem: TextInput {
            text: spinBox.displayText
            font.pixelSize: 13
            font.italic: control.hasAutomatic && spinBox.value === -1
            color: (control.hasAutomatic && spinBox.value === -1) ? theme.accentText : theme.foreground
            selectionColor: theme.accent
            selectedTextColor: theme.accentForeground
            horizontalAlignment: Qt.AlignHCenter
            verticalAlignment: Qt.AlignVCenter
            readOnly: !spinBox.editable
            selectByMouse: true
            clip: true
            // SpinBox commits the value itself; only bring back the text of a rejected edit.
            onEditingFinished: Qt.callLater(() => { text = Qt.binding(() => spinBox.displayText) })
        }
        down.indicator: Rectangle {
            x: spinBox.mirrored ? parent.width - width : 0
            height: parent.height
            width: 30
            radius: Math.max(4, theme.radius)
            color: spinBox.down.pressed ? theme.selection : "transparent"
            Rectangle {
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.right: spinBox.mirrored ? undefined : parent.right
                anchors.left: spinBox.mirrored ? parent.left : undefined
                width: 1
                color: theme.border
            }
            Label {
                anchors.centerIn: parent
                text: "−"
                color: spinBox.enabled && spinBox.value > spinBox.from
                    ? theme.foreground : theme.secondaryText
                font.pixelSize: 15
                font.bold: true
            }
        }
        up.indicator: Rectangle {
            x: spinBox.mirrored ? 0 : parent.width - width
            height: parent.height
            width: 30
            radius: Math.max(4, theme.radius)
            color: spinBox.up.pressed ? theme.selection : "transparent"
            Rectangle {
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.left: spinBox.mirrored ? undefined : parent.left
                anchors.right: spinBox.mirrored ? parent.right : undefined
                width: 1
                color: theme.border
            }
            Label {
                anchors.centerIn: parent
                text: "+"
                color: spinBox.enabled && spinBox.value < spinBox.to
                    ? theme.foreground : theme.secondaryText
                font.pixelSize: 15
                font.bold: true
            }
        }
    }

    ComboBox {
        id: comboBox
        objectName: "parameterCombo-" + control.deviceId + "-" + control.spec.property
        visible: control.spec.type === "combobox"
        Layout.fillWidth: true
        Material.foreground: theme.foreground
        model: control.spec.values ?? []
        currentIndex: model.indexOf(control.spec.value ?? control.spec.default)
        Accessible.name: control.dynamicText(control.spec.label)
        displayText: control.dynamicText(model[currentIndex])
        delegate: ItemDelegate {
            required property string modelData
            required property int index
            enabled: control.enabled
            width: parent ? parent.width : implicitWidth
            highlighted: comboBox.highlightedIndex === index
            background: Rectangle {
                color: parent.highlighted ? theme.selection : "transparent"
            }
            contentItem: Label {
                text: control.dynamicText(parent.modelData)
                color: comboBox.currentIndex === parent.index ? theme.accentText : theme.foreground
                font.bold: comboBox.currentIndex === parent.index
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }
        }
        popup.Material.theme: theme.light ? Material.Light : Material.Dark
        popup.Material.background: theme.surface
        popup.Material.foreground: theme.foreground
        popup.Material.accent: theme.accent
        popup.background: Rectangle {
            radius: theme.radius
            color: theme.surface
            border.width: 1
            border.color: theme.border
        }
        onActivated: control.apply(model[currentIndex])
    }

    RowLayout {
        visible: control.spec.type === "color"
        Layout.fillWidth: true
        spacing: 6
        Button {
            objectName: "parameterColor-" + control.deviceId + "-" + control.spec.property
            flat: true
            topInset: 0
            bottomInset: 0
            leftInset: 0
            rightInset: 0
            topPadding: 7
            bottomPadding: 7
            leftPadding: 10
            rightPadding: 10
            Layout.fillWidth: true
            text: control.spec.value ?? control.spec.default
            Accessible.name: qsTr("Choose color")
            onClicked: picker.open()
            background: Rectangle {
                radius: Math.max(4, theme.radius)
                color: theme.surface
                border.width: parent.visualFocus ? 2 : 1
                border.color: parent.visualFocus ? theme.accent : theme.border
            }
            contentItem: RowLayout {
                spacing: 8
                Rectangle {
                    width: 18
                    height: 18
                    radius: Math.max(3, Math.min(theme.radius, 4))
                    color: control.spec.value ?? control.spec.default
                    border.width: 1
                    border.color: theme.border
                }
                Label {
                    text: control.spec.value ?? control.spec.default
                    color: theme.foreground
                    font.pixelSize: 13
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
            }
        }
        Button {
            // The software backend displaces elevated Material backgrounds to the window origin.
            flat: true
            topInset: 0
            bottomInset: 0
            leftInset: 0
            rightInset: 0
            topPadding: 7
            bottomPadding: 7
            leftPadding: 10
            rightPadding: 10
            visible: control.deviceId === ""
            objectName: "themeToggle"
            background: Rectangle {
                radius: Math.max(4, theme.radius)
                color: parent.checked ? theme.accent
                    : (parent.visualFocus ? theme.selection : theme.surface)
                border.width: parent.visualFocus ? 2 : 1
                border.color: parent.checked ? theme.accent : theme.border
            }
            contentItem: Label {
                text: parent.text
                color: parent.checked ? theme.accentForeground : theme.foreground
                font.bold: parent.checked
                font.pixelSize: 12
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            text: qsTr("Theme")
            checkable: true
            checked: !!control.spec.linked
            Accessible.name: qsTr("Follow theme color")
            onClicked: {
                const keys = ["accent", "background", "foreground", "red", "yellow",
                              "orange", "green", "cyan", "blue", "magenta"]
                control.apply(control.spec.linked ? control.spec.value
                    : keys.includes(control.spec.default) ? control.spec.default : "accent")
            }
        }
    }

    Popup {
        id: picker
        objectName: "parameterPicker-" + control.deviceId + "-" + control.spec.property
        padding: 16
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        Material.theme: theme.light ? Material.Light : Material.Dark
        Material.background: theme.surface
        Material.foreground: theme.foreground
        Material.accent: theme.accent
        background: Rectangle {
            radius: theme.radius
            color: theme.surface
            border.width: 1
            border.color: theme.border
        }
        ColumnLayout {
            GridLayout {
                columns: 4
                Repeater {
                    model: ["#ff4040", "#ff9900", "#ffff00", "#40ff80",
                            "#40cfff", "#4040ff", "#cf40ff", "#ffffff"]
                    Button {
                        flat: true
                        required property string modelData
                        Layout.preferredWidth: 48
                        Accessible.name: qsTr("Set color %1").arg(modelData)
                        background: Rectangle {
                            color: parent.modelData
                            radius: theme.radius
                            border.width: parent.activeFocus ? 3 : 1
                            border.color: parent.activeFocus ? theme.accent : theme.border
                        }
                        onClicked: {
                            control.apply(modelData)
                            picker.close()
                        }
                    }
                }
            }
            ModelTextField {
                id: hex
                objectName: "parameterHex-" + control.deviceId + "-" + control.spec.property
                modelText: control.spec.value ?? control.spec.default
                validator: RegularExpressionValidator { regularExpression: /#[0-9a-fA-F]{6}/ }
                Accessible.name: qsTr("Hex color")
                placeholderText: qsTr("#rrggbb")
                onCommitted: value => {
                    control.apply(value)
                    picker.close()
                }
            }
            Button {
                flat: true
                text: qsTr("Apply")
                onClicked: {
                    hex.commit()
                    picker.close()
                }
            }
        }
    }
}
