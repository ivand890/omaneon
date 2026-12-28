import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

RowLayout {
    id: root
    property string selectedDeviceId: ""
    property bool compact: false
    signal selectDevice(string deviceId)

    spacing: 0

    function dynamicText(source) {
        const language = translator.language
        return translator.dynamic(source || "")
    }
    function errorText(source) {
        const parts = translator.displayError(source || "")
        const message = dynamicText(parts.message)
        return parts.file ? qsTr("%1 (%2:%3)").arg(message).arg(parts.file).arg(parts.line) : message
    }
    function deviceStateText(state) {
        const language = translator.language
        if (state === "running")
            return qsTr("Running")
        if (state === "starting")
            return qsTr("Starting")
        if (state === "absent")
            return qsTr("Device off (receiver connected)")
        if (state === "failed")
            return qsTr("Failed")
        return state || ""
    }
    function hasOutputOverrides(deviceId) {
        const map = (daemonClient.output.devices ?? {})[deviceId] ?? {}
        return Object.keys(map).length > 0
    }

    readonly property var selectedDevice: {
        if (!selectedDeviceId)
            return null
        for (let i = 0; i < daemonClient.devices.length; ++i) {
            if (daemonClient.devices[i].id === selectedDeviceId)
                return daemonClient.devices[i]
        }
        return null
    }
    readonly property bool selectedAbsent: selectedDevice ? selectedDevice.state === "absent" : false
    readonly property var integerParams: (selectedDevice ? (selectedDevice.parameters ?? []) : [])
        .filter(p => daemonClient.integerParameter(p))
    readonly property var otherParams: (selectedDevice ? (selectedDevice.parameters ?? []) : [])
        .filter(p => !daemonClient.integerParameter(p))

    // Left master list: All devices (global defaults) above a divider, then each device.
    Rectangle {
        Layout.preferredWidth: root.compact ? 180 : 260
        Layout.fillHeight: true
        color: theme.background

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            RowLayout {
                visible: !root.compact
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                Layout.topMargin: 12
                Layout.bottomMargin: 6
                Label {
                    text: qsTr("Devices")
                    color: theme.secondaryText
                    font.pixelSize: 11
                    font.bold: true
                    font.capitalization: Font.AllUppercase
                    Layout.fillWidth: true
                }
                Label {
                    text: String(daemonClient.devices.length)
                    color: theme.secondaryText
                    font.pixelSize: 11
                }
            }

            PanelScrollView {
                id: devicesListScroll
                objectName: "devicesListScroll"
                Layout.fillWidth: true
                Layout.fillHeight: true
                horizontalInset: 8
                verticalInset: 6

                ColumnLayout {
                    width: devicesListScroll.availableWidth
                    spacing: 2

                    Button {
                        objectName: "deviceList-all"
                        flat: true
                        topInset: 0
                        bottomInset: 0
                        leftInset: 0
                        rightInset: 0
                        topPadding: 7
                        bottomPadding: 7
                        leftPadding: 10
                        rightPadding: 10
                        Layout.fillWidth: true
                        Accessible.name: qsTr("All devices")
                        onClicked: root.selectDevice("")
                        background: Rectangle {
                            radius: Math.max(4, theme.radius)
                            color: root.selectedDevice === null ? theme.selection
                                : (parent.hovered ? theme.surface : "transparent")
                            border.width: parent.visualFocus ? 2 : 0
                            border.color: theme.accent
                        }
                        contentItem: ColumnLayout {
                            id: allContent
                            spacing: 1
                            Label {
                                text: qsTr("All devices")
                                color: root.selectedDevice === null ? theme.accentText : theme.foreground
                                font.bold: root.selectedDevice === null
                                font.pixelSize: 13
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                            Label {
                                text: qsTr("Global output defaults")
                                color: theme.secondaryText
                                font.pixelSize: 11
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        Layout.bottomMargin: 4
                        height: 1
                        color: theme.border
                    }

                    Label {
                        visible: daemonClient.devices.length === 0
                        text: qsTr("No devices found")
                        color: theme.secondaryText
                        font.pixelSize: 12
                        Layout.fillWidth: true
                        leftPadding: 8
                        topPadding: 6
                    }

                    Repeater {
                        model: daemonClient.devices.length
                        Button {
                            id: devRow
                            required property int index
                            readonly property var modelData: daemonClient.devices[index]
                            readonly property bool current: root.selectedDevice !== null
                                && root.selectedDevice.id === modelData.id
                            readonly property bool hasError: (modelData.error || "").length > 0
                            objectName: "deviceList-" + modelData.id
                            flat: true
                            topInset: 0
                            bottomInset: 0
                            leftInset: 0
                            rightInset: 0
                            topPadding: 7
                            bottomPadding: 7
                            leftPadding: 10
                            rightPadding: 10
                            Layout.fillWidth: true
                            opacity: modelData.state === "absent" ? 0.6 : 1.0
                            Accessible.name: root.dynamicText(modelData.name)
                            onClicked: root.selectDevice(modelData.id)
                            background: Rectangle {
                                radius: Math.max(4, theme.radius)
                                color: devRow.current ? theme.selection
                                    : (devRow.hovered ? theme.surface : "transparent")
                                border.width: devRow.visualFocus ? 2 : 0
                                border.color: theme.accent
                            }
                            contentItem: RowLayout {
                                id: rowContent
                                spacing: 6
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 1
                                    Label {
                                        text: root.dynamicText(devRow.modelData.name)
                                        textFormat: Text.PlainText
                                        color: devRow.current ? theme.accentText : theme.foreground
                                        font.bold: devRow.current
                                        font.pixelSize: 13
                                        elide: Text.ElideRight
                                        Layout.fillWidth: true
                                    }
                                    Label {
                                        text: devRow.hasError
                                            ? qsTr("Device error: %1").arg(root.errorText(devRow.modelData.error))
                                            : root.deviceStateText(devRow.modelData.state)
                                        color: devRow.hasError ? theme.error : theme.secondaryText
                                        font.pixelSize: 11
                                        elide: Text.ElideRight
                                        Layout.fillWidth: true
                                    }
                                }
                                Rectangle {
                                    width: 6
                                    height: 6
                                    radius: 3
                                    color: theme.accent
                                    visible: root.hasOutputOverrides(devRow.modelData.id)
                                    Accessible.name: qsTr("Customized output")
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    Rectangle {
        Layout.fillHeight: true
        width: 1
        color: theme.border
    }

    // Right detail panel
    PanelScrollView {
        id: detailScroll
        objectName: "devicesDetailScroll"
        Layout.fillWidth: true
        Layout.fillHeight: true
        horizontalInset: root.compact ? 14 : 24
        verticalInset: root.compact ? 12 : 20

        ColumnLayout {
            width: detailScroll.availableWidth
            spacing: 16

            // Global output defaults ("All devices")
            ColumnLayout {
                objectName: "allDevicesDetail"
                visible: root.selectedDevice === null
                Layout.fillWidth: true
                spacing: 14

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 3
                    Label {
                        text: qsTr("All devices")
                        color: theme.foreground
                        font.pixelSize: root.compact ? 16 : 20
                        font.bold: true
                        Layout.fillWidth: true
                    }
                    Label {
                        text: qsTr("Global output correction inherited by every device.")
                        color: theme.secondaryText
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                    }
                }

                Label {
                    text: qsTr("Output correction")
                    color: theme.secondaryText
                    font.pixelSize: 11
                    font.bold: true
                    font.capitalization: Font.AllUppercase
                    Layout.fillWidth: true
                }
                Label {
                    text: qsTr("Preview shows effect colors before LED correction.")
                    color: theme.secondaryText
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }
                OutputControls {
                    deviceId: ""
                    whiteBalance: false
                    columns: root.compact ? 2 : 3
                }

                Rectangle {
                    Layout.fillWidth: true
                    height: 1
                    color: theme.border
                }

                Label {
                    text: qsTr("White balance")
                    color: theme.secondaryText
                    font.pixelSize: 11
                    font.bold: true
                    font.capitalization: Font.AllUppercase
                    Layout.fillWidth: true
                }
                OutputControls {
                    deviceId: ""
                    whiteBalance: true
                    columns: root.compact ? 2 : 3
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: 10
                    Button {
                        objectName: "resetOutputDefaultsButton"
                        flat: true
                        topInset: 0
                        bottomInset: 0
                        leftInset: 0
                        rightInset: 0
                        topPadding: 7
                        bottomPadding: 7
                        leftPadding: 12
                        rightPadding: 12
                        text: qsTr("Reset output defaults")
                        Accessible.name: qsTr("Reset output defaults")
                        onClicked: daemonClient.resetOutput()
                        background: Rectangle {
                            radius: Math.max(4, theme.radius)
                            color: parent.visualFocus || parent.hovered ? theme.selection : theme.surface
                            border.width: parent.visualFocus ? 2 : 1
                            border.color: parent.visualFocus ? theme.accent : theme.border
                        }
                        contentItem: Label {
                            text: parent.text
                            color: theme.foreground
                            font.pixelSize: 13
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                    Button {
                        objectName: "resetWhiteBalanceButton"
                        flat: true
                        topInset: 0
                        bottomInset: 0
                        leftInset: 0
                        rightInset: 0
                        topPadding: 7
                        bottomPadding: 7
                        leftPadding: 12
                        rightPadding: 12
                        text: qsTr("Reset white balance")
                        Accessible.name: qsTr("Reset white balance")
                        onClicked: daemonClient.resetWhiteBalance()
                        background: Rectangle {
                            radius: Math.max(4, theme.radius)
                            color: parent.visualFocus || parent.hovered ? theme.selection : "transparent"
                            border.width: parent.visualFocus ? 2 : 1
                            border.color: parent.visualFocus ? theme.accent : theme.border
                        }
                        contentItem: Label {
                            text: parent.text
                            color: theme.foreground
                            font.pixelSize: 13
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }
            }

            // Individual device setup
            Frame {
                id: deviceFrame
                visible: root.selectedDevice !== null
                objectName: root.selectedDevice ? ("deviceCard-" + root.selectedDevice.id) : "deviceCard-none"
                opacity: root.selectedAbsent ? 0.55 : 1.0
                Layout.fillWidth: true
                padding: root.compact ? 12 : 16
                Material.background: theme.surface
                Material.foreground: theme.foreground
                background: Rectangle {
                    radius: Math.max(4, theme.radius)
                    color: theme.surface
                    border.width: 1
                    border.color: theme.border
                }

                ColumnLayout {
                    width: parent.width
                    spacing: 10

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 3
                        Label {
                            objectName: root.selectedDevice ? ("deviceName-" + root.selectedDevice.id) : "deviceName-none"
                            text: root.selectedDevice ? root.dynamicText(root.selectedDevice.name) : ""
                            textFormat: Text.PlainText
                            color: theme.foreground
                            font.pixelSize: root.compact ? 16 : 19
                            font.bold: true
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                        }
                        Label {
                            objectName: root.selectedDevice ? ("deviceState-" + root.selectedDevice.id) : "deviceState-none"
                            text: root.selectedDevice
                                ? qsTr("%1 · %2 LEDs")
                                    .arg(root.deviceStateText(root.selectedDevice.state))
                                    .arg((root.selectedDevice.leds ?? []).length)
                                : ""
                            color: theme.secondaryText
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                        }
                        Label {
                            objectName: root.selectedDevice ? ("deviceError-" + root.selectedDevice.id) : "deviceError-none"
                            visible: root.selectedDevice !== null && (root.selectedDevice.error || "").length > 0
                            text: root.selectedDevice
                                ? qsTr("Device error: %1").arg(root.errorText(root.selectedDevice.error))
                                : ""
                            color: theme.error
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                        }
                    }

                    ColumnLayout {
                        objectName: root.selectedDevice ? ("deviceParameters-" + root.selectedDevice.id) : "deviceParameters-none"
                        enabled: !root.selectedAbsent
                        Layout.fillWidth: true
                        spacing: 12

                        Label {
                            visible: root.selectedDevice !== null && (root.selectedDevice.parameters ?? []).length > 0
                            text: qsTr("Device settings")
                            color: theme.secondaryText
                            font.pixelSize: 11
                            font.bold: true
                            font.capitalization: Font.AllUppercase
                            Layout.fillWidth: true
                        }

                        Label {
                            visible: root.selectedDevice !== null && (root.selectedDevice.parameters ?? []).length === 0
                            text: qsTr("This device has no hardware parameters.")
                            color: theme.secondaryText
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                        }

                        GridLayout {
                            visible: root.integerParams.length > 0
                            columns: root.compact ? 2 : 3
                            columnSpacing: 12
                            rowSpacing: 10
                            Layout.fillWidth: true
                            Repeater {
                                model: root.integerParams.length
                                ParameterControl {
                                    required property int index
                                    spec: root.integerParams[index]
                                    deviceId: root.selectedDevice ? root.selectedDevice.id : ""
                                    Layout.fillWidth: true
                                }
                            }
                        }

                        ColumnLayout {
                            visible: root.otherParams.length > 0
                            Layout.fillWidth: true
                            spacing: 10
                            Repeater {
                                model: root.otherParams.length
                                ParameterControl {
                                    required property int index
                                    spec: root.otherParams[index]
                                    deviceId: root.selectedDevice ? root.selectedDevice.id : ""
                                    Layout.fillWidth: true
                                    Layout.maximumWidth: 320
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        height: 1
                        color: theme.border
                    }

                    Label {
                        text: qsTr("Output correction")
                        color: theme.secondaryText
                        font.pixelSize: 11
                        font.bold: true
                        font.capitalization: Font.AllUppercase
                        Layout.fillWidth: true
                    }
                    Label {
                        text: qsTr("Preview shows effect colors before LED correction.")
                        color: theme.secondaryText
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                    }
                    OutputControls {
                        deviceId: root.selectedDevice ? root.selectedDevice.id : ""
                        whiteBalance: false
                        columns: root.compact ? 2 : 3
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        height: 1
                        color: theme.border
                    }

                    Label {
                        text: qsTr("White balance")
                        color: theme.secondaryText
                        font.pixelSize: 11
                        font.bold: true
                        font.capitalization: Font.AllUppercase
                        Layout.fillWidth: true
                    }
                    Label {
                        text: qsTr("Match this device to the others: lower the channel that looks too strong.")
                        color: theme.secondaryText
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                    }
                    OutputControls {
                        deviceId: root.selectedDevice ? root.selectedDevice.id : ""
                        whiteBalance: true
                        columns: root.compact ? 2 : 3
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Button {
                            objectName: "inheritAllButton"
                            flat: true
                            topInset: 0
                            bottomInset: 0
                            leftInset: 0
                            rightInset: 0
                            topPadding: 7
                            bottomPadding: 7
                            leftPadding: 12
                            rightPadding: 12
                            text: qsTr("Inherit all")
                            enabled: root.selectedDevice !== null && root.hasOutputOverrides(root.selectedDevice.id)
                            Accessible.name: qsTr("Inherit all")
                            onClicked: {
                                if (root.selectedDevice)
                                    daemonClient.resetDeviceOutput(root.selectedDevice.id)
                            }
                            background: Rectangle {
                                radius: Math.max(4, theme.radius)
                                color: parent.visualFocus || parent.hovered ? theme.selection : "transparent"
                                border.width: parent.visualFocus ? 2 : 1
                                border.color: parent.visualFocus ? theme.accent : theme.border
                            }
                            contentItem: Label {
                                text: parent.text
                                color: parent.enabled ? theme.foreground : theme.secondaryText
                                font.pixelSize: 13
                                verticalAlignment: Text.AlignVCenter
                            }
                        }
                    }
                }
            }
        }
    }
}
