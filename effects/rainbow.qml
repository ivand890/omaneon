// Original work for Omaneon; HSV hue cycle and plane projection from elementary color geometry.
import QtQuick

Item {
    id: root
    readonly property string name: qsTr("Rainbow wave")
    readonly property string description: qsTr("Sweep a moving rainbow wave across the canvas.")
    property real time: 0
    property real speed: 0.2
    property real scale: 1
    property string direction: "horizontal"
    property real saturation: 1
    property real brightness: 1
    readonly property var parameters: [
        {property: "speed", label: qsTr("Speed"), type: "number", default: 0.2, min: -10, max: 10},
        {property: "scale", label: qsTr("Wavelength"), type: "number", default: 1, min: 0.1, max: 10},
        {property: "direction", label: qsTr("Direction"), type: "combobox", default: "horizontal",
            values: ["horizontal", "vertical"]},
        {property: "saturation", label: qsTr("Saturation"), type: "number", default: 1, min: 0, max: 1},
        {property: "brightness", label: qsTr("Brightness"), type: "number", default: 1, min: 0, max: 1}
    ]
    Repeater {
        model: 256
        Rectangle {
            required property int index
            readonly property bool vertical: root.direction === "vertical"
            x: vertical ? 0 : index * root.width / 256
            y: vertical ? index * root.height / 256 : 0
            width: vertical ? root.width : root.width / 256 + 0.5
            height: vertical ? root.height / 256 + 0.5 : root.height
            readonly property real hue: ((index / 256 / root.scale - root.time * root.speed) % 1 + 1) % 1
            color: Qt.hsva(hue, root.saturation, root.brightness, 1)
        }
    }
}
