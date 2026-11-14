// Source: original work for Omaneon; cosine interpolation from elementary trigonometry.
import QtQuick

Item {
    id: root
    readonly property string name: qsTr("Theme breathe")
    readonly property string description: qsTr("Breathe smoothly between two theme colors.")
    property real time: 0
    property color first: "#ffffff"
    property color second: "#000000"
    property real period: 4
    readonly property var parameters: [
        {property: "first", label: qsTr("First"), type: "color", default: "accent"},
        {property: "second", label: qsTr("Second"), type: "color", default: "background"},
        {property: "period", label: qsTr("Period"), type: "number", default: 4, min: 0.1, max: 120}
    ]
    readonly property real blend: (1 - Math.cos(time * 2 * Math.PI / period)) / 2
    Rectangle {
        anchors.fill: parent
        color: Qt.rgba(root.first.r * (1-root.blend) + root.second.r * root.blend,
                       root.first.g * (1-root.blend) + root.second.g * root.blend,
                       root.first.b * (1-root.blend) + root.second.b * root.blend, 1)
    }
}
