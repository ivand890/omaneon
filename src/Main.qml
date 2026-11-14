import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 960
    height: 680
    minimumWidth: 640
    minimumHeight: 560
    visible: true
    title: qsTr("Omaneon")
    color: "#0e0e10"

    Material.theme: Material.Dark
    Material.accent: theme.accent
    Material.roundedScale: theme.radius

    property bool helpVisible: false

    Shortcut { sequence: "?"; context: Qt.ApplicationShortcut; onActivated: win.helpVisible = !win.helpVisible }
    Shortcut { sequence: "Q"; context: Qt.ApplicationShortcut; onActivated: Qt.quit() }

    // Right-to-left languages mirror the window; the Translator sets the
    // application's layout direction.
    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 32
            spacing: 16
            Label { text: qsTr("Omaneon"); font.pixelSize: 32; Layout.alignment: Qt.AlignHCenter }
            Label {
                text: daemonClient.connected ? qsTr("Daemon is running") : qsTr("Daemon is not running")
                font.pixelSize: 20
                Layout.alignment: Qt.AlignHCenter
            }
            Label {
                visible: daemonClient.connected && daemonClient.status.version !== undefined
                text: qsTr("Version: %1\nPID: %2\nUptime: %3 seconds")
                    .arg(daemonClient.status.version ?? "")
                    .arg(daemonClient.status.pid ?? "")
                    .arg(daemonClient.status.uptimeSeconds ?? 0)
                Layout.alignment: Qt.AlignHCenter
            }
            Label {
                visible: !daemonClient.connected
                text: qsTr("Start the daemon with:\nsystemctl --user start omaneon")
                horizontalAlignment: Text.AlignHCenter
                Layout.alignment: Qt.AlignHCenter
            }
            Label {
                text: qsTr("Devices")
                font.pixelSize: 22
            }
            Label {
                visible: daemonClient.connected && daemonClient.devices.length === 0
                text: qsTr("No devices found")
            }
            ScrollView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                ColumnLayout {
                    width: parent.width
                    Repeater {
                        model: daemonClient.devices
                        delegate: ColumnLayout {
                            required property var modelData
                            Layout.fillWidth: true
                            Label {
                                text: qsTr("%1 · %2 · %3 LEDs").arg(modelData.name)
                                    .arg(modelData.state === "running" ? qsTr("Running")
                                         : modelData.state === "starting" ? qsTr("Starting") : qsTr("Failed"))
                                    .arg(modelData.leds.length)
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                            }
                            Label {
                                visible: modelData.state === "failed"
                                text: modelData.error
                                color: "#ff9999"
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                            }
                        }
                    }
                }
            }
            Label {
                text: qsTr("Fill color")
                font.pixelSize: 22
            }
            RowLayout {
                enabled: daemonClient.connected
                Repeater {
                    model: ["#ff0000", "#00ff00", "#0088ff", "#ffffff"]
                    delegate: Button {
                        required property string modelData
                        Layout.preferredWidth: 40
                        Layout.preferredHeight: 40
                        Accessible.name: qsTr("Set color %1").arg(modelData)
                        background: Rectangle {
                            color: modelData
                            radius: 6
                            border.width: daemonClient.fillColor === modelData ? 3 : 0
                            border.color: Material.accent
                        }
                        onClicked: daemonClient.setFillColor(modelData)
                    }
                }
                TextField {
                    id: colorField
                    Layout.preferredWidth: 140
                    placeholderText: qsTr("#rrggbb")
                    Accessible.name: qsTr("Hex color")
                    Binding {
                        target: colorField
                        property: "text"
                        value: daemonClient.fillColor
                        when: !colorField.activeFocus
                        restoreMode: Binding.RestoreNone
                    }
                    onAccepted: daemonClient.setFillColor(text)
                }
                Button {
                    text: qsTr("Apply")
                    onClicked: daemonClient.setFillColor(colorField.text)
                }
            }
            Label {
                visible: daemonClient.error.length > 0
                text: daemonClient.error
                color: "#ff9999"
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
            Label {
                visible: win.helpVisible
                text: qsTr("? — Show shortcuts\nQ — Quit")
                Layout.alignment: Qt.AlignHCenter
            }
        }
    }
}
