import QtQuick
import QtQuick.Window
import QtQml
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

ApplicationWindow {
    id: root
    objectName: "mainWindow"
    MdPythonInstall { id: pythonInstall; parent: Overlay.overlay }
    MdPythonWorkflowConfirm { id: pythonWorkflow; parent: Overlay.overlay }
    Connections {
        target: backend
        function onPythonRequested(request) {
            if (request.kind === "install") pythonInstall.open()
            else { pythonWorkflow.info = request; pythonWorkflow.open() }
        }
        function onPythonDismiss() { pythonInstall.close(); pythonWorkflow.close() }
    }
    MdEditReview {
        id: reviewDialog
        agentActivity: agentBar
        parent: Overlay.overlay
        onLocate: frame => timelineSurface.panTo(frame * timelineSurface.pixelsPerFrame
            - (timelineSurface.width - timelineSurface.nameWidth) * 0.2)
    }
    MdExchange { id: exchangeDialog; parent: Overlay.overlay }
    MdAgentConnectDialog { id: agentConnectDialog; parent: Overlay.overlay }
    MdMulticam { id: multicamDialog; parent: Overlay.overlay }
    MdProjectLibrary { id: projectLibrary }
    // GUI acceptance uses the same action, fields and button as a user.
    function driveAudioForm(request) {
        audioAction.trigger()
        audioSource.text = request.source
        audioOutput.text = request.output
        audioBrief.text = request.brief
        if (audioDialog.visible && audioSubmit.enabled) audioSubmit.clicked()
    }
    MdDialog {
        id: audioDialog
        objectName: "autoAudioDialog"
        heading: "智能配音配乐"
        parent: Overlay.overlay
        initialWidth: 610
        readonly property bool done: audioTask.project.length > 0
        onOpened: {
            if (audioTask.running) audioStop.forceActiveFocus()
            else if (audioSubmit.enabled) audioSubmit.forceActiveFocus()
            else audioSource.forceActiveFocus()
        }
        component AudioPath: TextField {
            Layout.fillWidth: true
            enabled: !audioTask.running
            selectByMouse: true
            color: backend.displaySkin.text
            placeholderTextColor: backend.displaySkin.textMuted
            background: Rectangle { color:backend.displaySkin.bgSunken; radius:3 }
        }
        contentItem: ColumnLayout {
            spacing: 12
            GridLayout {
                columns: 3
                Layout.fillWidth: true
                columnSpacing: 12
                rowSpacing: 12
                Text { text: "原片"; color: backend.displaySkin.text }
                AudioPath { id: audioSource; objectName: "autoAudioSource"; placeholderText:"6 至 60 秒的视频文件" }
                MdButton {
                    text: "选择视频"
                    enabled: !audioTask.running
                    onClicked: {
                        const selected = backend.pickAudioVideo()
                        if (selected) audioSource.text = selected
                    }
                }
                Text { text: "输出"; color: backend.displaySkin.text }
                AudioPath { id: audioOutput; objectName: "autoAudioOutput"; placeholderText:"新的工程和成片目录" }
                MdButton {
                    text: "选择位置"
                    enabled: !audioTask.running
                    onClicked: {
                        const folder = backend.pickAudioDestination()
                        if (folder) audioOutput.text = folder
                    }
                }
                Text { text: "剪辑要求"; color: backend.displaySkin.text; Layout.alignment: Qt.AlignTop }
                ScrollView {
                    Layout.columnSpan: 2
                    Layout.fillWidth: true
                    Layout.preferredHeight: 106
                    TextArea {
                        id: audioBrief
                        objectName: "autoAudioBrief"
                        enabled: !audioTask.running
                        selectByMouse: true
                        wrapMode: TextEdit.Wrap
                        textFormat: TextEdit.PlainText
                        color: backend.displaySkin.text
                        placeholderText: "输入剪辑要求"
                        placeholderTextColor: backend.displaySkin.textMuted
                        background: Rectangle { color: backend.displaySkin.bgSunken; radius: 3 }
                    }
                }
            }
            Text {
                Layout.fillWidth: true
                visible: text.length > 0
                text: audioTask.status
                textFormat: Text.PlainText
                color: backend.displaySkin.text
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                MdButton {
                    id: audioStop
                    visible: audioTask.running
                    text: audioTask.stopping ? "正在停止" : "停止"
                    enabled: !audioTask.stopping
                    onClicked: audioTask.stop()
                }
                MdButton {
                    visible: audioDialog.done
                    text: "播放成片"
                    onClicked: audioTask.viewFilm()
                }
                MdButton {
                    visible: audioDialog.done
                    primary: true
                    text: "打开新工程"
                    onClicked: {
                        if (backend.openProjectPrompt(audioTask.project)) audioDialog.close()
                    }
                }
                MdButton {
                    id: audioSubmit
                    objectName: "autoAudioStart"
                    visible: !audioTask.running
                    primary: !audioDialog.done
                    text: "开始"
                    enabled: !audioTask.running && !!audioSource.text.trim() && !!audioOutput.text.trim() && !!audioBrief.text.trim()
                    onClicked: audioTask.start(audioSource.text, audioOutput.text, audioBrief.text)
                }
            }
        }
    }
    Connections {
        target:backend
        function onRecoveryInspected(original,points) {
            projectLibrary.close()
            restoreDialog.folder=original
            restoreDialog.points=JSON.parse(points)
            restoreDialog.open()
        }
        function onPackageInspected(original,report) {
            packageDialog.folder=original
            packageDialog.report=JSON.parse(report)
            packageDialog.open()
        }
    }
    MdDialog {
        id:restoreDialog
        objectName:"restoreDialog"
        property string folder
        property var points:[]
        heading:"从恢复点另存"
        initialWidth: 580
        contentItem:ColumnLayout {
            spacing:12
            Text {
                Layout.fillWidth:true
                text:restoreDialog.folder
                textFormat:Text.PlainText
                color:backend.displaySkin.textMuted
                elide:Text.ElideMiddle
            }
            Text { visible:!restoreDialog.points.length; color:backend.displaySkin.text; text:"该目录没有恢复点" }
            ListView {
                id:pointList
                Layout.fillWidth:true
                Layout.preferredHeight:Math.min(260,contentHeight)
                clip:true
                model:restoreDialog.points
                delegate:RowLayout {
                    required property var modelData
                    readonly property string stamp:modelData.id
                    width:pointList.width-12
                    height:46
                    Text {
                        text:Qt.formatDateTime(new Date(Date.UTC(+stamp.slice(1,5),+stamp.slice(5,7)-1,
                             +stamp.slice(7,9),+stamp.slice(9,11),+stamp.slice(11,13),+stamp.slice(13,15))),"yyyy-MM-dd hh:mm:ss")
                        color:backend.displaySkin.text
                    }
                    Text {
                        Layout.fillWidth:true
                        text:modelData.valid?modelData.name+" · 修订 "+modelData.revision:"无法读取"
                        textFormat:Text.PlainText
                        color:backend.displaySkin.textMuted
                        elide:Text.ElideRight
                    }
                    MdButton {
                        text:"恢复到新目录"
                        enabled:modelData.valid && !backend.copyingProject
                        onClicked:{
                            backend.recoverFrom(restoreDialog.folder,modelData.id)
                            if (backend.copyingProject) restoreDialog.close()
                        }
                    }
                }
                ScrollBar.vertical:ScrollBar {}
            }
            MdButton { text:"关闭"; Layout.alignment:Qt.AlignRight; onClicked:restoreDialog.close() }
        }
    }
    MdDialog {
        id:packageDialog
        objectName:"packageDialog"
        property string folder
        property var report:({})
        heading:report.mode==="used"?"仅打包当前序列已用原件":"打包全部原件"
        initialWidth: 530
        onOpened:if (publish.enabled) publish.forceActiveFocus()
        contentItem:ColumnLayout {
            spacing:14
            Text {
                Layout.fillWidth:true
                textFormat:Text.PlainText
                color:backend.displaySkin.text
                wrapMode:Text.WrapAnywhere
                maximumLineCount:5
                elide:Text.ElideRight
                text:packageDialog.report.mode==="used"?
                    "序列 "+(packageDialog.report.sequenceName || packageDialog.report.sequenceId)+
                    " 及其嵌套内容，共 "+packageDialog.report.uniqueFiles+" 个原件。\n副本不含 "+
                    packageDialog.report.omittedAssets+" 项未用素材及撤销历史。":
                    "全部序列及撤销历史，共 "+(packageDialog.report.uniqueFiles||0)+" 个原件。"
            }
            ScrollView {
                Layout.fillWidth:true
                visible:detail.text.length>0
                Layout.preferredHeight:Math.min(220,detail.implicitHeight)
                TextArea {
                    id:detail
                    readOnly:true
                    selectByMouse:true
                    color:backend.displaySkin.text
                    wrapMode:TextEdit.Wrap
                    text:[packageDialog.report.message||"",
                        packageDialog.report.missingFonts?.length?"本机缺少字体 "+packageDialog.report.missingFonts.join("、"):""].filter(Boolean).join("\n")
                }
            }
            RowLayout {
                Layout.alignment:Qt.AlignRight
                MdButton {text:"取消";onClicked:packageDialog.close()}
                MdButton {
                    id:publish
                    text:"选择保存位置"
                    primary:true
                    enabled:!!packageDialog.report.ok && !backend.copyingProject
                    onClicked:{
                        const r=packageDialog.report
                        packageDialog.close()
                        backend.publishPackage(packageDialog.folder,r.sequenceId,r.revision)
                    }
                }
            }
        }
    }
    MdMotionProject { id: motion; initialWidth: 700 }
    // R3 / D10 / D11: Single persistent caption workspace host (manages BOTH edit & recognize subpages).
    property string captionViewMode: "manage" // "manage" | "recognize"
    property bool captionWinPositioned: false
    property real captionDockOverrideWidth: 0
    Item {
        id: captionWorkspaceHost
        objectName: "captionWorkspaceHost"
        parent: root.captionManagerDetached ? captionWinFrame.contentItem : dockedCaptionContent
        anchors.fill: parent
        visible: root.captionManagerOpen && !!backend.projectPath

        MdCaptionManager {
            id: captionMgr
            anchors.fill: parent
            visible: root.captionViewMode === "manage"
            detached: root.captionManagerDetached
            showEmbeddedHeader: false
            onOpenRecognizeRequested: root.openCaptionRecognize(false)
            onCloseRequested: root.closeCaptionManager()
            onPopoutRequested: detach => root.setCaptionDetached(detach)
        }
        MdCaptions {
            id: captionRecognizePage
            anchors.fill: parent
            visible: root.captionViewMode === "recognize"
            onBackRequested: {
                captionRecognizePage.closePopups()
                root.captionViewMode = "manage"
            }
            onLocateRequested: {
                if (backend.locateRecognitionResult()) {
                    root.openCaptionManager(backend.activeCaptionId, false)
                }
            }
            onUndoRequested: {
                if (backend.canUndoLastRecognition()) backend.undo()
            }
        }
    }
    function syncCaptionForeground() {
        const winActive = root.captionManagerDetached ? (captionManagerWin.visible && captionManagerWin.active) : true
        backend.setCaptionWorkspaceForeground(root.captionManagerOpen && root.captionViewMode === "recognize" && winActive)
    }
    onCaptionManagerOpenChanged: syncCaptionForeground()
    onCaptionViewModeChanged: syncCaptionForeground()
    onCaptionManagerDetachedChanged: syncCaptionForeground()
    MdDialog {
        id: syncDialog
        objectName: "firstSyncDialog"
        property string canvasName
        heading: "同步画布"
        initialWidth: 460
        onOpened: syncOk.forceActiveFocus()
        onClosed: backend.answerSync(false)
        ColumnLayout {
            width: syncDialog.availableWidth
            spacing: 20
            Text {
                Layout.fillWidth: true
                text: "是否同步「" + syncDialog.canvasName + "」的画布内容？"
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                maximumLineCount: 4
                elide: Text.ElideRight
                color: backend.displaySkin.text
            }
            RowLayout {
                Layout.alignment: Qt.AlignHCenter
                MdButton { text: "取消"; onClicked: syncDialog.close() }
                MdButton {
                    id: syncOk
                    text: "确定"
                    primary: true
                    onClicked: { backend.answerSync(true); syncDialog.close() }
                }
            }
        }
    }
    MdDialog {
        id: renderDialog
        objectName: "renderDialog"
        heading: "导出"
        initialWidth: 650
        property string codec: "h264"
        property var supported: []
        property bool probing: false
        Connections {
            target:backend
            function onDeliveryCodecsReady(codecs) {
                renderDialog.supported=codecs
                renderDialog.probing=false
            }
        }
        readonly property string format: codec==="prores"?"mov":codec==="h264" || codec==="hevc"?"mp4":codec
        readonly property bool movie: format==="mp4" || format==="mov"
        property var presets: ({})
        property var sequence: ({})
        property bool marked: false
        property string warnings: ""
        property string deliveryMessage: ""
        property int sizeOption: 0
        property int channels: 0
        property int rate: 0
        property bool burn: true
        readonly property bool valid: (format==="wav" || sizeOption!==5 ||
            (outW.acceptableInput && outH.acceptableInput && !(Number(outW.text)%2 || Number(outH.text)%2))) &&
            (!movie || !outFps.text || (outFps.acceptableInput && frameRate()>=1 && frameRate()<=120)) &&
            (format!=="mp4" || !bitrate.text || bitrate.acceptableInput)
        function frameRate() {
            const parts=outFps.text.split("/")
            return Number(parts[0])/Number(parts[1]||1)
        }
        function preset(name) {
            const p=presets[name]
            if (!p) return
            presetName.text=name
            codec=p.codec;sizeOption=p.sizeOption;channels=p.channels;rate=p.rate;burn=p.burn
            outW.text=p.width;outH.text=p.height;outFps.text=p.fps;bitrate.text=p.kbps
        }
        function savePreset(remove) {
            const value=remove?{}:{codec:codec,sizeOption:sizeOption,channels:channels,rate:rate,burn:burn,
                width:outW.text,height:outH.text,fps:outFps.text,kbps:bitrate.text}
            if (backend.setDeliveryPreset(presetName.text,value)) {
                presets=backend.deliveryPresets()
                if (remove) presetName.clear()
            }
        }
        component DeliveryField: TextField {
            Layout.preferredWidth:84
            selectByMouse:true
            color:backend.displaySkin.text
            placeholderTextColor:backend.displaySkin.textMuted
            background:Rectangle {color:backend.displaySkin.bgSunken;radius:3}
        }
        function settings() {
            const s={}
            if (format!=="wav") {
                s.captions=burn
                if (sizeOption>0) {
                    const sizes=[[0,0],[1280,720],[1920,1080],[720,1280],[1080,1920]]
                    s.width=sizeOption===5?Number(outW.text):sizes[sizeOption][0]
                    s.height=sizeOption===5?Number(outH.text):sizes[sizeOption][1]
                }
            }
            if (format!=="png") { if (rate) s.rate=rate;if (channels) s.channels=channels }
            if (movie) {
                s.codec=codec
                if (outFps.text) {
                    if (outFps.text.includes(".")) {
                        const decimal=outFps.text.split(".")
                        s.fps=Number(decimal.join(""))
                        s.fpsDen=Math.pow(10,decimal[1].length)
                    } else {
                        const parts=outFps.text.split("/")
                        s.fps=Number(parts[0]);s.fpsDen=Number(parts[1]||1)
                    }
                }
                if (format==="mp4") s.kbps=Number(bitrate.text)||0
            }
            return s
        }
        onOpened: {
            deliveryMessage=""
            warnings=""
            sequence=JSON.parse(backend.sequenceJson||"{}")
            presets=backend.deliveryPresets()
            if (!probing) { probing=true; backend.probeDeliveryCodecs() }
            if (!outW.text) outW.text=String(sequence.width||1920)
            if (!outH.text) outH.text=String(sequence.height||1080)
            addJob.forceActiveFocus()
            Qt.callLater(()=>{if (visible) warnings=backend.renderWarnings()})
        }
        contentItem: ColumnLayout {
            spacing: 10
            RowLayout {
                Repeater {
                    model: ["h264","hevc","prores","wav","png"]
                    MdButton {
                        required property string modelData
                        text: ({h264:"MP4 · H.264",hevc:"MP4 · H.265",prores:"MOV · ProRes 422",wav:"WAV",png:"PNG · 当前帧"})[modelData]
                        flat: modelData!==renderDialog.codec
                        enabled:modelData==="wav" || modelData==="png" || renderDialog.supported.includes(modelData)
                        onClicked: renderDialog.codec=modelData
                    }
                }
            }
            RowLayout {
                visible: renderDialog.format!=="png"
                MdButton { text: "全片"; flat: renderDialog.marked; onClicked: renderDialog.marked=false }
                MdButton {
                    text: "时间线入出点"
                    flat: !renderDialog.marked
                    enabled: backend.programOut>backend.programIn
                    onClicked: renderDialog.marked=true
                }
                Text {
                    color: backend.displaySkin.text
                    text: renderDialog.marked?backend.programIn+" – "+(backend.programOut-1)+" 帧":""
                }
            }
            RowLayout {
                visible:renderDialog.format!=="wav"
                Repeater {
                    model:["工程画幅","横 720p","横 1080p","竖 720p","竖 1080p","自定义"]
                    MdButton {
                        required property int index
                        required property string modelData
                        text:modelData;flat:renderDialog.sizeOption!==index
                        onClicked:renderDialog.sizeOption=index
                    }
                }
            }
            RowLayout {
                visible:renderDialog.format!=="wav" && renderDialog.sizeOption===5
                DeliveryField {id:outW;objectName:"outputWidth";placeholderText:"宽";validator:IntValidator {bottom:16;top:8192}}
                Text {text:"×";color:backend.displaySkin.text}
                DeliveryField {id:outH;objectName:"outputHeight";placeholderText:"高";validator:IntValidator {bottom:16;top:8192}}
                Repeater {
                    model:["16:9","9:16","1:1","4:3"]
                    MdButton {
                        required property string modelData
                        text:modelData
                        enabled:outW.acceptableInput && outH.acceptableInput
                        onClicked:{
                            const a=modelData.split(":").map(Number)
                            const units=Math.round(Math.max(Number(outW.text),Number(outH.text))/Math.max(...a)/2)*2
                            outW.text=String(units*a[0]);outH.text=String(units*a[1])
                        }
                    }
                }
                Text {visible:!renderDialog.valid;text:"请检查尺寸和帧率";color:backend.displaySkin.text}
            }
            RowLayout {
                visible:renderDialog.movie
                Text {text:"帧率";color:backend.displaySkin.text}
                DeliveryField {
                    id:outFps;objectName:"outputFps"
                    Layout.preferredWidth:120
                    placeholderText:"工程帧率"
                    validator:RegularExpressionValidator {regularExpression:/([1-9]\d{0,2}(\.\d{1,5})?|[1-9]\d{0,7}\/(100000|[1-9]\d{0,4}))/}
                }
                MdButton {text:"跟随工程";flat:!outFps.text;onClicked:outFps.clear()}
                MdButton {text:"29.97";flat:outFps.text!=="30000/1001";onClicked:outFps.text="30000/1001"}
                Text { text:"kbps"; color:backend.displaySkin.text;visible:renderDialog.format==="mp4" }
                DeliveryField {
                    id:bitrate
                    visible:renderDialog.format==="mp4"
                    placeholderText:"自动"
                    validator:IntValidator {bottom:1;top:200000}
                }
                Text { text:renderDialog.codec==="prores"?"PCM":"AAC";color:backend.displaySkin.textMuted }
                Text {
                    visible:renderDialog.format==="mp4" && !bitrate.text
                    text:"同规格随区间内使用最长的视频，其他自动"
                    color:backend.displaySkin.textMuted
                    Layout.fillWidth:true
                    wrapMode:Text.Wrap
                }
            }
            RowLayout {
                visible:renderDialog.format!=="png"
                Repeater {
                    model:[0,44100,48000]
                    MdButton {
                        required property int modelData
                        text:modelData?(modelData/1000)+" kHz":"工程采样率";flat:renderDialog.rate!==modelData
                        onClicked:renderDialog.rate=modelData
                    }
                }
                MdButton {text:"工程声道";flat:renderDialog.channels!==0;onClicked:renderDialog.channels=0}
                MdButton {text:"单声道";flat:renderDialog.channels!==1;onClicked:renderDialog.channels=1}
                MdButton {text:"立体声";flat:renderDialog.channels!==2;onClicked:renderDialog.channels=2}
            }
            RowLayout {
                visible:renderDialog.format!=="wav"
                MdButton {text:renderDialog.burn?"烧录可见文字":"不烧录文字";flat:!renderDialog.burn;onClicked:renderDialog.burn=!renderDialog.burn}
                Text {
                    color:backend.displaySkin.textMuted
                    text:"工程  "+(renderDialog.sequence.width||0)+" × "+(renderDialog.sequence.height||0)+"    "+
                        (renderDialog.sequence.frameRate?.num / renderDialog.sequence.frameRate?.den).toFixed(3)+" fps"
                }
            }
            RowLayout {
                MdButton {
                    text:"预设 ▾";enabled:Object.keys(renderDialog.presets).length>0
                    onClicked:presetMenu.popup()
                    MdMenu {
                        id:presetMenu
                        Instantiator {
                            model:Object.keys(renderDialog.presets)
                            delegate:MenuItem {required property string modelData;text:modelData;onTriggered:renderDialog.preset(modelData)}
                            onObjectAdded:function(i,o){presetMenu.insertItem(i,o)}
                            onObjectRemoved:function(i,o){presetMenu.removeItem(o)}
                        }
                    }
                }
                DeliveryField {id:presetName;objectName:"deliveryName";placeholderText:"预设名称";maximumLength:48;Layout.fillWidth:true}
                MdButton {
                    text:Object.keys(renderDialog.presets).includes(presetName.text.trim())?"更新预设":"保存预设"
                    enabled:renderDialog.valid && !!presetName.text.trim()
                    onClicked:renderDialog.savePreset(false)
                }
                MdButton {
                    text:"移除预设"
                    enabled:Object.keys(renderDialog.presets).includes(presetName.text.trim())
                    onClicked:renderDialog.savePreset(true)
                }
            }
            Text {
                Layout.fillWidth:true;wrapMode:Text.Wrap
                visible:text.length>0
                textFormat:Text.PlainText
                color:backend.displaySkin.text
                text:renderDialog.probing?"正在检查编码器…":renderDialog.movie && !renderDialog.supported.includes(renderDialog.codec)?
                     "当前编码不可用，请更换编码或检查驱动":renderDialog.warnings
            }
            ListView {
                clip: true
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(140,contentHeight)
                model: backend.exportJobs
                delegate: RowLayout {
                    required property var modelData
                    width: ListView.view.width
                    height: 36
                    Text {
                        text: modelData.file+" · r"+modelData.revision
                        color: backend.displaySkin.text
                        elide: Text.ElideMiddle
                        Layout.fillWidth: true
                    }
                    Text {
                        color: backend.displaySkin.textMuted
                        text: ({queued:"排队中",running:modelData.percent+"%",failed:modelData.error||"失败",done:"完成",canceled:"已取消"})[modelData.state]
                    }
                    MdButton {
                        text: modelData.state==="done"?"打开目录":modelData.state==="running"||modelData.state==="queued"?"取消":"重试"
                        onClicked: backend.manageExport(modelData.id,modelData.state==="done"?"folder":modelData.state==="running"||modelData.state==="queued"?"cancel":"retry")
                    }
                }
            }
            RowLayout {
                Text {
                    Layout.fillWidth:true
                    color:backend.displaySkin.textMuted
                    elide:Text.ElideRight
                    text:renderDialog.deliveryMessage
                    textFormat:Text.PlainText
                }
                MdButton {
                    id: addJob
                    text: "选择位置并导出"
                    enabled: (!renderDialog.marked || renderDialog.format==="png" || backend.programOut>backend.programIn) &&
                             renderDialog.valid && (!renderDialog.movie || (!renderDialog.probing && renderDialog.supported.includes(renderDialog.codec)))
                    onClicked: {
                        let before=backend.statusText
                        let started=backend.exportMediaPrompt(renderDialog.format,renderDialog.marked,renderDialog.settings())
                        renderDialog.deliveryMessage=!started && backend.statusText!==before ? backend.statusText : ""
                    }
                }
            }
        }
    }
    width: 1440
    height: 900
    visibility: Window.Windowed
    flags: Qt.Window | Qt.FramelessWindowHint | Qt.WindowSystemMenuHint | Qt.WindowMinimizeButtonHint | Qt.WindowMaximizeButtonHint | Qt.WindowCloseButtonHint
    title: "漫朵剪辑台 — " + (backend.projectName || "未打开")
    color: backend.displaySkin.bg
    palette.window: backend.displaySkin.bgRaised
    palette.windowText: backend.displaySkin.text
    palette.base: backend.displaySkin.bgSunken
    palette.text: backend.displaySkin.text
    palette.button: backend.displaySkin.button
    palette.buttonText: backend.displaySkin.text
    palette.highlight: backend.displaySkin.accentFill
    palette.highlightedText: backend.displaySkin.accentText
    palette.toolTipBase: backend.displaySkin.bgRaised
    palette.toolTipText: backend.displaySkin.text
    font.family: "Segoe UI"
    font.pixelSize: 14
    property bool isMaximized: visibility === Window.Maximized
    property bool isFullScreen: visibility === Window.FullScreen
    property rect lastNormalRect: Qt.rect(100, 100, 1440, 900)
    property var fullscreenSnapshot: null
    function captureNormalRect() {
        if (visibility === Window.Windowed && visible && !closePhase && !fullscreenSnapshot && width > 0 && height > 0) {
            lastNormalRect = Qt.rect(x, y, width, height)
        }
    }
    onXChanged: captureNormalRect()
    onYChanged: captureNormalRect()
    onWidthChanged: {
        captureNormalRect()
        if (keysDialog.visible) keysDialog.clampToWindow(false)
    }
    onHeightChanged: {
        captureNormalRect()
        if (keysDialog.visible) keysDialog.clampToWindow(false)
    }
    onVisibilityChanged: function(visibility) {
        if (visibility === Window.Windowed && !fullscreenSnapshot) captureNormalRect()
    }
    function toggleMaximized() {
        if (root.isFullScreen) { root.exitFullscreen(); return }
        if (root.visibility === Window.Maximized) root.showNormal()
        else root.showMaximized()
    }
    function enterFullscreen() {
        if (root.isFullScreen) return
        const wasMax = root.visibility === Window.Maximized
        const snapRect = wasMax ? lastNormalRect : Qt.rect(root.x, root.y, root.width, root.height)
        fullscreenSnapshot = {
            wasMaximized: wasMax,
            x: snapRect.x,
            y: snapRect.y,
            width: Math.max(400, snapRect.width),
            height: Math.max(300, snapRect.height),
            screenName: root.screen ? root.screen.name : ""
        }
        root.showFullScreen()
    }
    function exitFullscreen() {
        if (!root.isFullScreen) return
        const snap = fullscreenSnapshot
        fullscreenSnapshot = null
        if (snap && snap.wasMaximized) {
            root.showMaximized()
            return
        }
        root.showNormal()
        if (snap) {
            let nx = snap.x, ny = snap.y, nw = snap.width, nh = snap.height
            const scr = root.screen
            if (scr) {
                const vx = scr.virtualX, vy = scr.virtualY, vw = scr.width, vh = scr.height
                const visibleX = nx < vx + vw - 60 && nx + nw > vx + 60
                const visibleY = ny < vy + vh - 60 && ny + nh > vy + 40
                if (!visibleX || !visibleY) {
                    nw = Math.min(nw, vw)
                    nh = Math.min(nh, vh)
                    nx = vx + Math.max(0, Math.round((vw - nw) / 2))
                    ny = vy + Math.max(0, Math.round((vh - nh) / 2))
                }
            }
            root.x = nx
            root.y = ny
            root.width = nw
            root.height = nh
        }
    }
    function toggleFullscreen() {
        if (root.isFullScreen) root.exitFullscreen()
        else root.enterFullscreen()
    }
    Connections {
        target: backend
        function onToggleFullscreenRequested() {
            if (!root.active && !root.isFullScreen) return
            if (keysDialog.visible || sequencesDialog.visible || canvasDialog.visible || mixer.visible || soundRoutes.visible || assetInfoDialog.visible) return
            root.toggleFullscreen()
        }
    }

    property alias tooltipLayer: tooltipLayer
    property bool tooltipMotion: {
        void active
        return backend.uiAnimationsEnabled()
    }
    Item {
        id: tooltipLayer
        anchors.fill: parent
        z: 10000
        property Item owner
    }

    property string pasteArea: ""
    Connections {
        target: timelineSurface
        function onPasteTargetChangedByClick() {
            root.pasteArea = "timeline"
        }
        function onPasteTargetReset() {
            root.pasteArea = ""
        }
    }
    readonly property bool shortcutOk: {
        var it = activeFocusItem
        return !(it && (it.inputMethodComposing || it instanceof TextInput || it instanceof TextEdit || it instanceof TextField || it instanceof TextArea))
    }

    function tc(frame) {
        var fps = Math.max(1, Math.round(backend.sourceFps))
        var f = Math.max(0, Math.floor(frame))
        var ff = f % fps
        var tot = Math.floor(f / fps)
        var ss = tot % 60
        var mm = Math.floor(tot / 60) % 60
        var hh = Math.floor(tot / 3600)
        function p(n) { return (n < 10 ? "0" : "") + n }
        return p(hh) + ":" + p(mm) + ":" + p(ss) + ":" + p(ff)
    }

    Rectangle {
        id: workspaceFrame
        objectName: "workspaceFrame"
        anchors.fill: parent
        z: 10
        color: "transparent"
        border.width: projectDrop.containsDrag ? 3 : 1
        border.color: projectDrop.containsDrag ? backend.displaySkin.accentFill : backend.displaySkin.windowFrame
    }

    DropArea {
        id: projectDrop
        objectName: "projectDrop"
        anchors.fill: parent
        z: 9000
        keys: ["text/uri-list"]
        function directory(event) {
            if (!event.hasUrls || event.urls.length !== 1 || !(event.supportedActions & Qt.CopyAction)) return ""
            return backend.droppedProjectDirectory(event.urls[0])
        }
        onEntered: function(event) {
            // Let the bin and the timeline handle ordinary media drops.
            if (directory(event)) event.accept(Qt.CopyAction)
            else event.accepted = false
        }
        onDropped: function(event) {
            const path = directory(event)
            if (!path) { event.accepted = false; return }
            event.accept(Qt.CopyAction)
            Qt.callLater(function() {
                timelineSurface.flushPendingEdit()
                backend.openProjectPrompt(path)
            })
        }
    }

    readonly property var actionBindings: {
        const bindings = {}
        for (const action of JSON.parse(backend.actionsJson).actions)
            bindings[action.id] = action.sequences
        return bindings
    }
    Instantiator {
        // Keep one application shortcut alive for each command when bindings change.
        model: []
        Component.onCompleted: model = JSON.parse(backend.actionsJson).actions
        Shortcut {
            required property var modelData
            objectName: "shortcut."+modelData.id
            readonly property bool fullscreenToggle: modelData.id==="window.toggleFullscreen"
            context: fullscreenToggle ? Qt.WindowShortcut : Qt.ApplicationShortcut
            readonly property bool deletion: modelData.id==="edit.delete" || modelData.id==="edit.rippleDelete"
            readonly property bool directional: modelData.id==="edit.selectForward" || modelData.id==="edit.selectBackward"
            readonly property bool fitViewer: modelData.id==="preview.fit"
            enabled: (!fullscreenToggle || (root.active && !timelineSurface.clipCaptured &&
                     !timelineSurface.pendingClipEdit && !assetBin.draggingAsset && !sourceView.draggingSource &&
                     !root.Overlay.overlay.visible)) &&
                     (!fitViewer || !root.Overlay.overlay.visible) &&
                     (!directional || (!root.Overlay.overlay.visible && !timelineSurface.clipCaptured &&
                     !timelineSurface.pendingClipEdit && !assetBin.draggingAsset && !sourceView.draggingSource)) &&
                     (!deletion || (
                        (modelData.id==="edit.delete" && timelineSurface.canDeleteFocusedNote) ||
                        (modelData.id==="edit.delete" && backend.editTargetKind==="caption" && backend.selectedCaptionIds.length>0 &&
                            !root.Overlay.overlay.visible && !timelineSurface.clipCaptured && !timelineSurface.pendingClipEdit && !assetBin.draggingAsset && !sourceView.draggingSource) ||
                        (backend.editTargetKind==="clip" && !!backend.selectedClipId &&
                            !root.Overlay.overlay.visible && !timelineSurface.clipCaptured && !timelineSurface.pendingClipEdit && !assetBin.draggingAsset))) &&
                     (!ripple || (backend.activeMonitor==="program" && !root.Overlay.overlay.visible &&
                     !timelineSurface.clipCaptured && !timelineSurface.pendingClipEdit &&
                     !assetBin.draggingAsset && !sourceView.draggingSource)) && root.shortcutOk && !soundRoutes.visible && !mixer.visible && !sequencesDialog.visible && !canvasDialog.visible && !keysDialog.visible && !assetInfoDialog.visible
            readonly property bool ripple: modelData.id==="edit.timeline.leftRipple" || modelData.id==="edit.timeline.rightRipple"
            autoRepeat: !fullscreenToggle && !fitViewer && !ripple && !deletion && !directional && modelData.id !== "edit.paste"
            sequences: root.actionBindings[modelData.id] || []
            onActivated: {
                if (modelData.id === "edit.delete" && timelineSurface.canDeleteFocusedNote) {
                    if (!root.Overlay.overlay.visible) timelineSurface.deleteFocusedNote()
                    return
                }
                if (modelData.id !== "edit.paste" || !root.pasteArea) {
                    backend.invokeAction(modelData.id)
                    return
                }
                if (root.Overlay.overlay.visible || timelineSurface.clipCaptured ||
                    timelineSurface.pendingClipEdit || assetBin.draggingAsset || sourceView.draggingSource) return
                backend.pasteImage(root.pasteArea === "timeline", timelineSurface.pasteTrack)
            }
            onActivatedAmbiguously: console.warn("快捷键冲突",modelData.id)
        }
    }

    property real splitRatio: Number(backend.layoutValue("splitRatio", 0.5))
    property real binRatio: Number(backend.layoutValue("binRatio", 0.21))
    property bool captionManagerOpen: false
    property bool captionManagerDetached: false
    readonly property bool captionDockedActive: captionManagerOpen && !captionManagerDetached && !!backend.projectPath
    readonly property bool narrowDockStack: captionDockedActive && workArea.width < 826
    function effectiveBinRatio(availW, fallbackRatio) {
        if (!captionDockedActive || availW <= 0) return fallbackRatio
        const desired = captionDockOverrideWidth > 0 ? captionDockOverrideWidth : Math.min(420, Math.max(320, Math.round(availW * 0.30)))
        const clamped = Math.max(260, Math.min(availW - 500, desired))
        return Math.max(0.18, Math.min(0.55, clamped / Math.max(1, availW)))
    }
    function ensureCaptionWinOnScreen() {
        const scr = captionManagerWin.screen || root.screen
        if (!scr) return
        const vx = scr.virtualX, vy = scr.virtualY
        const vw = scr.desktopAvailableWidth || scr.width
        const vh = scr.desktopAvailableHeight || scr.height
        if (!captionWinPositioned) {
            const w = Math.min(480, Math.max(320, vw - 16))
            const h = Math.min(540, Math.max(360, vh - 16))
            captionManagerWin.width = Math.round(w)
            captionManagerWin.height = Math.round(h)
            captionManagerWin.x = Math.round(vx + (vw - w) / 2)
            captionManagerWin.y = Math.round(vy + (vh - h) / 2)
            captionWinPositioned = true
            return
        }
        const cw = Math.min(captionManagerWin.width, Math.max(320, vw - 16))
        const ch = Math.min(captionManagerWin.height, Math.max(360, vh - 16))
        captionManagerWin.width = Math.round(cw)
        captionManagerWin.height = Math.round(ch)
        captionManagerWin.x = Math.round(Math.max(vx + 8, Math.min(vx + vw - cw - 8, captionManagerWin.x)))
        captionManagerWin.y = Math.round(Math.max(vy + 8, Math.min(vy + vh - ch - 8, captionManagerWin.y)))
    }
    function flushCaptionBeforeTransition() {
        captionMgr.closePopups()
        captionRecognizePage.closePopups()
        if (typeof Qt !== "undefined" && Qt.inputMethod) Qt.inputMethod.commit()
        return captionMgr.flushPending()
    }
    function wakeDetachedCaptionWindow() {
        ensureCaptionWinOnScreen()
        if (captionManagerWin.visibility === Window.Minimized) captionManagerWin.showNormal()
        else captionManagerWin.show()
        captionManagerWin.raise()
        captionManagerWin.requestActivate()
    }
    function setCaptionDetached(detach) {
        if (detach === captionManagerDetached) return
        if (!flushCaptionBeforeTransition()) return
        captionManagerDetached = detach
        if (detach) {
            wakeDetachedCaptionWindow()
        } else {
            captionManagerWin.hide()
        }
        syncCaptionForeground()
    }
    function closeCaptionManager() {
        if (!flushCaptionBeforeTransition()) return
        captionManagerOpen = false
        if (captionManagerWin.visible) captionManagerWin.hide()
        syncCaptionForeground()
    }
    function openCaptionManager(cueId, focusBody) {
        if (!backend.projectPath) return
        captionManagerOpen = true
        captionViewMode = "manage"
        if (captionManagerDetached) wakeDetachedCaptionWindow()
        captionMgr.openCue(cueId || "", !!focusBody)
        syncCaptionForeground()
    }
    function openCaptionRecognize(focusTask) {
        if (!backend.projectPath) return
        if (!flushCaptionBeforeTransition()) return
        captionManagerOpen = true
        captionViewMode = "recognize"
        if (captionManagerDetached) wakeDetachedCaptionWindow()
        captionRecognizePage.prepareDraft(!focusTask)
        syncCaptionForeground()
    }
    property bool episodeContextOpen: false
    property bool shotReviewOpen: false
    property bool tallMediaPool: Boolean(backend.layoutValue("tallMediaPool", false))
    property real tallBinRatio: Number(backend.layoutValue("tallBinRatio", 0.21))
    property real tallTimelineRatio: Number(backend.layoutValue("tallTimelineRatio", 0.5556))
    property real activeTimelineRatio: tallMediaPool ? tallTimelineRatio : previewTimelineRatio
    readonly property int headerHeight: 46
    property real previewTimelineRatio: Number(backend.layoutValue("previewTimelineRatio", 0.5556))

    ColumnLayout {
        id: rootLayout
        anchors.fill: parent
        spacing: 0

        Rectangle {
            id: workspaceHeader
            objectName: "workspaceHeader"
            Layout.fillWidth: true
            Layout.preferredHeight: root.headerHeight
            color: backend.displaySkin.bgRaised
            Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom; height: 1; color: backend.displaySkin.border }

            MouseArea {
                id: headerDrag
                objectName: "headerDrag"
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton
                onPressed: if (!root.isFullScreen) root.startSystemMove()
                onDoubleClicked: root.isFullScreen ? root.exitFullscreen() : root.toggleMaximized()
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: windowControls.width + 16
                spacing: 8
                z: 1
                clip: true

                Row {
                    id: headerBrand
                    objectName: "headerBrand"
                    spacing: 6
                    height: parent.height
                    Item {
                        width: 31; height: 29
                        anchors.verticalCenter: parent.verticalCenter
                        Image {
                            objectName: "manduoBrandIcon"
                            anchors.centerIn: parent
                            width: 28; height: 28
                            fillMode: Image.PreserveAspectFit
                            readonly property real pixels: 28 * Screen.devicePixelRatio
                            source: "qrc:/manduo-" + (pixels <= 28 ? 28 : pixels <= 40 ? 40 :
                                    pixels <= 48 ? 48 : pixels <= 64 ? 64 : 96) + ".png"
                        }
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: "Manduo"
                        color: backend.displaySkin.text
                        font.pixelSize: 18
                        font.bold: true
                    }
                }

                Rectangle { width: 1; height: 22; color: backend.displaySkin.border }

                Text {
                    id: projectCrumb
                    Layout.maximumWidth: Math.max(110, Math.min(310, root.width * 0.22))
                    elide: Text.ElideMiddle
                    text: "工程 ▾  /  " + backend.projectName
                    color: backend.displaySkin.textMuted
                    font.pixelSize: 14
                    MouseArea {
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: projectMenu.open()
                    }
                    MdMenu {
                        id: projectMenu
                        y: projectCrumb.height
                        width: 280
                        property var points: []
                        onAboutToShow: { backend.refreshRecentProjects(); points = backend.recoveryPoints() }
                        Action { text: "新建工程"; onTriggered: projectFormat.open() }
                        Action {
                            id: audioAction
                            text: audioTask.running ? "智能配音配乐 · 运行中" : "智能配音配乐…"
                            onTriggered: audioDialog.open()
                        }
                        Action { text: "更改帧率并另存"; enabled: !backend.canvasBusy && backend.projectPath.length>0; onTriggered: rateDialog.open() }
                        Action { text: "打开工程"; onTriggered: backend.openProjectPrompt("") }
                        Action { text: "项目管理"; onTriggered: projectLibrary.open() }
                        Action { text: "导入目录…"; enabled: !backend.importing && !backend.canvasBusy; onTriggered: backend.importDirectoryPrompt() }
                        Action { text: "修改记录…"; enabled: backend.projectPath.length > 0; onTriggered: reviewDialog.open() }
                        Action { text: "多机位剪辑…"; enabled: backend.projectPath.length > 0; onTriggered: multicamDialog.open() }
                        Action { text: motion.label("动态模板…", "Motion templates…"); enabled: backend.projectPath.length > 0; onTriggered: motion.open() }
                        Action { text: "字幕管理"; enabled: backend.projectPath.length > 0; onTriggered: root.openCaptionManager("", false) }
                        Action { text: "识别字幕…"; enabled: backend.projectPath.length > 0; onTriggered: root.openCaptionRecognize(false) }
                        Action { text:"打包全部原件…"; enabled:!backend.copyingProject && !backend.canvasBusy && !!backend.projectPath; onTriggered:backend.inspectPackage(false) }
                        Action { text:"仅打包当前序列已用原件…"; enabled:!backend.copyingProject && !backend.canvasBusy && !!backend.projectPath; onTriggered:backend.inspectPackage(true) }
                        MenuItem { text:"取消复制"; visible:backend.copyingProject; height:visible?implicitHeight:0; onTriggered:backend.cancelProjectCopy() }
                        Action { text: "另存工程副本"; enabled: !backend.canvasBusy && backend.projectPath.length > 0; onTriggered: backend.saveCopyPrompt() }
                        Action { text: backend.relinking ? "取消重连" : "重连丢失或变更的素材"; enabled: backend.relinking || (!backend.canvasBusy && backend.projectPath.length > 0); onTriggered: backend.relinking ? backend.cancelRelink() : backend.relinkPrompt() }
                        Action { text: "创建恢复点"; enabled: backend.projectPath.length>0; onTriggered: backend.saveRecoveryPoint() }
                        Action { text:"从工程目录恢复…"; enabled:!backend.copyingProject && !backend.canvasBusy; onTriggered:backend.inspectBackups() }
                        MdMenu {
                            title: "从恢复点另存"
                            enabled: projectMenu.points.length>0
                            Instantiator {
                                model: projectMenu.points
                                delegate: MenuItem {
                                    required property string modelData
                                    text: Qt.formatDateTime(new Date(Date.UTC(+modelData.slice(1,5),+modelData.slice(5,7)-1,
                                        +modelData.slice(7,9),+modelData.slice(9,11),+modelData.slice(11,13),
                                        +modelData.slice(13,15))),"yyyy-MM-dd hh:mm:ss")
                                    onTriggered: backend.recoverCopy(modelData)
                                }
                                onObjectAdded: function(index, object) { recoveryMenu.insertItem(index,object) }
                                onObjectRemoved: function(index, object) { recoveryMenu.removeItem(object) }
                            }
                            id: recoveryMenu
                        }
                        MenuSeparator { }
                        Instantiator {
                            id: recentInstantiator
                            model: backend.recentProjects
                            delegate: MenuItem {
                                text: (modelData.current ? "✓ " : "    ") + modelData.label + (modelData.missing ? "（失效）" : "")
                                enabled: !(modelData.current === true)
                                onTriggered: {
                                    if (modelData.missing) {
                                        removeRecentDialog.path = modelData.path
                                        removeRecentDialog.label = modelData.label
                                        removeRecentDialog.open()
                                    } else {
                                        backend.openRecentProject(modelData.path)
                                    }
                                }
                            }
                            onObjectAdded: function(index, object) { projectMenu.insertItem(15 + index, object) }
                            onObjectRemoved: function(index, object) { projectMenu.removeItem(object) }
                        }
                        MenuItem {
                            text: "无最近工程"
                            enabled: false
                            height: backend.recentProjects.length === 0 ? implicitHeight : 0
                            visible: backend.recentProjects.length === 0
                        }
                        MenuSeparator {}
                        MenuItem {
                            text: "时间线通栏"
                            checkable: true
                            checked: !root.tallMediaPool
                            onTriggered: { root.tallMediaPool = false; backend.setLayoutValue("tallMediaPool", false) }
                        }
                        MenuItem {
                            text: "媒体池贯穿到底"
                            checkable: true
                            checked: root.tallMediaPool
                            onTriggered: { root.tallMediaPool = true; backend.setLayoutValue("tallMediaPool", true) }
                        }
                    }
                }
                MdAgentActivity {
                    id: agentBar
                    objectName: "agentActivity"
                    english: motion.english
                    fps: timelineSurface.frameRate
                    frames: timelineSurface.lastFrame
                    shots: timelineSurface.videoTracks.reduce((n,t) => n + t.clips.filter(c => c.enabled !== false).length, 0)
                    onReviewRequested: { reviewDialog.showAgent = true; reviewDialog.open() }
                    Layout.minimumWidth: 214
                    Layout.preferredWidth: Math.min(580, Math.max(280, root.width * 0.42))
                    Layout.preferredHeight: 34
                    Layout.alignment: Qt.AlignVCenter
                }
                Item {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    Layout.preferredHeight: 22
                    Text {
                        objectName: "workspaceStatus"
                        anchors.fill: parent
                        text: workspaceFlow.summary || backend.syncProgress || ""
                        textFormat: Text.PlainText
                        color: backend.displaySkin.textMuted
                        font.pixelSize: 12
                        horizontalAlignment: Text.AlignRight
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                        maximumLineCount: 1
                        wrapMode: Text.NoWrap
                        clip: true
                    }
                }
                // R3 / D13: Independent top-right task entry (always accessible, never blocks monitors).
                MdButton {
                    id: workspaceTaskBtn
                    objectName: "workspaceTaskButton"
                    readonly property var asrTask: backend.recognitionTask || ({})
                    readonly property bool hasAsrTask: String(asrTask.status || "idle") !== "idle"
                    readonly property bool asrActive: !!asrTask.active
                    flat: !asrActive
                    primary: false
                    pixelSize: 12
                    implicitHeight: 26
                    visible: hasAsrTask || root.width >= 900
                    text: {
                        if (asrActive) {
                            const st = asrTask.status === "stopping" ? "停止中"
                                : asrTask.stage === "mix" ? "混音"
                                : asrTask.stage === "write" ? "写入"
                                : "识别"
                            return root.width < 1040 ? ("1 · " + st) : ("任务 1 · " + st + " " + Number(asrTask.elapsedSec || 0) + "s")
                        }
                        if (asrTask.status === "succeeded") return "任务 · 完成"
                        if (asrTask.status === "failed") return "任务 · 未完成"
                        if (asrTask.status === "stopped") return "任务 · 已停"
                        if (asrTask.status === "unconfirmed_stop") return "任务 · 待确认"
                        return "任务"
                    }
                    tooltipText: asrActive ? "查看或停止当前识别任务" : "查看最近识别任务"
                    onClicked: workspaceTaskPanel.opened ? workspaceTaskPanel.close() : workspaceTaskPanel.open()
                    Popup {
                        id: workspaceTaskPanel
                        objectName: "workspaceTaskPanel"
                        parent: Overlay.overlay
                        x: Math.max(8, Math.min(root.width - width - 12, workspaceTaskBtn.mapToItem(root.contentItem, workspaceTaskBtn.width, 0).x - width))
                        y: root.headerHeight + 6
                        width: Math.min(340, Math.max(260, root.width - 24))
                        padding: 10
                        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
                        background: Rectangle {
                            color: backend.displaySkin.bgRaised
                            border.color: backend.displaySkin.border
                            border.width: 1
                            radius: 9
                        }
                        contentItem: ColumnLayout {
                            spacing: 8
                            RowLayout {
                                Layout.fillWidth: true
                                Text {
                                    text: "任务"
                                    color: backend.displaySkin.text
                                    font.pixelSize: 15
                                    font.weight: Font.Bold
                                    Layout.fillWidth: true
                                }
                                MdButton {
                                    flat: true
                                    pixelSize: 12
                                    text: "关闭"
                                    onClicked: workspaceTaskPanel.close()
                                }
                            }
                            MdRecognitionTask {
                                Layout.fillWidth: true
                                compact: true
                                onOpenDetailsRequested: {
                                    workspaceTaskPanel.close()
                                    root.openCaptionRecognize(true)
                                }
                                onLocateRequested: {
                                    workspaceTaskPanel.close()
                                    if (backend.locateRecognitionResult()) {
                                        root.openCaptionManager(backend.activeCaptionId, false)
                                    }
                                }
                                onUndoRequested: {
                                    if (backend.canUndoLastRecognition()) backend.undo()
                                }
                                onRetryRequested: {
                                    workspaceTaskPanel.close()
                                    root.openCaptionRecognize(true)
                                    captionRecognizePage.startRecognize("retry")
                                }
                            }
                        }
                    }
                }
                MdButton {
                    visible: !backend.projectPath && !agentBar.visible
                    text: "新建工程"
                    onClicked: projectFormat.open()
                }
                MdButton {
                    visible: !backend.projectPath && !agentBar.visible
                    text: "打开工程"
                    flat: true
                    onClicked: backend.openProjectPrompt("")
                }
                MdButton { objectName: "projectLibraryButton"; text: "项目管理"; visible: root.width >= 1100; flat: true; pixelSize: 12; onClicked: projectLibrary.open() }
                MdIconButton { objectName: "headerAgent"; kind: "copyAgent"; tooltipText: "外部智能体接入"; onClicked: agentConnectDialog.refreshAndOpen() }
                MdIconButton {
                    objectName: "headerSave"
                    actionId: "project.saveCanvas"
                    kind: "saveProject"
                    tooltipText: "保存到画布"
                    visible: backend.canvasLinked
                    enabled: backend.canSaveCanvas && !backend.canvasBusy
                    onClicked: backend.saveCanvas()
                }
                MdIconButton {
                    objectName: "headerExport"
                    kind: "exportProject"
                    tooltipText: "导出工程"
                    contentItem: Text {
                        text: "导出"
                        font.pixelSize: 12
                        color: backend.displaySkin.text
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    onClicked: exportMenu.popup()
                    MdMenu {
                        id: exportMenu
                        objectName: "headerExportMenu"
                        MenuItem { text: "导出成片与队列"; onTriggered: renderDialog.open() }
                        MenuItem { text: "导出时间线…"; onTriggered: exchangeDialog.open() }
                        MenuItem { text: "导出交换 JSON"; onTriggered: backend.exportProjectPrompt() }
                    }
                }
            }

            Row {
                id: windowControls
                objectName: "windowControls"
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                spacing: 0
                z: 2000
                Repeater {
                    model: [
                        { id: "winMin", icon: "winMin", tip: "最小化", danger: false, kind: "min" },
                        { id: "winMax", icon: (root.isMaximized || root.isFullScreen) ? "winRestore" : "winMax", tip: root.isFullScreen ? "退出全屏" : (root.isMaximized ? "还原" : "最大化"), danger: false, kind: "max" },
                        { id: "winClose", icon: "winClose", tip: "关闭", danger: true, kind: "close" }
                    ]
                    delegate: Rectangle {
                        id: windowButton
                        required property var modelData
                        objectName: modelData.id
                        width: height
                        height: 32
                        radius: 4
                        color: closeHover.hovered && modelData.danger ? backend.displaySkin.bgLocked : (btnHover.hovered ? backend.displaySkin.buttonHover : "transparent")
                        MdChromeIcon {
                            objectName: "windowGlyph"
                            anchors.centerIn: parent
                            width: 12
                            height: 12
                            kind: modelData.icon
                            ink: closeHover.hovered && modelData.danger ? backend.displaySkin.danger : backend.displaySkin.textMuted
                        }
                        HoverHandler { id: btnHover }
                        HoverHandler { id: closeHover; enabled: modelData.danger }
                        MouseArea {
                            id: windowPress
                            anchors.fill: parent
                            acceptedButtons: Qt.LeftButton
                            hoverEnabled: false
                            z: 1
                            onClicked: {
                                if (modelData.kind === "min") backend.minimizeMainWindow()
                                else if (modelData.kind === "max") root.toggleMaximized()
                                else root.close()
                            }
                        }
                        MdToolTip {
                            anchorItem: windowButton
                            interested: btnHover.hovered || closeHover.hovered
                            pressed: windowPress.pressed
                            text: windowButton.modelData.tip
                        }
                    }
                }
            }
        }

        Item {
            id: workArea
            readonly property int actionBarHeight: 40
            Layout.fillWidth: true
            Layout.fillHeight: true

            MdSplit {
                id: tallBinSplit
                anchors.fill: parent
                visible: root.tallMediaPool
                vertical: root.narrowDockStack
                emphasized: true
                defaultRatio: 0.21
                minRatio: 0.12
                maxRatio: 0.55
                minFirst: root.captionDockedActive ? (root.narrowDockStack ? 200 : 280) : 150
                minSecond: root.narrowDockStack ? 200 : 500
                ratio: root.effectiveBinRatio(vertical ? height : width, root.tallBinRatio)
                onResizeFinished: {
                    if (root.captionDockedActive) {
                        root.captionDockOverrideWidth = Math.round((vertical ? height : width) * ratio)
                    } else {
                        root.tallBinRatio = ratio
                        backend.setLayoutValue("tallBinRatio", ratio)
                    }
                }
                leftItem: Item { id: tallBinSlot; anchors.fill: parent }
                rightItem: Item { id: tallEditorSlot; anchors.fill: parent }
            }

            MdSplit {
                id: previewTimelineSplit
                objectName: "previewTimelineSplit"
                parent: root.tallMediaPool ? tallEditorSlot : workArea
                anchors.fill: parent
                vertical: true
                emphasized: true
                defaultRatio: 0.5556
                minRatio: 0.28
                maxRatio: 0.82
                minFirst: 240
                minSecond: root.height < 720 ? 232 : 165
                ratio: root.activeTimelineRatio
                Connections {
                    target: root
                    function onTallMediaPoolChanged() { previewTimelineSplit.ratio = root.activeTimelineRatio }
                }
                onResizeFinished: {
                    if (root.tallMediaPool) {
                        root.tallTimelineRatio = ratio
                        backend.setLayoutValue("tallTimelineRatio", ratio)
                    } else {
                        root.previewTimelineRatio = ratio
                        backend.setLayoutValue("previewTimelineRatio", ratio)
                    }
                }
                topItem: Item {
                    id: monitorTop
                    anchors.fill: parent
                    MdSplit {
                        id: binSplit
                        objectName: "binSplit"
                        anchors.fill: parent
                        visible: !root.tallMediaPool
                        vertical: root.narrowDockStack
                        emphasized: true
                        defaultRatio: 0.21
                        minRatio: 0.12
                        maxRatio: 0.55
                        minFirst: root.captionDockedActive ? (root.narrowDockStack ? 160 : 280) : 150
                        minSecond: root.narrowDockStack ? 180 : 500
                        ratio: root.effectiveBinRatio(vertical ? height : width, root.binRatio)
                        onResizeFinished: {
                            if (root.captionDockedActive) {
                                root.captionDockOverrideWidth = Math.round((vertical ? height : width) * ratio)
                            } else {
                                root.binRatio = ratio
                                backend.setLayoutValue("binRatio", ratio)
                            }
                        }
                        leftItem: Item { id: standardBinSlot; anchors.fill: parent }
                        rightItem: Item { id: monitorStandard; anchors.fill: parent }
                    }
                }
                bottomItem: MdTimeline { id: timelineSurface; onChooseAudio: soundRoutes.showChoices(false); english: motion.english; presentation: workspaceFlow; onEditCaption: cueId => root.openCaptionManager(cueId, !!cueId); anchors.fill: parent }
            }

            // R3 / D10: Real-space left Bin / Subtitle tabbed pane (never overlaps monitors or timeline).
            Item {
                id: leftPoolContainer
                objectName: "leftPoolContainer"
                parent: root.tallMediaPool ? tallBinSlot : standardBinSlot
                anchors.fill: parent

                Rectangle {
                    id: leftTabStrip
                    objectName: "leftPoolTabs"
                    visible: root.captionDockedActive
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    height: visible ? 32 : 0
                    color: backend.displaySkin.bgRaised
                    Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom; height: 1; color: backend.displaySkin.border }
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 6
                        anchors.rightMargin: 6
                        spacing: 4
                        MdButton {
                            objectName: "leftTabMedia"
                            text: "素材"
                            pixelSize: 12
                            implicitHeight: 24
                            flat: true
                            onClicked: root.closeCaptionManager()
                        }
                        MdButton {
                            objectName: "leftTabCaptions"
                            text: root.captionViewMode === "recognize" ? "语音识别" : "字幕"
                            pixelSize: 12
                            implicitHeight: 24
                            primary: true
                            onClicked: {}
                        }
                        Item { Layout.fillWidth: true }
                        MdButton {
                            objectName: "captionMgrRecognize"
                            visible: root.captionViewMode === "manage"
                            text: "识别字幕"
                            pixelSize: 11
                            implicitHeight: 24
                            primary: true
                            onClicked: root.openCaptionRecognize(false)
                        }
                        MdButton {
                            objectName: "captionMgrPopout"
                            text: "弹出"
                            pixelSize: 11
                            implicitHeight: 24
                            onClicked: root.setCaptionDetached(true)
                        }
                        MdButton {
                            objectName: "captionMgrClose"
                            width: 26; height: 24; padding: 0; flat: true; pixelSize: 15
                            text: "×"
                            Accessible.name: "收起字幕管理"
                            onClicked: root.closeCaptionManager()
                        }
                    }
                }

                MdBin {
                    id: assetBin
                    visible: !root.captionDockedActive
                    onPoolPressed: root.pasteArea = "bin"
                    presentation: workspaceFlow
                    actionBarHeight: workArea.actionBarHeight
                    onOpenEpisodeContext: root.episodeContextOpen = !root.episodeContextOpen
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: leftTabStrip.bottom
                    anchors.bottom: parent.bottom
                    onAssetDragMoved: (position, alias, duration, info) => timelineSurface.queueAssetDrag(position, alias, duration,info)
                    onAssetDragFinished: (position, assetId, alias, duration,info) => timelineSurface.finishAssetDrag(position, assetId, alias, duration,info)
                    onAssetDragCanceled: timelineSurface.cancelAssetDrag()
                }

                Rectangle {
                    id: dockedCaptionSlot
                    objectName: "dockedCaptionSlot"
                    visible: root.captionDockedActive
                    color: backend.displaySkin.bgRaised
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: leftTabStrip.bottom
                    anchors.bottom: parent.bottom

                    MdDialogHeader {
                        id: dockedCaptionHeader
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        height: 40
                        title: root.captionViewMode === "recognize" ? "语音识别字幕" : "字幕管理"
                        badgeText: root.captionViewMode === "manage" && captionMgr.rows.length > 0 ? (captionMgr.rows.length + " 条") : ""
                        showBack: root.captionViewMode === "recognize"
                        backLabel: "返回字幕管理"
                        showClose: false
                        draggable: false
                        onBackClicked: {
                            captionRecognizePage.closePopups()
                            root.captionViewMode = "manage"
                        }
                    }

                    Item {
                        id: dockedCaptionContent
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: dockedCaptionHeader.bottom
                        anchors.bottom: parent.bottom
                        clip: true
                    }
                }
            }
            MdWorkspaceFlow {
                id: workspaceFlow
                objectName: "workspaceFlow"
                anchors.fill: parent
                z: 35
                bin: assetBin
                timeline: timelineSurface
                sourceScreen: sourceView.screenItem
                progressScreen: programView.screenItem
                taskLabel: motion.busy || motion.autoApplying ? motion.status || qsTr("正在处理动态模板") :
                           reviewDialog.busy ? qsTr("正在处理剪辑") :
                           multicamDialog.busy ? qsTr("正在处理多机位") :
                           exchangeDialog.busy ? qsTr("正在导出时间线") :
                           projectLibrary.busy ? qsTr("正在清理工程") :
                           episodeContextDrawer.visible && episodeContextDrawer.loading ? qsTr("正在读取剧集内容") :
                           backend.voiceState || (backend.exporting ? qsTr("正在导出") : "")
            }
            ShotReview {
                id: shotReviewDrawer
                visible: root.shotReviewOpen && !busy
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.right: parent.right
                width: Math.min(Math.max(320, workArea.width * 0.30), workArea.width - 24)
                z: 41
                onCloseRequested: root.shotReviewOpen = false
            }
            MdEpisodeContext {
                id: episodeContextDrawer
                visible: root.episodeContextOpen
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.right: parent.right
                width: Math.min(Math.max(320, workArea.width * 0.30), workArea.width - 24)
                z: 40
                onCloseRequested: root.episodeContextOpen = false
            }
            Rectangle {
                parent: root.tallMediaPool ? monitorTop : monitorStandard
                anchors.fill: parent
                color: backend.displaySkin.bgScreens
                MdSplit {
                    id: monitorSplit
                    objectName: "monitorSplit"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.bottom: actionBar.top
                    // The window frame is painted above both monitor layouts.
                    anchors.rightMargin: workspaceFrame.border.width
                    defaultRatio: 0.5
                    minRatio: 0.22
                    maxRatio: 0.78
                    minFirst: 250
                    minSecond: 235
                    ratio: root.splitRatio
                    onRatioChanged: {
                        root.splitRatio = ratio
                        backend.setLayoutValue("splitRatio", ratio)
                    }
                    leftItem: MdMonitor {
                        id: sourceView
                        onChooseAudio: soundRoutes.showChoices(true)
                        english: motion.english
                        objectName: "sourceMonitor"
                        anchors.fill: parent
                        title: "原素材监视器"
                        playhead: backend.sourcePlayhead
                        frameRate: backend.sourceFps
                        program: false
                        onActivated: backend.activateMonitor("source")
                        onSourceDragging: (p,info) => timelineSurface.queueAssetDrag(p,info.label,info.duration,info)
                        onSourceReleased: (p,info) => timelineSurface.finishAssetDrag(p,info.id,info.label,info.duration,info)
                        onSourceCanceled: timelineSurface.cancelAssetDrag()
                    }
                    rightItem: MdMonitor {
                        id: programView
                        reviewWindow: root
                        onChooseAudio: soundRoutes.showChoices(false)
                        onEditCaptionRequested: cueId => root.openCaptionManager(cueId, true)
                        onFlushCaptionPendingRequested: { if (root.captionManagerOpen) captionMgr.flushPending() }
                        objectName: "programMonitor"
                        timelineEnd: timelineSurface.lastFrame - 1
                        frameRate: timelineSurface.frameRate
                        anchors.fill: parent
                        title: "时间线监视器"
                        playhead: backend.playhead
                        program: true
                        onActivated: backend.activateMonitor("program")
                    }
                }
                Rectangle {
                    id: actionBar
                    objectName: "actionBar"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: workArea.actionBarHeight
                    color: backend.displaySkin.bgScreens
                    Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top; height: 1; color: backend.displaySkin.border }
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 14
                        anchors.rightMargin: 14
                        spacing: 6
                        Rectangle { width: 6; height: 6; radius: 3; color: backend.displaySkin.dot; Layout.alignment: Qt.AlignVCenter }
                        Text {
                            text: {
                                void backend.labelRevision
                                return backend.selectedAssetId ? backend.assetDisplayName(backend.selectedAssetId) : "未选素材"
                            }
                            Layout.maximumWidth: Math.max(38, actionBar.width / 4)
                            elide: Text.ElideMiddle
                            color: backend.displaySkin.text
                            font.pixelSize: 12
                        }
                        MdButton {
                            flat: true
                            text: "ⓘ"
                            tooltipText: "查看所选版本的素材信息"
                            onClicked: assetInfoDialog.open()
                        }
                        MdButton {
                            objectName: "analyzeShots"
                            flat: true
                            text: "分析镜头"
                            pixelSize: 12
                            enabled: !!backend.selectedAssetId && backend.selectedMediaKind === "video" &&
                                     !shotReviewDrawer.busy && !backend.canvasBusy && !backend.importing
                            onClicked: {
                                root.shotReviewOpen = true
                                shotReviewDrawer.startForAsset(backend.selectedAssetId)
                            }
                        }
                        Text {
                            visible:backend.markOut>backend.markIn && actionBar.width>=720
                            text: "选区 " + root.tc(backend.markIn).slice(3) + " – " + root.tc(backend.markOut-1).slice(3)
                            color: backend.displaySkin.textMuted
                            font.pixelSize: 12
                        }
                        Item { Layout.fillWidth: true }
                        MdButton {
                            objectName: "mdButton"
                            actionId: "edit.insert"
                            text: "插入"
                            pixelSize: 12
                            tooltipText:"在播放头插入选区"
                            enabled:!!backend.selectedAssetId && backend.markOut>backend.markIn
                            onClicked: backend.invokeAction("edit.insert")
                        }
                        MdButton {
                            objectName:"appendSource"
                            text:"追加到轨尾"
                            pixelSize:12
                            enabled:!!backend.selectedAssetId && backend.markOut>backend.markIn
                            onClicked: {
                                if (backend.appendFromMarks()) Qt.callLater(timelineSurface.revealAppend)
                            }
                        }
                        MdButton {
                            objectName: "mdButton"
                            actionId: "edit.replace"
                            text: "换条 ▾"
                            pixelSize: 12
                            onClicked: replaceMenu.popup()
                            MdMenu {
                                id: replaceMenu
                                Action { text:"仅画面"; onTriggered:backend.replaceSelected("video") }
                                Action { text:"仅声音"; onTriggered:backend.replaceSelected("audio") }
                                Action { text:"音画一起"; onTriggered:backend.replaceSelected("av") }
                            }
                        }
                    }
                }
            }
        }

        Rectangle {
            id: footerBar
            objectName: "footerBar"
            Layout.fillWidth: true
            Layout.preferredHeight: 32
            color: backend.displaySkin.bgRaised
            Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top; height: 1; color: backend.displaySkin.border }
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 17
                anchors.rightMargin: 10
                spacing: 22
                Row {
                    spacing: 6
                    Layout.alignment: Qt.AlignVCenter
                    Rectangle { width: 6; height: 6; radius: 3; color: backend.displaySkin.dot; anchors.verticalCenter: parent.verticalCenter }
                    Text {
                        text:backend.statusText || "就绪"
                        width:Math.min(implicitWidth,root.width*.42)
                        elide:Text.ElideMiddle
                        textFormat:Text.PlainText
                        color:backend.displaySkin.textMuted
                        font.pixelSize:12
                    }
                }
                Text { text: backend.formatSummary; color: backend.displaySkin.textMuted; font.pixelSize: 12 }
                Item { Layout.fillWidth: true }
                MdButton {
                    objectName: "openCaptionManager"
                    text: "字幕管理"
                    flat: true
                    enabled: !!backend.projectPath
                    onClicked: root.openCaptionManager("", false)
                }
                MdButton {
                    objectName: "openSequences"
                    text: "序列"
                    flat: true
                    enabled: !!backend.projectPath
                    onClicked: sequencesDialog.open()
                }
                MdButton {
                    objectName: "openMixer"
                    flat: true
                    text: qsTr("混音台")
                    enabled: !!backend.projectPath
                    onClicked: mixer.open()
                }
                MdButton {
                    id: footerKeys
                    objectName: "footerKeys"
                    flat: true
                    text: "⌨ 快捷键"
                    pixelSize: 12
                    font.pixelSize: 12
                    onClicked: keysDialog.open()
                }
            }
        }
    }

    MdSequences { id: sequencesDialog }
    MdMixer { id: mixer }

    // R3 / D9 / D10 / D11: Frameless rounded non-modal popout tool window sharing MdDialogFrame.
    Window {
        id: captionManagerWin
        objectName: "captionManagerWindow"
        visible: root.captionManagerOpen && root.captionManagerDetached && !!backend.projectPath
        flags: Qt.Window | Qt.FramelessWindowHint | Qt.WindowSystemMenuHint | Qt.WindowCloseButtonHint
        width: 480
        height: 540
        minimumWidth: 320
        minimumHeight: 360
        color: "transparent"
        palette.window: backend.displaySkin.bgRaised
        palette.windowText: backend.displaySkin.text
        palette.base: backend.displaySkin.bgSunken
        palette.text: backend.displaySkin.text
        palette.button: backend.displaySkin.button
        palette.buttonText: backend.displaySkin.text
        palette.highlight: backend.displaySkin.accentFill
        palette.highlightedText: backend.displaySkin.accentText
        palette.toolTipBase: backend.displaySkin.bgRaised
        palette.toolTipText: backend.displaySkin.text
        title: root.captionViewMode === "recognize" ? "语音识别字幕" : "字幕管理"
        onActiveChanged: root.syncCaptionForeground()
        onScreenChanged: if (visible) root.ensureCaptionWinOnScreen()
        onXChanged: if (visible && visibility === Window.Windowed) root.captionWinPositioned = true
        onYChanged: if (visible && visibility === Window.Windowed) root.captionWinPositioned = true
        onWidthChanged: if (visible && visibility === Window.Windowed) root.captionWinPositioned = true
        onHeightChanged: if (visible && visibility === Window.Windowed) root.captionWinPositioned = true
        onClosing: function(close) {
            close.accepted = false
            root.closeCaptionManager()
        }
        Shortcut {
            sequence: "Esc"
            context: Qt.WindowShortcut
            onActivated: {
                if (root.captionViewMode === "recognize") {
                    captionRecognizePage.closePopups()
                    root.captionViewMode = "manage"
                } else {
                    root.closeCaptionManager()
                }
            }
        }
        MdDialogFrame {
            id: captionWinFrame
            targetWindow: captionManagerWin
            title: root.captionViewMode === "recognize" ? "语音识别字幕" : "字幕管理"
            badgeText: root.captionViewMode === "manage" && captionMgr.rows.length > 0 ? (captionMgr.rows.length + " 条") : ""
            showBack: root.captionViewMode === "recognize"
            backLabel: "返回字幕管理"
            closeLabel: "关闭" + title
            closeObjectName: "captionWinCloseButton"
            padContent: false
            onBackClicked: {
                captionRecognizePage.closePopups()
                root.captionViewMode = "manage"
            }
            onCloseClicked: root.closeCaptionManager()
            headerActions: [
                MdButton {
                    objectName: "captionWinRecognize"
                    visible: root.captionViewMode === "manage"
                    text: "识别字幕"
                    pixelSize: 12
                    implicitHeight: 26
                    primary: true
                    onClicked: root.openCaptionRecognize(false)
                },
                MdButton {
                    objectName: "captionWinDockBack"
                    text: "停回"
                    pixelSize: 12
                    implicitHeight: 26
                    onClicked: root.setCaptionDetached(false)
                }
            ]
        }
    }
    MdDialog {
        id: soundRoutes
        objectName: "audioRoutes"
        property bool sourceMode: false
        property var dataSet: ({})
        property bool loading: false
        property int generation: 0
        heading: sourceMode ? qsTr("原片音流与声道") : qsTr("片段音流与声道")
        initialWidth: 410
        function showChoices(source) {
            dataSet = {}
            sourceMode = source
            loading = true
            open()
            const serial=++generation
            Qt.callLater(function(){
                if (generation!==serial || !visible) return
                dataSet=backend.audioChoices(source)
                loading=false
            })
        }
        contentItem: ColumnLayout {
            spacing: 6
            Text {
                visible: !routeList.count
                color: backend.displaySkin.text
                text: soundRoutes.loading ? qsTr("正在读取音流…") : qsTr("没有可用音流，请选择带声素材或音频片段")
            }
            ListView {
                id:routeList
                Layout.fillWidth:true
                Layout.preferredHeight: Math.min(320,count*36)
                clip:true
                model:soundRoutes.dataSet.choices || []
                ScrollBar.vertical: ScrollBar {}
                delegate: MdButton {
                    required property var modelData
                    width:ListView.view.width-10
                    height:36
                    text:(modelData.selected?"✓  ":"")+modelData.label
                    flat:!modelData.selected
                    onClicked: {
                        const opts=soundRoutes.dataSet
                        if (backend.chooseAudioRoute(soundRoutes.sourceMode,opts.owner,opts.revision,
                                                   modelData.ordinal,modelData.channel)) soundRoutes.close()
                        else soundRoutes.showChoices(soundRoutes.sourceMode)
                    }
                }
            }
        }
    }
    MdDialog {
        id: keysDialog
        objectName: "keysDialog"
        heading: "快捷键"
        property string error: ""
        readonly property var actionsList: JSON.parse(backend.actionsJson).actions || []
        FontMetrics { id: keyMetrics; font.family: "Segoe UI"; font.pixelSize: 13 }
        readonly property real minKeyFieldWidth: Math.max(132, Math.ceil(keyMetrics.advanceWidth("Ctrl+Alt+Shift+A")) + 24)
        readonly property real longestLabelWidth: {
            let maxW = 140
            for (const a of actionsList) maxW = Math.max(maxW, keyMetrics.advanceWidth(a.label || ""))
            return Math.min(220, Math.ceil(maxW) + 16)
        }
        readonly property real preferredDialogWidth: Math.max(590, Math.ceil(longestLabelWidth + 2 * (minKeyFieldWidth + 32) + 12 + 28 + 48))
        initialWidth: preferredDialogWidth
        initialHeight: 580
        minDialogWidth: 340
        minDialogHeight: 260
        function clampToWindow(recenter) {
            if (recenter) applyInitialGeometry()
            else clampToHost()
        }
        function assign(id,slot,key) {error=backend.changeShortcut(id,slot,key)}
        contentItem: Item {
            id: keysContentWrap
            ColumnLayout {
                anchors.fill: parent
                spacing: 10
                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    ListView {
                        id: keysListView
                        objectName: "keysDialogList"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.rightMargin: 28
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        clip: true
                        spacing: 4
                        model: keysDialog.actionsList
                        ScrollBar.vertical: keysScrollBar
                        delegate: Item {
                            id: entry
                            required property var modelData
                            readonly property int slotCount: Math.max(2, entry.modelData.sequences.length)
                            readonly property bool stacked: keysListView.width < 460
                            readonly property real clearW: 26
                            readonly property real fieldGap: 6
                            readonly property real labelColW: stacked ? keysListView.width
                                : Math.max(110, Math.min(240, Math.round(keysListView.width * 0.28)))
                            readonly property real slotsAreaW: stacked ? keysListView.width : Math.max(100, keysListView.width - labelColW - 8)
                            readonly property int colsPerRow: Math.max(1, stacked ? (keysListView.width < 290 ? 1 : 2) : Math.min(slotCount, Math.max(2, Math.floor((slotsAreaW + fieldGap) / (keysDialog.minKeyFieldWidth + clearW + fieldGap)))))
                            readonly property int slotRows: Math.ceil(slotCount / colsPerRow)
                            readonly property real cellW: Math.max(80, Math.floor((slotsAreaW - (colsPerRow - 1) * fieldGap) / colsPerRow))
                            readonly property real fieldW: Math.max(48, cellW - clearW - 2)
                            width: keysListView.width
                            height: (stacked ? 22 : 0) + slotRows * 34 + Math.max(0, slotRows - 1) * 4 + 4
                            Text {
                                id: actionNameText
                                x: 0
                                y: entry.stacked ? 2 : Math.round((entry.height - height) / 2)
                                width: entry.labelColW
                                text: entry.modelData.label
                                color: backend.displaySkin.text
                                font.pixelSize: 13
                                elide: Text.ElideRight
                            }
                            Grid {
                                x: entry.stacked ? 0 : entry.labelColW + 8
                                y: entry.stacked ? 24 : Math.round((entry.height - height) / 2)
                                columns: entry.colsPerRow
                                columnSpacing: entry.fieldGap
                                rowSpacing: 4
                                Repeater {
                                    model: entry.slotCount
                                    Row {
                                        required property int index
                                        spacing: 2
                                        TextField {
                                            objectName: "keySlotInput"
                                            width: entry.fieldW
                                            height: 30
                                            color: backend.displaySkin.text
                                            font.pixelSize: 12
                                            selectByMouse: true
                                            enabled: index <= entry.modelData.sequences.length
                                            text: entry.modelData.sequences[index] || ""
                                            onAccepted: keysDialog.assign(entry.modelData.id, index, text)
                                            background: Rectangle {
                                                color: backend.displaySkin.bgSunken
                                                border.color: parent.activeFocus ? backend.displaySkin.accent : backend.displaySkin.border
                                                radius: 4
                                            }
                                        }
                                        MdButton {
                                            objectName: "keyClearBtn"
                                            width: entry.clearW
                                            height: 30
                                            padding: 0
                                            text: "×"
                                            flat: true
                                            enabled: index < entry.modelData.sequences.length
                                            onClicked: keysDialog.assign(entry.modelData.id, index, "")
                                        }
                                    }
                                }
                            }
                        }
                    }
                    ScrollBar {
                        id: keysScrollBar
                        objectName: "keysDialogScrollBar"
                        anchors.right: parent.right
                        anchors.rightMargin: 2
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        width: 10
                        policy: ScrollBar.AlwaysOn
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        objectName: "keysDialogError"
                        Layout.fillWidth: true
                        text: keysDialog.error
                        color: backend.displaySkin.danger
                        elide: Text.ElideRight
                    }
                    MdButton { objectName: "keysResetBtn"; text: "恢复默认"; onClicked: keysDialog.assign("", -1, "") }
                    MdButton { objectName: "keysDoneBtn"; text: "完成"; primary: true; onClicked: keysDialog.close() }
                }
            }
        }
    }

    // Keep the event loop alive for the save watcher. Never destroy the window
    // before the user has decided, or while a failed save may need recovery.
    property string closePhase: ""
    property int previousVisibility: Window.Windowed
    function hideForClose(phase) {
        if (visible) previousVisibility = visibility
        closePhase = phase
        hide()
    }
    function restoreAfterClose() {
        if (!closePhase) return
        closePhase = ""
        visibility = previousVisibility
        requestActivate()
    }
    function finishClose() {
        if (closePhase === "quit") return
        if (backend.exporting) {
            hideForClose("exporting")
            backend.pause()
            return
        }
        // D14: Only invalidate/stop active recognition AFTER user approved leaving & exports finished.
        backend.cancelRecognitionForLeave()
        hideForClose("quit")
        Qt.callLater(function() { Qt.exit(0) })
    }
    function checkClose() {
        timelineSurface.flushPendingEdit()
        if (backend.canvasBusy) {
            hideForClose("waiting")
            backend.pause()
        } else if (backend.requestCanvasClose()) {
            finishClose()
        } else {
            restoreAfterClose()
        }
    }
    onClosing: function(event) {
        event.accepted = false
        if (audioTask.running) {
            audioDialog.open()
            return
        }
        if (!closePhase && !canvasDialog.visible) checkClose()
    }

    Connections {
        target: backend
        function onConfirmFirstSync(name) {
            syncDialog.canvasName = name
            syncDialog.open()
        }
        function onConfirmCanvasChange(name, purpose) {
            root.restoreAfterClose()
            canvasDialog.projectToSave = name
            canvasDialog.purpose = purpose || "switch"
            canvasDialog.open()
        }
        function onCloseSaveStarted() {
            root.hideForClose("saving")
            backend.pause()
        }
        function onExportChanged() {
            if (root.closePhase === "exporting" && !backend.exporting) root.finishClose()
        }
        function onCanvasCloseApproved() { root.finishClose() }
        function onCanvasWorkflowChanged() {
            if (!root.closePhase || backend.canvasBusy) return
            // Completion handlers publish idle before success, failure or a new job.
            Qt.callLater(function() {
                if (backend.canvasBusy) return
                if (root.closePhase === "waiting") root.checkClose()
                else if (root.closePhase === "saving") root.restoreAfterClose()
            })
        }
    }

    MdDialog {
        id:rateDialog
        objectName:"rateDialog"
        heading:"更改帧率并另存"
        initialWidth: 610
        property var report:({})
        property int choice:0
        function choose(index) {
            choice=index
            const fps=projectFormat.rates[index]
            report=backend.previewRate(fps[0],fps[1])
        }
        onAboutToShow:choose(4)
        contentItem:ColumnLayout {
            RowLayout {
                Repeater {
                    model:projectFormat.rates
                    MdButton {
                        required property int index
                        required property var modelData
                        text:String(Math.round(1000*modelData[0]/modelData[1])/1000)
                        primary:rateDialog.choice===index
                        onClicked:rateDialog.choose(index)
                    }
                }
            }
            Text {
                Layout.fillWidth:true
                text:rateDialog.report.error || rateDialog.report.summary || ""
                wrapMode:Text.Wrap
                color:backend.displaySkin.text
            }
            ListView {
                Layout.fillWidth:true
                Layout.preferredHeight:Math.min(220,count*26)
                clip:true
                model:rateDialog.report.changes || []
                ScrollBar.vertical:ScrollBar {}
                delegate:Text {
                    required property string modelData
                    height:26
                    text:modelData
                    textFormat:Text.PlainText
                    color:backend.displaySkin.text
                }
            }
            RowLayout {
                Layout.alignment:Qt.AlignRight
                MdButton {text:"取消";onClicked:rateDialog.close()}
                MdButton {
                    text:"另存副本"
                    enabled:rateDialog.report.revision===backend.revision && !backend.canvasBusy
                    onClicked:{
                        const fps=projectFormat.rates[rateDialog.choice]
                        if (backend.copyRate(fps[0],fps[1],rateDialog.report.revision)) rateDialog.close()
                    }
                }
            }
        }
    }
    MdDialog {
        id: projectFormat
        objectName: "projectFormatDialog"
        heading: "新建工程"
        initialWidth: 480
        property int format: 0
        property int rate: 2
        readonly property var formats: [[1920,1080],[1080,1920],[1080,1080],[1280,720],[3840,2160]]
        readonly property var rates: [[24000,1001],[24,1],[25,1],[30000,1001],[30,1],[50,1],[60,1]]
        onAboutToShow: { format=0; rate=2 }
        onOpened: createButton.forceActiveFocus()
        ColumnLayout {
            width: projectFormat.availableWidth
            spacing: 12
            Text { text: "画面尺寸"; color: backend.displaySkin.text }
            GridLayout {
                columns: 3
                Repeater {
                    model: projectFormat.formats
                    MdButton {
                        required property var modelData
                        required property int index
                        Layout.fillWidth: true
                        text: modelData[0]+" × "+modelData[1]
                        primary: index===projectFormat.format
                        onClicked: projectFormat.format=index
                    }
                }
            }
            Text { text: "帧率（默认 25 fps，常用 25 / 30）"; color: backend.displaySkin.text }
            GridLayout {
                columns: 4
                Repeater {
                    model: ["23.976","24","25","29.97","30","50","60"]
                    MdButton {
                        required property string modelData
                        required property int index
                        Layout.fillWidth: true
                        text: modelData
                        primary: index===projectFormat.rate
                        onClicked: projectFormat.rate=index
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                MdButton {
                    text: "跟随视频"
                    onClicked: { projectFormat.close(); backend.createFromVideo() }
                }
                Item { Layout.fillWidth: true }
                MdButton { text: "取消"; onClicked: projectFormat.close() }
                MdButton {
                    id: createButton
                    primary: true
                    text: "确定"
                    onClicked: {
                        const size=projectFormat.formats[projectFormat.format]
                        const fps=projectFormat.rates[projectFormat.rate]
                        projectFormat.close()
                        backend.createWithFormat(size[0],size[1],fps[0],fps[1])
                    }
                }
            }
        }
    }

    MdDialog {
        id: canvasDialog
        objectName: "canvasLeaveDialog"
        heading: "保存剪辑进度"
        initialWidth: 480
        property string projectToSave
        property string purpose: "switch"
        property string choice: "cancel"
        readonly property string leaveVerb: purpose === "close" ? "关闭" : (purpose === "sync" ? "同步" : "切换")
        onAboutToShow: choice = "cancel"
        onOpened: saveProgress.forceActiveFocus()
        onClosed: backend.resolveCanvasChange(choice)

        ColumnLayout {
            width: canvasDialog.availableWidth
            spacing: 16
            Text {
                Layout.fillWidth: true
                text: "要保存「" + canvasDialog.projectToSave + "」的剪辑进度吗？"
                color: backend.displaySkin.text
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                MdButton { text: "取消"; onClicked: canvasDialog.close() }
                MdButton {
                    text: "放弃并" + canvasDialog.leaveVerb
                    onClicked: { canvasDialog.choice = "discard"; canvasDialog.close() }
                }
                MdButton {
                    id: saveProgress
                    primary: true
                    text: "保存并" + canvasDialog.leaveVerb
                    onClicked: { canvasDialog.choice = "save"; canvasDialog.close() }
                }
            }
        }
    }

    MdDialog {
        id: removeRecentDialog
        heading: "最近工程不可用"
        initialWidth: 480
        property string path
        property string label
        ColumnLayout {
            width: removeRecentDialog.availableWidth
            spacing: 16
            Text {
                Layout.fillWidth: true
                text: "「" + removeRecentDialog.label + "」当前无法打开。可从最近列表移除该条（不删除磁盘文件）。"
                color: backend.displaySkin.text
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                MdButton { text: "取消"; onClicked: removeRecentDialog.close() }
                MdButton {
                    primary: true
                    text: "从最近移除"
                    onClicked: {
                        backend.removeRecentProject(removeRecentDialog.path)
                        removeRecentDialog.close()
                    }
                }
            }
        }
    }

    MdDialog {
        id: assetInfoDialog
        objectName: "assetInfoDialog"
        heading: "素材信息"
        initialWidth: 420
        Text {
            width: assetInfoDialog.availableWidth
            text: backend.selectedAssetId ? ("别名　" + (backend.assetAlias(backend.selectedAssetId) || "—") + "\n版本　" + backend.selectedAssetId) : "未选择素材"
            color: backend.displaySkin.textMuted
            font.pixelSize: 14
            wrapMode: Text.Wrap
        }
    }


    MdCurveWindow {
        id: curveWindow
    }
    Connections {
        target: backend
        function onCurveWindowRequested(tab) { curveWindow.openOnTab(tab) }
    }

    // Frameless resize edges (hidden when maximized), following a custom title-bar window.
    Item {
        id: resizeBorders
        objectName: "resizeBorders"
        anchors.fill: parent
        visible: !root.isMaximized && !root.isFullScreen
        z: 1000
        enabled: visible
        property int grip: 6
        function edgeMove(edges) { root.startSystemResize(edges) }
        MouseArea { anchors.left: parent.left; anchors.top: parent.top; width: parent.grip; height: parent.grip; cursorShape: Qt.SizeFDiagCursor; onPressed: resizeBorders.edgeMove(Qt.LeftEdge | Qt.TopEdge) }
        MouseArea { anchors.right: parent.right; anchors.top: parent.top; anchors.rightMargin: 150; width: parent.grip; height: parent.grip; cursorShape: Qt.SizeBDiagCursor; onPressed: resizeBorders.edgeMove(Qt.RightEdge | Qt.TopEdge) }
        MouseArea { anchors.left: parent.left; anchors.bottom: parent.bottom; width: parent.grip; height: parent.grip; cursorShape: Qt.SizeBDiagCursor; onPressed: resizeBorders.edgeMove(Qt.LeftEdge | Qt.BottomEdge) }
        MouseArea { anchors.right: parent.right; anchors.bottom: parent.bottom; width: parent.grip; height: parent.grip; cursorShape: Qt.SizeFDiagCursor; onPressed: resizeBorders.edgeMove(Qt.RightEdge | Qt.BottomEdge) }
        MouseArea { anchors.left: parent.left; anchors.top: parent.top; anchors.topMargin: parent.grip; anchors.bottom: parent.bottom; anchors.bottomMargin: parent.grip; width: parent.grip; cursorShape: Qt.SizeHorCursor; onPressed: resizeBorders.edgeMove(Qt.LeftEdge) }
        MouseArea { anchors.right: parent.right; anchors.top: parent.top; anchors.topMargin: 60; anchors.bottom: parent.bottom; anchors.bottomMargin: parent.grip; width: parent.grip; cursorShape: Qt.SizeHorCursor; onPressed: resizeBorders.edgeMove(Qt.RightEdge) }
        MouseArea { anchors.top: parent.top; anchors.left: parent.left; anchors.leftMargin: parent.grip; anchors.right: parent.right; anchors.rightMargin: 150; height: parent.grip; cursorShape: Qt.SizeVerCursor; onPressed: resizeBorders.edgeMove(Qt.TopEdge) }
        MouseArea { anchors.bottom: parent.bottom; anchors.left: parent.left; anchors.leftMargin: parent.grip; anchors.right: parent.right; anchors.rightMargin: parent.grip; height: parent.grip; cursorShape: Qt.SizeVerCursor; onPressed: resizeBorders.edgeMove(Qt.BottomEdge) }
    }
}
