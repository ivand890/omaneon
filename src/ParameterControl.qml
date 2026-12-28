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
    onEnabledChanged: {
        if (!enabled) {
            // Discard pending hex input before closing so focus loss cannot submit it.
            hex.synchronize()
            picker.close()
            if (comboBox.popup)
                comboBox.popup.close()
        }
    }

    function dynamicText(source) {
        const language = translator.language
        return translator.dynamic(source || "")
    }

    function apply(value) {
        if (!enabled)
            return
        daemonClient.setParameter(deviceId, spec.property, value)
    }

    Label {
        objectName: "parameterLabel-" + control.deviceId + "-" + control.spec.property
        text: control.dynamicText(control.spec.label)
        Layout.fillWidth: true
        elide: Text.ElideRight
    }
    RowLayout {
        visible: control.spec.type === "number"
        Layout.fillWidth: true
        Slider {
            id: slider
            Layout.fillWidth: true
            from: control.spec.min ?? 0
            to: control.spec.max ?? 100
            stepSize: control.spec.step ?? 0
            value: control.spec.value ?? control.spec.default
            Accessible.name: control.dynamicText(control.spec.label)
            onMoved: control.apply(value)
        }
        Label { text: Number(slider.value).toLocaleString(Qt.locale(), 'f', 2) }
    }
    Switch {
        visible: control.spec.type === "boolean"
        checked: control.spec.value ?? control.spec.default
        Accessible.name: control.dynamicText(control.spec.label)
        onToggled: control.apply(checked)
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
        Button {
            objectName: "parameterColor-" + control.deviceId + "-" + control.spec.property
            flat: true
            Layout.fillWidth: true
            text: control.spec.value ?? control.spec.default
            Accessible.name: qsTr("Choose color")
            icon.color: text
            onClicked: picker.open()
            Rectangle {
                width: 20
                height: 20
                radius: theme.radius
                color: control.spec.value ?? control.spec.default
                border.width: 1
                border.color: theme.border
                anchors.left: parent.left
                anchors.leftMargin: 12
                anchors.verticalCenter: parent.verticalCenter
            }
        }
        Button {
            // The software backend displaces elevated Material backgrounds to the window origin.
            flat: true
            visible: control.deviceId === ""
            objectName: "themeToggle"
            background: Rectangle {
                radius: theme.radius
                color: parent.checked ? theme.accent
                    : (parent.activeFocus ? theme.selection : "transparent")
                border.width: parent.activeFocus ? 2 : 0
                border.color: parent.checked ? theme.foreground : theme.accent
            }
            contentItem: Label {
                text: parent.text
                color: parent.checked ? theme.accentForeground : theme.foreground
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
