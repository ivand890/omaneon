import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: root
    property string deviceId: ""
    property bool whiteBalance: false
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
            RowLayout {
                Layout.fillWidth: true
                Label { text: control.modelData.label; Layout.fillWidth: true }
                Label { text: Number(control.effective).toFixed(2) }
                CheckBox {
                    visible: root.deviceId.length > 0
                    text: qsTr("Inherit")
                    checked: control.inherited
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
