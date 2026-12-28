import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

GridLayout {
    id: root
    property string deviceId: ""
    property bool whiteBalance: false
    columns: 1
    columnSpacing: 20
    rowSpacing: 8
    readonly property var overrides: (daemonClient.output.devices ?? {})[deviceId] ?? {}
    Layout.fillWidth: true

    Repeater {
        model: root.whiteBalance ? [
            {key: "red", label: qsTr("Red"), min: 0, max: 1, fallback: 1},
            {key: "green", label: qsTr("Green"), min: 0, max: 1, fallback: 1},
            {key: "blue", label: qsTr("Blue"), min: 0, max: 1, fallback: 1}
        ] : [
            {key: "brightness", label: qsTr("Brightness"), min: 0, max: 1, fallback: 1},
            {key: "gamma", label: qsTr("Gamma"), min: 1, max: 3, fallback: 2.2},
            {key: "saturation", label: qsTr("Saturation"), min: 0, max: 2, fallback: 1}
        ]
        ColumnLayout {
            id: control
            required property var modelData
            readonly property bool inherited: root.overrides[modelData.key] === undefined
            readonly property real effective: (root.deviceId.length > 0 && !inherited)
                ? root.overrides[modelData.key]
                : (daemonClient.output[modelData.key] ?? modelData.fallback)
            Layout.fillWidth: true
            spacing: 2
            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Label {
                    text: control.modelData.label
                    color: theme.foreground
                    font.pixelSize: 13
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }
                Label {
                    text: Number(control.effective).toFixed(2)
                    color: theme.secondaryText
                    font.pixelSize: 12
                }
                CheckBox {
                    objectName: "inherit-" + root.deviceId + "-" + control.modelData.key
                    visible: root.deviceId.length > 0
                    text: qsTr("Inherit")
                    font.pixelSize: 12
                    padding: 0
                    checked: control.inherited
                    Accessible.name: qsTr("Inherit %1").arg(control.modelData.label)
                    onClicked: daemonClient.setOutput(root.deviceId, control.modelData.key,
                        checked ? null : control.effective)
                }
            }
            Slider {
                objectName: "output-" + root.deviceId + "-" + control.modelData.key
                Layout.fillWidth: true
                from: control.modelData.min
                to: control.modelData.max
                stepSize: 0.01
                value: control.effective
                enabled: root.deviceId.length === 0 || !control.inherited
                Accessible.name: control.modelData.label
                onMoved: daemonClient.setOutput(root.deviceId, control.modelData.key, value)
            }
        }
    }
}
