// Source: original work for Omaneon; mirrors the screen across the lighting canvas.
import QtQuick
import Omaneon.Effects 1.0

Item {
    id: root
    readonly property string name: qsTr("Ambilight")
    readonly property string description: qsTr("Match the lighting to the colors on screen.")
    property var screen: null
    property real time: 0
    property real saturation: 1
    property real smoothing: 0.15
    readonly property var parameters: [
        {property: "saturation", label: qsTr("Saturation"), type: "number", default: 1, min: 0, max: 2},
        {property: "smoothing", label: qsTr("Smoothing"), type: "number", default: 0.15, min: 0, max: 1}
    ]

    ScreenView {
        anchors.fill: parent
        frame: root.screen
        time: root.time
        saturation: root.saturation
        smoothing: root.smoothing
    }
}
