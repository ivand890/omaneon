// Source: original work for Omaneon; normalized spectral bars in theme palette order.
import QtQuick

Item {
    id: root
    readonly property string name: qsTr("Spectrum")
    readonly property string description: qsTr("Show audio spectrum bars in the theme palette.")
    property var audioSpectrum: []
    override property var palette: ["#ff5555", "#ffff55", "#ffaa55", "#55ff55", "#55ffff", "#5555ff", "#ff55ff"]
    property color background: "#000000"
    property real gain: 1
    property bool mirror: false
    readonly property var parameters: [
        {property: "gain", label: qsTr("Gain"), type: "number", default: 1, min: 0, max: 4},
        {property: "mirror", label: qsTr("Mirror"), type: "boolean", default: false}
    ]
    Rectangle {
        anchors.fill: parent
        color: root.background
    }
    Repeater {
        model: 32
        Rectangle {
            required property int index
            x: index * root.width / 32
            width: root.width / 32
            height: root.height * Math.min(1, Math.max(0, (root.audioSpectrum[index] || 0) * root.gain))
            y: root.mirror ? (root.height - height) / 2 : root.height - height
            color: root.palette[Math.floor(index * (root.palette.length - 1) / 31)]
        }
    }
}
