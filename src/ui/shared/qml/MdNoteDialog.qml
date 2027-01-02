import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: dlg
    objectName: "timelineNoteDialog"
    anchors.centerIn: parent
    width: Math.min(440, (parent ? parent.width : 640) - 24)
    heading: editMode ? (english ? "Edit note" : "编辑便签") : (english ? "Add note" : "添加便签")
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    property bool english: false
    property bool editMode: false
    property string noteId: ""
    property int baseRevision: -1
    property string projectKey: ""
    property real fps: 25
    property string errorText: ""
    property bool submitting: false
    property Item returnFocusItem: null
    property bool restoreFocusOnClose: true

    signal noteSaved(string id, int begin, int end)
    signal noteDeleted(string id)

    function formatTc(frame) {
        const rate = Math.max(1, Math.round(fps))
        const f = Math.max(0, Math.floor(frame))
        const ff = f % rate
        const tot = Math.floor(f / rate)
        const ss = tot % 60
        const mm = Math.floor(tot / 60) % 60
        const hh = Math.floor(tot / 3600)
        const p = n => (n < 10 ? "0" : "") + n
        return p(hh) + ":" + p(mm) + ":" + p(ss) + ":" + p(ff)
    }

    function parseFrame(text) {
        const s = String(text || "").trim()
        if (!s.length) return -1
        if (/^\d+$/.test(s)) return Number(s)
        const m = /^(\d{1,2}):([0-5]?\d):([0-5]?\d):(\d{1,3})$/.exec(s)
        if (!m) return -1
        const rate = Math.max(1, Math.round(fps))
        const ff = Number(m[4])
        if (ff >= rate) return -1
        return ((Number(m[1]) * 3600 + Number(m[2]) * 60 + Number(m[3])) * rate) + ff
    }

    function openNew(beginFrame, endFrame, focusBack) {
        editMode = false
        noteId = ""
        baseRevision = backend.revision
        projectKey = backend.projectPath
        returnFocusItem = focusBack || null
        restoreFocusOnClose = true
        errorText = ""
        submitting = false
        const b = Math.max(0, Math.round(beginFrame))
        const e = Math.max(b + 1, Math.round(endFrame))
        beginInput.text = formatTc(b)
        endInput.text = formatTc(e)
        textArea.text = ""
        open()
    }

    function openEdit(note, focusBack) {
        if (!note || !note.id) return
        editMode = true
        noteId = note.id
        baseRevision = backend.revision
        projectKey = backend.projectPath
        returnFocusItem = focusBack || null
        restoreFocusOnClose = true
        errorText = ""
        submitting = false
        beginInput.text = formatTc(note.begin)
        endInput.text = formatTc(note.end)
        textArea.text = note.text || ""
        open()
    }

    function focusTextEnd() {
        textArea.forceActiveFocus()
        textArea.cursorPosition = textArea.length
    }

    onOpened: {
        Qt.callLater(dlg.focusTextEnd)
    }

    onClosed: {
        submitting = false
        if (restoreFocusOnClose && returnFocusItem) {
            const target = returnFocusItem
            Qt.callLater(function() {
                if (target && target.visible) target.forceActiveFocus()
            })
        }
        returnFocusItem = null
    }

    function focusCycleOrder() {
        const order = [textArea, confirmBtn, cancelBtn]
        if (editMode) order.push(deleteBtn)
        order.push(beginInput, endInput)
        return order
    }

    function moveFocusFrom(item, backwards) {
        const order = focusCycleOrder()
        const idx = order.indexOf(item)
        if (idx < 0) { focusTextEnd(); return }
        const next = order[(idx + (backwards ? order.length - 1 : 1)) % order.length]
        next.forceActiveFocus()
        if (next === textArea) textArea.cursorPosition = textArea.length
    }

    function submit() {
        if (submitting || textArea.inputMethodComposing || beginInput.inputMethodComposing || endInput.inputMethodComposing)
            return
        if (projectKey !== backend.projectPath) {
            errorText = english ? "Project changed; reopen dialog." : "工程已切换，请重新打开"
            return
        }
        const b = parseFrame(beginInput.text)
        const e = parseFrame(endInput.text)
        if (b < 0 || b > 2147483646) {
            errorText = english ? "Invalid start timecode or frame." : "开始时间码或帧号无效"
            beginInput.forceActiveFocus()
            return
        }
        if (e <= b || e > 2147483647) {
            errorText = english ? "End must be after start by at least 1 frame." : "结束位置必须比开始晚至少 1 帧"
            endInput.forceActiveFocus()
            return
        }
        submitting = true
        errorText = ""
        const res = editMode
            ? backend.updateTimelineNote(noteId, b, e, textArea.text, baseRevision)
            : backend.addTimelineNote(b, e, textArea.text, baseRevision)
        submitting = false
        if (!res || !res.ok) {
            errorText = (res && res.error) ? res.error : (english ? "Save failed." : "保存失败，请重试")
            textArea.forceActiveFocus()
            return
        }
        const savedId = res.id || noteId
        noteSaved(savedId, b, e)
        close()
    }

    function removeNote() {
        if (!editMode || submitting || !noteId) return
        submitting = true
        const res = backend.deleteTimelineNote(noteId, baseRevision)
        submitting = false
        if (!res || !res.ok) {
            errorText = (res && res.error) ? res.error : (english ? "Delete failed." : "删除失败")
            return
        }
        const removed = noteId
        noteDeleted(removed)
        close()
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                Text {
                    text: dlg.english ? "Start (TC or frame)" : "开始（时间码或帧）"
                    color: backend.displaySkin.textMuted
                    font.pixelSize: 12
                }
                TextField {
                    id: beginInput
                    objectName: "noteBeginInput"
                    Layout.fillWidth: true
                    color: backend.displaySkin.text
                    font.family: "Consolas"
                    selectByMouse: true
                    background: Rectangle {
                        color: backend.displaySkin.bgSunken
                        border.color: beginInput.activeFocus ? backend.displaySkin.accent : backend.displaySkin.border
                        radius: 4
                    }
                    Keys.onPressed: function(event) {
                        if (beginInput.inputMethodComposing || event.isAutoRepeat) return
                        if (event.key === Qt.Key_Tab && !(event.modifiers & Qt.ShiftModifier)) {
                            event.accepted = true; endInput.forceActiveFocus()
                        } else if (event.key === Qt.Key_Backtab || (event.key === Qt.Key_Tab && (event.modifiers & Qt.ShiftModifier))) {
                            event.accepted = true; dlg.moveFocusFrom(beginInput, true)
                        } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && (event.modifiers & Qt.ControlModifier)) {
                            event.accepted = true; dlg.submit()
                        } else if (event.key === Qt.Key_Escape) {
                            event.accepted = true; dlg.close()
                        }
                    }
                }
                Text {
                    readonly property int f: dlg.parseFrame(beginInput.text)
                    text: f >= 0 ? (dlg.english ? ("Frame " + f) : ("第 " + f + " 帧")) : (dlg.english ? "Invalid" : "格式无效")
                    color: f >= 0 ? backend.displaySkin.textFaint : backend.displaySkin.danger
                    font.pixelSize: 11
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                Text {
                    text: dlg.english ? "End (exclusive)" : "结束（不含此帧）"
                    color: backend.displaySkin.textMuted
                    font.pixelSize: 12
                }
                TextField {
                    id: endInput
                    objectName: "noteEndInput"
                    Layout.fillWidth: true
                    color: backend.displaySkin.text
                    font.family: "Consolas"
                    selectByMouse: true
                    background: Rectangle {
                        color: backend.displaySkin.bgSunken
                        border.color: endInput.activeFocus ? backend.displaySkin.accent : backend.displaySkin.border
                        radius: 4
                    }
                    Keys.onPressed: function(event) {
                        if (endInput.inputMethodComposing || event.isAutoRepeat) return
                        if (event.key === Qt.Key_Tab && !(event.modifiers & Qt.ShiftModifier)) {
                            event.accepted = true; dlg.focusTextEnd()
                        } else if (event.key === Qt.Key_Backtab || (event.key === Qt.Key_Tab && (event.modifiers & Qt.ShiftModifier))) {
                            event.accepted = true; beginInput.forceActiveFocus()
                        } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && (event.modifiers & Qt.ControlModifier)) {
                            event.accepted = true; dlg.submit()
                        } else if (event.key === Qt.Key_Escape) {
                            event.accepted = true; dlg.close()
                        }
                    }
                }
                Text {
                    readonly property int f: dlg.parseFrame(endInput.text)
                    readonly property int b: dlg.parseFrame(beginInput.text)
                    text: f >= 0 ? (b >= 0 && f > b
                        ? (dlg.english ? ("Frame " + f + " (" + (f - b) + "f)") : ("第 " + f + " 帧 · " + (f - b) + " 帧"))
                        : (dlg.english ? ("Frame " + f) : ("第 " + f + " 帧")))
                        : (dlg.english ? "Invalid" : "格式无效")
                    color: f >= 0 ? backend.displaySkin.textFaint : backend.displaySkin.danger
                    font.pixelSize: 11
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 4
            Text {
                text: dlg.english ? "Note (optional)" : "修改意见（可留空）"
                color: backend.displaySkin.textMuted
                font.pixelSize: 12
            }
            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: 116
                clip: true
                TextArea {
                    id: textArea
                    objectName: "noteTextArea"
                    color: backend.displaySkin.text
                    placeholderText: dlg.english ? "Write notes here or leave blank..." : "输入修改意见（可留空，Enter 换行，Tab 到确定，Ctrl+Enter 提交）"
                    placeholderTextColor: backend.displaySkin.textFaint
                    wrapMode: TextEdit.Wrap
                    selectByMouse: true
                    background: Rectangle {
                        color: backend.displaySkin.bgSunken
                        border.color: textArea.activeFocus ? backend.displaySkin.accent : backend.displaySkin.border
                        radius: 4
                    }
                    Keys.onPressed: function(event) {
                        if (textArea.inputMethodComposing) return
                        if (event.key === Qt.Key_Tab && !(event.modifiers & Qt.ShiftModifier)) {
                            event.accepted = true
                            confirmBtn.forceActiveFocus()
                        } else if (event.key === Qt.Key_Backtab || (event.key === Qt.Key_Tab && (event.modifiers & Qt.ShiftModifier))) {
                            event.accepted = true
                            endInput.forceActiveFocus()
                        } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && (event.modifiers & Qt.ControlModifier)) {
                            event.accepted = true
                            if (!event.isAutoRepeat) dlg.submit()
                        } else if (event.key === Qt.Key_Escape) {
                            event.accepted = true
                            dlg.close()
                        }
                    }
                }
            }
        }

        Text {
            objectName: "noteDialogError"
            Layout.fillWidth: true
            visible: dlg.errorText.length > 0
            text: dlg.errorText
            color: backend.displaySkin.danger
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            MdButton {
                id: deleteBtn
                objectName: "noteDeleteBtn"
                visible: dlg.editMode
                text: dlg.english ? "Delete" : "删除"
                enabled: !dlg.submitting
                onClicked: dlg.removeNote()
                Keys.onPressed: function(event) {
                    if (event.isAutoRepeat) return
                    if (event.key === Qt.Key_Tab && !(event.modifiers & Qt.ShiftModifier)) {
                        event.accepted = true; beginInput.forceActiveFocus()
                    } else if (event.key === Qt.Key_Backtab || (event.key === Qt.Key_Tab && (event.modifiers & Qt.ShiftModifier))) {
                        event.accepted = true; cancelBtn.forceActiveFocus()
                    } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        event.accepted = true; dlg.removeNote()
                    } else if (event.key === Qt.Key_Escape) {
                        event.accepted = true; dlg.close()
                    }
                }
            }

            Item { Layout.fillWidth: true }

            MdButton {
                id: cancelBtn
                objectName: "noteCancelBtn"
                text: dlg.english ? "Cancel" : "取消"
                onClicked: dlg.close()
                Keys.onPressed: function(event) {
                    if (event.isAutoRepeat) return
                    if (event.key === Qt.Key_Tab && !(event.modifiers & Qt.ShiftModifier)) {
                        event.accepted = true; dlg.moveFocusFrom(cancelBtn, false)
                    } else if (event.key === Qt.Key_Backtab || (event.key === Qt.Key_Tab && (event.modifiers & Qt.ShiftModifier))) {
                        event.accepted = true; confirmBtn.forceActiveFocus()
                    } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Escape) {
                        event.accepted = true; dlg.close()
                    }
                }
            }

            MdButton {
                id: confirmBtn
                objectName: "noteConfirmBtn"
                primary: true
                text: dlg.english ? "OK" : "确定"
                enabled: !dlg.submitting
                onClicked: dlg.submit()
                Keys.onPressed: function(event) {
                    if (event.isAutoRepeat) { event.accepted = true; return }
                    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        event.accepted = true; dlg.submit()
                    } else if (event.key === Qt.Key_Backtab || (event.key === Qt.Key_Tab && (event.modifiers & Qt.ShiftModifier))) {
                        event.accepted = true; dlg.focusTextEnd()
                    } else if (event.key === Qt.Key_Tab && !(event.modifiers & Qt.ShiftModifier)) {
                        event.accepted = true; cancelBtn.forceActiveFocus()
                    } else if (event.key === Qt.Key_Escape) {
                        event.accepted = true; dlg.close()
                    }
                }
            }
        }
    }
}
