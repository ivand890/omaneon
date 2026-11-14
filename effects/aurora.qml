// Source: original work for Omaneon; drifting sinusoidal bands and linear color interpolation.
import QtQuick

Item {
    id: root
    readonly property string name: qsTr("Aurora")
    readonly property string description: qsTr("Drift soft bands of the theme palette across the canvas.")
    property real time: 0
    override property var palette: ["#ff5555", "#ffff55", "#ffaa55", "#55ff55", "#55ffff", "#5555ff", "#ff55ff"]
    property real speed: 0.1
    property real scale: 1
    property real intensity: 1
    readonly property var parameters: [
        {property: "speed", label: qsTr("Speed"), type: "number", default: 0.1, min: -2, max: 2},
        {property: "scale", label: qsTr("Scale"), type: "number", default: 1, min: 0.1, max: 10},
        {property: "intensity", label: qsTr("Intensity"), type: "number", default: 1, min: 0, max: 1}
    ]
    // Share static stops across rows; only one translation per row changes each frame.
    Gradient {
        id: bands
        orientation: Gradient.Horizontal
        GradientStop { position: 0 / 7; color: root.dimmed(0) }
        GradientStop { position: 1 / 7; color: root.dimmed(1) }
        GradientStop { position: 2 / 7; color: root.dimmed(2) }
        GradientStop { position: 3 / 7; color: root.dimmed(3) }
        GradientStop { position: 4 / 7; color: root.dimmed(4) }
        GradientStop { position: 5 / 7; color: root.dimmed(5) }
        GradientStop { position: 6 / 7; color: root.dimmed(6) }
        GradientStop { position: 7 / 7; color: root.dimmed(0) }
    }
    function dimmed(index) {
        const color = Qt.color(palette[index % palette.length])
        return Qt.rgba(color.r * intensity, color.g * intensity, color.b * intensity, 1)
    }
    Repeater {
        model: 40
        Item {
            required property int index
            y: index * root.height / 40
            width: root.width
            height: root.height / 40
            clip: true
            Item {
                readonly property real phase: root.time * root.speed
                    + 0.25 * Math.sin(index / 40 * 6 + root.time * root.speed)
                x: -((phase % 1 + 1) % 1) * root.width * root.scale
                width: root.width * root.scale
                height: parent.height
                Repeater {
                    model: Math.ceil(1 / root.scale) + 1
                    Rectangle {
                        required property int index
                        x: index * parent.width
                        width: parent.width
                        height: parent.height
                        gradient: bands
                    }
                }
            }
        }
    }
}
