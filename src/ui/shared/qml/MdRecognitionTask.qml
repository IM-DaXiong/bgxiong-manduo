import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

// Shared recognition task status & detail component (R3 / D13):
// Used both in the top-right expandable task panel and inside the recognition subpage.
Item {
    id: card
    objectName: "recognitionTaskCard"
    property var task: backend.recognitionTask || ({})
    property bool compact: false

    signal openDetailsRequested()
    signal locateRequested()
    signal undoRequested()
    signal retryRequested()
    signal newTaskRequested()

    readonly property bool active: !!task.active
    readonly property bool committing: !!task.committing
    readonly property bool canStop: !!task.canStop
    readonly property bool canRetry: !!task.canRetry
    readonly property string status: String(task.status || "idle")
    readonly property string stage: String(task.stage || "")
    readonly property bool hasProgress: !!task.hasDeterminateProgress && Number(task.progressTotal || 0) > 0
    readonly property int elapsedSec: Math.max(0, Number(task.elapsedSec || 0))
    readonly property int windowCount: Math.max(0, Number(task.windowCount || 0))
    readonly property int windowIndex: Math.max(0, Number(task.windowIndex || 0))

    function formatElapsed(sec) {
        const s = Math.max(0, Math.floor(sec))
        const m = Math.floor(s / 60)
        const r = s % 60
        return (m > 0 ? (m + " 分 ") : "") + r + " 秒"
    }

    function statusTitle() {
        if (status === "stopping") return "正在停止"
        if (status === "succeeded") return "识别完成"
        if (status === "stopped") return "已停止"
        if (status === "unconfirmed_stop") return "已停止等待"
        if (status === "failed") return "识别未完成"
        if (stage === "mix") return "正在混音"
        if (stage === "recognize") return "正在识别"
        if (stage === "validate") return "正在校验"
        if (stage === "write" || committing) return "正在写入字幕"
        if (stage === "prepare") return "正在准备"
        if (active) return "正在识别字幕"
        return "暂无识别任务"
    }

    function statusColor() {
        if (status === "succeeded") return "#6bd498"
        if (status === "failed") return "#ff7a7a"
        if (status === "unconfirmed_stop") return "#ffb86c"
        if (status === "stopped") return backend.displaySkin.textMuted
        if (active) return backend.displaySkin.accent
        return backend.displaySkin.textMuted
    }

    implicitHeight: inner.implicitHeight + (compact ? 16 : 20)
    implicitWidth: 280

    Rectangle {
        anchors.fill: parent
        radius: 6
        color: backend.displaySkin.bgSunken
        border.color: card.active ? backend.displaySkin.accentFill : backend.displaySkin.border
        border.width: 1

        ColumnLayout {
            id: inner
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: card.compact ? 8 : 10
            spacing: 6

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                BusyIndicator {
                    visible: card.active
                    running: card.active
                    Layout.preferredWidth: 16
                    Layout.preferredHeight: 16
                }
                Rectangle {
                    visible: !card.active && card.status !== "idle"
                    width: 8; height: 8; radius: 4
                    color: card.statusColor()
                    Layout.alignment: Qt.AlignVCenter
                }
                Text {
                    objectName: "recognitionTaskTitle"
                    Layout.fillWidth: true
                    text: card.statusTitle() + (card.windowCount > 1 && card.active ? (" · 第 " + Math.max(1, card.windowIndex) + "/" + card.windowCount + " 窗") : "")
                    textFormat: Text.PlainText
                    color: backend.displaySkin.text
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
                Text {
                    objectName: "recognitionTaskElapsed"
                    visible: card.status !== "idle"
                    text: card.formatElapsed(card.elapsedSec)
                    textFormat: Text.PlainText
                    color: backend.displaySkin.textMuted
                    font.pixelSize: 12
                }
            }

            // Determinate progress bar ONLY when real progress is available (never fake percentages)
            ProgressBar {
                visible: card.active && card.hasProgress
                Layout.fillWidth: true
                from: 0
                to: Math.max(1, Number(card.task.progressTotal || 1))
                value: Math.max(0, Math.min(to, Number(card.task.progressDone || 0)))
            }

            Text {
                visible: String(card.task.summary || "").length > 0
                Layout.fillWidth: true
                text: String(card.task.summary || "")
                textFormat: Text.PlainText
                color: backend.displaySkin.textMuted
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }

            Text {
                objectName: "recognitionTaskMessage"
                visible: String(card.task.message || "").length > 0
                Layout.fillWidth: true
                text: String(card.task.message || "")
                textFormat: Text.PlainText
                color: card.status === "failed" ? "#ff9b9b" : (card.status === "unconfirmed_stop" ? "#ffd08a" : backend.displaySkin.textMuted)
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }

            Flow {
                Layout.fillWidth: true
                spacing: 6
                visible: card.status !== "idle"

                MdButton {
                    objectName: "recognitionTaskStop"
                    visible: card.active
                    enabled: card.canStop
                    pixelSize: 12
                    text: card.status === "stopping" ? "正在停止" : (card.committing ? "正在写入" : "停止")
                    onClicked: backend.stopRecognitionTask(String(card.task.taskId || ""), Number(card.task.attempt || -1))
                }
                MdButton {
                    objectName: "recognitionTaskDetails"
                    visible: card.compact && card.status !== "idle"
                    pixelSize: 12
                    text: "查看详情"
                    onClicked: card.openDetailsRequested()
                }
                MdButton {
                    objectName: "recognitionTaskLocate"
                    visible: card.status === "succeeded"
                    enabled: !!card.task.canLocateAdded
                    pixelSize: 12
                    primary: !card.compact
                    text: "查看字幕"
                    onClicked: card.locateRequested()
                }
                MdButton {
                    objectName: "recognitionTaskUndo"
                    visible: card.status === "succeeded" && !!card.task.canUndo
                    pixelSize: 12
                    text: "撤销本批"
                    onClicked: card.undoRequested()
                }
                MdButton {
                    objectName: "recognitionTaskRetry"
                    visible: card.status === "failed" && card.canRetry
                    pixelSize: 12
                    primary: !card.compact
                    text: "重试失败窗口"
                    onClicked: card.retryRequested()
                }
                MdButton {
                    objectName: "recognitionTaskNew"
                    visible: !card.compact && !card.active && card.status !== "idle"
                    pixelSize: 12
                    text: "新建识别"
                    onClicked: card.newTaskRequested()
                }
            }
        }
    }
}
