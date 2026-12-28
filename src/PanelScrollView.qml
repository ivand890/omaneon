import QtQuick
import QtQuick.Controls
import QtQuick.Window

ScrollView {
    id: view
    // Material draws the vertical bar inside the view, over the content. Reserving at least
    // its width on both edges keeps the bar clear of controls in both LTR and RTL layouts.
    readonly property real barReserve: Math.max(ScrollBar.vertical.width,
                                                ScrollBar.vertical.implicitWidth, 12)
    property real horizontalInset: 12
    property real verticalInset: 10
    leftPadding: Math.max(horizontalInset, barReserve + 4)
    rightPadding: Math.max(horizontalInset, barReserve + 4)
    topPadding: verticalInset
    bottomPadding: verticalInset
    clip: true
    contentWidth: availableWidth
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

    function isDescendant(item, ancestor) {
        let current = item
        while (current) {
            if (current === ancestor)
                return true
            current = current.parent
        }
        return false
    }

    function reveal(item) {
        const flick = view.contentItem
        if (!view.visible || !item || !flick || !flick.contentItem || !item.visible)
            return
        if (!view.isDescendant(item, flick.contentItem) || flick.contentHeight <= flick.height)
            return
        const point = item.mapToItem(flick.contentItem, 0, 0)
        if (point.y < flick.contentY)
            flick.contentY = Math.max(0, point.y)
        else if (point.y + item.height > flick.contentY + flick.height)
            flick.contentY = Math.min(flick.contentHeight - flick.height,
                                      point.y + item.height - flick.height)
    }

    Connections {
        target: view.Window.window
        function onActiveFocusItemChanged() {
            Qt.callLater(() => view.reveal(view.Window.window?.activeFocusItem))
        }
    }
}
