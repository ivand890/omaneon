import QtQuick
import QtQuick.Controls

TextField {
    id: field
    property string modelText: ""
    property bool dirty: false
    signal committed(string value)
    selectionColor: theme.accent
    selectedTextColor: theme.accentForeground

    function synchronize() {
        dirty = false
        text = modelText
    }

    function commit() {
        const apply = dirty && acceptableInput
        dirty = false
        if (apply)
            committed(text)
        synchronize()
    }

    onModelTextChanged: {
        if (!(activeFocus && dirty))
            text = modelText
    }
    Component.onCompleted: synchronize()
    onTextEdited: dirty = true
    onActiveFocusChanged: {
        if (!activeFocus)
            commit()
    }
    Keys.onPressed: event => {
        if (event.key === Qt.Key_Escape) {
            synchronize()
            event.accepted = true
        } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            commit()
            event.accepted = true
        } else if (!dirty && (event.matches(StandardKey.Undo) || event.matches(StandardKey.Redo))) {
            // The field takes these keys before the window's shortcuts can see them.
            if (event.matches(StandardKey.Undo))
                daemonClient.undoLayout()
            else
                daemonClient.redoLayout()
            event.accepted = true
        }
    }
}
