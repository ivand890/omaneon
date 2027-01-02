import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Window

Item {
    id: root
    required property bool compact
    required property var errorText
    required property var dynamicText

    readonly property bool dialogVisible: dialog.visible
    readonly property string mode: dialog.mode

    signal effectImported(string effectId)
    signal effectDeleted(string effectId)

    property Item previousFocus: null
    property url lastFolder: daemonClient.defaultEffectFolder()
    property string exportTargetId: ""
    property string exportTargetName: ""

    function isDescendant(item, ancestor) {
        let current = item
        while (current) {
            if (current === ancestor)
                return true
            current = current.parent
        }
        return false
    }

    function captureFocus() {
        const current = Window.window ? Window.window.activeFocusItem : null
        if (current && !isDescendant(current, dialog.contentItem))
            previousFocus = current
    }

    function restoreFocus() {
        const target = previousFocus
        previousFocus = null
        if (root.Window.window)
            root.Window.window.requestActivate()
        if (target && target.visible && target.enabled)
            target.forceActiveFocus(Qt.TabFocusReason)
    }

    function openImportPicker() {
        if (!daemonClient.connected || daemonClient.effectFileBusy)
            return
        captureFocus()
        daemonClient.cancelEffectOperation()
        importPicker.currentFolder = lastFolder.toString().length > 0
            ? lastFolder : daemonClient.defaultEffectFolder()
        importPicker.open()
    }

    function handleImportFilePicked(fileUrl) {
        if (!previousFocus)
            captureFocus()
        const prepared = daemonClient.prepareEffectImport(fileUrl)
        if (!prepared.ok) {
            dialog.openError("import-error", prepared.fileName || "", prepared.error || "")
            return
        }
        dialog.openTrust(prepared.fileName || "", prepared.id || "")
    }

    function handleImportPickerCancelled() {
        daemonClient.cancelEffectOperation()
        restoreFocus()
    }

    function prepareExportPicker(entry) {
        if (!entry || !entry.id || (entry.error && entry.error.length > 0))
            return false
        exportTargetId = entry.id
        exportTargetName = root.dynamicText(entry.name) || entry.id
        const folder = lastFolder.toString().length > 0
            ? lastFolder : daemonClient.defaultEffectFolder()
        exportPicker.currentFolder = folder
        exportPicker.selectedFile = daemonClient.suggestedExportUrl(entry.id, folder)
        return true
    }

    function openExportPicker(entry) {
        if (!daemonClient.connected || daemonClient.effectFileBusy)
            return
        captureFocus()
        if (!prepareExportPicker(entry))
            return
        exportPicker.open()
    }

    function handleExportFilePicked(fileUrl) {
        if (!exportTargetId.length)
            return
        const res = daemonClient.exportEffect(exportTargetId, fileUrl)
        if (res.state === "error")
            dialog.openError("export-error", exportTargetName || exportTargetId, res.error || "")
    }

    function handleExportPickerCancelled() {
        exportTargetId = ""
        exportTargetName = ""
        daemonClient.cancelEffectOperation()
        restoreFocus()
    }

    function openDeleteDialog(entry) {
        if (!daemonClient.connected || daemonClient.effectFileBusy)
            return
        if (!entry || !entry.user)
            return
        captureFocus()
        const id = entry.id || ""
        const name = root.dynamicText(entry.name) || id
        const isBroken = !!(entry.error && entry.error.length > 0)
        const isActive = !isBroken && daemonClient.effect.id === id
        if (isActive)
            dialog.openDeleteActive(id, name, "")
        else
            dialog.openDeleteConfirm(id, name)
    }

    function resetAndClose() {
        if (importPicker.visible)
            importPicker.close()
        if (exportPicker.visible)
            exportPicker.close()
        exportTargetId = ""
        exportTargetName = ""
        daemonClient.cancelEffectOperation()
        if (dialog.visible) {
            dialog.completedSuccess = true
            dialog.close()
        }
    }

    Connections {
        target: daemonClient
        function onChanged() {
            if (!daemonClient.connected)
                root.resetAndClose()
        }
        function onEffectImportFinished(state, id, error) {
            if (!daemonClient.connected || !dialog.visible)
                return
            if (state === "ok") {
                dialog.pendingImportedId = id
                dialog.close()
            } else if (state === "bundled" || state === "exists" || state === "invalid_id") {
                dialog.openIdStep(state, id, error)
            } else {
                dialog.openError("import-error", dialog.fileName, error)
            }
        }
        function onEffectExportFinished(state, id, path, error) {
            if (!daemonClient.connected)
                return
            if (state === "ok") {
                root.exportTargetId = ""
                root.exportTargetName = ""
                return
            }
            if (state === "exists") {
                dialog.openExportOverwrite(path, error)
            } else {
                dialog.openError("export-error", root.exportTargetName || id, error)
            }
        }
        function onEffectDeleteFinished(state, id, error) {
            if (!daemonClient.connected || !dialog.visible)
                return
            if (state === "ok") {
                dialog.pendingDeletedId = id
                dialog.close()
            } else if (state === "effect_active") {
                dialog.openDeleteActive(id, dialog.targetName, error)
            } else {
                dialog.error = error
                cancelButton.forceActiveFocus(Qt.TabFocusReason)
            }
        }
    }

    FileDialog {
        id: importPicker
        objectName: "importEffectFileDialog"
        parentWindow: root.Window.window
        title: qsTr("Import effect")
        fileMode: FileDialog.OpenFile
        nameFilters: [qsTr("QML effects (*.qml)"), qsTr("All files (*)")]
        onAccepted: {
            if (currentFolder.toString().length > 0)
                root.lastFolder = currentFolder
            root.handleImportFilePicked(selectedFile)
        }
        onRejected: root.handleImportPickerCancelled()
    }

    FileDialog {
        id: exportPicker
        objectName: "exportEffectFileDialog"
        parentWindow: root.Window.window
        title: qsTr("Export effect")
        fileMode: FileDialog.SaveFile
        defaultSuffix: "qml"
        options: FileDialog.DontConfirmOverwrite
        nameFilters: [qsTr("QML effects (*.qml)"), qsTr("All files (*)")]
        onAccepted: {
            if (currentFolder.toString().length > 0)
                root.lastFolder = currentFolder
            root.handleExportFilePicked(selectedFile)
        }
        onRejected: root.handleExportPickerCancelled()
    }

    component ActionButton: Button {
        property bool primary: false
        property bool destructive: false
        flat: true
        verticalPadding: 0
        leftPadding: 12
        rightPadding: 12
        topInset: 0
        bottomInset: 0
        implicitHeight: 32
        Accessible.name: text
        Keys.onReturnPressed: click()
        Keys.onEnterPressed: click()
        background: Rectangle {
            radius: Math.max(4, theme.radius)
            color: parent.primary ? theme.accent : parent.hovered ? theme.selection : "transparent"
            border.width: parent.visualFocus ? 2 : 1
            border.color: parent.visualFocus ? theme.foreground
                : parent.primary ? theme.accent : theme.border
            opacity: parent.enabled ? 1.0 : 0.5
        }
        contentItem: Label {
            text: parent.text
            textFormat: Text.PlainText
            color: parent.primary ? theme.accentForeground
                : parent.destructive ? theme.error : theme.foreground
            font.pixelSize: 13
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            opacity: parent.enabled ? 1.0 : 0.6
        }
    }

    Popup {
        id: dialog
        objectName: "effectFileDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(440, (Overlay.overlay ? Overlay.overlay.width : 460) - 24)
        margins: 12
        padding: root.compact ? 14 : 18
        modal: true
        dim: true
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        property string mode: ""
        property string conflictKind: ""
        property string conflictId: ""
        property string fileName: ""
        property string targetId: ""
        property string targetName: ""
        property string message: ""
        property string error: ""
        property bool completedSuccess: false
        property string pendingImportedId: ""
        property string pendingDeletedId: ""

        background: Rectangle {
            color: theme.background
            border.width: 1
            border.color: theme.border
            radius: Math.max(6, theme.radius)
        }

        function applyInitialFocus() {
            if (mode === "import-trust" || mode === "export-overwrite" || mode === "delete-confirm") {
                cancelButton.forceActiveFocus(Qt.TabFocusReason)
            } else if (mode === "import-id") {
                idField.forceActiveFocus()
                idField.selectAll()
            } else if (mode === "import-error" || mode === "export-error" || mode === "delete-active") {
                closeButton.forceActiveFocus(Qt.TabFocusReason)
            }
        }

        function showDialog() {
            completedSuccess = false
            pendingImportedId = ""
            pendingDeletedId = ""
            if (root.Window.window)
                root.Window.window.requestActivate()
            if (!visible)
                open()
            applyInitialFocus()
        }

        function openTrust(pickedFileName, derivedId) {
            mode = "import-trust"
            conflictKind = ""
            conflictId = ""
            fileName = pickedFileName
            targetId = derivedId
            targetName = ""
            message = ""
            error = ""
            showDialog()
        }

        function openIdStep(kind, id, failure) {
            mode = "import-id"
            conflictKind = kind
            conflictId = id
            targetId = id
            error = failure
            idField.text = id
            showDialog()
        }

        function openError(errorMode, subject, failure) {
            mode = errorMode
            conflictKind = ""
            conflictId = ""
            if (errorMode === "import-error") {
                fileName = subject
                targetName = ""
            } else {
                fileName = ""
                targetName = subject
            }
            message = ""
            error = failure
            showDialog()
        }

        function openExportOverwrite(path, prompt) {
            mode = "export-overwrite"
            conflictKind = ""
            conflictId = ""
            fileName = path
            targetName = ""
            message = prompt
            error = ""
            showDialog()
        }

        function openDeleteActive(id, name, reason) {
            mode = "delete-active"
            conflictKind = ""
            conflictId = ""
            fileName = ""
            targetId = id
            targetName = name
            message = reason.length > 0
                ? root.errorText(reason)
                : qsTr("Cannot delete the active effect; select another effect first.")
            error = ""
            showDialog()
        }

        function openDeleteConfirm(id, name) {
            mode = "delete-confirm"
            conflictKind = ""
            conflictId = ""
            fileName = ""
            targetId = id
            targetName = name
            message = qsTr("Remove this effect from your user effects directory?")
            error = ""
            showDialog()
        }

        function acceptTrust() {
            const res = daemonClient.acceptEffectImportTrust()
            if (res.state === "pending")
                return
            if (res.state === "bundled" || res.state === "exists" || res.state === "invalid_id")
                openIdStep(res.state, res.id || "", res.error || "")
            else if (res.state === "error")
                openError("import-error", fileName, res.error || "")
        }

        function submitImportId(replace) {
            const id = idField.text
            const res = daemonClient.submitEffectImport(id, replace)
            if (res.state === "pending")
                return
            if (res.state === "bundled" || res.state === "exists" || res.state === "invalid_id")
                openIdStep(res.state, res.id || id, res.error || "")
            else if (res.state === "error")
                openError("import-error", fileName, res.error || "")
        }

        function confirmExportOverwrite() {
            const res = daemonClient.confirmExportOverwrite()
            if (res.state === "ok") {
                root.exportTargetId = ""
                root.exportTargetName = ""
                close()
            } else if (res.state === "exists") {
                openExportOverwrite(res.path || fileName, res.error || "")
            } else {
                openError("export-error", root.exportTargetName || res.id || "", res.error || "")
            }
        }

        function confirmDelete() {
            error = ""
            const res = daemonClient.deleteEffect(targetId)
            if (res.state === "error") {
                error = res.error || ""
                cancelButton.forceActiveFocus(Qt.TabFocusReason)
            }
        }

        onOpened: applyInitialFocus()

        onClosed: {
            const importedId = pendingImportedId
            const deletedId = pendingDeletedId
            const closingMode = mode
            const wasSuccess = completedSuccess || importedId.length > 0 || deletedId.length > 0
            completedSuccess = false
            pendingImportedId = ""
            pendingDeletedId = ""
            mode = ""
            conflictKind = ""
            conflictId = ""
            error = ""
            message = ""
            if (closingMode === "export-overwrite" || closingMode === "export-error") {
                root.exportTargetId = ""
                root.exportTargetName = ""
            }
            daemonClient.cancelEffectOperation()
            // Emit after the modal popup finishes closing so list focus is not undone.
            if (importedId.length > 0)
                root.effectImported(importedId)
            else if (deletedId.length > 0)
                root.effectDeleted(deletedId)
            else if (!wasSuccess)
                root.restoreFocus()
        }

        contentItem: ColumnLayout {
            LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
            LayoutMirroring.childrenInherit: true
            spacing: 12

            Label {
                objectName: "effectDialogTitle"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: dialog.mode === "import-trust" ? qsTr("Import effect?")
                    : dialog.mode === "import-id"
                        ? (dialog.conflictKind === "bundled" ? qsTr("Choose another effect ID")
                            : dialog.conflictKind === "exists" ? qsTr("Effect already exists")
                            : qsTr("Choose an effect ID"))
                    : dialog.mode === "import-error" ? qsTr("Could not import effect")
                    : dialog.mode === "export-overwrite" ? qsTr("Replace existing file?")
                    : dialog.mode === "export-error" ? qsTr("Could not export effect")
                    : dialog.mode === "delete-active" ? qsTr("Cannot delete active effect")
                    : dialog.mode === "delete-confirm" ? qsTr("Delete effect?")
                    : ""
                textFormat: Text.PlainText
                color: theme.foreground
                font.pixelSize: 16
                font.bold: true
                wrapMode: Text.Wrap
            }

            Label {
                objectName: "effectDialogSubject"
                visible: text.length > 0
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: dialog.fileName.length > 0
                    ? qsTr("File: %1").arg(daemonClient.sanitizeDisplayText(dialog.fileName))
                    : dialog.targetName.length > 0
                        ? qsTr("Effect: %1").arg(daemonClient.sanitizeDisplayText(dialog.targetName))
                        : ""
                textFormat: Text.PlainText
                color: theme.foreground
                font.pixelSize: 13
                font.bold: dialog.mode === "import-trust" || dialog.mode === "delete-confirm"
                wrapMode: Text.WrapAnywhere
                maximumLineCount: 2
                elide: Text.ElideRight
            }

            Rectangle {
                visible: dialog.mode === "import-trust"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                implicitHeight: warningLabel.implicitHeight + 16
                radius: Math.max(4, theme.radius)
                color: theme.surface
                border.width: 1
                border.color: theme.warning

                Label {
                    id: warningLabel
                    objectName: "effectTrustWarning"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.margins: 10
                    text: {
                        const language = translator.language
                        return daemonClient.effectTrustWarning()
                    }
                    textFormat: Text.PlainText
                    color: theme.warning
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                }
            }

            Label {
                objectName: "effectDialogMessage"
                visible: dialog.message.length > 0
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: daemonClient.sanitizeDisplayText(dialog.message)
                textFormat: Text.PlainText
                color: dialog.mode === "delete-active" ? theme.warning : theme.secondaryText
                font.pixelSize: 13
                wrapMode: Text.Wrap
                maximumLineCount: 6
                elide: Text.ElideRight
            }

            TextField {
                id: idField
                objectName: "effectImportIdField"
                visible: dialog.mode === "import-id"
                Layout.fillWidth: true
                placeholderText: qsTr("Effect ID")
                Accessible.name: placeholderText
                color: theme.foreground
                selectionColor: theme.accent
                selectedTextColor: theme.accentForeground
                readOnly: daemonClient.effectFileBusy
                // Enter never replaces an existing effect; it only submits a rename.
                onAccepted: dialog.submitImportId(false)
            }

            Label {
                objectName: "effectDialogError"
                visible: dialog.error.length > 0
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: daemonClient.sanitizeDisplayText(root.errorText(dialog.error))
                textFormat: Text.PlainText
                color: theme.error
                font.pixelSize: 13
                wrapMode: Text.Wrap
                maximumLineCount: 6
                elide: Text.ElideRight
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 8

                ActionButton {
                    id: cancelButton
                    objectName: "effectDialogCancel"
                    visible: dialog.mode === "import-trust" || dialog.mode === "import-id"
                        || dialog.mode === "export-overwrite" || dialog.mode === "delete-confirm"
                    enabled: daemonClient.connected
                    text: qsTr("Cancel")
                    onClicked: dialog.close()
                }

                ActionButton {
                    id: closeButton
                    objectName: "effectDialogClose"
                    visible: dialog.mode === "import-error" || dialog.mode === "export-error"
                        || dialog.mode === "delete-active"
                    enabled: !daemonClient.effectFileBusy
                    text: qsTr("Close")
                    onClicked: dialog.close()
                }

                ActionButton {
                    id: trustConfirmButton
                    objectName: "effectImportTrustConfirm"
                    visible: dialog.mode === "import-trust"
                    enabled: !daemonClient.effectFileBusy && daemonClient.connected
                    text: qsTr("Import")
                    primary: true
                    onClicked: dialog.acceptTrust()
                }

                ActionButton {
                    id: replaceImportButton
                    objectName: "effectImportReplace"
                    visible: dialog.mode === "import-id" && dialog.conflictKind === "exists"
                    enabled: !daemonClient.effectFileBusy && daemonClient.connected
                        && idField.text === dialog.conflictId
                    text: qsTr("Replace")
                    destructive: true
                    onClicked: dialog.submitImportId(true)
                }

                ActionButton {
                    id: submitImportButton
                    objectName: "effectImportSubmit"
                    visible: dialog.mode === "import-id"
                    enabled: !daemonClient.effectFileBusy && daemonClient.connected
                        && idField.text.length > 0
                    text: qsTr("Import")
                    primary: true
                    onClicked: dialog.submitImportId(false)
                }

                ActionButton {
                    id: replaceExportButton
                    objectName: "effectExportReplace"
                    visible: dialog.mode === "export-overwrite"
                    enabled: !daemonClient.effectFileBusy && daemonClient.connected
                    text: qsTr("Replace")
                    destructive: true
                    onClicked: dialog.confirmExportOverwrite()
                }

                ActionButton {
                    id: deleteConfirmButton
                    objectName: "effectDeleteConfirm"
                    visible: dialog.mode === "delete-confirm"
                    enabled: !daemonClient.effectFileBusy && daemonClient.connected
                    text: qsTr("Delete")
                    destructive: true
                    onClicked: dialog.confirmDelete()
                }
            }
        }
    }
}
