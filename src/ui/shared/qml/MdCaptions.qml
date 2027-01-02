import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: dlg
    objectName: "captionsDialog"
    heading: "标题与字幕"
    property var rows: []
    readonly property bool populated: rows.length > 0
    property bool batchMode: false
    property bool initiallyPopulated: false
    property int selected: -1
    property var chosen: []
    property bool retryAvailable: false
    property var presets: []
    property string scope: "clip"
    property string ownerPath: ""
    property string ownerSequence: ""
    readonly property bool ownsDraft: visible && ownerPath === backend.projectPath &&
                                      ownerSequence === JSON.parse(backend.sequenceJson || "{}").sequenceId
    onOpened: (populated ? confirmCaptions : addSubtitle).forceActiveFocus()
    property int baseRevision: -1
    property string notice: ""
    onAboutToHide:{
        if (backend.recognizing) backend.cancelRecognition()
        backend.clearCaptionRetry()
    }
    Connections {
        target:backend
        function onCaptionDraft(cues,message) {
            if (!dlg.ownsDraft) return
            dlg.notice=message
            dlg.retryAvailable=backend.canRetryCaptions()
            if (!cues) return
            let start=dlg.rows.length
            dlg.rows=dlg.rows.concat(JSON.parse(cues))
            dlg.jump(start)
        }
    }
    readonly property var cue: rows[selected]
    readonly property color ink: backend.displaySkin.text
    function editCue(i) {
        baseRevision=backend.revision
        ownerPath=backend.projectPath
        ownerSequence=JSON.parse(backend.sequenceJson || "{}").sequenceId || ""
        retryAvailable=false
        chosen=[]
        try {presets=JSON.parse(backend.layoutValue("captionPresets","[]"))} catch(e) {presets=[]}
        notice=""
        rows=JSON.parse(backend.captionData())
        initiallyPopulated=populated
        batchMode=false
        selected=i>=0 ? i : (rows.length ? 0 : -1)
        if (cue) lang.text=cue.language
        open()
        if (selected>=0) list.positionViewAtIndex(selected,ListView.Contain)
    }
    function update(key,value) {
        if (!cue) return
        let copy=rows.slice()
        copy[selected]=Object.assign({},cue)
        copy[selected][key]=value
        rows=copy
    }
    function isSubtitle(c) { return !c.title && (!c.role || c.role==="subtitle") }
    function sameTrack(c) {return isSubtitle(c) && c.language===lang.text && (c.layer||0)===(cue?.layer||0)}
    function style(c) {
        const copy={}
        for (const key of ["font","size","outline","spacing","background","color","outlineColor",
                            "backgroundColor","align","x","y"]) copy[key]=c[key]
        return copy
    }
    function applyStyle(s) {
        rows=rows.map((c,i)=>chosen.length?chosen.includes(i)?Object.assign({},c,s):c:
            i===selected?Object.assign({},c,s):c)
    }
    function rememberStyle() {
        const name=presetName.text.trim()
        if (!name || !cue) return
        if (presets.some(p=>p.name===name)) {notice="样式名已存在";return}
        presets=presets.concat([{name,values:style(cue)}])
        backend.setLayoutValue("captionPresets",JSON.stringify(presets))
        presetName.clear()
        notice=""
    }
    function append(role) {
        if (typeof role==="boolean") role=role?"title":"subtitle"
        const title=role!=="subtitle"
        const lower=role==="name"
        let marked=backend.programOut>backend.programIn
        let f=marked ? backend.programIn : backend.playhead
        let rate=JSON.parse(backend.sequenceJson).frameRate
        rows=rows.concat([{begin:f,end:marked?backend.programOut:f+Math.round(2*rate.num/rate.den),
            language:lang.text||"zh",text:lower?"人名":role==="text"?"文字":title?"标题":"字幕",
            title:title,role,background:lower||!title,layer:title?1:0,align:lower?"left":"center",
            color:"#FFFFFF",outlineColor:"#000000",backgroundColor:"#A2000000",
            size:role==="title"?80:52,spacing:0,outline:2,x:lower?8:50,y:lower?76:title?50:88,font:"",visible:true}])
        chosen=[]
        batchMode=false
        selected=rows.length-1
        list.positionViewAtEnd()
        body.forceActiveFocus()
        body.selectAll()
    }
    function jump(i,additive) {
        if (i<0 || i>=rows.length) return
        if (additive) {
            let ids=chosen.length?chosen:[selected]
            chosen=ids.includes(i)?ids.filter(k=>k!==i):ids.concat(i)
        } else chosen=[]
        selected=i
        lang.text=cue.language
        backend.setPlayhead(cue.begin)
        list.positionViewAtIndex(i,ListView.Contain)
    }
    function alignAudio() {
        const tracks=JSON.parse(backend.sequenceJson).audioTracks
        const candidates=[]
        for (const t of tracks) {
            if (t.muted) continue
            for (const c of t.clips) {
                if (c.enabled===false || c.audio?.muted) continue
                if (c.timeline.begin<cue.end && c.timeline.end>cue.begin)
                    candidates.push(c)
            }
        }
        let match=candidates.find(c=>c.clipId===backend.selectedClipId)
        if (!match && candidates.length===1) match=candidates[0]
        if (!match) {notice=candidates.length?"请先在时间线上选中要对齐的音频片段":"当前字幕没有相交的音频片段";return}
        const copy=rows.slice()
        copy[selected]=Object.assign({},cue,{begin:match.timeline.begin,end:match.timeline.end})
        rows=copy
        notice=""
    }
    function exportTrack(format) {
        backend.exportCaptions(JSON.stringify(rows.filter(c=>c.language===lang.text)),format)
        notice=backend.statusText
    }
    readonly property string warning: {
        let ends=new Map()
        if (cue?.font && !backend.captionFontAvailable(cue.font)) return "字体未安装，将使用替代字体"
        for (let c of rows.slice().sort((a,b)=>a.begin-b.begin)) {
            if (c.begin<0 || c.end<=c.begin || !c.text.trim() || !c.language.trim()) return "请检查起止帧、语言及正文"
            if (!isSubtitle(c) || !c.visible) continue
            let key=c.language+"-"+(c.layer||0)
            if (ends.get(key)>c.begin) return c.language+" 字幕有重叠"
            ends.set(key,c.end)
        }
        return ""
    }
    component Field: TextField {
        Layout.preferredWidth: 65
        Layout.preferredHeight: 31
        font.pixelSize: 14
        placeholderTextColor: backend.displaySkin.textMuted
        selectByMouse: true
        color: dlg.ink
        background: Rectangle { color: backend.displaySkin.bgSunken; radius: 4; border.color: parent.activeFocus ? backend.displaySkin.accentInk : backend.displaySkin.border }
    }
    component LabelText: Text { color: dlg.ink; font.pixelSize: 14 }
    component Numeric: Field {
        required property string key
        text: String(dlg.cue?.[key] ?? "")
        validator: IntValidator { bottom: 0 }
        onTextEdited: if (acceptableInput) dlg.update(key,Number(text))
    }
    component ColorField: Field {
        required property string key
        Layout.preferredWidth: 104
        leftPadding:21
        text:dlg.cue?.[key]??""
        maximumLength:9
        validator: RegularExpressionValidator {regularExpression:/^#([a-fA-F0-9]{6}|[a-fA-F0-9]{8})$/}
        onTextEdited:if (acceptableInput) dlg.update(key,text)
        Rectangle {
            x:4; width:12; height:12; anchors.verticalCenter:parent.verticalCenter
            color:parent.acceptableInput?parent.text:"transparent"
            border.color:backend.displaySkin.textMuted
        }
    }

    component SectionName: LabelText {
        Layout.preferredWidth: 78
        color: backend.displaySkin.textMuted
    }
    component Rule: Rectangle {
        Layout.fillWidth: true
        implicitHeight: 1
        color: backend.displaySkin.border
    }

    contentItem: ColumnLayout {
        spacing: dlg.populated ? 11 : 16
        GridLayout {
            Layout.fillWidth: true
            columns: dlg.populated ? 2 : 1
            columnSpacing: 16
            rowSpacing: dlg.populated ? 8 : 16
            RowLayout {
                spacing: 8
                SectionName { text: "手动创建" }
                MdButton {
                    id: addSubtitle
                    objectName: "captionCreateFirst"
                    primary: !dlg.populated
                    text: "新建字幕"
                    onClicked: dlg.append("subtitle")
                }
                MdButton { text:"标题"; onClicked: dlg.append("title") }
                MdButton { text:"文字"; onClicked: dlg.append("text") }
                MdButton { text:"人名条"; onClicked: dlg.append("name") }
            }
            RowLayout {
                spacing: 8
                SectionName { text: "字幕文件" }
                MdButton {
                    text:"导入 SRT / VTT"
                    enabled:dlg.ownsDraft
                    onClicked: {
                        let data=backend.importCaptions()
                        if (!data) { dlg.notice=backend.statusText; return }
                        let start=dlg.rows.length
                        let fresh=JSON.parse(data)
                        for (let c of fresh) c.language=lang.text
                        dlg.rows=dlg.rows.concat(fresh)
                        dlg.jump(start)
                    }
                }
                MdButton { visible:dlg.populated; text:"导出 SRT"; enabled:dlg.ownsDraft; onClicked: dlg.exportTrack("srt") }
                MdButton { visible:dlg.populated; text:"导出 VTT"; enabled:dlg.ownsDraft; onClicked: dlg.exportTrack("vtt") }
            }
            RowLayout {
                spacing: 8
                SectionName { text: "语言轨" }
                Field { id: lang; text: "zh"; Layout.preferredWidth: 92 }
                MdButton {
                    visible:dlg.populated
                    text:"仅显示此轨"
                    enabled: dlg.rows.some(c=>dlg.isSubtitle(c) && c.language===lang.text)
                    onClicked: dlg.rows=dlg.rows.map(c=>!dlg.isSubtitle(c)?c:Object.assign({},c,{visible:c.language===lang.text}))
                }
            }
            RowLayout {
                spacing: 8
                SectionName { text: "语音识别" }
                MdButton {
                    enabled:!backend.recognizing
                    text:dlg.scope==="clip"?"所选片段":dlg.scope==="range"?"时间线选区":"所选整轨"
                    rightPadding: 28
                    MdChromeIcon {
                        anchors.right: parent.right
                        anchors.rightMargin: 8
                        anchors.verticalCenter: parent.verticalCenter
                        kind: "play"
                        width: 13
                        rotation: 90
                    }
                    onClicked:scopeMenu.popup()
                    MdMenu {
                        id:scopeMenu
                        MenuItem { text:"所选片段"; onTriggered:dlg.scope="clip" }
                        MenuItem { text:"时间线选区"; onTriggered:dlg.scope="range" }
                        MenuItem { text:"所选整轨"; onTriggered:dlg.scope="track" }
                    }
                }
                MdButton {
                    visible:dlg.ownsDraft && dlg.retryAvailable && !backend.recognizing
                    text:"重试失败段"
                    onClicked:dlg.notice=backend.recognizeCaptions(lang.text.trim(),"retry")?"正在重试":backend.statusText
                }
                MdButton {
                    text:backend.recognizing?"停止等待":"识别字幕"
                    enabled:backend.recognizing || (dlg.ownsDraft && !!lang.text.trim())
                    onClicked:{
                        if (backend.recognizing) {backend.cancelRecognition();dlg.notice="已停止等待，服务端任务可能仍在运行";return}
                        if (backend.projectPath!==dlg.ownerPath || backend.revision!==dlg.baseRevision) {dlg.notice="工程有新编辑，请重新打开字幕";return}
                        dlg.retryAvailable=false
                        dlg.notice=backend.recognizeCaptions(lang.text.trim(),dlg.scope)?"正在转写":backend.statusText
                    }
                }
            }
        }
        Rule {}
        RowLayout {
            visible: dlg.populated
            Layout.fillHeight: true
            Layout.fillWidth: true
            spacing: 18
            ColumnLayout {
                Layout.preferredWidth: Math.min(268,dlg.width * 0.27)
                Layout.fillHeight: true
                spacing: 8
                RowLayout {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 31
                    LabelText { text: "字幕与标题  ·  " + dlg.rows.length; font.bold: true }
                    Item { Layout.fillWidth: true }
                    LabelText {
                        visible: dlg.chosen.length > 0
                        text: "已选 " + dlg.chosen.length
                        color: backend.displaySkin.accentInk
                    }
                }
                ListView {
                    id: list
                    clip: true
                    Layout.fillHeight: true
                    Layout.fillWidth: true
                    Layout.minimumHeight: 0
                    spacing: 3
                    model: dlg.rows.length
                    ScrollBar.vertical: ScrollBar {}
                    delegate: Rectangle {
                        required property int index
                        readonly property var entry: dlg.rows[index] || ({})
                        readonly property bool highlighted: index === dlg.selected || dlg.chosen.includes(index)
                        width: list.width
                        height: 60
                        radius: 5
                        color: highlighted ? backend.displaySkin.selectedRow : backend.displaySkin.bgSunken
                        border.color: index === dlg.selected ? backend.displaySkin.accentInk : "transparent"
                        Column {
                            anchors.verticalCenter: parent.verticalCenter
                            x: 12
                            width: parent.width - 26
                            spacing: 3
                            LabelText {
                                width: parent.width
                                elide: Text.ElideRight
                                textFormat: Text.PlainText
                                font.pixelSize: 12
                                color: highlighted ? backend.displaySkin.selectedRowText : backend.displaySkin.textMuted
                                text: (entry.role==="name"?"人名条":entry.role==="text"?"文字":entry.title||entry.role==="title"?"标题":entry.language)
                                      + "  ·  " + (entry.layer || 0) + "     " + entry.begin + " – " + entry.end + " 帧"
                            }
                            LabelText {
                                width: parent.width
                                color: highlighted ? backend.displaySkin.selectedRowText : dlg.ink
                                elide: Text.ElideRight
                                textFormat: Text.PlainText
                                text: (entry.text || "").split("\n")[0]
                            }
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: mouse => dlg.jump(index,mouse.modifiers & Qt.ControlModifier)
                        }
                    }
                }
            }
            ScrollView {
                id: editor
                implicitWidth: 640
                implicitHeight: 360
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumWidth: 0
                Layout.minimumHeight: 0
                clip: true
                contentWidth: Math.max(606, availableWidth - 12)
                contentHeight: editorFields.implicitHeight
                ScrollBar.vertical.policy: editor.contentHeight > editor.availableHeight ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
                ColumnLayout {
                    id: editorFields
                    width: editor.contentWidth
                    spacing: 8
                    enabled: !!dlg.cue
                    RowLayout {
                        spacing: 8
                        LabelText { text: "起帧" }
                        Numeric { key: "begin"; Layout.preferredWidth: 84 }
                        LabelText { text: "止帧" }
                        Numeric { key: "end"; Layout.preferredWidth: 84 }
                        Item { Layout.fillWidth: true }
                        MdButton { text:"上一句"; enabled:dlg.selected>0; onClicked:dlg.jump(dlg.selected-1) }
                        MdButton { text:"下一句"; enabled:dlg.selected+1<dlg.rows.length; onClicked:dlg.jump(dlg.selected+1) }
                        MdButton { text:"对齐音频"; onClicked:dlg.alignAudio() }
                    }
                    ScrollView {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 82
                        clip: true
                        TextArea {
                            id: body
                            padding: 10
                            font.pixelSize: 16
                            color: dlg.ink
                            wrapMode: TextEdit.Wrap
                            selectByMouse: true
                            text: dlg.cue?.text ?? ""
                            onTextChanged: if (activeFocus && dlg.cue && dlg.cue.text!==text) dlg.update("text",text)
                            background: Rectangle {
                                color: backend.displaySkin.bgSunken
                                radius: 5
                                border.color: body.activeFocus ? backend.displaySkin.accentInk : backend.displaySkin.border
                            }
                        }
                    }
                    RowLayout {
                        spacing: 8
                        MdButton {
                            text: dlg.cue?.binding==="fixed" ? "固定" : dlg.cue?.binding==="clip" ? "随片段" : "随时间线"
                            onClicked: {
                                const mode=dlg.cue.binding==="fixed" ? "timeline" :
                                    (dlg.cue.binding==="clip" || !backend.selectedClipId) ? "fixed" : "clip"
                                dlg.update("binding",mode)
                                dlg.update("clipId",mode==="clip" ? backend.selectedClipId : "")
                            }
                        }
                        MdButton { text:dlg.cue?.visible?"烧录":"不烧录"; onClicked:dlg.update("visible",!dlg.cue.visible) }
                        Item { Layout.fillWidth: true }
                        MdButton {
                            text:"在播放头拆分"
                            enabled: !!dlg.cue && backend.playhead>dlg.cue.begin && backend.playhead<dlg.cue.end
                            onClicked: {
                                let copy=dlg.rows.slice()
                                copy.splice(dlg.selected,1,Object.assign({},dlg.cue,{end:backend.playhead}),Object.assign({},dlg.cue,{id:"",begin:backend.playhead}))
                                dlg.chosen=[]
                                dlg.rows=copy
                            }
                        }
                        MdButton {
                            text:"合并下句"
                            enabled: !!dlg.cue && dlg.rows[dlg.selected+1]?.language===dlg.cue.language &&
                                dlg.rows[dlg.selected+1]?.visible===dlg.cue.visible &&
                                (dlg.rows[dlg.selected+1]?.binding || "fixed")===(dlg.cue.binding || "fixed") &&
                                (dlg.rows[dlg.selected+1]?.clipId || "")===(dlg.cue.clipId || "") &&
                                dlg.rows[dlg.selected+1]?.role===dlg.cue.role && dlg.rows[dlg.selected+1]?.title===dlg.cue.title &&
                                dlg.rows[dlg.selected+1]?.layer===dlg.cue.layer
                            onClicked: {
                                dlg.chosen=[]
                                let copy=dlg.rows.slice(), next=copy.splice(dlg.selected+1,1)[0]
                                copy[dlg.selected]=Object.assign({},dlg.cue,{begin:Math.min(dlg.cue.begin,next.begin),end:Math.max(dlg.cue.end,next.end),text:dlg.cue.text+"\n"+next.text})
                                dlg.rows=copy
                            }
                        }
                        MdButton { text:"删除"; onClicked: {
                            dlg.chosen=[]
                            dlg.rows=dlg.rows.filter((c,i)=>i!==dlg.selected)
                            dlg.selected=Math.min(dlg.selected,dlg.rows.length-1)
                        } }
                    }
                    Rule {}
                    RowLayout {
                        MdButton { text:"文字样式"; flat:dlg.batchMode; onClicked:dlg.batchMode=false }
                        MdButton { text:"批量编辑"; flat:!dlg.batchMode; onClicked:dlg.batchMode=true }
                        Item { Layout.fillWidth: true }
                        MdButton {
                            text:dlg.chosen.length?"应用至所选 "+dlg.chosen.length:"选择本轨"
                            enabled:dlg.chosen.length>0 || (!!dlg.cue && dlg.isSubtitle(dlg.cue))
                            onClicked:{
                                if (dlg.chosen.length) dlg.applyStyle(dlg.style(dlg.cue))
                                else dlg.chosen=dlg.rows.map((c,i)=>dlg.sameTrack(c)&&c.visible?i:-1).filter(i=>i>=0)
                            }
                        }
                    }
                    ColumnLayout {
                        visible: !dlg.batchMode
                        Layout.fillWidth: true
                        spacing: 8
                        RowLayout {
                            spacing: 8
                            LabelText { text:"字体" }
                            Field { Layout.fillWidth:true; placeholderText:"默认字体"; text: dlg.cue?.font ?? ""; onTextEdited: dlg.update("font",text) }
                            LabelText { text:"字号" }
                            Numeric { key:"size" }
                            LabelText { text:"层级" }
                            Numeric { key:"layer" }
                            LabelText { text:"字距" }
                            Numeric { key:"spacing" }
                        }
                        RowLayout {
                            spacing: 8
                            LabelText { text:"横向 %" }
                            Numeric { key:"x" }
                            LabelText { text:"纵向 %" }
                            Numeric { key:"y" }
                            Item { Layout.fillWidth: true }
                            Repeater {
                                model:["左对齐","居中","右对齐"]
                                MdButton {
                                    required property int index
                                    required property string modelData
                                    text:modelData
                                    readonly property string value:["left","center","right"][index]
                                    flat:dlg.cue?.align!==value
                                    onClicked:dlg.update("align",value)
                                }
                            }
                        }
                        RowLayout {
                            spacing: 8
                            LabelText { text:"文字" }
                            ColorField { key:"color" }
                            LabelText { text:"描边" }
                            ColorField { key:"outlineColor" }
                            LabelText { text:"粗细" }
                            Numeric { key:"outline"; Layout.preferredWidth: 48 }
                            Item { Layout.fillWidth: true }
                            MdButton { text:dlg.cue?.background?"底色开":"底色关"; flat:!dlg.cue?.background; onClicked:dlg.update("background",!dlg.cue.background) }
                            ColorField { key:"backgroundColor" }
                        }
                        RowLayout {
                            Field { id:presetName; objectName:"captionPresetName"; Layout.fillWidth:true; placeholderText:"样式名" }
                            MdButton { text:"保存样式"; enabled:!!presetName.text.trim(); onClicked:dlg.rememberStyle() }
                            MdButton {
                                text:"套用样式"
                                enabled:dlg.presets.length>0
                                onClicked:styleMenu.popup()
                                MdMenu {
                                    id:styleMenu
                                    Instantiator {
                                        model:dlg.presets
                                        delegate:MenuItem {
                                            required property var modelData
                                            text:modelData.name
                                            onTriggered:dlg.applyStyle(modelData.values)
                                        }
                                        onObjectAdded:(index,object)=>styleMenu.insertItem(index,object)
                                        onObjectRemoved:(index,object)=>styleMenu.removeItem(object)
                                    }
                                }
                            }
                        }
                    }
                    ColumnLayout {
                        visible: dlg.batchMode
                        Layout.fillWidth: true
                        spacing: 12
                        RowLayout {
                            spacing: 8
                            LabelText { text:"查找" }
                            Field { id: find; Layout.fillWidth:true }
                            LabelText { text:"替换为" }
                            Field { id: replacement; Layout.fillWidth:true }
                            MdButton {
                                text:"替换本轨"; enabled:find.text.length>0
                                onClicked: dlg.rows=dlg.rows.map(c=>!dlg.sameTrack(c)||!c.visible?c:Object.assign({},c,{text:c.text.split(find.text).join(replacement.text)}))
                            }
                        }
                        RowLayout {
                            spacing: 8
                            LabelText { text:"偏移帧数" }
                            Field { id: offset; text:"0"; validator:IntValidator{} }
                            MdButton {
                                text:"本轨移帧"
                                onClicked: {
                                    const next=dlg.rows.map(c=>!dlg.sameTrack(c)||!c.visible?c:Object.assign({},c,{begin:c.begin+Number(offset.text),end:c.end+Number(offset.text)}))
                                    if (next.some(c=>c.begin<0 || c.end>2147483647)) {dlg.notice="移帧超出时间线";return}
                                    dlg.rows=next
                                }
                            }
                        }
                    }
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignBottom
            LabelText { Layout.fillWidth:true; elide:Text.ElideRight; text:!dlg.ownsDraft ? "序列已切换，请重新打开字幕" : dlg.notice || dlg.warning }
            MdButton { text:dlg.populated || dlg.initiallyPopulated ? "取消" : "关闭"; onClicked:dlg.close() }
            MdButton {
                id:confirmCaptions
                visible:dlg.populated || dlg.initiallyPopulated
                objectName:"confirmRealCaptions"
                text:"确定"
                primary:true
                enabled:dlg.ownsDraft && !backend.recognizing
                onClicked: {
                    if (!dlg.ownsDraft) {dlg.notice="请重新打开字幕";return}
                    if (backend.saveCaptions(JSON.stringify(dlg.rows),dlg.baseRevision,dlg.ownerSequence)) dlg.close()
                    else dlg.notice=backend.statusText
                }
            }
        }
    }
}
