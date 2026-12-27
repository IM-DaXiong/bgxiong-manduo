import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

Rectangle {
    id: root
    signal reviewRequested()
    property bool english: false
    property int frames: 0
    property real fps: 25
    property int shots: 0
    readonly property bool active: backend.agentRunActive
    readonly property var current: backend.agentStep
    readonly property string statusText: backend.agentRunStatus
    readonly property bool compact: width < 405
    readonly property bool finished: !backend.agentVisualRun && ["completed","failed","stopped"].includes(statusText)
    readonly property string resultText: statusText === "completed" ?
        (backend.agentBatch ? tr2("本批完成","Batch done") : tr2("剪辑完成","Completed"))
        : statusText === "failed" ? tr2("剪辑失败","Failed") : tr2("已终止","Stopped")
    readonly property bool blocked: backend.agentRunPhase === "unavailable"
    property string dismissed: ""
    function tr2(a,b) { return english ? b : a }
    function seconds(t) {
        return (t.pts * t.timeBase.num / t.timeBase.den).toFixed(2)
    }
    function describe(step) {
        const phase = step.phase
        if (phase === "observe") {
            const src = step.target
            const name = src?.assetVersionId ? backend.assetDisplayName(src.assetVersionId) : ""
            const range = src?.sourceStart && src?.sourceEnd ? "  " + seconds(src.sourceStart) + "–" + seconds(src.sourceEnd) + " s" : ""
            return (name || tr2("查看素材","Inspecting")) + range + (step.note ? " · " + step.note : "")
        }
        if (phase === "preview" && step.ok === false) return tr2("预演未通过","Preview rejected")
        if (phase === "committed" || phase === "preview") {
            const n = step.changes?.length || 0
            const action = phase === "preview" ? tr2("预演","Preview") : tr2("已提交","Committed")
            const item = step.changes?.[step.changeIndex ?? 0]
            const span = item?.after || item?.before
            const label = span ? " · " + item.trackId + "  " + span.begin + "–" + span.end : ""
            if (phase === "committed" && n > 1) {
                const shown = step.shown === undefined ? "" : tr2(" · 展示 "," · Showing ") + step.shown + "/" + step.total
                return tr2("整批已提交","Batch committed") + shown + label
            }
            return action + (n > 1 ? " " + n : "") + label
        }
        return ({ready:tr2("等待选片","Ready"),stopped:tr2("已终止","Stopped"),stopping:tr2("正在终止","Stopping"),
            completed:tr2("剪辑完成","Completed"),failed:tr2("剪辑失败","Failed")})[phase] || tr2("正在剪辑","Editing")
    }
    visible: active || (statusText !== "" && dismissed !== backend.agentRunId)
    height: visible ? 34 : 0
    color: backend.displaySkin.bgRaised
    border.color: backend.displaySkin.border
    border.width: 1
    radius: 6
    component ActionButton: MdButton { flat: true; pixelSize: 12 }
    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 8
        anchors.rightMargin: 4
        spacing: 3
        Rectangle {
            width: 7; height: 7; radius: 4
            color: root.active ? backend.displaySkin.accentFill : backend.displaySkin.textMuted
        }
        Text {
            Layout.fillWidth: true
            Layout.minimumWidth: 30
            textFormat: Text.PlainText
            text: root.blocked ? root.tr2("步骤中断，请核对工程","Check project history")
                : root.finished ? root.resultText + " · " + (root.frames / root.fps).toFixed(2) + " s · " + root.shots + root.tr2(" 镜"," shots")
                : root.describe(root.current.phase ? root.current : backend.agentRecords[0] || {phase:backend.agentRunPhase})
            color: backend.displaySkin.text
            font.pixelSize: 13
            elide: Text.ElideRight
        }
        ActionButton {
            visible: root.active && backend.agentFollowLive && !root.blocked
            text: backend.agentWatching ? root.tr2("暂停跟随","Pause") : root.tr2("恢复跟随","Resume")
            onClicked: backend.pauseAgentFollow(backend.agentWatching)
        }
        ActionButton {
            visible: backend.agentBacklog > 1 && !root.compact
            text: root.tr2("跳过 ","Skip ") + backend.agentBacklog
            onClicked: backend.skipAgentSteps()
        }
        ActionButton {
            visible: !root.compact || !backend.agentFollowLive
            text: backend.agentFollowLive ? root.tr2("实时反馈开","Live on") : root.tr2("实时反馈关","Live off")
            onClicked: backend.setAgentFollowLive(!backend.agentFollowLive)
        }
        ActionButton {
            visible: root.finished && root.frames > 0
            text: root.statusText === "completed" && !backend.agentBatch ? root.tr2("播放粗剪","Play cut") : root.tr2("播放","Play")
            onClicked: { backend.activateMonitor("program"); backend.setPlayhead(0); backend.togglePlay() }
        }
        ActionButton {
            visible: !root.compact || !root.active
            text: root.tr2("修改记录","History")
            onClicked: root.reviewRequested()
        }
        MdButton {
            objectName: "agentStop"
            pixelSize: 12
            text: root.active ? root.tr2("终止","Stop") : root.tr2("关闭","Close")
            onClicked: {
                if (!root.active) { root.dismissed = backend.agentRunId; return }
                backend.pauseAgentFollow(true)
                Qt.callLater(function(){ backend.stopAgentRun() })
            }
        }
    }
}
