import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: dialog
    objectName: "silenceDialog"
    heading: "去静音"
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(468, parent.width - 32)
    required property real frameRate
    property int count: 0
    property int cuts: 0
    property bool busy: false
    property string message: ""
    readonly property bool valid: track.valid && threshold.valid && head.valid && tail.valid && minimum.valid

    function invalidate() {
        if (!visible) return
        if (cuts) backend.cancelSilence()
        cuts = 0
        message = ""
    }
    function present() {
        count = backend.silenceSelectionCount()
        busy = false
        cuts = 0
        message = ""
        for (const field of [track, threshold, head, tail, minimum])
            field.read()
        open()
    }
    onClosed: {
        backend.cancelSilence()
        busy = false
        cuts = 0
    }
    Connections {
        target: backend
        function onSilenceAnalyzed(cuts, frames, message) {
            if (!dialog.visible) return
            dialog.busy = false
            dialog.cuts = cuts
            dialog.message = message || "将移除 " + cuts + " 段静音，共 " + frames + " 帧（" +
                             (frames / dialog.frameRate).toFixed(2) + " 秒）"
        }
    }

    component Parameter: RowLayout {
        id: param
        required property string key
        required property string label
        required property int low
        required property int high
        required property int initial
        readonly property int value: Number(input.text)
        readonly property bool valid: input.acceptableInput && Number.isInteger(Number(input.text))
        Layout.fillWidth: true
        enabled: !dialog.busy
        spacing: 4
        function read() {
            const n = Number(backend.layoutValue("silence." + key, initial))
            input.text = String(Number.isInteger(n) && n >= low && n <= high ? n : initial)
        }
        function reset() { input.text = String(initial) }
        function save() { backend.setLayoutValue("silence." + key, value) }
        function step(delta) {
            input.text = String(Math.max(low, Math.min(high, (valid ? value : initial) + delta)))
        }
        Text { text: param.label; color: backend.displaySkin.text; font.pixelSize: 14; Layout.fillWidth: true }
        Text { text: param.low + " ～ " + param.high; font.pixelSize: 12; color: backend.displaySkin.textMuted; rightPadding: 8 }
        MdButton {
            implicitWidth: 28
            Accessible.name: "减少" + param.label
            enabled: !param.valid || param.value > param.low
            contentItem: Item {
                Rectangle { anchors.centerIn: parent; width: 10; height: 2; color: backend.displaySkin.text }
            }
            onClicked: param.step(-1)
        }
        TextField {
            id: input
            objectName: param.key
            Accessible.name: param.label
            Layout.preferredWidth: 58
            Layout.preferredHeight: 28
            horizontalAlignment: TextInput.AlignHCenter
            color: backend.displaySkin.text
            selectByMouse: true
            validator: IntValidator { bottom: param.low; top: param.high; locale: "C" }
            onTextChanged: dialog.invalidate()
            Keys.onUpPressed: param.step(1)
            Keys.onDownPressed: param.step(-1)
            background: Rectangle {
                radius: 4
                color: backend.displaySkin.bgSunken
                border.color: input.activeFocus || !input.acceptableInput ? backend.displaySkin.accentInk : backend.displaySkin.border
            }
        }
        MdButton {
            implicitWidth: 28
            Accessible.name: "增加" + param.label
            enabled: !param.valid || param.value < param.high
            contentItem: Item {
                Rectangle { anchors.centerIn: parent; width: 10; height: 2; color: backend.displaySkin.text }
                Rectangle { anchors.centerIn: parent; width: 2; height: 10; color: backend.displaySkin.text }
            }
            onClicked: param.step(1)
        }
    }

    contentItem: ColumnLayout {
        spacing: 10
        Text {
            text: dialog.count ? "已选 " + dialog.count + " 个音频片段   ·   " + Number(dialog.frameRate.toFixed(3)) + " 帧/秒"
                               : "请先在时间线上选择一个或多个音频片段"
            color: backend.displaySkin.accentInk
        }
        Parameter { id: track; key: "silenceTrack"; label: "素材音轨（文件顺序）"; low: 1; high: 128; initial: 1 }
        Parameter { id: threshold; key: "silenceThreshold"; label: "静音阈值（dB）"; low: -90; high: 0; initial: -40 }
        Parameter { id: head; key: "silenceHead"; label: "有声段前保留（帧）"; low: 0; high: 30; initial: 3 }
        Parameter { id: tail; key: "silenceTail"; label: "有声段后保留（帧）"; low: 0; high: 30; initial: 5 }
        Parameter { id: minimum; key: "silenceMinimum"; label: "最短静音（帧）"; low: 1; high: 120; initial: 12 }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: backend.displaySkin.border }
        Text {
            Layout.fillWidth: true
            text: "应用后将同步移除同期画面并收拢，接缝保留为剪辑点。可一次撤销。"
            wrapMode: Text.Wrap
            color: backend.displaySkin.textMuted
            font.pixelSize: 13
        }
        Text {
            Layout.fillWidth: true
            visible: text.length > 0
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: dialog.busy ? "正在本机分析音频…" : !dialog.valid ? "请输入范围内的整数" : dialog.message
            color: backend.displaySkin.accentInk
        }
        RowLayout {
            Layout.topMargin: 4
            MdButton {
                text: "恢复默认"
                flat: true
                enabled: !dialog.busy
                onClicked: { for (const field of [track, threshold, head, tail, minimum]) field.reset() }
            }
            Item { Layout.fillWidth: true }
            MdButton { objectName: "silenceCancel"; text: "取消"; onClicked: dialog.close() }
            MdButton {
                objectName: "silenceAnalyze"
                text: "分析静音"
                primary: true
                visible: !dialog.cuts
                enabled: dialog.count > 0 && !dialog.busy && dialog.valid
                onClicked: {
                    for (const field of [track, threshold, head, tail, minimum]) field.save()
                    dialog.busy = true
                    backend.analyzeSilence(track.value, threshold.value, head.value, tail.value, minimum.value)
                }
            }
            MdButton {
                objectName: "silenceApply"
                text: "应用去静音"
                primary: true
                visible: dialog.cuts > 0
                onClicked: {
                    if (backend.applySilence()) dialog.close()
                    else {
                        dialog.cuts = 0
                        dialog.message = backend.statusText
                    }
                }
            }
        }
    }
}
