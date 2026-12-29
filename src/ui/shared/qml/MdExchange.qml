import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: root
    objectName: "exchangeDialog"
    heading: "导出时间线"
    width: Math.min(640, Overlay.overlay.width - 32)
    height: Math.min(510, Overlay.overlay.height - 32)
    property string format: "otio"
    property bool busy: false
    property string project: ""
    property string sequence: ""
    property bool preRender: false
    property var report: null
    function start(preview) {
        if (busy || backend.projectPath !== project) return
        if (preview) {
            sequence=JSON.parse(backend.sequenceJson).sequenceId
            preRender=false
        }
        if (sequence!==JSON.parse(backend.sequenceJson).sequenceId) {report=null;return}
        let args = {sequenceId:sequence, expectedRevision:preview ? backend.revision : report.revision,
                    format:format, preview:preview, preRender:preview || preRender}
        if (!preview) {
            args.outputDir = backend.exchangeDirectory()
            if (!args.outputDir || project !== backend.projectPath) return
        }
        busy = backend.runWorkspaceTool("exchange",JSON.stringify(args))
        if (!busy) report = {ok:false,message:"请稍后重试"}
    }
    onOpened: { project = backend.projectPath; report = null; preRender=false; checkButton.forceActiveFocus() }
    onClosed: if (busy) backend.cancelWorkspaceTool("exchange")
    Connections {
        target: backend
        function onProjectChanged() { if (root.visible && root.project !== backend.projectPath) root.close() }
        function onWorkspaceToolFinished(tool,output) {
            if (tool !== "exchange") return
            root.busy = false
            root.report = JSON.parse(output)
            if (root.report.ok && root.report.preview) {
                if (root.report.strictBlocked) renderChoice.forceActiveFocus()
                else save.forceActiveFocus()
            }
        }
    }
    contentItem: ColumnLayout {
        spacing: 12
        RowLayout {
            enabled: !root.busy
            Repeater {
                model: ["otio","xmeml","fcpxml"]
                delegate: MdButton {
                    required property string modelData
                    text: ({otio:"达芬奇 OTIO",fcpxml:"FCPXML",xmeml:"Final Cut Pro 7 XML"})[modelData]
                    primary: root.format === modelData
                    onClicked: { root.format = modelData; root.report = null }
                }
            }
        }
        Text {
            Layout.fillWidth: true
            color: backend.displaySkin.text
            wrapMode: Text.WrapAnywhere
            textFormat: Text.PlainText
            text: root.busy ? (root.preRender?"正在预渲染并校验交接文件…":"正在核对原片与时间线…") : !root.report ? "" : !root.report.ok ?
                  "未完成  " + (root.report.message || root.report.errorCode || root.report.code) :
                  "修订 " + root.report.revision + "    " + root.report.trackCount + " 条轨道    " +
                  root.report.clipCount + " 个片段    " + (root.report.timelinePath || "")
        }
        ListView {
            id: warnings
            Layout.fillHeight: true
            Layout.fillWidth: true
            clip: true
            ScrollBar.vertical: ScrollBar {}
            model: (root.report?.features || []).concat(root.report?.warnings || [])
            delegate: Text {
                required property var modelData
                width: warnings.width - 12
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
                color: backend.displaySkin.text
                text: modelData.feature ?
                    (({render:root.preRender?"预渲染":root.report.strictBlocked && modelData.feature.startsWith("变速")?"需预渲染":"仅清单",
                       manifest:"仅清单",editable:"可编辑"})[modelData.status]+"  "+modelData.feature+"   "+modelData.objectId+
                         "   "+modelData.begin+" – "+(modelData.end-1)+" 帧") :
                    (modelData.message || modelData.code) + "  " + modelData.objectId
            }
        }
        RowLayout {
            visible:!!root.report?.preview && !!root.report?.ranges?.length
            enabled:!root.busy
            MdButton {
                id:renderChoice
                text:(root.preRender?"✓ ":"")+"预渲染 "+(root.report?.ranges?.length||0)+" 个区间"
                flat:!root.preRender
                onClicked:root.preRender=!root.preRender
            }
            Text { Layout.fillWidth:true;color:backend.displaySkin.text;wrapMode:Text.Wrap
                text:root.preRender?"合成区间的音画将替换为 ProRes，字幕另存 SRT":
                    root.report?.strictBlocked?"变速与定格需要预渲染":"仅清单项需在目标软件重设" }
        }
        RowLayout {
            MdButton { visible:root.busy; text:"取消"; onClicked:backend.cancelWorkspaceTool("exchange") }
            Item { Layout.fillWidth:true }
            MdButton { id:checkButton; enabled:!root.busy; text:"检查原片"; onClicked:root.start(true) }
            MdButton { id:save; primary:true; text:"选择目录并导出"; enabled:!root.busy && !!root.report?.ok && !!root.report?.preview && (root.preRender || !root.report?.strictBlocked); onClicked:root.start(false) }
        }
    }
}
