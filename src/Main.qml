import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1160
    height: 800
    minimumWidth: 850
    minimumHeight: 650
    visible: true
    title: qsTr("Omaneon")
    color: "#0e0e10"
    Material.theme: Material.Dark
    Material.accent: theme.accent
    Material.roundedScale: theme.radius
    property bool helpVisible: false
    Binding {
        target: daemonClient
        property: "previewEnabled"
        value: win.visible && win.visibility !== Window.Minimized
    }
    Shortcut {
        sequence: "?"
        onActivated: win.helpVisible = !win.helpVisible
    }
    Shortcut {
        sequence: "Q"
        onActivated: Qt.quit()
    }
    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 24
            spacing: 16
            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("Omaneon"); font.pixelSize: 30; font.bold: true }
                Item { Layout.fillWidth: true }
                Label {
                    text: daemonClient.connected ? qsTr("Daemon is running") : qsTr("Daemon is not running")
                    color: daemonClient.connected ? theme.accent : "#aaaaaa"
                }
                Button {
                    text: qsTr("Shortcuts")
                    onClicked: win.helpVisible = !win.helpVisible
                }
            }
            ColumnLayout {
                visible: !daemonClient.connected
                Layout.fillWidth: true
                Layout.fillHeight: true
                Item { Layout.fillHeight: true }
                Label {
                    text: qsTr("Daemon is not running")
                    font.pixelSize: 26
                    Layout.alignment: Qt.AlignHCenter
                }
                Label {
                    text: qsTr("Start the daemon with:\nsystemctl --user start omaneon")
                    horizontalAlignment: Text.AlignHCenter
                    Layout.alignment: Qt.AlignHCenter
                }
                Item { Layout.fillHeight: true }
            }
            RowLayout {
                visible: daemonClient.connected
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 20
                ColumnLayout {
                    Layout.preferredWidth: 240
                    Layout.maximumWidth: 240
                    Layout.fillHeight: true
                    Label { text: qsTr("Effects"); font.pixelSize: 20 }
                    ListView {
                        id: effectList
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        spacing: 8
                        model: daemonClient.effects
                        activeFocusOnTab: true
                        Keys.onPressed: event => {
                            if (event.key === Qt.Key_J) {
                                incrementCurrentIndex()
                                event.accepted = true
                            } else if (event.key === Qt.Key_K) {
                                decrementCurrentIndex()
                                event.accepted = true
                            } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                daemonClient.selectEffect(model[currentIndex].id)
                                event.accepted = true
                            }
                        }
                        delegate: ItemDelegate {
                            required property var modelData
                            required property int index
                            width: ListView.view.width
                            height: 112
                            highlighted: daemonClient.effect.id === modelData.id
                            background: Rectangle {
                                color: parent.highlighted ? "#292930" : "transparent"
                                radius: theme.radius
                                border.width: effectList.activeFocus
                                    && effectList.currentIndex === index ? 2 : 0
                                border.color: theme.accent
                            }
                            enabled: !modelData.error
                            contentItem: ColumnLayout {
                                Label { text: modelData.name; font.bold: true; Layout.fillWidth: true }
                                Label {
                                    text: modelData.error || modelData.description
                                    wrapMode: Text.WordWrap
                                    Layout.fillWidth: true
                                    color: "#aaaaaa"
                                }
                            }
                            onClicked: {
                                effectList.currentIndex = index
                                daemonClient.selectEffect(modelData.id)
                            }
                        }
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Label { text: qsTr("Canvas preview"); font.pixelSize: 20 }
                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Image {
                            id: preview
                            anchors.centerIn: parent
                            width: parent.width
                            height: Math.min(parent.height, width * 200 / 320)
                            source: daemonClient.preview
                            fillMode: Image.PreserveAspectFit
                            smooth: true
                            cache: false
                            Repeater {
                                model: daemonClient.devices
                                Rectangle {
                                    required property var modelData
                                    property var placement: daemonClient.layout[modelData.id]
                                    visible: placement !== undefined
                                    x: (preview.width - preview.paintedWidth) / 2
                                       + (placement?.x ?? 0) * preview.paintedWidth
                                    y: (preview.height - preview.paintedHeight) / 2
                                       + (placement?.y ?? 0) * preview.paintedHeight
                                    width: (placement?.width ?? 0) * preview.paintedWidth
                                    height: (placement?.height ?? 0) * preview.paintedHeight
                                    rotation: placement?.rotation ?? 0
                                    color: "transparent"
                                    border.color: "white"
                                    border.width: 2
                                    Label {
                                        anchors.centerIn: parent
                                        text: modelData.name
                                        color: "white"
                                        style: Text.Outline
                                        styleColor: "black"
                                    }
                                }
                            }
                        }
                    }
                    Label {
                        text: qsTr("320 × 200 · %1").arg(daemonClient.status.renderBackend ?? "")
                        color: "#aaaaaa"
                    }
                }
                ScrollView {
                    Layout.preferredWidth: 260
                    Layout.maximumWidth: 260
                    Layout.fillHeight: true
                    clip: true
                    contentWidth: availableWidth
                    ColumnLayout {
                        width: parent.width
                        Label { text: qsTr("Effect parameters"); font.pixelSize: 20 }
                        Repeater {
                            model: (daemonClient.effect.parameters ?? []).length
                            ParameterControl {
                                required property int index
                                spec: daemonClient.effect.parameters[index]
                            }
                        }
                    }
                }
            }
            Label {
                visible: daemonClient.connected
                text: qsTr("Devices")
                font.pixelSize: 20
            }
            ScrollView {
                visible: daemonClient.connected
                Layout.fillWidth: true
                Layout.preferredHeight: 215
                clip: true
                contentWidth: availableWidth
                ColumnLayout {
                    width: parent.width
                    Label { visible: daemonClient.devices.length === 0; text: qsTr("No devices found") }
                    Repeater {
                        model: daemonClient.devices.length
                        Frame {
                            id: deviceFrame
                            required property int index
                            property var modelData: daemonClient.devices[index]
                            Layout.fillWidth: true
                            ColumnLayout {
                                anchors.fill: parent
                                Label {
                                    text: qsTr("%1 · %2 · %3 LEDs").arg(modelData.name)
                                        .arg(modelData.state === "running" ? qsTr("Running")
                                            : modelData.state === "starting" ? qsTr("Starting") : qsTr("Failed"))
                                        .arg(modelData.leds.length)
                                    font.bold: true
                                }
                                Label {
                                    visible: modelData.error.length > 0
                                    text: modelData.error
                                    color: "#ff9999"
                                }
                                RowLayout {
                                    Repeater {
                                        model: deviceFrame.modelData.parameters.length
                                        ParameterControl {
                                            required property int index
                                            spec: deviceFrame.modelData.parameters[index]
                                            deviceId: deviceFrame.modelData.id
                                            Layout.preferredWidth: 240
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
            Label {
                visible: daemonClient.error.length > 0
                text: daemonClient.error
                color: "#ff9999"
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
        }
        Rectangle {
            anchors.centerIn: parent
            width: 510
            height: 210
            radius: theme.radius
            color: "#242428"
            border.color: theme.accent
            visible: win.helpVisible
            Label {
                anchors.centerIn: parent
                text: qsTr("Tab — Move between controls\n↑/↓ or j/k — Move in effect list\nEnter — Apply effect\n←/→ — Adjust slider\nSpace — Toggle or open control\n? — Show shortcuts\nQ — Quit")
                lineHeight: 1.4
            }
        }
    }
}
