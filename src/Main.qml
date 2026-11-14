import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 960
    height: 680
    minimumWidth: 640
    minimumHeight: 460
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
            anchors.centerIn: parent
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
                visible: win.helpVisible
                text: qsTr("? — Show shortcuts\nQ — Quit")
                Layout.alignment: Qt.AlignHCenter
            }
        }
    }
}
