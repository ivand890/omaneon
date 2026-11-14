// Original work for Omaneon; no external effect sources.
import QtQuick

Item {
    id: root
    readonly property string name: qsTr("Solid")
    property color accent: "#ffffff"
    property color color: accent
    readonly property var parameters: [
        {property: "color", label: qsTr("Color"), type: "color", default: accent.toString()}
    ]
    Rectangle {
        anchors.fill: parent
        color: root.color
    }
}
