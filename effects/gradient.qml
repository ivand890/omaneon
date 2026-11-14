// Original work for Omaneon; projection and triangular wave derived from elementary geometry.
import QtQuick

Item {
    id: root
    readonly property string name: qsTr("Gradient")
    readonly property string description: qsTr("Blend two colors across a directional gradient.")
    property real time: 0
    property color from: "#ff0000"
    property color to: "#0000ff"
    property real angle: 0
    property real speed: 0
    readonly property var parameters: [
        {property: "from", label: qsTr("From"), type: "color", default: "accent"},
        {property: "to", label: qsTr("To"), type: "color", default: "background"},
        {property: "angle", label: qsTr("Angle"), type: "number", default: 0, min: 0, max: 360},
        {property: "speed", label: qsTr("Speed"), type: "number", default: 0, min: -10, max: 10}
    ]
    clip: true
    readonly property real radians: angle * Math.PI / 180
    readonly property real span: Math.abs(width * Math.cos(radians)) + Math.abs(height * Math.sin(radians))
    Item {
        width: root.span
        height: root.width + root.height
        anchors.centerIn: parent
        rotation: root.angle
        Repeater {
            model: 256
            Rectangle {
                required property int index
                x: index * parent.width / 256
                width: parent.width / 256 + 0.5
                height: parent.height
                // Reflect the phase to scroll continuously without a discontinuity at either endpoint.
                readonly property real phase: ((index / 255 + root.time * root.speed) % 2 + 2) % 2
                readonly property real t: phase <= 1 ? phase : 2 - phase
                color: Qt.rgba(root.from.r * (1-t) + root.to.r * t,
                               root.from.g * (1-t) + root.to.g * t,
                               root.from.b * (1-t) + root.to.b * t, 1)
            }
        }
    }
}
