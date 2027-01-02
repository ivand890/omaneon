import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

// Modal, searchable keyboard shortcuts reference in the style of Omarchy's keybindings menu.
Item {
    id: root
    property bool open: false
    property bool compact: false
    signal closeRequested()

    property Item previousFocus: null
    readonly property real keyColumnWidth: compact ? 168 : 190

    // Add new shortcuts as one-line entries in their section so every string goes through qsTr().
    readonly property var entries: [
        // Selection
        {section: qsTr("Selection"), keys: qsTr("Tab"), action: qsTr("Cycle to next item or group on canvas")},
        {section: qsTr("Selection"), keys: qsTr("Shift+Tab"), action: qsTr("Cycle to previous item or group on canvas")},
        {section: qsTr("Selection"), keys: qsTr("Shift+Click"), action: qsTr("Toggle item or group in selection")},
        {section: qsTr("Selection"), keys: qsTr("Drag empty canvas"), action: qsTr("Select items in area")},
        {section: qsTr("Selection"), keys: qsTr("N"), action: qsTr("Add next item or group")},
        {section: qsTr("Selection"), keys: qsTr("Shift+N"), action: qsTr("Replace last item or group with next")},
        {section: qsTr("Selection"), keys: qsTr("I"), action: qsTr("Select current group member")},
        {section: qsTr("Selection"), keys: qsTr("Ctrl+Click"), action: qsTr("Select clicked group member")},
        {section: qsTr("Selection"), keys: qsTr("Ctrl+G"), action: qsTr("Group items or add to selected group")},
        {section: qsTr("Selection"), keys: qsTr("Ctrl+Shift+G"), action: qsTr("Ungroup or remove isolated member")},
        {section: qsTr("Selection"), keys: qsTr("Right"), action: qsTr("Unfold zones or groups in list")},
        {section: qsTr("Selection"), keys: qsTr("Left"), action: qsTr("Fold zones or groups in list")},
        {section: qsTr("Selection"), keys: qsTr("G"), action: qsTr("Switch between Devices and Groups list")},
        {section: qsTr("Selection"), keys: qsTr("Escape"), action: qsTr("Deselect")},

        // View
        {section: qsTr("View"), keys: qsTr("Ctrl++"), action: qsTr("Zoom in")},
        {section: qsTr("View"), keys: qsTr("Ctrl+-"), action: qsTr("Zoom out")},
        {section: qsTr("View"), keys: qsTr("Wheel"), action: qsTr("Zoom around pointer")},
        {section: qsTr("View"), keys: qsTr("Ctrl+Arrows"), action: qsTr("Pan view")},
        {section: qsTr("View"), keys: qsTr("Middle drag"), action: qsTr("Pan view")},
        {section: qsTr("View"), keys: qsTr("Space+Drag"), action: qsTr("Pan view")},
        {section: qsTr("View"), keys: qsTr("F"), action: qsTr("Fit all")},
        {section: qsTr("View"), keys: qsTr("V"), action: qsTr("Hide or show selection on canvas")},
        {section: qsTr("View"), keys: qsTr("Shift+V"), action: qsTr("Show all on canvas")},

        // Arrange
        {section: qsTr("Arrange"), keys: qsTr("Arrows"), action: qsTr("Move selection")},
        {section: qsTr("Arrange"), keys: qsTr("Shift+Arrows"), action: qsTr("Move selection 5× faster")},
        {section: qsTr("Arrange"), keys: qsTr("Alt+Arrows"), action: qsTr("Move selection finely")},
        {section: qsTr("Arrange"), keys: qsTr("+"), action: qsTr("Scale up")},
        {section: qsTr("Arrange"), keys: qsTr("-"), action: qsTr("Scale down")},
        {section: qsTr("Arrange"), keys: qsTr("Ctrl+Wheel"), action: qsTr("Scale selection")},
        {section: qsTr("Arrange"), keys: qsTr("Shift+Wheel"), action: qsTr("Rotate selection 15°")},
        {section: qsTr("Arrange"), keys: qsTr("["), action: qsTr("Rotate counter-clockwise 15°")},
        {section: qsTr("Arrange"), keys: qsTr("]"), action: qsTr("Rotate clockwise 15°")},
        {section: qsTr("Arrange"), keys: qsTr("Alt+["), action: qsTr("Rotate counter-clockwise 1°")},
        {section: qsTr("Arrange"), keys: qsTr("Alt+]"), action: qsTr("Rotate clockwise 1°")},
        {section: qsTr("Arrange"), keys: qsTr("Ctrl+]"), action: qsTr("Bring forward")},
        {section: qsTr("Arrange"), keys: qsTr("Ctrl+["), action: qsTr("Send backward")},
        {section: qsTr("Arrange"), keys: qsTr("Ctrl+Shift+]"), action: qsTr("Bring to front")},
        {section: qsTr("Arrange"), keys: qsTr("Ctrl+Shift+["), action: qsTr("Send to back")},
        {section: qsTr("Arrange"), keys: qsTr("W"), action: qsTr("Shrink width")},
        {section: qsTr("Arrange"), keys: qsTr("Shift+W"), action: qsTr("Grow width")},
        {section: qsTr("Arrange"), keys: qsTr("H"), action: qsTr("Shrink height")},
        {section: qsTr("Arrange"), keys: qsTr("Shift+H"), action: qsTr("Grow height")},
        {section: qsTr("Arrange"), keys: qsTr("Drag handles"), action: qsTr("Resize or rotate selection")},
        {section: qsTr("Arrange"), keys: qsTr("Alt"), action: qsTr("Disable snapping")},
        {section: qsTr("Arrange"), keys: qsTr("Shift"), action: qsTr("Lock aspect ratio")},
        {section: qsTr("Arrange"), keys: qsTr("S"), action: qsTr("Split into zones or rejoin")},
        {section: qsTr("Arrange"), keys: qsTr("F2"), action: qsTr("Rename selected zone")},
        {section: qsTr("Arrange"), keys: qsTr("A"), action: qsTr("Arrange canvas or selection")},
        {section: qsTr("Arrange"), keys: qsTr("Super+C / Ctrl+C"), action: qsTr("Copy size, rotation and shape")},
        {section: qsTr("Arrange"), keys: qsTr("Super+V / Ctrl+V"), action: qsTr("Paste size and rotation")},
        {section: qsTr("Arrange"), keys: qsTr("Super+Shift+V / Ctrl+Shift+V"), action: qsTr("Paste size, rotation and shape")},
        {section: qsTr("Arrange"), keys: qsTr("0"), action: qsTr("Reset selected placements")},
        {section: qsTr("Arrange"), keys: qsTr("Double-click"), action: qsTr("Reset selected placements")},
        {section: qsTr("Arrange"), keys: qsTr("Ctrl+Z"), action: qsTr("Undo")},
        {section: qsTr("Arrange"), keys: qsTr("Ctrl+Shift+Z"), action: qsTr("Redo")},

        // Effects
        {section: qsTr("Effects"), keys: qsTr("J"), action: qsTr("Next effect")},
        {section: qsTr("Effects"), keys: qsTr("K"), action: qsTr("Previous effect")},
        {section: qsTr("Effects"), keys: qsTr("Enter"), action: qsTr("Apply effect")},
        {section: qsTr("Effects"), keys: qsTr("Ctrl+I"), action: qsTr("Import effect")},
        {section: qsTr("Effects"), keys: qsTr("E"), action: qsTr("Export effect")},
        {section: qsTr("Effects"), keys: qsTr("Delete"), action: qsTr("Delete user effect")},

        // General
        {section: qsTr("General"), keys: qsTr("Ctrl+Tab"), action: qsTr("Leave canvas for controls")},
        {section: qsTr("General"), keys: qsTr("Ctrl+P"), action: qsTr("Open profiles")},
        {section: qsTr("General"), keys: qsTr("?"), action: qsTr("Show shortcuts")},
        {section: qsTr("General"), keys: qsTr("Q"), action: qsTr("Quit")}
    ]

    readonly property var filteredEntries: {
        const query = searchField.text.trim().toLowerCase()
        if (!query.length)
            return entries
        const terms = query.split(/\s+/)
        return entries.filter(entry => {
            const haystack = (entry.section + " " + entry.keys + " " + entry.action).toLowerCase()
            for (let i = 0; i < terms.length; ++i) {
                if (haystack.indexOf(terms[i]) === -1)
                    return false
            }
            return true
        })
    }

    function isDescendant(item, ancestor) {
        let current = item
        while (current) {
            if (current === ancestor)
                return true
            current = current.parent
        }
        return false
    }

    function revealCurrent(movingUp) {
        if (list.currentIndex < 0 || list.count === 0)
            return
        if (list.currentIndex === 0) {
            list.positionViewAtBeginning()
            return
        }
        list.positionViewAtIndex(list.currentIndex, ListView.Contain)
        if (movingUp && list.currentIndex > 0
                && root.filteredEntries[list.currentIndex].section
                   !== root.filteredEntries[list.currentIndex - 1].section
                && list.currentItem) {
            // Keep the section heading above the first row of a section in view when stepping up.
            const headingSpace = root.compact ? 32 : 36
            const top = list.currentItem.y - headingSpace
            if (top < list.contentY)
                list.contentY = Math.max(0, top)
        }
    }

    function moveSelection(delta) {
        if (list.count === 0)
            return
        const base = list.currentIndex < 0 ? 0 : list.currentIndex
        const next = Math.max(0, Math.min(list.count - 1, base + delta))
        list.currentIndex = next
        revealCurrent(delta < 0)
    }

    anchors.fill: parent
    visible: open

    onFilteredEntriesChanged: {
        list.currentIndex = filteredEntries.length > 0 ? 0 : -1
        list.positionViewAtBeginning()
    }

    onVisibleChanged: {
        if (visible) {
            const current = Window.window ? Window.window.activeFocusItem : null
            previousFocus = current && !isDescendant(current, root) ? current : null
            searchField.text = ""
            list.currentIndex = filteredEntries.length > 0 ? 0 : -1
            list.positionViewAtBeginning()
            searchField.forceActiveFocus()
        } else {
            const target = previousFocus
            previousFocus = null
            if (target && target.visible && target.enabled)
                target.forceActiveFocus()
        }
    }

    // Dimmed backdrop; consumes clicks, hovers and wheel events so the canvas behind stays still.
    Rectangle {
        objectName: "shortcutBackdrop"
        anchors.fill: parent
        color: Qt.alpha(theme.background, 0.72)

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            hoverEnabled: true
            onClicked: root.closeRequested()
            onWheel: wheel => wheel.accepted = true
        }
    }

    Rectangle {
        id: dialog
        objectName: "shortcutHelp"
        anchors.centerIn: parent
        width: Math.min(640, parent.width - 24)
        height: Math.min(580, parent.height - 24)
        radius: Math.max(6, theme.radius)
        color: theme.surface
        border.width: 1
        border.color: theme.border

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            hoverEnabled: true
            onWheel: wheel => wheel.accepted = true
        }

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: root.compact ? 14 : 18
            spacing: root.compact ? 10 : 12

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Label {
                    objectName: "shortcutHelpTitle"
                    text: qsTr("Keyboard shortcuts")
                    color: theme.foreground
                    font.pixelSize: root.compact ? 15 : 16
                    font.bold: true
                    horizontalAlignment: Text.AlignLeft
                    Layout.fillWidth: true
                }

                Button {
                    id: closeButton
                    objectName: "shortcutHelpClose"
                    flat: true
                    topInset: 0
                    bottomInset: 0
                    leftInset: 0
                    rightInset: 0
                    topPadding: 5
                    bottomPadding: 5
                    leftPadding: 10
                    rightPadding: 10
                    text: qsTr("Close")
                    Accessible.name: qsTr("Close")
                    onClicked: root.closeRequested()
                    // Tab stays inside the modal instead of reaching the controls it covers.
                    KeyNavigation.tab: searchField
                    KeyNavigation.backtab: searchField
                    Keys.onUpPressed: event => {
                        root.moveSelection(-1)
                        event.accepted = true
                    }
                    Keys.onDownPressed: event => {
                        root.moveSelection(1)
                        event.accepted = true
                    }
                    background: Rectangle {
                        radius: Math.max(4, theme.radius)
                        color: parent.hovered || parent.visualFocus ? theme.selection : "transparent"
                        border.width: parent.visualFocus ? 2 : 0
                        border.color: theme.accent
                    }
                    contentItem: Label {
                        text: parent.text
                        color: theme.secondaryText
                        font.pixelSize: root.compact ? 12 : 13
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }

            TextField {
                id: searchField
                objectName: "shortcutSearch"
                Layout.fillWidth: true
                implicitHeight: root.compact ? 36 : 40
                KeyNavigation.tab: closeButton
                KeyNavigation.backtab: closeButton
                Accessible.name: qsTr("Search shortcuts")
                color: theme.foreground
                selectionColor: theme.accent
                selectedTextColor: theme.accentForeground
                font.pixelSize: root.compact ? 13 : 14
                horizontalAlignment: Text.AlignLeft
                verticalAlignment: Text.AlignVCenter
                leftPadding: 12
                rightPadding: 12
                topPadding: 0
                bottomPadding: 0
                topInset: 0
                bottomInset: 0
                background: Rectangle {
                    radius: Math.max(4, theme.radius)
                    color: theme.background
                    border.width: searchField.activeFocus ? 2 : 1
                    border.color: searchField.activeFocus ? theme.accent : theme.border
                }
                // Drawn explicitly so Material's floating placeholder never collides with the custom frame.
                Label {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: searchField.leftPadding
                    anchors.rightMargin: searchField.rightPadding
                    visible: searchField.text.length === 0 && searchField.preeditText.length === 0
                    text: qsTr("Search shortcuts")
                    color: theme.secondaryText
                    font.pixelSize: searchField.font.pixelSize
                    horizontalAlignment: Text.AlignLeft
                    elide: Text.ElideRight
                }
                Keys.onUpPressed: event => {
                    root.moveSelection(-1)
                    event.accepted = true
                }
                Keys.onDownPressed: event => {
                    root.moveSelection(1)
                    event.accepted = true
                }
                Keys.onPressed: event => {
                    if (event.key === Qt.Key_PageDown) {
                        root.moveSelection(5)
                        event.accepted = true
                    } else if (event.key === Qt.Key_PageUp) {
                        root.moveSelection(-5)
                        event.accepted = true
                    }
                }
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                PanelScrollView {
                    id: scroll
                    objectName: "shortcutHelpScroll"
                    anchors.fill: parent
                    anchors.leftMargin: -10
                    anchors.rightMargin: -10
                    horizontalInset: 0
                    verticalInset: 0
                    visible: root.filteredEntries.length > 0

                    contentItem: ListView {
                        id: list
                        objectName: "shortcutList"
                        model: root.filteredEntries
                        spacing: root.compact ? 2 : 4
                        clip: true
                        highlightMoveDuration: 0
                        keyNavigationEnabled: false
                        Accessible.role: Accessible.List
                        Accessible.name: qsTr("Keyboard shortcuts")
                        section.property: "section"
                        section.criteria: ViewSection.FullString
                        section.delegate: Item {
                            required property string section
                            width: ListView.view.width
                            height: sectionLabel.implicitHeight + (root.compact ? 14 : 18)
                            Accessible.role: Accessible.Heading
                            Accessible.name: section

                            Label {
                                id: sectionLabel
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                anchors.leftMargin: 10
                                anchors.rightMargin: 10
                                anchors.bottomMargin: root.compact ? 4 : 6
                                text: parent.section
                                textFormat: Text.PlainText
                                color: theme.secondaryText
                                font.pixelSize: 11
                                font.bold: true
                                font.capitalization: Font.AllUppercase
                                horizontalAlignment: Text.AlignLeft
                            }
                        }

                        delegate: ItemDelegate {
                            id: row
                            required property int index
                            required property var modelData
                            objectName: "shortcutRow-" + index
                            width: ListView.view.width
                            height: Math.max(root.compact ? 34 : 38,
                                             rowContent.implicitHeight + (root.compact ? 12 : 16))
                            padding: 0
                            leftPadding: 10
                            rightPadding: 10
                            topPadding: root.compact ? 6 : 8
                            bottomPadding: root.compact ? 6 : 8
                            focusPolicy: Qt.NoFocus
                            highlighted: ListView.isCurrentItem
                            Accessible.role: Accessible.ListItem
                            Accessible.name: qsTr("%1: %2").arg(modelData.keys).arg(modelData.action)
                            onClicked: {
                                list.currentIndex = index
                                searchField.forceActiveFocus()
                            }
                            background: Rectangle {
                                color: row.highlighted ? theme.selection
                                    : row.hovered ? Qt.alpha(theme.selection, 0.45) : "transparent"
                                radius: Math.max(4, theme.radius)
                                border.width: row.highlighted ? 1 : 0
                                border.color: theme.accent
                            }
                            contentItem: RowLayout {
                                id: rowContent
                                spacing: root.compact ? 12 : 16

                                Label {
                                    objectName: "shortcutKeys-" + row.index
                                    Layout.preferredWidth: root.keyColumnWidth
                                    Layout.minimumWidth: root.keyColumnWidth
                                    Layout.maximumWidth: root.keyColumnWidth
                                    Layout.alignment: Qt.AlignVCenter
                                    text: row.modelData.keys
                                    textFormat: Text.PlainText
                                    wrapMode: Text.WordWrap
                                    color: row.highlighted ? theme.accentText : theme.foreground
                                    font.pixelSize: root.compact ? 12 : 13
                                    font.bold: true
                                    horizontalAlignment: Text.AlignLeft
                                }

                                Label {
                                    objectName: "shortcutAction-" + row.index
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    Layout.alignment: Qt.AlignVCenter
                                    text: row.modelData.action
                                    textFormat: Text.PlainText
                                    wrapMode: Text.WordWrap
                                    color: theme.foreground
                                    font.pixelSize: root.compact ? 12 : 13
                                    horizontalAlignment: Text.AlignLeft
                                }
                            }
                        }
                    }
                }

                Label {
                    objectName: "shortcutNoResults"
                    anchors.centerIn: parent
                    width: parent.width - 24
                    visible: root.filteredEntries.length === 0
                    text: qsTr("No matching shortcuts")
                    color: theme.secondaryText
                    font.pixelSize: 13
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    Accessible.name: text
                }
            }
        }
    }
}
