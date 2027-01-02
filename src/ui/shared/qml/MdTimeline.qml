import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes
import Manduo

Rectangle {
    id: root
    objectName: "timeline"
    color: backend.displaySkin.bg
    border.width: backend.agentRunActive && backend.agentWatching ? 2 : 0
    border.color: backend.displaySkin.accentFill

    // Convert the selection once per notification, not once per visible clip and drag event.
    readonly property var selectedClipIds: new Set(Array.from(backend.selectedClips))
    readonly property string selectedLink: {
        if (!backend.selectedClipId) return ""
        return JSON.parse(backend.selectedClipJson || "{}").linkGroupId || ""
    }
    property bool english: false
    // Label colors are persistent clip metadata, independent of selection and theme.
    readonly property var clipPalette: backend.displaySkin.clipLabelColors || ({
        red:"#f56461", orange:"#ff9945", yellow:"#f5d24a", green:"#6acb62",
        teal:"#39c9ba", blue:"#5599fa", purple:"#ad80ee", pink:"#fa87bd"
    })
    readonly property var clipLabels: backend.timelineColors
    function labelSwatch(clipId) {
        const key = root.clipLabels[clipId]
        return typeof key === "string" && root.clipPalette[key] || ""
    }
    function labelTextColor(clipId) {
        const key = root.clipLabels[clipId]
        const map = backend.displaySkin.clipLabelText
        return typeof key === "string" && map && map[key] || ""
    }
    MdMenu {
        id: clipMenu
        objectName: "clipDeleteMenu"
        property string target
        property int revision
        property string project
        property int targetBegin: 0
        property int targetEnd: 1
        readonly property bool valid: target === backend.selectedClipId && !!target &&
            backend.editTargetKind === "clip" &&
            project === backend.projectPath && revision === backend.revision
        Action { text: qsTr("删除"); enabled: clipMenu.valid; onTriggered: backend.deleteSelected() }
        Action { text: qsTr("波纹删除"); enabled: clipMenu.valid; onTriggered: backend.rippleDeleteSelected() }
        MdMenu {
            id: colorMenu
            objectName: "clipColorMenu"
            title: root.english ? "Clip color" : "片段颜色"
            enabled: clipMenu.valid
            swatches: root.clipPalette
            Instantiator {
                model: [
                    ["red", "红色", "Red"], ["orange", "橙色", "Orange"],
                    ["yellow", "黄色", "Yellow"], ["green", "绿色", "Green"],
                    ["teal", "青色", "Teal"], ["blue", "蓝色", "Blue"],
                    ["purple", "紫色", "Purple"], ["pink", "粉色", "Pink"],
                    ["", "恢复默认", "Reset color"]
                ]
                delegate: Action {
                    required property var modelData
                    objectName: modelData[0] || "resetColor"
                    text: modelData[root.english ? 2 : 1]
                    enabled: clipMenu.valid
                    onTriggered: if (clipMenu.valid) backend.setSelectionColor(modelData[0])
                }
                onObjectAdded: function(i, item) { colorMenu.insertAction(i, item) }
                onObjectRemoved: function(i, item) { colorMenu.removeAction(item) }
            }
        }
        MenuSeparator {}
        Action {
            objectName: "clipAddNoteAction"
            text: root.english ? "Add note (cover clip)" : "添加便签（覆盖此片段）"
            enabled: !!backend.projectPath && clipMenu.targetEnd > clipMenu.targetBegin
            onTriggered: noteDialog.openNew(clipMenu.targetBegin, clipMenu.targetEnd, root)
        }
        Action {
            objectName: "clipAddRangeNoteAction"
            text: root.english ? "Add note for range" : "为所选区间添加便签"
            enabled: !!backend.projectPath && backend.programOut > backend.programIn
            onTriggered: noteDialog.openNew(backend.programIn, backend.programOut, root)
        }
    }
    MdMenu {
        id: blankTimelineMenu
        objectName: "blankTimelineMenu"
        property int lockedBegin: 0
        property int lockedEnd: 75
        Action {
            objectName: "blankAddNoteAction"
            text: root.english ? "Add note" : "添加便签"
            enabled: !!backend.projectPath
            onTriggered: noteDialog.openNew(blankTimelineMenu.lockedBegin, blankTimelineMenu.lockedEnd, root)
        }
        Action {
            objectName: "blankAddRangeNoteAction"
            text: root.english ? "Add note for range" : "为所选区间添加便签"
            enabled: !!backend.projectPath && backend.programOut > backend.programIn
            onTriggered: noteDialog.openNew(backend.programIn, backend.programOut, root)
        }
    }
    MdMenu {
        id: noteMenu
        objectName: "noteContextMenu"
        property var targetNote: null
        Action {
            objectName: "noteMenuEdit"
            text: root.english ? "Edit note" : "编辑便签"
            enabled: !!noteMenu.targetNote
            onTriggered: if (noteMenu.targetNote) noteDialog.openEdit(noteMenu.targetNote, root)
        }
        Action {
            objectName: "noteMenuDelete"
            text: root.english ? "Delete note" : "删除便签"
            enabled: !!noteMenu.targetNote
            onTriggered: if (noteMenu.targetNote) root.deleteNoteById(noteMenu.targetNote.id)
        }
    }
    MdNoteDialog {
        id: noteDialog
        parent: Overlay.overlay
        english: root.english
        fps: root.frameRate
        onNoteSaved: function(id, b, e) {
            root.selectNote(id, false)
            root.revealNoteRange(b, e)
        }
        onNoteDeleted: function(id) {
            if (root.selectedNoteId === id) {
                root.selectedNoteId = ""
                root.noteFocusActive = false
            }
        }
    }
    readonly property var actionKeys: {
        const keys={}
        for (const a of JSON.parse(backend.actionsJson).actions) keys[a.id]=a.sequences.join(" / ")
        return keys
    }
    signal chooseAudio()
    signal editCaption(string cueId)
    MdDialog {
        id:soundEdit
        heading:"声音剪点"
        property int base:0
        property string edge:"start"
        property string owner:""
        function show(which) {
            edge=which
            owner=backend.selectedClipId
            base=backend.revision
            soundFrameOffset.text=String(backend.soundOffset(which))
            open()
            soundFrameOffset.forceActiveFocus()
            soundFrameOffset.selectAll()
        }
        function apply(n) {
            if (owner===backend.selectedClipId && backend.setSoundOffset(edge,n,base,true) &&
                backend.setSoundOffset(edge,n,base,false)) close()
        }
        contentItem:RowLayout {
            Text { color:backend.displaySkin.text; text:"提前 − / 延后 +" }
            TextField {
                id:soundFrameOffset
                Layout.preferredWidth:85
                color:backend.displaySkin.text
                validator:IntValidator {bottom:-100000;top:100000}
                onAccepted:if(acceptableInput) soundEdit.apply(Number(text))
                background:Rectangle { color:backend.displaySkin.bgSunken; radius:4 }
            }
            Text { text:"帧"; color:backend.displaySkin.text }
            MdButton {text:"恢复同步";onClicked:soundEdit.apply(0)}
            MdButton {text:"确定";enabled:soundFrameOffset.acceptableInput;onClicked:soundEdit.apply(Number(soundFrameOffset.text))}
        }
    }

    // Project the immutable receipt onto the current viewport. Never add ghost
    // clips to the sequence, its hit test model or the export range.
    Item {
        id: receiptLayer
        objectName: "agentTimelineOverlay"
        anchors.fill: parent
        z: 36
        clip: true
        enabled: false
        readonly property var step: backend.agentStep
        readonly property bool preview: step.phase === "preview"
        readonly property var outlines: {
            if (!backend.agentWatching || !(preview ? step.ok : step.phase === "committed")) return []
            const spans = []
            function add(c,span,old) {
                if (!span) return
                const id = old && c.beforeTrackId ? c.beforeTrackId : c.trackId
                const caption = id === "captions"
                const index = caption ? (root.seq.captions || []).findIndex(cue =>
                    cue.begin === span.begin && cue.end === span.end) : 0
                const audio = root.audioTracks.some(t => t.trackId === id)
                const names = root.english
                    ? {gainDb:"Gain",fadeInFrames:"Fade in",fadeOutFrames:"Fade out",fadeIn:"Fade in",fadeOut:"Fade out",pan:"Pan",opacity:"Opacity"}
                    : {gainDb:"增益",fadeInFrames:"淡入",fadeOutFrames:"淡出",fadeIn:"淡入",fadeOut:"淡出",pan:"声像",opacity:"不透明度"}
                const params = Object.keys(c.parameters || {}).filter(k => names[k])
                    .map(k => names[k] + " " + c.parameters[k].after).join(" · ")
                const label = preview ? (root.english ? "Preview" : "预演") : params
                spans.push({begin:span.begin,end:span.end,trackId:id,index:Math.max(index,0),
                    kind:caption ? "caption" : audio ? "audio" : "video", old, label})
            }
            for (const c of step.changes || []) {
                if (c.before && (!c.after || c.beforeTrackId !== c.trackId ||
                    c.before.begin !== c.after.begin || c.before.end !== c.after.end)) add(c,c.before,true)
                add(c,c.after,false)
            }
            return spans
        }
        Connections {
            target: backend
            function onAgentPresentationChanged() {
                if (!backend.agentWatching || !receiptLayer.outlines.length) return
                const entry = receiptLayer.outlines.find(e => !e.old) || receiptLayer.outlines[0]
                root.flowRect(entry,receiptLayer,true)
            }
        }
        Repeater {
            model: receiptLayer.outlines
            delegate: Item {
                required property var modelData
                readonly property rect slot: {
                    void root.width; void root.height; void root.seq
                    void videoPane.contentY; void audioPane.contentY; void captionLanes.contentY
                    return root.flowRect(modelData,receiptLayer,false)
                }
                x: slot.x; y: slot.y; width: slot.width; height: slot.height
                visible: width > 0 && height > 0
                opacity: modelData.old ? 0.65 : 1
                Shape {
                    id: outline
                    anchors.fill: parent
                    ShapePath {
                        strokeWidth: 2
                        strokeColor: modelData.old ? backend.displaySkin.text : backend.displaySkin.accentFill
                        fillColor: "transparent"
                        strokeStyle: receiptLayer.preview || modelData.old ? ShapePath.DashLine : ShapePath.SolidLine
                        dashPattern: [4,2]
                        startX: 1; startY: 1
                        PathLine { x: outline.width-1; y: 1 }
                        PathLine { x: outline.width-1; y: outline.height-1 }
                        PathLine { x: 1; y: outline.height-1 }
                        PathLine { x: 1; y: 1 }
                    }
                }
                Rectangle {
                    visible: modelData.label.length > 0 && parent.width > 34 && parent.height >= 17
                    x: 2; y: 1
                    width: Math.min(parent.width-4,operation.implicitWidth+8)
                    height: 16
                    color: backend.displaySkin.bgRaised
                    Text {
                        id: operation
                        text: modelData.label
                        font.pixelSize: 12
                        anchors.centerIn: parent
                        width: parent.width-6
                        elide: Text.ElideRight
                        color: backend.displaySkin.text
                    }
                }
            }
        }
    }
    property string pasteTrack: ""
    signal pasteTargetChangedByClick()
    signal pasteTargetReset()
    Item {
        anchors.fill: parent
        z: 10000
        PointHandler {
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onActiveChanged: if (active) {
                const focused = root.Window.activeFocusItem
                if (focused && (focused instanceof TextInput || focused instanceof TextEdit) &&
                    !focused.contains(focused.mapFromItem(root, point.position))) root.forceActiveFocus(Qt.MouseFocusReason)
                const row = root.rowAt(body.mapFromItem(root, point.position).y)
                if (row?.modelData.kind === "video") root.pasteTrack = row.modelData.trackId
                root.pasteTargetChangedByClick()
            }
        }
    }
    property var seq: ({})
    property var gainRange: null
    onSeqChanged: {
        gainRange = null
        gainDrop = null
    }
    Shortcut {
        sequence: "Esc"
        enabled: !!root.gainRange && !root.clipCaptured
        onActivated: root.gainRange = null
    }
    property string sequenceText
    property string sequenceProject
    required property var presentation
    function flowRect(entry, layer, follow) {
        const isCue = entry.kind === "caption"
        const pane = isCue ? captionLanes : entry.kind === "audio" ? audioPane : videoPane
        const row = isCue ? captionLanes.contentItem : pane.trackItem(entry.trackId)
        if (!row || !pane.visible) return Qt.rect(0,0,0,0)
        const top = isCue ? 20 * (ruler.layoutRows.offsets[entry.index] ?? 0) : 3
        const h = isCue ? 19 : row.mediaHeight - 6
        const widthPx = Math.max(isCue ? 1 : 8, (entry.end-entry.begin) * pixelsPerFrame)
        if (follow) {
            const y = row.mapToItem(pane,0,top).y
            if (y < 0 || y+h > pane.height)
                pane.contentY = Math.max(0, Math.min(pane.contentHeight-pane.height,pane.contentY+y-pane.height/2+h/2))
            if (xOf(entry.begin) >= pane.width-5 || xOf(entry.begin)+widthPx <= nameWidth)
                panTo(entry.begin*pixelsPerFrame-(pane.width-nameWidth)*.2)
        }
        const x = Math.max(nameWidth,xOf(entry.begin))
        const w = Math.min(pane.width,xOf(entry.begin)+widthPx)-x
        const y = row.mapToItem(pane,0,top).y
        if (w <= 0 || y+h <= 0 || y >= pane.height) return Qt.rect(0,0,0,0)
        return pane.mapToItem(layer,x,Math.max(y,0),w,Math.min(pane.height,y+h)-Math.max(0,y))
    }
    property real pixelsPerFrame: Number(backend.layoutValue("timelineScale", 0.8))
    // The open lane belongs to one explicit click, never to selection or layout settings.
    property var speedRow: null
    property string speedClipId: ""
    function closeSpeedLane() {
        speedClipId = ""
        speedRow = null
    }
    function toggleSpeedLane(row, cid) {
        const closing = speedClipId === cid
        closeSpeedLane()
        if (closing) return
        if (backend.selectedClipId !== cid) backend.chooseClip(cid, false, false)
        if (backend.selectedClipId !== cid) return
        speedRow = row
        speedClipId = cid
        Qt.callLater(row.trackPane.revealSpeed)
    }
    onSpeedRowChanged: if (!speedRow) speedClipId = ""
    onSequenceProjectChanged: closeSpeedLane()
    // Only follow a new selection. Repeated state notifications must not
    // undo manual scrolling, especially while dragging or adjusting gain.
    readonly property string focusClip: backend.selectedClipId
    onFocusClipChanged: if (focusClip) Qt.callLater(revealSelectedTrack)
    function revealSelectedTrack() {
        if (!focusClip || clipCaptured || speedRow || backend.selectedClips.length>1) return
        const clip=JSON.parse(backend.selectedClipJson || "{}")
        if (clip.clipId!==focusClip) return
        const pane=audioTracks.some(t=>t.trackId===clip.trackId)?audioPane:videoPane
        pane.revealTrack(clip.trackId)
    }
    Connections {
        target: backend
        function onSelectionChanged() {
            if (root.speedClipId && root.speedClipId !== backend.selectedClipId) root.closeSpeedLane()
            const range = root.gainRange
            if (range && range.id !== backend.selectedClipId && !range.spans?.[backend.selectedClipId])
                root.gainRange = null
        }
    }
    property int nameWidth: Math.max(88, Number(backend.layoutValue("trackNameWidth", 132)))
    property bool selectionFollows: Boolean(backend.layoutValue("selectionFollowsPlayhead",false))
    property var excludedTracks: ({})
    readonly property var trackFlags: backend.timelineTrackFlags
    property var trackBrush: null
    function commitTrackBrush(brush) {
        if (!brush || brush.revision !== backend.revision || brush.path !== backend.projectPath ||
            brush.sequenceId !== seq.sequenceId) return
        if (brush.field === "excluded") {
            const next = Object.assign({}, excludedTracks)
            for (const id of brush.ids) next[id] = brush.value
            excludedTracks = next
            syncSelection()
        } else {
            backend.setTrackFlags(brush.ids, brush.field, brush.value, brush.revision)
        }
    }
    Connections {
        target: root.Window.window
        function onActiveChanged() {
            if (!root.Window.window.active) root.trackBrush = null
        }
    }
    Shortcut {
        sequence: "Esc"
        enabled: !!root.trackBrush
        onActivated: root.trackBrush = null
    }
    function syncSelection() {
        if (backend.editTargetKind === "caption" || backend.editTargetKind === "note") return
        if (!selectionFollows || backend.activeMonitor !== "program" || clipCaptured ||
            pendingClipEdit || gainRange || root.Overlay.overlay.visible) return
        const frame = backend.playhead
        let hit = ""
        for (const group of [videoTracks,audioTracks]) {
            for (const lane of group) {
                if (lane.locked || excludedTracks[lane.trackId]) continue
                const clips = lane.clips || []
                let lo = 0, hi = clips.length
                while (lo < hi) {
                    const mid = (lo+hi) >>> 1
                    if (clips[mid].timeline.end <= frame) lo = mid+1
                    else hi = mid
                }
                if (lo < clips.length && clips[lo].timeline.begin <= frame) {
                    hit = clips[lo].clipId
                    break
                }
            }
            if (hit) break
        }
        if (hit !== backend.selectedClipId || backend.selectedClips.length > 1)
            backend.selectClip(hit)
    }
    component TrackButton: MdButton {
        id: trackControl
        required property string field
        required property var lane
        readonly property string laneId: lane.trackId
        readonly property bool stored: field === "excluded" ? !!root.excludedTracks[laneId]
            : !!(root.trackFlags[laneId]?.[field] ?? lane[field])
        readonly property bool staged: root.trackBrush?.field === field && root.trackBrush.ids.includes(laneId)
            ? root.trackBrush.value : stored
        primary: field === "excluded" || field === "hidden" ? !staged : staged
        function newBrush() {
            return {field, value: !stored, ids: [laneId], path: backend.projectPath,
                    revision: backend.revision, sequenceId: root.seq.sequenceId}
        }
        // Keyboard and accessibility activation still go through the original button.
        onClicked: if (!root.trackBrush) root.commitTrackBrush(newBrush())
        MouseArea {
            id: brushPointer
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton
            preventStealing: true
            onPressed: mouse => {
                root.takeOver()
                trackControl.forceActiveFocus(Qt.MouseFocusReason)
                const brush = trackControl.newBrush()
                brush.order = (brush.field === "excluded" ? videoPane.visibleTrackIds().concat(audioPane.visibleTrackIds())
                    : brush.field === "hidden" ? videoPane.visibleTrackIds() : audioPane.visibleTrackIds())
                brush.origin = brush.order.indexOf(trackControl.laneId)
                if (brush.origin >= 0) root.trackBrush = brush
            }
            function paintAt(mx, my) {
                const brush = root.trackBrush
                if (!brush || mx < 0 || mx >= width) return false
                const pos = mapToItem(body, mx, my)
                const row = root.rowAt(pos.y)
                if (!row) return false
                const index = brush.order.indexOf(row.modelData.trackId)
                if (index < 0) return false
                if (!brush.ids.includes(row.modelData.trackId)) {
                    // Include rows skipped by coalesced pointer events. Reversing
                    // direction only extends the painted interval, never toggles it.
                    const ids = brush.order.slice(Math.min(index, brush.origin), Math.max(index, brush.origin)+1)
                    root.trackBrush = Object.assign({}, brush, {ids: Array.from(new Set(brush.ids.concat(ids)))})
                }
                return true
            }
            onPositionChanged: mouse => { if (pressed) paintAt(mouse.x, mouse.y) }
            onReleased: mouse => {
                const brush = paintAt(mouse.x, mouse.y) ? root.trackBrush : null
                root.trackBrush = null
                root.commitTrackBrush(brush)
            }
            onCanceled: root.trackBrush = null
        }
        width: 22
        height: Math.min(22,parent.height-3)
        anchors.verticalCenter: parent.verticalCenter
        pixelSize: 11
        padding: 0
        leftPadding: 0
        rightPadding: 0
    }
    property real scrollX: 0
    property bool rippleTrim: Boolean(backend.layoutValue("rippleTrim",false))
    property bool snapEnabled: Boolean(backend.layoutValue("timelineSnap", true))
    MdDialog {
        id: marker
        parent: Overlay.overlay
        heading: "时间线标记"
        property int frame: 0
        property string mode: "timeline"
        property string ownerId: ""
        function showAt(pos) {
            const m=backend.timelineMarkers.find(m=>m.frame===pos)
            mode=m?.binding || "timeline"
            ownerId=m?.clipId || ""
            backend.pause()
            frame=pos
            markerName.text=m?.name || ("标记 "+pos)
            open()
            markerName.forceActiveFocus()
            markerName.selectAll()
        }
        contentItem: RowLayout {
            TextField {
                id: markerName
                Layout.fillWidth:true
                color:backend.displaySkin.text
                maximumLength:120
                background:Rectangle { color:backend.displaySkin.bgSunken;radius:3 }
                onAccepted: if (markerName.text.trim() && backend.setMarker(marker.frame,markerName.text,marker.mode,marker.ownerId)) marker.close()
            }
            MdButton {
                text: marker.mode==="fixed" ? "固定" : marker.mode==="clip" ? "随片段" : "随时间线"
                onClicked: {
                    marker.mode=marker.mode==="timeline" ? (backend.selectedClipId ? "clip" : "fixed") :
                                marker.mode==="clip" ? "fixed" : "timeline"
                    marker.ownerId=marker.mode==="clip" ? backend.selectedClipId : ""
                }
            }
            MdButton { text:"移除";onClicked:if (backend.setMarker(marker.frame,"")) marker.close() }
            MdButton { text:"确定";enabled:!!markerName.text.trim();onClicked:if (backend.setMarker(marker.frame,markerName.text,marker.mode,marker.ownerId)) marker.close() }
        }
    }
    MdDialog {
        id: rangeDraft
        objectName:"rangeDraft"
        parent:Overlay.overlay
        property var report:({})
        function present(action,label) {
            report=backend.previewRangeEdit(action)
            if (report.range) {heading=label+"  "+report.range+" · "+report.frames+" 帧";open()}
        }
        onClosed:backend.cancelRangeEdit()
        contentItem: ColumnLayout {
            ListView {
                Layout.preferredHeight:Math.min(265,count*26)
                Layout.fillWidth:true
                model:rangeDraft.report.changes||[]
                clip:true
                ScrollBar.vertical:ScrollBar {}
                delegate:Text {
                    required property string modelData
                    text:modelData
                    textFormat:Text.PlainText
                    height:26
                    color:backend.displaySkin.text
                }
            }
            RowLayout {
                Layout.alignment:Qt.AlignRight
                MdButton {text:"取消";onClicked:rangeDraft.close()}
                MdButton {text:"应用";onClicked:{backend.applyRangeEdit();rangeDraft.close()}}
            }
        }
    }
    MdDialog {
        id: roll
        objectName:"rollDialog"
        heading:"滚动修剪"
        parent:Overlay.overlay
        initialWidth: 780
        property var range:({})
        property int offset:0
        property int rendered:0
        property bool valid:false
        property bool busy:backend.trimState==="busy"
        function showCut() {
            if (busy) return
            range=backend.rollLimits()
            offset=0
            valid=false
            open()
            if (range.clip) preview()
        }
        function preview() {
            rendered=offset
            valid=backend.rollAt(range.clip,range.revision,offset,true)
        }
        Timer {id:debounce;interval:125;onTriggered:if (roll.visible && !roll.busy) roll.preview()}
        onBusyChanged:if (!busy && visible && rendered!==offset) debounce.restart()
        onOffsetChanged:if (visible && range.clip) {valid=false;debounce.restart()}
        contentItem:ColumnLayout {
            Text {
                Layout.fillWidth:true
                color:backend.displaySkin.text
                text:!roll.range.clip?"请选择有相邻片段的未锁定剪点":roll.busy?"正在读取剪点":
                    !roll.valid || backend.trimState==="error"?"请检查素材、轨道关联与可用余量":
                    "偏移 "+roll.offset+" 帧     可向前 "+roll.range.in+" 帧     向后 "+roll.range.out+" 帧"
            }
            RowLayout {
                visible:!!roll.range.clip
                Repeater {
                    model:2
                    ColumnLayout {
                        required property int index
                        Image {
                            Layout.fillWidth:true
                            Layout.preferredHeight:195
                            fillMode:Image.PreserveAspectFit
                            cache:false
                            source:roll.valid && !roll.busy && backend.trimState!=="error" ?
                                "image://monitor/cut/"+(parent.index?"right/":"left/")+backend.trimState:""
                        }
                        Text {
                            color:backend.displaySkin.text
                            text:(parent.index?"后段首帧 ":"前段尾帧 ")+((roll.range.cut||0)+roll.offset+parent.index-1)
                        }
                    }
                }
            }
            RowLayout {
                visible:!!roll.range.clip
                MdButton {text:"−1";enabled:roll.offset> -roll.range.in;onClicked:roll.offset--}
                Slider {
                    Layout.fillWidth:true
                    from:-(roll.range.in||0);to:roll.range.out||0
                    stepSize:1;value:roll.offset
                    onMoved:roll.offset=Math.round(value)
                }
                MdButton {text:"+1";enabled:roll.offset<roll.range.out;onClicked:roll.offset++}
                MdButton {text:"取消";onClicked:roll.close()}
                MdButton {
                    text:"应用"
                    enabled:roll.valid && !roll.busy && roll.offset!==0 && roll.offset===roll.rendered && backend.trimState!=="error"
                    onClicked:if (backend.rollAt(roll.range.clip,roll.range.revision,roll.offset,false)) roll.close()
                }
            }
        }
    }
    MdDialog {
        id: duck
        objectName:"duckDialog"
        initialWidth: 530
        parent: Overlay.overlay
        heading:"配乐避让对白"
        property var points:[]
        property int rev:0
        property string music:""
        property string speech:""
        property bool busy:false
        property string message:""
        function resetPreview() {
            backend.cancelDuck()
            points=[];message="";busy=false
        }
        function run(bypass) {
            if (backend.applyDuck(music,rev,bypass)) close()
            else message=backend.statusText
        }
        onClosed:resetPreview()
        Connections {
            target:backend
            function onDuckPreviewReady(points,message) {
                duck.busy=false
                duck.message=message
                duck.points=points
                graph.requestPaint()
            }
        }
        onAboutToShow: {
            rev=backend.revision
            music=backend.selectedClipId
            resetPreview()
            speech=""
        }
        contentItem: ColumnLayout {
            RowLayout {
                MdButton {
                    text:root.audioTracks.find(t=>t.trackId===duck.speech)?.name || duck.speech || "选择对白轨"
                    onClicked:dialogues.popup()
                    MdMenu {
                        id:dialogues
                        Repeater {
                            model:root.audioTracks
                            MenuItem {
                                required property var modelData
                                text:modelData.name || modelData.trackId
                                enabled:!(root.trackFlags[modelData.trackId]?.muted ?? modelData.muted) && !modelData.clips.some(c=>c.clipId===duck.music)
                                onTriggered:{duck.speech=modelData.trackId;duck.resetPreview()}
                            }
                        }
                    }
                }
                Text {text:"降低 dB";color:backend.displaySkin.text}
                TextField {
                    id:depth;text:"12";Layout.preferredWidth:48
                    color:backend.displaySkin.text
                    validator:IntValidator{bottom:1;top:48}
                    onTextEdited:duck.resetPreview()
                    background:Rectangle {color:backend.displaySkin.bgSunken;radius:4}
                }
                Text {text:"缓变帧";color:backend.displaySkin.text}
                TextField {
                    id:ramp;text:"6";Layout.preferredWidth:48
                    color:backend.displaySkin.text
                    validator:IntValidator{bottom:1;top:300}
                    onTextEdited:duck.resetPreview()
                    background:Rectangle {color:backend.displaySkin.bgSunken;radius:4}
                }
            }
            Canvas {
                id:graph
                Layout.fillWidth:true;Layout.preferredHeight:90
                visible:duck.points.length>0
                onVisibleChanged:if (visible) requestPaint()
                onPaint: {
                    const ctx=getContext("2d")
                    ctx.fillStyle=backend.displaySkin.bgSunken
                    ctx.fillRect(0,0,width,height)
                    ctx.strokeStyle=backend.displaySkin.accentFill
                    ctx.lineWidth=2
                    ctx.beginPath()
                    for (const point of duck.points) ctx.lineTo(point.x*width,5-point.db/48*(height-10))
                    ctx.stroke()
                }
            }
            Text {
                Layout.fillWidth:true;wrapMode:Text.Wrap;color:backend.displaySkin.text
                visible:!!text
                text:duck.busy?"正在分析对白…":duck.message
            }
            Text {
                Layout.fillWidth:true;elide:Text.ElideRight;color:backend.displaySkin.text
                visible:duck.points.length>0
                text:{
                    let spans=[]
                    for(let i=0;i<duck.points.length-1;i++) {
                        const a=duck.points[i], b=duck.points[i+1]
                        if(a.db<0 && a.db===b.db) spans.push(a.frame+"–"+(b.frame-1))
                    }
                    return "降低 "+depth.text+" dB　帧 "+spans.join("、")
                }
            }
            RowLayout {
                MdButton {
                    text:"移除避让"
                    visible:root.audioTracks.some(t=>t.clips.some(c=>c.clipId===duck.music && c.audio.duck && c.audio.duck.length))
                    enabled:!duck.busy
                    onClicked:duck.run(true)
                }
                Item {Layout.fillWidth:true}
                MdButton {text:"取消";onClicked:duck.close()}
                MdButton {
                    objectName:"duckPreview"
                    text:"预演包络";enabled:!duck.busy && !!duck.speech && depth.acceptableInput && ramp.acceptableInput
                    onClicked:{
                        duck.resetPreview();duck.busy=true
                        backend.previewDuck(duck.music,duck.speech,Number(depth.text),Number(ramp.text),duck.rev)
                    }
                }
                MdButton {objectName:"duckApply";text:"应用";primary:true;enabled:!duck.busy && duck.points.length>0;onClicked:duck.run(false)}
            }
        }
    }
    MdDialog {
        id: voice
        objectName: "voiceDialog"
        parent: Overlay.overlay
        heading: "录制旁白"
        property bool busy: !!backend.voiceState
        property var inputs: []
        property int device: 0
        onAboutToShow: {device=0;inputs=[""].concat(Array.from(backend.voiceDevices()))}
        onAboutToHide: if (busy) backend.endVoice(false)
        closePolicy: busy ? Popup.NoAutoClose : Popup.CloseOnEscape | Popup.CloseOnPressOutside
        contentItem: ColumnLayout {
            MdButton {
                Layout.fillWidth: true
                text: voice.inputs[voice.device] || "系统默认麦克风"
                enabled: !voice.busy
                onClicked: voiceMenu.popup()
                MdMenu {
                    id: voiceMenu
                    Repeater {
                        model:voice.inputs
                        MenuItem {
                            required property int index
                            required property string modelData
                            text:modelData || "系统默认麦克风"
                            onTriggered:voice.device=index
                        }
                    }
                }
            }
            RowLayout {
                enabled: !voice.busy
                Text {text:"倒数（秒）";color:backend.displaySkin.text}
                TextField {
                    id: count
                    text:"3"
                    Layout.preferredWidth:50
                    color:backend.displaySkin.text
                    validator:IntValidator {bottom:0;top:10}
                    background:Rectangle {color:backend.displaySkin.bgSunken;radius:4}
                }
                Text {text:"延迟补偿（毫秒）";color:backend.displaySkin.text}
                TextField {
                    id: delay
                    text:"0"
                    Layout.preferredWidth:60
                    color:backend.displaySkin.text
                    validator:IntValidator {bottom:0;top:2000}
                    background:Rectangle {color:backend.displaySkin.bgSunken;radius:4}
                }
            }
            Text {Layout.fillWidth:true;wrapMode:Text.Wrap;color:backend.displaySkin.text;text:backend.voiceState || backend.statusText}
            RowLayout {
                MdButton {text:"取消";onClicked:{if (voice.busy) backend.endVoice(false);voice.close()}}
                MdButton {
                    visible:!voice.busy
                    text:"重录并静音上一条"
                    enabled:count.acceptableInput && delay.acceptableInput
                    onClicked:backend.beginVoice(voice.inputs[voice.device],Number(count.text),Number(delay.text),true)
                }
                MdButton {
                    text:voice.busy?"停止并保存":"开始录音"
                    enabled:voice.busy ? backend.voiceState.startsWith("正在") : count.acceptableInput && delay.acceptableInput
                    onClicked: {
                        if (voice.busy) { if (backend.endVoice(true)) voice.close() }
                        else backend.beginVoice(voice.inputs[voice.device],Number(count.text),Number(delay.text),false)
                    }
                }
            }
        }
    }
    MdDialog {
        id: processingDialog
        parent: Overlay.overlay
        heading: "处理片段"
        initialWidth: 475
        property bool pitch:true
        function run(op,value) {
            if (backend.processClip(op,value,pitch)) close()
        }
        component ValueBox: TextField {
            Layout.preferredWidth: 70
            selectByMouse: true
            color:backend.displaySkin.text
            background:Rectangle {color:backend.displaySkin.bgSunken;radius:4;border.color:backend.displaySkin.border}
        }
        contentItem:ColumnLayout {
            RowLayout {
                ValueBox { id:speedPercent;text:"100";validator:IntValidator{bottom:50;top:200} }
                Text {text:"%";color:backend.displaySkin.text}
                MdButton {text:"保持音调";flat:!processingDialog.pitch;onClicked:processingDialog.pitch=!processingDialog.pitch}
                MdButton {text:"变速";enabled:speedPercent.acceptableInput;onClicked:processingDialog.run("speed",Number(speedPercent.text)/100)}
            }
            RowLayout {
                MdButton {text:"倒放";onClicked:processingDialog.run("reverse",1)}
                MdButton {text:"定格播放头画面";onClicked:processingDialog.run("freeze",1)}
            }
            RowLayout {
                ValueBox {id:amount;text:"12";validator:IntValidator{bottom:1;top:97}}
                Text {text:"dB";color:backend.displaySkin.text}
                MdButton {text:"降噪";enabled:amount.acceptableInput;onClicked:processingDialog.run("denoise",Number(amount.text))}
            }
            RowLayout {
                ValueBox {id:loudness;text:"-16";validator:IntValidator{bottom:-36;top:-5}}
                Text {text:"LUFS";color:backend.displaySkin.text}
                MdButton {text:"响度归一";enabled:loudness.acceptableInput;onClicked:processingDialog.run("normalize",Number(loudness.text))}
            }
            Text {Layout.fillWidth:true;elide:Text.ElideRight;color:backend.displaySkin.text;text:backend.statusText}
        }
    }
    MdDialog {
        id: dissolve
        objectName: "transitionEditor"
        parent: Overlay.overlay
        property int limit:0
        heading:"剪点转场"
        property int expected:0
        property string kind:"dissolve"
        property string owner:""
        property bool exists:false
        onOpened:{
            owner=backend.selectedClipId
            expected=backend.revision
            const fx=JSON.parse(backend.selectedClipJson||"{}").transform?.transition
            exists=!!fx?.id
            kind=fx?.type||"dissolve"
            limit=backend.transitionFrames(0,kind)
            blendFrames.text=String(fx?.frames||Math.min(limit,12))
        }
        contentItem: ColumnLayout {
            Text {
                color:backend.displaySkin.text
                text:dissolve.limit?"可用余量 "+dissolve.limit+" 帧":"请检查相邻剪点、锁轨及下一片段的源入点"
            }
            RowLayout {
                Repeater {
                    model:[["叠化","dissolve"],["淡黑","black"],["淡白","white"],["擦除","wipe"],["声音交叉","audio"]]
                    MdButton {
                        required property var modelData
                        text:modelData[0]
                        flat:dissolve.kind!==modelData[1]
                        onClicked:{dissolve.kind=modelData[1];dissolve.limit=backend.transitionFrames(0,dissolve.kind)}
                    }
                }
            }
            Slider {
                Layout.fillWidth:true
                from:1
                objectName:"transitionLength"
                to:Math.max(1,dissolve.limit)
                stepSize:1
                value:Number(blendFrames.text)
                onMoved:blendFrames.text=String(Math.round(value))
            }
            RowLayout {
                MdButton {text:"移除";enabled:dissolve.exists;onClicked:if(dissolve.owner===backend.selectedClipId &&
                    backend.transitionFrames(0,"remove",dissolve.expected)) dissolve.close()}
                TextField {
                    id:blendFrames
                    objectName:"transitionFrameCount"
                    Layout.preferredWidth:80
                    color:backend.displaySkin.text
                    validator:IntValidator {bottom:1;top:dissolve.limit}
                    background:Rectangle {color:backend.displaySkin.bgSunken;radius:3}
                }
                Text {text:"帧";color:backend.displaySkin.text}
                MdButton {text:"取消";onClicked:dissolve.close()}
                MdButton {objectName:"transitionApply";text:"确定";enabled:dissolve.limit>0 && blendFrames.acceptableInput;onClicked:if (dissolve.owner===backend.selectedClipId && backend.transitionFrames(Number(blendFrames.text),dissolve.kind,dissolve.expected)) dissolve.close()}
            }
        }
    }
    property bool autoFollow: Boolean(backend.layoutValue("autoFollow",true))
    Connections {
        target: backend
        function onPlayheadChanged() {
            if (root.selectionFollows) root.syncSelection()
            if (!root.autoFollow || !backend.playing || backend.activeMonitor!=="program" ||
                    root.clipCaptured || root.gainRange) return
            const x=root.xOf(backend.playhead)
            if (x>root.width-20 || x<root.nameWidth)
                root.panTo(backend.playhead*root.pixelsPerFrame-(root.width-root.nameWidth)*0.2)
        }
        function onTimelineCommand(command) {
            if (command==="timeline.leftRipple" || command==="timeline.rightRipple") {
                if (!root.pendingClipEdit && !dragGhost.shown && !rangeDraft.visible)
                    backend.previewRangeEdit(command)
                return
            }
            if (command==="timeline.marker") {backend.quickMarker();return}
            if (command==="timeline.follow") {
                root.autoFollow=!root.autoFollow
                backend.setLayoutValue("autoFollow",root.autoFollow)
            } else if (command==="timeline.fit") {
                root.toggleFit()
            } else if (command==="timeline.zoomIn" || command==="timeline.zoomOut") {
                if (!root.clipCaptured && !root.trackBrush && !root.assetGesture && !root.pendingClipEdit)
                    root.zoomAt(root.pixelsPerFrame * (command==="timeline.zoomIn" ? 1.25 : 0.8), root.zoomAnchorX())
            } else if (command==="timeline.range") {
                let marked=backend.programOut>backend.programIn
                let a=marked?backend.programIn:0, b=marked?backend.programOut:root.lastFrame
                root.zoomAt((root.width-root.nameWidth-24)/Math.max(1,b-a),root.nameWidth)
                root.panTo(a*root.pixelsPerFrame-8)
            } else {
                const forward=command==="timeline.next" || command==="timeline.nextMark"
                let edges=command.endsWith("Mark") ? backend.timelineMarkers.slice() : root.snapEdges.slice()
                if (!forward) edges.reverse()
                let edge=edges.find(e=>forward?e.frame>backend.playhead:e.frame<backend.playhead)
                if (!edge) return
                backend.activateMonitor("program")
                backend.setPlayhead(Math.min(edge.frame,Math.max(0,root.lastFrame-1)))
                root.panTo(backend.playhead*root.pixelsPerFrame-(root.width-root.nameWidth)/2)
            }
        }
    }
    property int snapGuideFrame: -1
    property var pendingClipEdit: null
    property bool assetGesture: false
    readonly property bool showingDrop: dragGhost.shown
    MdDialog {
        id: conflict
        objectName: "timelineConflict"
        parent: Overlay.overlay
        heading: "时间线已更新"
        closePolicy: Popup.CloseOnEscape
        property var draft: null
        property var report: ({})
        property bool attempted: false
        function present(edit, result) {
            draft = edit
            report = result
            attempted = false
            open()
            review.forceActiveFocus()
        }
        function reviewDraft() {
            const preview = !report.ok
            const result = backend.finishTimelineGesture(draft, report.revision, preview)
            if (result.ok && !preview) { close(); return }
            report = result
            attempted = !result.conflict
        }
        onClosed: draft = null
        contentItem: ColumnLayout {
            Text {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                color: backend.displaySkin.text
                text: {
                    const d=conflict.draft, r=conflict.report
                    if (!d) return ""
                    const before=d.clipId ? "　"+d.originTrack+"  ["+d.originBegin+", "+d.originEnd+")" : ""
                    const now=d.clipId ? "　"+(r.range || "片段已删除或替换") : ""
                    return "拖动前 · 版本 "+d.revision+before+"\n当前 · 版本 "+r.revision+now
                            +"\n草稿　"+d.trackId+"  ["+d.begin+", "+d.end+")"
                }
            }
            Text {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: conflict.attempted
                text: conflict.report.ok ? "预演通过，可应用草稿" : "无法应用，请检查素材、已选片段、轨道锁定和目标空位"
                color: backend.displaySkin.text
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                MdButton { text: "放弃草稿"; onClicked: conflict.close() }
                MdButton {
                    id: review
                    text: conflict.report.ok ? "应用草稿" : "重新预演"
                    enabled: !!conflict.report.available
                    onClicked: conflict.reviewDraft()
                }
            }
        }
    }
    MdSilenceDialog {
        id: silenceDialog
        frameRate: root.frameRate
    }
    property var editingTrack: ({})
    MdDialog {
        id: mix
        parent: Overlay.overlay
        property bool trackMode: false
        property string key: ""
        heading: trackMode ? "轨道混音" : "片段混音"
        function load(item,track) {
            trackMode=track
            key=track ? item.trackId : item.clipId
            const values=track ? item : item.audio
            gain.text=String(Math.round(values.gainDb*100)/100)
            panInput.text=String(Math.round((values.pan||0)*100))
            muted.checked=!!values.muted
            fadeIn.text=String(values.fadeInFrames||0)
            fadeOut.text=String(values.fadeOutFrames||0)
            open()
        }
        onOpened: applyMix.forceActiveFocus()
        component NumberInput: TextField {
            Layout.preferredWidth: 80
            selectByMouse: true
            color: backend.displaySkin.text
            background: Rectangle { color: backend.displaySkin.bgSunken; radius: 4; border.color: backend.displaySkin.border }
        }
        contentItem: ColumnLayout {
            spacing: 10
            RowLayout {
                Text { text: "增益 dB"; color: backend.displaySkin.text }
                NumberInput { id: gain; validator: DoubleValidator { bottom: -96; top: 24; decimals: 2; locale: "C" } }
                Text { text: "声像 %"; color: backend.displaySkin.text }
                NumberInput { id: panInput; validator: IntValidator { bottom: -100; top: 100 } }
            }
            RowLayout {
                visible: !mix.trackMode
                Text { text: "淡入帧数"; color: backend.displaySkin.text }
                NumberInput { id: fadeIn; validator: IntValidator { bottom: 0 } }
                Text { text: "淡出帧数"; color: backend.displaySkin.text }
                NumberInput { id: fadeOut; validator: IntValidator { bottom: 0 } }
            }
            RowLayout {
                MdButton { id: muted; checkable: true; text: checked?"取消静音":"静音"; flat: !checked }
                MdButton { text: "复位"; onClicked: { gain.text=panInput.text=fadeIn.text=fadeOut.text="0"; muted.checked=false } }
                Item { Layout.fillWidth: true }
                MdButton {
                    id: applyMix
                    text: "确定"
                    enabled: gain.acceptableInput && panInput.acceptableInput && fadeIn.acceptableInput && fadeOut.acceptableInput
                    onClicked: if (backend.setMix(mix.trackMode,mix.key,Number(gain.text),Number(panInput.text)/100,muted.checked,Number(fadeIn.text),Number(fadeOut.text))) mix.close()
                }
            }
        }
    }
    MdDialog {
        id: trackSettings
        parent: Overlay.overlay
        heading: "轨道 · " + (root.editingTrack.trackId || "")
        property var row: root.editingTrack
        function change(op,val) {
            const id = row.trackId
            close()
            backend.editTrack(id,op,String(val))
        }
        onOpened: { trackName.text = row.name || row.trackId; saveName.forceActiveFocus() }
        contentItem: ColumnLayout {
            spacing: 10
            RowLayout {
                TextField {
                    id: trackName
                    Layout.fillWidth: true
                    color: backend.displaySkin.text
                    background: Rectangle { radius: 4; color: backend.displaySkin.bgSunken }
                }
                MdButton { id: saveName; text: "重命名"; onClicked: trackSettings.change("rename",trackName.text) }
            }
            RowLayout {
                MdButton { text: trackSettings.row.target?"取消目标":"设为目标"; onClicked: trackSettings.change("target",trackSettings.row.target?0:1) }
                MdButton { text: trackSettings.row.solo?"取消独听":"独听"; onClicked: trackSettings.change("solo",trackSettings.row.solo?0:1) }
                MdButton { visible: trackSettings.row.kind==="video"; text: trackSettings.row.hidden?"显示":"隐藏"; onClicked: trackSettings.change("hidden",trackSettings.row.hidden?0:1) }
                MdButton { text: trackSettings.row.locked?"解锁":"锁定"; onClicked: { backend.setTrackLocked(trackSettings.row.trackId,!trackSettings.row.locked); trackSettings.close() } }
            }
            RowLayout {
                MdButton { text:"粘贴至此轨"; onClicked:if(backend.pasteToTrack(trackSettings.row.trackId,false)) trackSettings.close() }
                MdButton { text:"推移粘贴"; onClicked:if(backend.pasteToTrack(trackSettings.row.trackId,true)) trackSettings.close() }
            }
            RowLayout {
                MdButton { text: "混音"; onClicked: { trackSettings.close(); mix.load(root.editingTrack,true) } }
                MdButton { text: "上移"; onClicked: trackSettings.change("up","") }
                MdButton { text: "下移"; onClicked: trackSettings.change("down","") }
                MdButton { text: "添加同类轨"; onClicked: { backend.invokeAction(trackSettings.row.kind==="video"?"track.addVideo":"track.addAudio"); trackSettings.close() } }
                MdButton {
                    objectName: "removeTimelineTrack"
                    text: "删除轨道"
                    enabled: !trackSettings.row.locked &&
                             (trackSettings.row.kind === "video" ? root.videoTracks : root.audioTracks).length > 1
                    onClicked: {
                        if (trackSettings.row.clips.length === 0) trackSettings.change("remove", 0)
                        else deleteTrack.open()
                    }
                }
            }
        }
    }
    MdDialog {
        id: deleteTrack
        objectName: "confirmTrackRemoval"
        parent: Overlay.overlay
        heading: "删除 " + (root.editingTrack.trackId||"") + " 及其中 " + (root.editingTrack.clips||[]).length + " 个片段？"
        contentItem: RowLayout {
            Item { Layout.fillWidth: true }
            MdButton { objectName: "cancelTrackRemoval"; text: "取消"; onClicked: deleteTrack.close() }
            MdButton { text: "确定"; onClicked: { deleteTrack.close(); trackSettings.change("remove",root.editingTrack.clips.length) } }
        }
    }
    property bool dropFeedbackPresented: false
    readonly property var allTracks: videoTracks.concat(audioTracks)
    readonly property var snapEdges: {
        const edges = [{frame: 0}]
        for (const track of allTracks) {
            for (const clip of track.clips || []) {
                edges.push({frame: clip.timeline.begin, clip: clip})
                edges.push({frame: clip.timeline.end, clip: clip})
            }
        }
        return edges.sort((a, b) => a.frame - b.frame)
    }
    // A preview lives until commit has replaced the sequence or the gesture is cancelled.
    property var trimDraft: null
    property var trackHeights: ({})
    readonly property var videoTracks: (seq.videoTracks || []).slice().reverse()
    readonly property var audioTracks: seq.audioTracks || []
    MdLayerEditor {id: adjustmentEditor}
    property string selectedAdjustment: ""
    property string selectedNoteId: ""
    property string hoveredNoteId: ""
    property bool noteFocusActive: false
    onNoteFocusActiveChanged: backend.setEditTargetNote(noteFocusActive)
    property bool noteListOpen: false
    property var noteDrag: null
    readonly property var notesModel: backend.timelineNotes || []
    readonly property bool canDeleteFocusedNote: noteFocusActive && !!selectedNoteId &&
        notesModel.some(n => n.id === selectedNoteId)
    readonly property bool notesWideLayout: root.width >= 760
    readonly property int noteListWidth: (noteListOpen && notesWideLayout) ? 240 : 0
    readonly property int noteListHeight: (noteListOpen && !notesWideLayout)
        ? Math.min(180, Math.max(110, Math.round((root.height - timelineHead.height) * 0.36))) : 0
    readonly property var noteLayout: {
        const list = notesModel || []
        const laneEnds = []
        const rowOf = {}
        for (const n of list) {
            let lane = laneEnds.findIndex(end => end <= n.begin)
            if (lane < 0) { lane = laneEnds.length; laneEnds.push(n.end) }
            else laneEnds[lane] = n.end
            rowOf[n.id] = lane
        }
        return { lanes: laneEnds.length, rowOf }
    }
    readonly property var activeGuideNote: {
        if (noteDrag) return { begin: noteDrag.begin, end: noteDrag.end, id: noteDrag.id }
        if (hoveredNoteId) {
            const h = notesModel.find(n => n.id === hoveredNoteId)
            if (h) return h
        }
        if (selectedNoteId) return notesModel.find(n => n.id === selectedNoteId) || null
        return null
    }
    function formatNoteTc(frame) {
        const fps = Math.max(1, Math.round(root.frameRate))
        const f = Math.max(0, Math.floor(frame))
        const ff = f % fps
        const tot = Math.floor(f / fps)
        const ss = tot % 60
        const mm = Math.floor(tot / 60) % 60
        const hh = Math.floor(tot / 3600)
        const p = n => (n < 10 ? "0" : "") + n
        return p(hh) + ":" + p(mm) + ":" + p(ss) + ":" + p(ff)
    }
    function defaultNoteEnd(beginFrame) {
        return Math.max(beginFrame + 1, beginFrame + Math.max(1, Math.round(root.frameRate * 3)))
    }
    function selectNote(noteId, clearClips) {
        selectedNoteId = noteId || ""
        noteFocusActive = !!selectedNoteId
        if (selectedNoteId && clearClips !== false) backend.selectClip("")
        if (selectedNoteId && noteListOpen) {
            const idx = notesModel.findIndex(n => n.id === selectedNoteId)
            if (idx >= 0) Qt.callLater(() => notesListView.positionViewAtIndex(idx, ListView.Contain))
        }
    }
    function revealNoteRange(b, e) {
        const span = Math.max(40, body.width - root.nameWidth)
        const x1 = root.xOf(b)
        const x2 = root.xOf(e)
        if (x1 < root.nameWidth || x1 > body.width - 36 || (x2 > body.width && (x2 - x1) <= span - 32))
            root.panTo(b * root.pixelsPerFrame - 24)
    }
    function jumpToNote(noteId) {
        if (noteDrag) return
        const note = notesModel.find(n => n.id === noteId)
        if (!note) return
        takeOver()
        backend.activateMonitor("program")
        selectNote(note.id, true)
        backend.setPlayhead(note.begin)
        revealNoteRange(note.begin, note.end)
    }
    function deleteNoteById(noteId) {
        if (!noteId) return false
        const res = backend.deleteTimelineNote(noteId, backend.revision)
        if (res && res.ok) {
            if (selectedNoteId === noteId) { selectedNoteId = ""; noteFocusActive = false }
            return true
        }
        return false
    }
    function deleteFocusedNote() {
        return canDeleteFocusedNote ? deleteNoteById(selectedNoteId) : false
    }
    function cancelNoteDrag() {
        if (!noteDrag) return
        noteDrag = null
        root.snapGuideFrame = -1
        backend.endTimelineGesture()
    }
    onNotesModelChanged: {
        if (selectedNoteId && !notesModel.some(n => n.id === selectedNoteId)) {
            selectedNoteId = ""
            noteFocusActive = false
        }
        if (hoveredNoteId && !notesModel.some(n => n.id === hoveredNoteId)) hoveredNoteId = ""
    }
    Connections {
        target: backend
        function onSelectionChanged() {
            if (backend.selectedClipId) root.noteFocusActive = false
        }
    }
    readonly property int layerExtent:[...(seq.adjustments || []),...(seq.nested || []),...(notesModel || [])].reduce((n,a)=>Math.max(n,a.end),0)
    readonly property real frameRate: seq.frameRate ? seq.frameRate.num / seq.frameRate.den : 24
    readonly property int lastFrame: videoTracks.concat(audioTracks).reduce((end, track) =>
        (track.clips || []).reduce((trackEnd, clip) => clip.enabled === false ? trackEnd : Math.max(trackEnd, clip.timeline.end), end), 0)
    // An adjustment is visible and editable beyond the last shot. It never
    // manufactures black frames or lengthens the playable media.
    readonly property real maxScroll: Math.max(200, Math.max(lastFrame,layerExtent) + Math.ceil(frameRate * 2)) * pixelsPerFrame

    function reload() {
        if (marquee.owner && (marquee.path !== backend.projectPath || marquee.revision !== backend.revision)) marquee.cancel()
        // Keep the pressed delegate alive if an earlier writer finishes mid-drag.
        if (clipCaptured && sequenceProject === backend.projectPath) { reloadDeferred=true; return }
        reloadDeferred=false
        if (sequenceProject !== backend.projectPath && conflict.visible) conflict.close()
        const next = backend.sequenceJson || "{}"
        if (next === sequenceText && sequenceProject === backend.projectPath) return
        trackBrush = null
        const incoming = JSON.parse(next)
        if (sequenceProject !== backend.projectPath || seq.sequenceId !== incoming.sequenceId) {
            root.cancelNoteDrag()
            root.selectedNoteId = ""
            root.hoveredNoteId = ""
            root.noteFocusActive = false
            if (noteDialog.visible) { noteDialog.restoreFocusOnClose = false; noteDialog.close() }
            root.pasteTrack = ""
            root.pasteTargetReset()
            // A temporary overview must not become another sequence's manual zoom.
            if (fitRestoreScale > 0) {
                pixelsPerFrame = fitRestoreScale
                panTo(0)
            }
            fitRestoreScale = 0
        }
        if (sequenceProject !== backend.projectPath) excludedTracks = ({})
        sequenceProject = backend.projectPath
        sequenceText = next
        seq = incoming
        const heights = {}
        const fallback = Number(backend.layoutValue("trackHeight", 46))
        for (const track of videoTracks.concat(audioTracks))
            heights[track.trackId] = boundedHeight(Number(backend.layoutValue("trackHeight." + track.trackId, fallback)))
        trackHeights = heights
        if (selectionFollows) Qt.callLater(root.syncSelection)
    }
    function boundedHeight(height) { return Math.max(18, Math.min(120, Math.round(height))) }
    Connections {
        target:backend
        function onAdjustmentSelected(trackId) {
            Qt.callLater(videoPane.revealTrack,trackId)
        }
    }
    function resizeTrack(trackId, height) {
        const next = Object.assign({}, trackHeights)
        next[trackId] = boundedHeight(height)
        trackHeights = next
    }
    function frameAt(x) { return Math.max(0, Math.round((x - nameWidth + scrollX) / pixelsPerFrame)) }
    function xOf(frame) { return nameWidth + frame * pixelsPerFrame - scrollX }
    function panTo(x) { scrollX = Math.max(0, Math.min(maxScroll, x)) }
    property real stripScale: pixelsPerFrame
    property bool zoomActive: false
    property int zoomPage: 0
    readonly property int previewPage: zoomActive ? zoomPage : viewportPage
    function takeOver() {
        if (backend.agentWatching) backend.pauseAgentFollow(true)
        if (presentation.presenting) presentation.skip()
    }
    function revealAppend() {
        const x=xOf(backend.playhead)
        const span=width-nameWidth
        if (x<nameWidth || x>width-Math.min(160,span*.3))
            panTo(backend.playhead*pixelsPerFrame-span*.2)
    }
    // Zero means the next fit starts a new overview. Never restore the old pan:
    // the user can point at a different frame while inspecting the whole cut.
    property real fitRestoreScale: 0
    readonly property real fitPointerX: fitHover.hovered && fitHover.point.position.x >= nameWidth
        && fitHover.point.position.x < body.width ? fitHover.point.position.x : -1
    onPixelsPerFrameChanged: fitRestoreScale = 0
    function zoomAnchorX() {
        return fitPointerX >= 0 ? fitPointerX : xOf(backend.playhead)
    }
    function toggleFit() {
        if (clipCaptured || body.width <= nameWidth + 24) return
        if (fitRestoreScale > 0) {
            zoomAt(fitRestoreScale, zoomAnchorX())
            return
        }
        const prior = pixelsPerFrame
        const span = Math.max(1, lastFrame, layerExtent)
        zoomAt((body.width - nameWidth - 24) / span, nameWidth)
        panTo(0)
        fitRestoreScale = prior
    }
    function zoomAt(next, x) {
        fitRestoreScale = 0
        takeOver()
        if (!zoomActive) {
            stripScale = pixelsPerFrame
            zoomPage = viewportPage
            zoomActive = true
        }
        const frame = Math.max(0, (x - nameWidth + scrollX) / pixelsPerFrame)
        pixelsPerFrame = Math.max(0.001, Math.min(8, next))
        panTo(nameWidth + frame * pixelsPerFrame - x)
        saveZoom.restart()
    }
    onMaxScrollChanged: if (scrollX > maxScroll) panTo(scrollX)
    Timer {
        id: saveZoom
        interval: 160
        onTriggered: {
            root.stripScale = root.pixelsPerFrame
            root.zoomActive = false
            backend.setLayoutValue("timelineScale", root.fitRestoreScale || root.pixelsPerFrame)
        }
    }
    Connections {
        target: backend
        function onProjectChanged() { root.reload() }
        function onCaptionsChanged() {
            if (!root.seq || !root.seq.sequenceId) return
            try {
                const caps = JSON.parse(backend.captionData() || "[]")
                const updated = Object.assign({}, root.seq, {captions: caps})
                root.seq = updated
                root.sequenceText = JSON.stringify(updated)
            } catch (e) {}
        }
    }
    Component.onCompleted: reload()
    Component.onDestruction: if (saveZoom.running) backend.setLayoutValue("timelineScale", fitRestoreScale || pixelsPerFrame)

    // Keep one viewport of overscan. Preserve the captured delegate during edge scroll.
    property bool clipCaptured: false
    property bool reloadDeferred: false
    onClipCapturedChanged: {
        if (clipCaptured) backend.pauseAgentFollow(true)
        else if (reloadDeferred) reload()
    }
    property int heldPage: 0
    // A commit can destroy the delegate before the next event loop turn.
    Timer { id: releaseCapture; interval: 0; onTriggered: root.clipCaptured=false }
    readonly property int pageSize: Math.max(128,Math.floor(body.width/4))
    readonly property int viewportPage: clipCaptured ? heldPage : Math.floor(scrollX/pageSize)
    function viewportClips(clips, live=false) {
        if (clips.length<40) return clips
        const page = live ? viewportPage : previewPage
        const scale = live || !zoomActive ? pixelsPerFrame : stripScale
        const left=(page-1)*pageSize/scale
        const right=((page+2)*pageSize+body.width)/scale
        let first=0, end=clips.length
        while (first<end) {
            const m=(first+end)>>>1
            if (clips[m].timeline.end<=left) first=m+1
            else end=m
        }
        end=first
        while(end<clips.length && clips[end].timeline.begin<right) ++end
        return clips.slice(first,end)
    }
    function rowAt(y) {
        return videoPane.rowAt(y) || audioPane.rowAt(y)
    }
    function showGhost(row, begin, width, label, allowed, fillColor, inkColor) {
        dragGhost.x = root.xOf(begin)
        dragGhost.y = row ? row.mapToItem(body, 0, 0).y : ruler.height
        dragGhost.width = width
        dragGhost.height = row ? row.mediaHeight - 2 : 24
        dragGhost.allowed = allowed
        dragGhost.label = label
        dragGhost.color = fillColor || (row && row.modelData.kind === "audio" ? backend.displaySkin.clipAudio : backend.displaySkin.clipVideo)
        dragGhost.textColor = inkColor || backend.displaySkin.text
        dragGhost.shown = true
    }
    function sameGroup(first, other) {
        return first && other && (first.clipId === other.clipId
            || (!!first.linkGroupId && first.linkGroupId === other.linkGroupId))
    }
    readonly property var links: {
        const index=new Map()
        for (const t of allTracks) for (const clip of t.clips || []) {
            if (!clip.linkGroupId) continue
            if (!index.has(clip.linkGroupId)) index.set(clip.linkGroupId,[])
            index.get(clip.linkGroupId).push({track:t,clip:clip})
        }
        return index
    }
    function overlaps(track, begin, end, clip) {
        if (track.locked) return true
        // Timeline tracks are sorted and non-overlapping. Skip everything left of this drop.
        const items=track.clips || []
        let lo=0, hi=items.length
        while (lo<hi) {
            const mid=(lo+hi)>>>1
            if (items[mid].timeline.end<=begin) lo=mid+1
            else hi=mid
        }
        for (let i=lo;i<items.length && items[i].timeline.begin<end;++i)
            if (!sameGroup(clip,items[i])) return true
        return false
    }
    function canSnapClip(track, clip, begin, end, edge) {
        const rippleHead = rippleTrim && edge === "in"
        if ((!rippleHead && begin < 0) || begin >= end || track.locked ||
            (edge !== "move" && !rippleTrim && overlaps(track, begin, end, clip))) return false
        const delta = begin - clip.timeline.begin
        if (edge === "in" && clip.sourceStart && clip.sourceStart.timeBase) {
            const tb = clip.sourceStart.timeBase
            if (clip.sourceStart.pts * tb.num * frameRate / tb.den + delta < -0.5) return false
        }
        if (!clip.linkGroupId) return true
        return !(links.get(clip.linkGroupId)||[]).some(entry => {
            const otherTrack=entry.track, member=entry.clip
            if (member.clipId === clip.clipId || !sameGroup(clip, member)) return false
            const linkedBegin = member.timeline.begin + (rippleHead ? 0 : delta)
            const duration = edge === "move" ? member.timeline.end - member.timeline.begin : end - begin
            return linkedBegin < 0 || otherTrack.locked
                || (edge !== "move" && !rippleTrim && overlaps(otherTrack, linkedBegin, linkedBegin + duration, clip))
                || (otherTrack === track && begin < linkedBegin + duration && end > linkedBegin)
        })
    }
    function snapOffset(positions, clip, valid) {
        snapGuideFrame = -1
        if (!snapEnabled) return 0
        const radius = 8 / pixelsPerFrame
        let best = null
        for (const position of positions) {
            function consider(frame) {
                const delta = frame - position
                const distance = Math.abs(delta)
                if (distance > radius || (best && (distance > best.distance
                        || (distance === best.distance && frame >= best.frame)))) return
                if (valid(delta)) best = {distance: distance, frame: frame, delta: delta}
            }
            consider(backend.playhead)
            let first = 0
            let end = snapEdges.length
            while (first < end) {
                const middle = Math.floor((first + end) / 2)
                if (snapEdges[middle].frame < position - radius) first = middle + 1
                else end = middle
            }
            for (let i = first; i < snapEdges.length && snapEdges[i].frame <= position + radius; ++i) {
                const target = snapEdges[i]
                if (!sameGroup(clip, target.clip)) consider(target.frame)
            }
        }
        if (!best) return 0
        snapGuideFrame = best.frame
        return best.delta
    }
    property var queuedAsset: null
    property var lastAssetPreview: null
    Timer {
        interval: 30
        repeat: true
        running: !!root.lastAssetPreview && !root.pendingClipEdit
        onTriggered: {
            const item=root.lastAssetPreview
            if (!item) return
            const point=body.mapFromItem(null,item.position.x,item.position.y)
            const dx=point.x>=body.width-24?12:point.x>=root.nameWidth && point.x<root.nameWidth+24?-12:0
            if (dx) {
                root.panTo(root.scrollX+dx)
                root.queuedAsset=item
            }
        }
    }
    function queueAssetDrag(position,label,duration,info) {
        if (pendingClipEdit || clipCaptured) return
        if (!assetGesture) assetGesture=backend.beginTimelineGesture()
        if (assetGesture) queuedAsset={position:position,label:label,duration:duration,info:info}
    }
    FrameAnimation {
        running: !!root.queuedAsset
        onTriggered: {
            const item=root.queuedAsset
            if (!item) return
            root.queuedAsset=null
            root.lastAssetPreview=item
            root.previewAssetDrag(item.position,item.label,item.duration,item.info)
        }
    }
    function previewAsset(x, y, label, duration, info) {
        const row = rowAt(y)
        if (pendingClipEdit) return null
        let frame = frameAt(x)
        let allowed = x >= nameWidth && !!row && !row.modelData.locked
        if (info && allowed) allowed = (row.modelData.kind==="audio")===info.audio
        snapGuideFrame = -1
        const length = Math.max(1, duration || 1)
        const paired=info && info.linked
        function partner(start) {
            return paired ? backend.pairedDropTrack(row.modelData.trackId,start,length) : ""
        }
        function fits(start) {
            return start>=0 && (!paired || !!partner(start))
        }
        if (allowed) {
            if (!info || !info.noSnap) frame += snapOffset(duration > 0 ? [frame, frame + duration] : [frame], null,delta=>fits(frame+delta))
        }
        const audio=allowed ? partner(frame) : ""
        if (paired && !audio) allowed=false
        showGhost(row, frame, duration > 0 ? Math.max(4, duration * pixelsPerFrame) : 100,
                  !allowed && paired && row && !row.modelData.locked && row.modelData.kind==="video"
                    ? (english ? "Check source audio track" : "请检查原声音轨") : label, allowed)
        showPartner(audio,frame,length)
        return allowed ? {frame:frame,trackId:row.modelData.trackId,partner:audio} : null
    }
    function showPartner(id,begin,length,fillColor,inkColor,video = false) {
        const pane = video ? videoPane : audioPane
        const second=id ? pane.trackItem(id) : null
        audioGhost.shown=!!second
        if (!second) return
        const top=second.mapToItem(pane,0,0).y
        if (top<0 || top+second.mediaHeight>pane.height)
            pane.panTo(pane.contentY+top)
        audioGhost.x=root.xOf(begin)
        audioGhost.width=Math.max(4,length*pixelsPerFrame)
        audioGhost.y=second.mapToItem(body,0,0).y
        audioGhost.height=second.mediaHeight-2
        audioGhost.color=fillColor || (video ? backend.displaySkin.clipVideo : backend.displaySkin.clipAudio)
        audioGhost.textColor=inkColor || backend.displaySkin.text
    }
    function previewAssetDrag(scenePosition, alias, duration, info) {
        const point = body.mapFromItem(null, scenePosition.x, scenePosition.y)
        if (point.x < 0 || point.y < 0 || point.x >= body.width || point.y >= body.height) {
            cancelAssetDrag()
            return null
        }
        return previewAsset(point.x, point.y, alias, duration,info)
    }
    function finishAssetDrag(scenePosition, assetId, alias, duration,info) {
        lastAssetPreview=queuedAsset=null
        const target = previewAssetDrag(scenePosition, alias, duration,info)
        if (!target || !info) {cancelAssetDrag();return}
        dropFeedbackPresented=false
        pendingClipEdit={edge:"asset",asset:assetId,token:info.token||"",begin:target.frame,trackId:target.trackId,
            end:target.frame+Math.max(1,duration||1), path:sequenceProject,
            paired:target.partner,projectId:info.projectId??backend.projectId,revision:info.revision??backend.revision}
    }
    function cancelAssetDrag() {
        lastAssetPreview=queuedAsset=null
        if (pendingClipEdit) return
        if (assetGesture) {backend.endTimelineGesture();assetGesture=false}
        snapGuideFrame = -1
        trimDraft = null
        dragGhost.shown = audioGhost.shown = false
    }

    FrameAnimation {
        running: !!root.pendingClipEdit
        onTriggered: {
            if (!root.dropFeedbackPresented) {
                root.dropFeedbackPresented = true
                return
            }
            root.flushPendingEdit()
        }
    }
    function flushPendingEdit() {
        if (!pendingClipEdit) return
        const edit = root.pendingClipEdit
        const result=backend.finishTimelineGesture(edit,edit.revision,false)
        if (result.conflict) conflict.present(edit,result)
        root.pendingClipEdit = null
        root.cancelAssetDrag()
    }

    // Copy keeps every original in place, including the grabbed clip and
    // linked sound. Capture group membership once, outside the motion loop.
    function copyMembers(ids) {
        const selected = new Set(ids), seen = new Set(), groups = new Set(), linked = new Set()
        const members = []
        let changed = true
        while (changed) {
            changed = false
            for (const track of allTracks) for (const clip of track.clips || []) {
                if (seen.has(clip.clipId)) continue
                if (!selected.has(clip.clipId) && !groups.has(clip.groupId) && !linked.has(clip.linkGroupId)) continue
                seen.add(clip.clipId)
                if (clip.groupId && !groups.has(clip.groupId)) { groups.add(clip.groupId); changed = true }
                if (clip.linkGroupId && !linked.has(clip.linkGroupId)) { linked.add(clip.linkGroupId); changed = true }
                members.push({track,clip})
            }
        }
        return members
    }
    function copyFits(members, anchor, track, delta) {
        return !!members && members.length > 0 && members.every(m => {
            const dest = m.track.trackId === anchor.trackId ? track : m.track
            const span = m.clip.timeline
            return !m.track.locked && span.begin + delta >= 0 && span.end + delta <= 2147483647 &&
                !overlaps(dest, span.begin + delta, span.end + delta, null)
        })
    }
    function previewClip(control, mouse, edge) {
        const point = control.mapToItem(body, mouse.x, mouse.y)
        // A ripple head edit changes the source in-point, not the timeline
        // start. A clip at frame zero can still reveal earlier source media.
        const rippleHead = rippleTrim && edge === "in"
        const delta = rippleHead ? Math.round((point.x-control.pressPoint.x)/pixelsPerFrame)
                                 : frameAt(point.x) - control.pressFrame
        const clip = control.gestureClip
        const duration = clip.timeline.end - clip.timeline.begin
        let begin = edge === "out" ? clip.timeline.begin
            : Math.max(rippleHead ? control.trimBounds.rippleBegin : 0,
                       Math.min(edge === "in" ? clip.timeline.end - 1 : Infinity, clip.timeline.begin + delta))
        let end = edge === "in" ? clip.timeline.end
            : edge === "out" ? Math.max(begin + 1, clip.timeline.end + delta) : begin + duration
        const origin = control.originRow
        const row = edge === "move" ? rowAt(point.y) : origin
        const track = row ? row.modelData : null
        let allowed = (rippleHead || point.x >= nameWidth) && !!track && !track.locked && track.kind === origin.modelData.kind
        snapGuideFrame = -1
        const copying = edge === "move" && control.copyIntent
        if (copying) {
            allowed = allowed && point.x < body.width && clip.timeline.begin + delta >= 0 &&
                copyFits(control.copyDraft, clip, track, delta)
        } else if (allowed && !(mouse.modifiers & Qt.AltModifier)) {
            const positions = edge === "move" ? [begin, end] : [edge === "in" ? begin : end]
            const adjustment = snapOffset(positions, clip, delta =>
                canSnapClip(track, clip, begin + (edge === "out" ? 0 : delta),
                    end + (edge === "in" ? 0 : delta), edge))
            if (edge !== "out") begin += adjustment
            if (edge !== "in") end += adjustment
        }
        if (!copying && allowed && (edge !== "move" || backend.selectedClips.length<=1))
            allowed=canSnapClip(track,clip,begin,end,edge)
        let label = copying ? (allowed ? (english ? "+ Copy  " : "+ 复制  ") + control.dragLabel
                                       : (english ? "Cannot copy here" : "无法复制到这里")) : control.dragLabel
        if (edge !== "move") {
            const inSource = begin >= (rippleHead ? control.trimBounds.rippleBegin : control.trimBounds.begin) && end <= control.trimBounds.end
            allowed = allowed && inSource
            label = allowed ? begin + " – " + end + "   ·   " + (end-begin) + " 帧"
                            : !inSource ? "素材时长不足" : "请检查轨道锁定与相邻片段"
            const shift=rippleTrim ? 0 : begin-clip.timeline.begin
            const change=end-begin-duration
            if (rippleTrim && allowed) label=(change>0?"+":"")+change+" 帧   →   "+(clip.timeline.end+change)
            // Ripple keeps the left timeline edge in place, but removes the same
            // amount of source at the head as an ordinary trim.
            const head = begin - clip.timeline.begin
            if (!allowed) trimDraft = null
            else if (!trimDraft || trimDraft.clip !== clip || trimDraft.head !== head ||
                     trimDraft.shift !== shift || trimDraft.delta !== change)
                trimDraft = {clip:clip, shift:shift, head:head, duration:end-begin, delta:change}
        }
        showGhost(row, rippleHead ? clip.timeline.begin : begin, Math.max(4, (end - begin) * pixelsPerFrame), label, allowed,
                  root.labelSwatch(clip.clipId), root.labelTextColor(clip.clipId))
        const partner=allowed && edge==="move" && (copying || track.kind==="video") && clip.linkGroupId
            ? (links.get(clip.linkGroupId)||[]).find(entry=>entry.track.kind!==track.kind) : null
        if (partner) {
            const span=partner.clip.timeline
            showPartner(partner.track.trackId,span.begin+begin-clip.timeline.begin,span.end-span.begin,
                        root.labelSwatch(partner.clip.clipId), root.labelTextColor(partner.clip.clipId), partner.track.kind==="video")
        } else audioGhost.shown=false
        return {begin: begin, end: end, track: track, allowed: allowed}
    }

    property Item activeGainLine: null
    // A group drag is captured by the source. Route its draft by clip ID
    // so a different delegate can show the live copy without taking focus.
    property var gainDrop: null
    function gainDestination(point) {
        if (point.x < nameWidth || point.x >= body.width) return null
        const track = audioPane.rowAt(point.y)?.modelData
        if (!track) return null
        const frame = (point.x - nameWidth + scrollX) / pixelsPerFrame
        const clips = track.clips
        let lo = 0, hi = clips.length
        while (lo < hi) {
            const mid = (lo + hi) >>> 1
            if (clips[mid].timeline.end <= frame) lo = mid + 1
            else hi = mid
        }
        if (lo === clips.length || clips[lo].timeline.begin > frame) return null
        return {clip: clips[lo], track: track, frame: frame}
    }
    component AudioGainLine: Item {
        id: level
        required property Item area
        readonly property string clipId: area.gestureClip.clipId
        readonly property real duration: Math.max(1, area.gestureClip.timeline.end - area.gestureClip.timeline.begin)
        readonly property var selection: root.gainRange?.spans
            ? root.gainRange.spans[clipId] || null : root.gainRange?.id === clipId ? root.gainRange : null
        readonly property var savedCurve: area.gestureClip.transform?.keys?.length
            ? backend.timelineGainKeys(clipId, backend.revision, "read", -1, 0, 0) : ({})
        // A waveform range doubles as a group marquee only when it fully
        // contains at least two independent quartets, including both fades.
        readonly property var batch: {
            if (!selection) return null
            // Groups on separate clips can have identical source times.
            // Only use this clip's members for hit-testing and highlighting.
            const groups = root.gainRange?.groups
            if (groups && groups.length < 2) return null
            const members = groups ? new Set(groups.filter(g => g.id === clipId).map(g => g.inner)) : null
            if (members && !members.size) return null
            const saved = savedCurve.points || []
            const inner = [], selected = new Set()
            let begin = 0, end = 0
            for (let i = 1; i + 2 < saved.length; ++i) {
                if (!saved[i].group) continue
                if (members ? !members.has(saved[i].source) :
                        saved[i-1].frame < selection.begin || saved[i+2].frame > selection.end) continue
                if (!inner.length) begin = saved[i-1].frame
                end = saved[i+2].frame
                inner.push(saved[i].source)
                for (let j = i-1; j <= i+2; ++j) selected.add(saved[j].source)
            }
            if (groups && inner.length) return {inner: groups, selected, begin, end, marquee: true}
            return inner.length > 1 ? {inner, selected, begin, end} : null
        }
        property var draft: null
        readonly property var receiving: root.gainDrop?.views
            ? root.gainDrop.views[clipId] || null : root.gainDrop?.id === clipId ? root.gainDrop : null
        readonly property var displayed: receiving?.view || draft || savedCurve
        readonly property var points: displayed.points || []
        readonly property var samples: displayed.samples || []
        property Item activeKey: null
        readonly property bool timing: !!activeKey && activeKey.timing
        readonly property real stored: Number(area.gestureClip.audio.gainDb || 0)
        property real proposed: 0
        readonly property bool movingSegment: area.adjustingGain && !!area.gainSegment
        readonly property bool sliding: movingSegment && area.slidingGroup
        readonly property bool transferring: sliding && !!root.gainDrop
        readonly property bool leveling: movingSegment && !sliding && !!area.gainSegment.batch
        readonly property real levelDelta: leveling ? (root.gainDrop?.delta ?? 0) : 0
        readonly property string dropError: transferring || leveling || receiving ? (root.gainDrop?.error || "") : ""
        readonly property real offset: sliding ? (root.gainDrop?.offset ?? draft?.offset ?? 0) : 0
        readonly property bool shaping: movingSegment && area.gainSegment.bend !== undefined
        property real proposedBend: 0
        readonly property string bendReading: !shaping ? "" :
            (area.gainSegment.entering ? "前过渡 " : "后过渡 ") +
            (proposedBend === 0 ? "平滑" :
             (proposedBend > 0 ? "先快后慢 " : "先慢后快 ") + Math.round(Math.abs(proposedBend)*100) + "%")
        readonly property real db: area.adjustingGain && !movingSegment ? proposed : stored
        readonly property bool hot: root.gainDrop ? transferring || leveling : !!activeKey || area.adjustingGain ||
                                    (area.containsMouse && area.nearGain && (!area.pressed || (area.gainCandidate && !area.hasMoved)))
        readonly property real radius: Math.max(1, height / 2 - 3)
        readonly property real cursorX: movingSegment ? (area.gainSegment.frame + offset) * width / duration
                                       : activeKey ? activeKey.x + activeKey.width/2 : area.x + area.mouseX
        readonly property real displayDb: db + (activeKey && !movingSegment ? activeKey.knot.db : automationAt(cursorX))
        readonly property real lineY: yAt(displayDb)
        function yAt(value) {
            return height / 2 - Math.max(-1, Math.min(1, position(value))) * radius
        }
        function automationAt(px) {
            if (samples.length < 2) return 0
            const frame = Math.min(1, Math.max(0, px / Math.max(1,width))) * duration
            let a = 0, b = samples.length - 1
            while (b - a > 1) {
                const m = (a + b) >> 1
                if (samples[m].x <= frame) a = m
                else b = m
            }
            const left = samples[a], right = samples[b]
            return left.y + (right.y - left.y) * (frame - left.x) / (right.x - left.x)
        }
        function add(px) {
            if (!area.originRow.modelData.locked && !root.pendingClipEdit && !root.assetGesture)
                backend.timelineGainKeys(clipId, backend.revision, "add", -1, px / width * duration, 0)
        }
        function segmentAt(px) {
            const frame = px * duration / width
            if (selection && frame >= selection.begin && frame <= selection.end) {
                if (batch) {
                    for (let i = 1; i + 2 < points.length; ++i) {
                        const b = points[i], c = points[i+1]
                        if (b.group && frame > b.frame && frame < c.frame && batch.selected.has(b.source))
                            return {left: b.source, right: c.source, frame, group: true,
                                    db: automationAt(px),
                                    begin: batch.begin, end: batch.end, batch: batch.inner, marquee: batch.marquee}
                    }
                }
                if (!root.gainRange?.spans)
                    return { range: selection, frame: frame, db: Math.max(-96, Math.min(24, stored + automationAt(px))) }
            }
            for (let i = 1; i < points.length; ++i) {
                if (frame >= points[i].frame) continue
                if (frame <= points[i-1].frame) break
                const a = points[i-1], b = points[i]
                return { left: a.source, right: b.source, frame: frame,
                         group: !!a.group, blocked: !!a.groupBlocked, firstIndex: i-2,
                         begin: a.group ? points[i-2].frame : 0, end: a.group ? points[i+1].frame : 0,
                         bend: a.bend, entering: a.entering, direction: Math.sign(b.db - a.db),
                         db: Math.max(-96, Math.min(24, stored + automationAt(px))) }
            }
            return null
        }
        function clearDrop(committed) {
            if (!root.gainDrop) return
            if (!committed && root.gainDrop.views)
                backend.cancelGainMarquee()
            else if (!committed && root.gainDrop.id && area.ownerId === backend.projectId && area.ownerPath === backend.projectPath)
                backend.timelineGainKeys(root.gainDrop.id, area.pressRevision, "cancel", -1, 0, 0)
            root.gainDrop = null
        }
        function dropGroup(point, hit, preview) {
            const target = hit?.clip
            const id = target?.clipId || ""
            const error = !target ? "请拖到音频片段" : hit.track.locked ? "目标音轨已锁定"
                        : target.enabled === false ? "目标片段已停用" : ""
            const segment = area.gainSegment
            if (!segment.marquee && root.gainDrop && (root.gainDrop.id !== id || error)) clearDrop(false)
            // A trackpad can pan the timeline while the mouse is held.
            // Use the current hit time for both preview and release.
            const offset = hit ? hit.frame - area.gestureClip.timeline.begin - segment.frame : 0
            const action = area.copyIntent ? (preview ? "previewCopy" : "copyGroup")
                                           : (preview ? "previewGroup" : "moveGroup")
            const result = error ? {} : backend.timelineGainKeys(area.pressClipId, area.pressRevision,
                action, segment.left, segment.frame, offset, id, segment.batch || [])
            if (!preview) return !!result.ok
            if (segment.marquee) {
                if (!result.views) backend.cancelGainMarquee()
                root.gainDrop = {views: result.views || {}, offset: result.offset ?? offset,
                    tip: body.mapToItem(root, point.x, point.y),
                    error: error || result.copyError || (result.views?.[id] ? "" :
                        area.copyIntent ? "无法复制到这里" : "无法移动到这里")}
                return false
            }
            if (!result.points && root.gainDrop) clearDrop(false)
            // Crossing the clip boundary supersedes any provisional vertical
            // gain change. On a miss restore the source as well as the target.
            if (!result.sourceView && draft)
                backend.timelineGainKeys(area.pressClipId, area.pressRevision, "cancel", -1, 0, 0)
            draft = result.sourceView || null
            const applied = result.offset ?? offset
            const shift = applied + area.gestureClip.timeline.begin - (target?.timeline.begin || 0)
            root.gainDrop = {id: result.points ? id : "", view: result.points ? result : null,
                offset: applied, begin: segment.begin + shift, end: segment.end + shift,
                tip: body.mapToItem(root, point.x, point.y),
                error: error || result.copyError || (result.points ? "" :
                    area.copyIntent ? "无法复制到这里" : "无法移动到这里")}
            return false
        }
        function slideGroup(point, hit, preview) {
            const segment = area.gainSegment
            if (segment.blocked) return false
            if (segment.batch || area.copyIntent || hit?.clip.clipId !== area.pressClipId)
                return dropGroup(point, hit, preview)
            if (root.gainDrop) clearDrop(false)
            const dx = point.x - area.pressPoint.x
            const result = backend.timelineGainKeys(area.pressClipId, area.pressRevision,
                preview ? "previewGroup" : "moveGroup", segment.left, segment.frame, dx * duration / width)
            if (preview && result.points) draft = result
            return result.ok
        }
        function shiftSegment(dy, preview) {
            const segment = area.gainSegment
            if (segment.bend !== undefined) {
                // Work from the press, not the preview. Dragging up always
                // lifts the curve, regardless of which end is louder.
                const bend = Math.max(-1, Math.min(1, segment.bend + segment.direction * dy / 16))
                proposedBend = Math.abs(bend) < .025 ? 0 : bend
                const shape = backend.timelineGainKeys(area.pressClipId, area.pressRevision,
                    preview ? "previewShape" : "moveShape", segment.left, segment.frame, proposedBend)
                if (preview && shape.points) draft = shape
                return shape.ok
            }
            const delta = Math.round((shifted(segment.db, dy) - segment.db) * 10) / 10
            if (segment.batch) {
                // Only the pressed plateau maps pointer travel to dB. The
                // backend limits the same delta against every selected pair.
                const groups = segment.marquee ? segment.batch :
                    segment.batch.map(inner => ({id: area.pressClipId, inner}))
                const result = backend.timelineGainKeys(area.pressClipId, area.pressRevision,
                    preview ? "previewLevels" : "moveLevels", segment.left, segment.frame, delta, "", groups)
                if (!preview) return !!result.ok
                if (!result.views) backend.cancelGainMarquee()
                root.gainDrop = {views: result.views || {}, delta: result.delta ?? 0,
                    error: result.copyError || (result.views || delta === 0 ? "" : "无法调整所选音量组")}
                return false
            }
            const result = segment.range
                ? backend.timelineGainKeys(area.pressClipId, area.pressRevision,
                    preview ? "previewRange" : "moveRange", segment.range.begin, segment.range.end, delta)
                : backend.timelineGainKeys(area.pressClipId, area.pressRevision,
                    preview ? "previewSegment" : "moveSegment", segment.left, segment.frame, delta)
            if (preview && result.points) draft = result
            return result.ok
        }
        function finishSegment(committed) {
            clearDrop(committed)
            if (!committed && draft)
                backend.timelineGainKeys(area.pressClipId, area.pressRevision, "cancel", -1, 0, 0)
            draft = null
        }
        // Allocate the most space to small changes near unity, keeping the full mixer range.
        function position(value) {
            return Math.sign(value) * Math.log(1 + Math.abs(value) / 6) / Math.log(value < 0 ? 17 : 5)
        }
        function shifted(value, dy) {
            const t = Math.max(-1, Math.min(1, position(value) + dy / Math.max(24, radius)))
            const next = Math.sign(t) * 6 * (Math.pow(t < 0 ? 17 : 5, Math.abs(t)) - 1)
            return dy === 0 ? value : Math.round(next * 10) / 10
        }
        function adjust(dy) { proposed = shifted(stored, dy) }
        Rectangle {
            objectName: "timelineGainRange." + level.clipId
            // A moving outline also shows the proposed span while it
            // overlaps the source and there is no audible copy yet.
            readonly property var span: level.receiving?.begin !== undefined ? level.receiving : level.selection
            visible: !!span
            x: span ? span.begin * level.width / level.duration : 0
            width: span ? Math.max(1, (span.end - span.begin) * level.width / level.duration) : 0
            y: 1
            height: parent.height - 2
            color: "transparent"
            border.color: level.dropError ? backend.displaySkin.textMuted : backend.displaySkin.accentFill
            Rectangle { anchors.fill: parent; color: parent.border.color; opacity: .18 }
        }
        Rectangle {
            objectName: "clipGainLine." + level.area.gestureClip.clipId
            visible: !level.samples.length
            x: 1
            width: parent.width - 2
            y: Math.round(level.lineY) - 1
            height: 3
            color: backend.displaySkin.mediaMatte
            opacity: level.hot ? 1 : 0.85
            Rectangle {
                anchors.centerIn: parent
                width: parent.width
                height: level.hot ? 2 : 1
                color: level.hot ? backend.displaySkin.accentFill : backend.displaySkin.clipAudioText
            }
        }
        Loader {
            anchors.fill: parent
            active: level.samples.length > 0
            sourceComponent: Shape {
                id: gainCurve
                readonly property var vertices: level.samples.map(s =>
                    Qt.point(s.x * level.width / level.duration, level.yAt(level.db + s.y)))
                ShapePath {
                    strokeColor: backend.displaySkin.mediaMatte
                    fillColor: "transparent"
                    strokeWidth: 4
                    PathPolyline { path: gainCurve.vertices }
                }
                ShapePath {
                    strokeColor: level.receiving?.begin !== undefined && !level.dropError || (level.hot && !level.transferring)
                                 ? backend.displaySkin.accentFill : backend.displaySkin.clipAudioText
                    fillColor: "transparent"
                    strokeWidth: 2
                    PathPolyline { path: gainCurve.vertices }
                }
            }
        }
        Rectangle {
            visible: level.shaping
            x: level.cursorX - width/2
            y: level.lineY - height/2
            width: 7
            height: width
            radius: width/2
            color: backend.displaySkin.accentFill
            border.color: backend.displaySkin.mediaMatte
        }
        Repeater {
            // Keep the grabbed item alive as the preview curve changes.
            model: level.points.length
            delegate: MouseArea {
                id: grip
                required property int index
                readonly property var knot: level.points[index] || {frame:0,db:0}
                property bool retiming: false
                readonly property bool timing: retiming || (!original && rampHandle.containsMouse)
                readonly property bool entering: knot.rampEdge < knot.frame
                readonly property bool highlighted: root.gainDrop ? !!knot.copied :
                    level.batch && !level.movingSegment ? level.batch.selected.has(knot.source) :
                    timing || containsMouse || pressed || (level.movingSegment &&
                    (level.sliding && !level.area.gainSegment.blocked
                     ? index >= level.area.gainSegment.firstIndex && index < level.area.gainSegment.firstIndex+4
                     : level.area.gainSegment.range
                     ? knot.frame > level.area.gainSegment.range.begin && knot.frame < level.area.gainSegment.range.end
                     : knot.source === level.area.gainSegment.left || knot.source === level.area.gainSegment.right))
                objectName: "timelineGainKey." + level.clipId + "." + index
                // Leave the centre of a short transition available for
                // bending, even at the default six-frame duration.
                readonly property var previous: level.points[index-1]
                readonly property var following: level.points[index+1]
                width: Math.max(3, Math.min(13,
                    previous?.bend !== undefined ? (knot.frame-previous.frame)*level.width/level.duration*.55 : 13,
                    knot.bend !== undefined && following ? (following.frame-knot.frame)*level.width/level.duration*.55 : 13))
                height: Math.min(13, level.height)
                x: Math.max(4, Math.min(level.width - 4, knot.frame * level.width / level.duration)) - width / 2
                y: level.yAt(level.db + knot.db) - height / 2
                enabled: !level.area.originRow.modelData.locked
                hoverEnabled: true
                preventStealing: true
                cursorShape: Qt.SizeAllCursor
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                Rectangle {
                    anchors.centerIn: parent
                    width: grip.highlighted ? 9 : 7
                    height: width
                    rotation: 45
                    border.color: backend.displaySkin.mediaMatte
                    color: grip.highlighted ? backend.displaySkin.accentFill : backend.displaySkin.clipAudioText
                }
                // Place the timing grip on the opposite edge from the gain
                // diamond. The bar spans the transition up to its fixed end.
                MouseArea {
                    id: rampHandle
                    // Keep the bar under its knot so both leave the scene
                    // together when a transfer empties the source curve.
                    objectName: (grip.entering ? "timelineGainRampIn." : "timelineGainRampOut.") +
                                level.clipId + "." + grip.index
                    visible: grip.knot.rampEdge !== undefined && !level.movingSegment && !level.selection
                    enabled: grip.enabled
                    width: 14
                    height: Math.min(12, level.height / 2)
                    readonly property real inner: grip.knot.frame * level.width / level.duration
                    readonly property real edge: (grip.knot.rampEdge ?? 0) * level.width / level.duration
                    readonly property real barLeft: Math.max(0, Math.min(level.width-width, inner - width/2))
                    x: barLeft - grip.x
                    y: (grip.y + grip.height/2 >= level.height/2 ? 0 : level.height - height) - grip.y
                    readonly property color ink: grip.timing ? backend.displaySkin.accentFill : backend.displaySkin.clipAudioText
                    hoverEnabled: true
                    preventStealing: true
                    cursorShape: Qt.SizeHorCursor
                    Rectangle {
                        x: Math.min(rampHandle.edge,rampHandle.inner) - rampHandle.barLeft
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.abs(rampHandle.inner-rampHandle.edge)
                        height: 2
                        color: rampHandle.ink
                        Rectangle {
                            x: grip.entering ? 0 : parent.width-width
                            anchors.verticalCenter: parent.verticalCenter
                            width: 2
                            height: 6
                            color: parent.color
                        }
                    }
                    Rectangle {
                        anchors.centerIn: parent
                        width: 9
                        height: Math.min(10,parent.height)
                        color: rampHandle.ink
                        border.color: backend.displaySkin.mediaMatte
                        radius: 2
                        Rectangle {
                            anchors.centerIn: parent
                            width: 1
                            height: Math.max(1,parent.height - 4)
                            color: backend.displaySkin.mediaMatte
                        }
                    }
                    onEntered: if (!grip.original) level.activeKey = grip
                    onExited: if (!grip.original && level.activeKey === grip) level.activeKey = null
                    onPressed: mouse => grip.begin(mouse, rampHandle)
                    onPositionChanged: mouse => { if (pressed) grip.preview(mouse) }
                    onReleased: mouse => { grip.preview(mouse); grip.finish(true) }
                    onCanceled: grip.finish(false)
                }
                property point start
                property var original: null
                property real frame
                property real gain
                property int revision
                property string ownerId
                property string ownerPath
                property string ownerClip
                property bool deleting
                function sameClip() {
                    return ownerId === backend.projectId && ownerPath === backend.projectPath && ownerClip === level.clipId
                }
                function preview(mouse) {
                    if (!original || deleting || !sameClip()) return
                    const p = (retiming ? rampHandle : grip).mapToItem(null, mouse.x, mouse.y)
                    frame = original.frame + (p.x - start.x) * level.duration / level.width
                    const dy = retiming ? 0 : start.y - p.y
                    gain = dy === 0 ? original.db : level.shifted(level.stored + original.db, dy) - level.stored
                    const result = backend.timelineGainKeys(ownerClip, revision, "preview", original.source, frame, gain)
                    if (result.points) level.draft = result
                }
                function finish(commit) {
                    if (!original) return
                    const source = original.source
                    original = null
                    backend.endTimelineGesture()
                    releaseCapture.restart()
                    if (sameClip()) {
                        const ok = commit && (deleting || level.draft) &&
                            backend.timelineGainKeys(ownerClip, revision, deleting ? "remove" : "move", source, frame, gain).ok
                        if (!ok && level.draft)
                            backend.timelineGainKeys(ownerClip, revision, "cancel", source, 0, 0)
                    }
                    level.draft = null
                    retiming = false
                    if (!containsMouse && !rampHandle.containsMouse) level.activeKey = null
                }
                onEntered: level.activeKey = grip
                onExited: if (!original && level.activeKey === grip) level.activeKey = null
                onPressed: mouse => begin(mouse, grip)
                function begin(mouse, target) {
                    if (root.pendingClipEdit || root.assetGesture || !backend.beginTimelineGesture()) {
                        mouse.accepted = false
                        return
                    }
                    root.gainRange = null
                    retiming = target === rampHandle
                    start = target.mapToItem(null, mouse.x, mouse.y)
                    ownerId = backend.projectId
                    ownerPath = backend.projectPath
                    ownerClip = level.clipId
                    revision = backend.revision
                    original = knot
                    frame = knot.frame
                    gain = knot.db
                    deleting = mouse.button === Qt.RightButton
                    level.activeKey = grip
                    releaseCapture.stop()
                    root.heldPage = root.viewportPage
                    root.clipCaptured = true
                    root.takeOver()
                }
                onPositionChanged: function(mouse) { if (pressed) preview(mouse) }
                onReleased: function(mouse) { preview(mouse); finish(true) }
                onCanceled: finish(false)
                Shortcut { sequence: "Esc"; enabled: !!grip.original; onActivated: grip.finish(false) }
                Connections {
                    target: grip.Window.window
                    function onActiveChanged() {
                        if (!grip.Window.window.active) grip.finish(false)
                    }
                }
            }
        }
        Loader {
            parent: root
            active: level.hot
            z: 100
            sourceComponent: Rectangle {
                readonly property point tip: {
                    if (level.transferring && root.gainDrop) return root.gainDrop.tip
                    // mapToItem doesn't subscribe to ancestor layout changes.
                    void body.y; void audioPane.y; void audioPane.height; void audioPane.contentY
                    void level.area.originRow.y; void root.scrollX
                    return level.mapToItem(root, level.cursorX, level.lineY)
                }
                x: Math.max(2, Math.min(root.width - width - 2, tip.x + 10))
                y: Math.max(2, tip.y - height - 8)
                width: reading.implicitWidth + 14
                height: reading.implicitHeight + 6
                color: backend.displaySkin.accentFill
                radius: 4
                Text {
                    id: reading
                    objectName: "timelineGainReading"
                    anchors.centerIn: parent
                    font.pixelSize: 12
                    font.bold: true
                    color: backend.displaySkin.accentText
                    text: level.sliding && level.area.gainSegment.blocked ? "需要四个独立且可见的关键帧"
                        : level.dropError ? level.dropError
                        : level.leveling
                        ? (level.levelDelta > 0 ? "+" : "") + level.levelDelta.toFixed(1) +
                          " dB · " + level.area.gainSegment.batch.length + " 组"
                        : level.sliding
                        ? (level.transferring ? (level.area.copyIntent ? "复制 " : "移动 ") : "") +
                          (level.offset > 0 ? "+" : "") +
                          (level.offset / root.frameRate).toFixed(2) + " 秒" +
                          (level.area.gainSegment.batch ? " · " + level.area.gainSegment.batch.length + " 组" : "")
                        : level.shaping ? level.bendReading : level.timing
                        ? (level.activeKey.entering ? "前过渡 " : "后过渡 ") +
                          (Math.abs(level.activeKey.knot.frame - level.activeKey.knot.rampEdge) / root.frameRate).toFixed(2) + " 秒"
                        : (level.displayDb > 0 ? "+" : "") + level.displayDb.toFixed(1) + " dB"
                }
            }
        }
    }

    component ClipDragArea: MouseArea {
        id: gesture
        Connections {
            target: gesture.pressed ? root : null
            function onRippleTrimChanged() { gesture.abortMove() }
        }
        property string edge: "move"
        property Item gainLine: null
        readonly property bool nearGain: gainLine && !originRow.modelData.locked &&
                                         Math.abs(mouseY - gainLine.lineY) <= Math.min(5, height / 4)
        property bool gainCandidate: false
        // Keep the waveform available for selections outside the line.
        readonly property bool overGroup: !pressed && nearGain && Math.abs(mouseY - gainLine.lineY) <= 2.5 &&
                                          !!gainLine.segmentAt(mouseX + x)?.group
        readonly property bool waveZone: !!gainLine && !originRow.modelData.locked &&
                                         mouseY >= Math.min(12, height * .30) &&
                                         Math.abs(mouseY - gainLine.lineY) > 1.5
        property bool waveCandidate: false
        property bool selectingWave: false
        property real waveStart: 0
        function selectWave(point) {
            // Keep the press anchored to the original clip. The other end
            // may cross gaps, track dividers and clips outside the viewport.
            const row = audioPane.rowAt(point.y, true) || originRow
            const at = Math.max(0, (point.x - root.nameWidth + root.scrollX) / root.pixelsPerFrame)
            const start = gestureClip.timeline.begin + waveStart
            const begin = Math.floor(Math.min(start, at))
            const end = Math.ceil(Math.max(start, at))
            if (row === originRow && begin >= gestureClip.timeline.begin && end <= gestureClip.timeline.end) {
                root.gainRange = { id: pressClipId, begin: begin - gestureClip.timeline.begin,
                                   end: end - gestureClip.timeline.begin }
                return
            }
            const first = Math.min(originRow.index, row.index), last = Math.max(originRow.index, row.index)
            const result = backend.timelineGainSelection(pressRevision, begin, end, first, last)
            root.gainRange = {id: pressClipId, begin, end, spans: result.spans || {}, groups: result.groups || []}
        }
        property var gainSegment: null
        property bool groupCandidate: false
        property bool slidingGroup: false
        property bool copyIntent: false
        property var copyDraft: null
        property real gainStartY: 0
        property bool adjustingGain: false
        onAdjustingGainChanged: root.activeGainLine = adjustingGain && !gainSegment ? gainLine : null
        property string pressClipId
        required property var gestureClip
        required property Item originRow
        property int pressFrame
        property point pressPoint
        property bool hasMoved: false
        property string ownerId
        property string ownerPath
        property var trimBounds
        property int pressRevision
        property var pressSelection
        property bool updated: false
        property bool canceledDrag: false
        function abortMove() {
            if (selectingWave) root.gainRange = null
            selectingWave = false
            if (adjustingGain && gainLine && ownerId === backend.projectId && ownerPath === backend.projectPath) {
                if (gainSegment) gainLine.finishSegment(false)
                else backend.previewTimelineGain(pressClipId, gainLine.stored)
            }
            adjustingGain=false
            copyDraft=null
            backend.endTimelineGesture()
            root.clipCaptured=false
            canceledDrag=true
            updated=false
            root.cancelAssetDrag()
        }
        Shortcut {sequences:["Esc","Alt+Esc"];enabled:gesture.pressed && gesture.hasMoved;onActivated:gesture.abortMove()}
        FrameAnimation {
            running:gesture.pressed && gesture.updated
            onTriggered:{
                if (!gesture.updated || gesture.canceledDrag) return
                gesture.updated=false
                const p=gesture.mapFromItem(body,gesture.dragPoint.x,gesture.dragPoint.y)
                root.previewClip(gesture,{x:p.x,y:p.y,modifiers:gesture.dragModifiers},gesture.edge)
            }
        }
        property point dragPoint
        property int dragModifiers
        Timer {
            interval: 30
            repeat: true
            running: gesture.pressed && gesture.hasMoved && !gesture.canceledDrag && !gesture.adjustingGain &&
                     !gesture.selectingWave
            onTriggered: {
                const dx=gesture.dragPoint.x
                const delta=dx<body.width-24 ? (dx<root.nameWidth+24 ? -12 : 0) : 12
                if (!delta) return
                root.panTo(root.scrollX+delta)
                const pt=gesture.mapFromItem(body,dx,gesture.dragPoint.y)
                root.previewClip(gesture,{x:pt.x,y:pt.y,modifiers:gesture.dragModifiers},gesture.edge)
            }
        }
        property string dragLabel
        hoverEnabled: true
        cursorShape: edge !== "move" ? Qt.SizeHorCursor
                     : adjustingGain && slidingGroup && (copyIntent || root.gainDrop)
                       ? (gainLine.dropError || gainSegment.blocked ? Qt.ForbiddenCursor :
                          copyIntent ? Qt.DragCopyCursor : Qt.DragMoveCursor)
                     : adjustingGain && slidingGroup ? Qt.SizeHorCursor
                     : pressed && copyIntent && hasMoved && !canceledDrag
                       ? (dragGhost.allowed ? Qt.DragCopyCursor : Qt.ForbiddenCursor)
                     : overGroup ? Qt.SizeAllCursor
                     : (selectingWave || (!pressed && waveZone)) ? Qt.CrossCursor
                     : (adjustingGain || (!pressed && nearGain)) ? Qt.SizeVerCursor
                     : pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
        preventStealing: true
        acceptedButtons: Qt.LeftButton
        onDoubleClicked: function(mouse) {
            if (!nearGain || !gainLine) { mouse.accepted = false; return }
            backend.endTimelineGesture()
            releaseCapture.restart()
            gainLine.add(mouse.x + x)
        }
        onPressed: function(mouse) {
            if (root.pendingClipEdit || root.assetGesture || !backend.beginTimelineGesture()) {
                mouse.accepted = false
                return
            }
            pressPoint = mapToItem(body, mouse.x, mouse.y)
            root.forceActiveFocus()
            pressClipId = gestureClip.clipId
            // The previous hover may still be in the old row after selection
            // reflows the toolbar. Hit-test the press in this clip's coordinates.
            const audio = !!gainLine && !originRow.modelData.locked
            const line = audio ? gainLine.yAt(gainLine.stored + gainLine.automationAt(mouse.x + x)) : 0
            const distance = Math.abs(mouse.y - line)
            gainCandidate = audio && distance <= Math.min(5, height / 4) &&
                !(mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier))
            waveCandidate = audio && mouse.y >= Math.min(12, height * .30) && distance > 1.5 &&
                !(mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier | Qt.AltModifier))
            if (waveCandidate) waveStart = (mouse.x + x) * gainLine.duration / gainLine.width
            gainSegment = gainCandidate ? gainLine.segmentAt(mouse.x + x) : null
            // Latch Alt on press. Releasing it while dragging cannot turn
            // a copy into a move. A click without a drag still adds one key.
            copyIntent = !!(mouse.modifiers & Qt.AltModifier)
            groupCandidate = (gainSegment?.group || gainSegment?.blocked || false) &&
                             (copyIntent || distance <= 2.5)
            if (groupCandidate) waveCandidate = false
            else if (waveCandidate && gainSegment?.batch) gainCandidate = false
            slidingGroup = false
            if (!gainSegment?.range && !gainSegment?.batch) root.gainRange = null
            // Selecting the first audio clip can reflow the toolbar above the tracks.
            if (gainCandidate || waveCandidate) gainStartY = mapToItem(null, mouse.x, mouse.y).y
            adjustingGain = false
            releaseCapture.stop()
            root.heldPage=root.viewportPage
            root.clipCaptured=true
            ownerId=backend.projectId
            ownerPath=backend.projectPath
            pressRevision=backend.revision
            if (edge !== "move") trimBounds=backend.trimBounds(gestureClip.clipId)
            canceledDrag=false
            updated=false
            pressFrame = root.frameAt(pressPoint.x)
            hasMoved = false
            dragLabel = backend.assetDisplayName(gestureClip.assetVersionId)
            // Selecting an audio clip can change toolbar height and move
            // the track under the pointer. Select the copy only on success.
            if (!copyIntent || edge !== "move" || groupCandidate) {
                if (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier) || !backend.selectedClips.includes(gestureClip.clipId))
                    backend.chooseClip(gestureClip.clipId, !!(mouse.modifiers & Qt.ControlModifier), !!(mouse.modifiers & Qt.ShiftModifier))
                else if (backend.selectedClipId !== gestureClip.clipId)
                    backend.focusSelectedClip(gestureClip.clipId)
            }
            pressSelection=Array.from(backend.selectedClips)
            copyDraft=null
            if ((!gainCandidate && !waveCandidate) || !backend.playing) backend.activateMonitor("program")
        }
        onPositionChanged: function(mouse) {
            if (!pressed || canceledDrag) return
            const point = mapToItem(body, mouse.x, mouse.y)
            // A marquee can start vertically towards another audio track.
            // Keep vertical dB adjustment when starting on the line itself.
            if (waveCandidate && (!hasMoved || selectingWave)) {
                const dx = Math.abs(point.x - pressPoint.x)
                const dy = Math.abs(gainStartY - mapToItem(null, mouse.x, mouse.y).y)
                if (selectingWave || (!gainCandidate && Math.max(dx, dy) >= 4) || (dx >= 4 && dx >= dy)) {
                    selectingWave = true
                    hasMoved = true
                    selectWave(point)
                    return
                }
                if (dx >= dy || dy < (gainCandidate ? 2 : 4)) return
                waveCandidate = false
                if (!gainCandidate) backend.activateMonitor("program")
            }
            if (gainCandidate && (!hasMoved || adjustingGain)) {
                const dy = gainStartY - mapToItem(null, mouse.x, mouse.y).y
                const dx = Math.abs(point.x - pressPoint.x)
                const vertical = Math.abs(dy) >= 2 && Math.abs(dy) > dx
                const hit = groupCandidate ? root.gainDestination(point) : null
                // Lock a batch's vertical drag even when it later passes over
                // another track. A single-clip selection can still jump straight
                // to a different clip on its first motion. Alt always copies.
                const levels = gainSegment?.batch && !copyIntent && !slidingGroup &&
                    (adjustingGain || (vertical && (gainSegment.marquee || hit?.clip.clipId === pressClipId)))
                const carry = groupCandidate && !levels && (copyIntent || !!gainSegment?.batch)
                if (carry && !adjustingGain && Math.max(dx, Math.abs(dy)) < 4) return
                const across = groupCandidate && !levels && hit && hit.clip.clipId !== pressClipId
                if (slidingGroup || carry || across || (groupCandidate && !adjustingGain && dx >= 4 && dx >= Math.abs(dy))) {
                    if (gainSegment.batch) root.gainRange = null
                    slidingGroup = true
                    gainLine.slideGroup(point, hit, true)
                    adjustingGain = true
                    hasMoved = true
                    return
                }
                if (adjustingGain || vertical) {
                    if (gainSegment) gainLine.shiftSegment(dy, true)
                    else {
                        gainLine.adjust(dy)
                        backend.previewTimelineGain(pressClipId, gainLine.proposed)
                    }
                    adjustingGain = true
                    hasMoved = true
                    return
                }
                if (dx < 4) return
                backend.activateMonitor("program")
            }
            hasMoved = hasMoved || (edge==="move"
                ? Math.abs(point.x - pressPoint.x) >= 4 || Math.abs(point.y - pressPoint.y) >= 4
                : (root.rippleTrim && edge==="in" ? Math.abs(point.x-pressPoint.x)>=root.pixelsPerFrame/2
                                                  : root.frameAt(point.x) !== pressFrame))
            if (hasMoved && copyIntent && edge==="move" && !copyDraft)
                copyDraft=root.copyMembers([pressClipId])
            dragPoint=point
            dragModifiers=mouse.modifiers
            if (hasMoved && !canceledDrag) updated=true
        }
        onReleased: function(mouse) {
            releaseCapture.restart()
            updated=false
            if (canceledDrag || ownerId!==backend.projectId || ownerPath!==backend.projectPath) {abortMove();return}
            if (selectingWave) {
                selectWave(mapToItem(body, mouse.x, mouse.y))
                selectingWave = false
                backend.endTimelineGesture()
                if (root.gainRange.begin === root.gainRange.end || pressRevision !== backend.revision)
                    root.gainRange = null
                return
            }
            if (adjustingGain) {
                const dy = gainStartY - mapToItem(null, mouse.x, mouse.y).y
                if (gainSegment) {
                    backend.endTimelineGesture()
                    const point = mapToItem(body, mouse.x, mouse.y)
                    const hit = groupCandidate ? root.gainDestination(point) : null
                    const across = groupCandidate && !gainSegment.batch && hit && hit.clip.clipId !== pressClipId
                    gainLine.finishSegment(pressClipId === gestureClip.clipId &&
                        (slidingGroup || across ? gainLine.slideGroup(point, hit, false) : gainLine.shiftSegment(dy, false)))
                    adjustingGain = false
                    return
                }
                gainLine.adjust(dy)
                const db = gainLine.proposed
                const stored = gainLine.stored
                adjustingGain = false
                backend.endTimelineGesture()
                if (pressClipId !== gestureClip.clipId || db === stored ||
                        !backend.setTimelineGain(pressClipId, db, pressRevision))
                    backend.previewTimelineGain(pressClipId, stored)
                return
            }
            if (!hasMoved) {
                backend.endTimelineGesture()
                if (gainCandidate && (mouse.modifiers & Qt.AltModifier))
                    gainLine.add(mouse.x + x)
                else if (!(mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)))
                    backend.chooseClip(gestureClip.clipId,false,false)
                return
            }
            const target = root.previewClip(gesture, mouse, edge)
            copyDraft=null
            if (!target.allowed || (target.begin === gestureClip.timeline.begin
                    && target.end === gestureClip.timeline.end && target.track.trackId === gestureClip.trackId)) {
                backend.endTimelineGesture()
                root.cancelAssetDrag()
                return
            }
            root.dropFeedbackPresented = false
            root.pendingClipEdit = {clipId: gestureClip.clipId, begin: target.begin, end: target.end,
                originTrack:gestureClip.trackId, originBegin:gestureClip.timeline.begin, originEnd:gestureClip.timeline.end,
                asset:gestureClip.assetVersionId, selection:pressSelection, ripple:root.rippleTrim,
                trackId: target.track.trackId, edge: edge==="move" && copyIntent ? "copy" : edge,
                projectId: ownerId, path:ownerPath, revision:pressRevision}
        }
        onCanceled: abortMove()
        Connections {
            target:gesture.Window.window
            function onActiveChanged() {
                if (gesture.pressed && !gesture.Window.window.active) gesture.abortMove()
            }
        }
    }


    // Delay selection until release. The same gesture works over a gap or
    // the top of a clip, including on a completely filled track.
    component MarqueeArea: MouseArea {
        id: area
        property string clipId: ""
        property bool grabbing: false
        acceptedButtons: Qt.LeftButton
        readonly property bool nearPlayhead: !clipId &&
            Math.abs(mapToItem(body, mouseX, mouseY).x - root.xOf(backend.playhead)) <= 5
        hoverEnabled: true
        preventStealing: true
        cursorShape: grabbing ? Qt.ClosedHandCursor : nearPlayhead ? Qt.OpenHandCursor
                     : clipId || marquee.visible ? Qt.CrossCursor : Qt.ArrowCursor
        function seek(mouse, dragging) {
            backend.scrubMonitor(true, root.frameAt(mapToItem(body, mouse.x, mouse.y).x), dragging)
        }
        onPressed: function(mouse) {
            if (root.pendingClipEdit || root.assetGesture || root.clipCaptured) {
                mouse.accepted = false
                return
            }
            root.noteFocusActive = false
            root.forceActiveFocus()
            // A press can arrive without a hover move. Hit-test the event,
            // not the previous cursor position (initially at timeline zero).
            const pos = mapToItem(body, mouse.x, mouse.y)
            grabbing = !clipId && Math.abs(pos.x - root.xOf(backend.playhead)) <= 5
            if (grabbing) {
                backend.activateMonitor("program")
                seek(mouse, true)
                return
            }
            marquee.start = pos
            marquee.owner = area
            marquee.additive = !!(mouse.modifiers & Qt.ControlModifier)
            marquee.revision = backend.revision
            marquee.path = backend.projectPath
            releaseCapture.stop()
            root.heldPage = root.viewportPage
            root.clipCaptured = true
        }
        onPositionChanged: function(mouse) {
            if (!pressed) return
            if (grabbing) seek(mouse, true)
            else if (marquee.owner === area) marquee.updateBox(mapToItem(body, mouse.x, mouse.y))
        }
        onReleased: function(mouse) {
            if (grabbing) {
                grabbing = false
                seek(mouse, false)
                return
            }
            if (marquee.owner !== area) return
            marquee.updateBox(mapToItem(body, mouse.x, mouse.y))
            const box = marquee.box
            const valid = marquee.revision === backend.revision && marquee.path === backend.projectPath
            marquee.cancel()
            if (!valid) return
            backend.activateMonitor("program")
            if (box) {
                if (!box.tracks.length) return
                root.gainRange = null
                backend.selectRange(box.tracks, box.begin, box.end, box.additive, true)
            } else if (clipId) {
                backend.chooseClip(clipId, !!(mouse.modifiers & Qt.ControlModifier), !!(mouse.modifiers & Qt.ShiftModifier))
            } else {
                backend.clearEditTarget()
                seek(mouse, false)
            }
        }
        onCanceled: {
            if (marquee.owner === area) marquee.cancel()
            if (grabbing) backend.scrubMonitor(true, backend.playhead)
            grabbing = false
        }
    }

    component TrackPane: Flickable {
        id: pane
        required property var tracks
        required property bool video
        anchors.fill: parent
        clip: true
        interactive: false
        contentWidth: width
        contentHeight: rows.height
        // Keep V1 aligned to the divider without stretching the video tracks.
        readonly property real preferredHeight: tracks.reduce(
            (total, t) => total + (root.trackHeights[t.trackId] ?? 46), 0)
        readonly property bool hasSpeed: !!root.speedRow && root.speedRow.trackPane === pane
        readonly property real spareHeight: height - (hasSpeed ? timelineSpeedLaneItem.height : 0)
        readonly property real fillScale: !video && preferredHeight > 0 ? Math.max(1, spareHeight/preferredHeight) : 1
        readonly property real maxY: Math.max(0, contentHeight - height)

        function panTo(y) { contentY = Math.max(0, Math.min(maxY, y)) }
        function revealTrack(trackId) {
            rows.forceLayout()
            const row=trackItem(trackId)
            if (!row) return
            const top=row.mapToItem(pane,0,0).y
            if (top<0 || row.height>height) panTo(contentY+top)
            else if (top+row.height>height) panTo(contentY+top+row.height-height)
        }
        function revealSpeed() {
            if (!hasSpeed) return
            rows.forceLayout()
            const row = root.speedRow
            if (row.y < contentY) panTo(row.y)
            if (row.y + row.height > contentY + height) panTo(row.y + row.height - height)
        }
        onMaxYChanged: {
            if (hasSpeed) Qt.callLater(revealSpeed)
            else if (video) contentY = maxY
            else {
                panTo(contentY)
                // A caption lane or a taller toolbar can shrink this viewport
                // after the initial selection has been revealed.
                if (root.focusClip) Qt.callLater(root.revealSelectedTrack)
            }
        }
        function trackItem(id) {
            for (const row of rows.children) if (row.modelData && row.modelData.trackId===id) return row
            return null
        }
        function visibleTrackIds() {
            const ids = []
            if (visible) for (const row of rows.children) {
                if (!row.modelData) continue
                const top = row.mapToItem(pane, 0, 0).y
                if (top < height && top + row.mediaHeight > 0) ids.push(row.modelData.trackId)
            }
            return ids
        }
        function intersectingTracks(top, bottom) {
            if (!visible) return []
            const first = Math.max(0, mapFromItem(body, 0, top).y)
            const last = Math.min(height, mapFromItem(body, 0, bottom).y)
            if (last < first) return []
            const ids = []
            for (const row of rows.children) {
                if (!row.modelData) continue
                const y = row.mapToItem(pane, 0, 0).y
                if (first < y + row.mediaHeight && last >= y && y < height && y + row.mediaHeight > 0)
                    ids.push(row.modelData.trackId)
            }
            return ids
        }
        function rowAt(bodyY, selecting) {
            const position = mapFromItem(body, 0, bodyY)
            if (!selecting && (position.y < 0 || position.y >= height)) return null
            const y = selecting ? Math.max(0, Math.min(height - .5, position.y)) : position.y
            const rowY = rows.mapFromItem(pane, 0, y).y
            const row = rows.childAt(1, rowY)
            return row && (selecting || rowY - row.y < row.mediaHeight) ? row : null
        }

        Column {
            id: rows
            width: pane.width
            y: pane.video ? Math.max(0, pane.height - height) : 0
            Repeater {
                model: pane.tracks.length
                delegate: Rectangle {
                    id: trackRow
                    required property int index
                    // Do not invalidate media previews on unchanged tracks.
                    property var modelData: ({trackId:"",clips:[]})
                    property string trackJson: ""
                    readonly property var incoming: pane.tracks[index]
                    function updateTrack() {
                        if (!incoming) return
                        const json=JSON.stringify(incoming)
                        if (trackJson!==json) {
                            trackJson=json
                            modelData=incoming
                        }
                    }
                    onIncomingChanged: updateTrack()
                    onModelDataChanged: {
                        if (root.speedRow === trackRow && (modelData.locked ||
                            !(modelData.clips || []).some(c => c.clipId === root.speedClipId))) root.closeSpeedLane()
                    }
                    Component.onCompleted: updateTrack()
                    objectName: "timelineTrack." + modelData.trackId
                    width: rows.width
                    readonly property real preferred: root.trackHeights[modelData.trackId] ?? 46
                    readonly property Item trackPane: pane
                    readonly property real mediaHeight: preferred * pane.fillScale
                    height: mediaHeight + (root.speedRow === trackRow ? timelineSpeedLaneItem.height : 0)
                    color: modelData.locked ? backend.displaySkin.bgLocked : backend.displaySkin.bgTrack

                    Item {
                        x: root.nameWidth
                        width: Math.max(0, trackRow.width - x)
                        height: trackRow.mediaHeight
                        clip: true
                        MarqueeArea { anchors.fill: parent }
                        Item {
                            x: -root.scrollX
                            width: parent.width + root.scrollX
                            height: parent.height
                            Repeater {
                                model:pane.video && trackRow.modelData.trackId===root.seq.videoTracks?.[0]?.trackId ? (root.seq.nested || []) : []
                                delegate: Rectangle {
                                    id:nestedBlock
                                    required property var modelData
                                    objectName:"nested."+modelData.id
                                    x:modelData.begin*root.pixelsPerFrame
                                    y:2
                                    width:Math.max(4,(modelData.end-modelData.begin)*root.pixelsPerFrame)
                                    height:Math.max(10,Math.min(22,trackRow.mediaHeight-4))
                                    z:6
                                    color:backend.displaySkin.bgRaised
                                    border.color:backend.displaySkin.accent
                                    radius:3
                                    Text {
                                        anchors.fill:parent
                                        anchors.leftMargin:6
                                        color:backend.displaySkin.text
                                        verticalAlignment:Text.AlignVCenter
                                        elide:Text.ElideRight
                                        text:"复合 · "+nestedBlock.modelData.childId
                                    }
                                    MouseArea {
                                        anchors.fill:parent
                                        onClicked:backend.setPlayhead(nestedBlock.modelData.begin)
                                        onDoubleClicked:backend.sequenceAction("enter",{childId:nestedBlock.modelData.childId})
                                    }
                                }
                            }
                            Repeater {
                                model:pane.video ? (root.seq.adjustments || []).filter(a=>a.trackId===trackRow.modelData.trackId):[]
                                delegate: Rectangle {
                                    id: gradeBlock
                                    required property var modelData
                                    objectName:"timelineAdjustment."+modelData.id
                                    property int delta:0
                                    property int edge:0
                                    readonly property int startFrame:modelData.begin+(edge===1?0:delta)
                                    readonly property int stopFrame:modelData.end+(edge===-1?0:delta)
                                    x:startFrame*root.pixelsPerFrame
                                    y:3
                                    width:Math.max(4,(stopFrame-startFrame)*root.pixelsPerFrame)
                                    height:Math.max(4,trackRow.mediaHeight-6)
                                    color:root.selectedAdjustment===modelData.id?backend.displaySkin.clipSelected:backend.displaySkin.clipVideo
                                    border.color:backend.displaySkin.accent
                                    opacity:modelData.enabled?1:.55
                                    radius:3
                                    Text {
                                        anchors.fill:parent;anchors.margins:5
                                        text:"调整图层   "+gradeBlock.startFrame+" – "+gradeBlock.stopFrame
                                        color:backend.displaySkin.text
                                        elide:Text.ElideRight
                                        verticalAlignment:Text.AlignVCenter
                                    }
                                    MouseArea {
                                        anchors.fill:parent
                                        hoverEnabled:true
                                        preventStealing:true
                                        property real startX
                                        property int baseRevision
                                        readonly property real grip:Math.min(8,width*.25)
                                        cursorShape:trackRow.modelData.locked?Qt.ArrowCursor:
                                            mouseX<grip || mouseX>width-grip?Qt.SizeHorCursor:pressed?Qt.ClosedHandCursor:Qt.OpenHandCursor
                                        onPressed:m=>{
                                            root.selectedAdjustment=gradeBlock.modelData.id
                                            backend.clearEditTarget()
                                            backend.activateMonitor("program")
                                            startX=mapToItem(body,m.x,m.y).x
                                            baseRevision=backend.revision
                                            gradeBlock.edge=m.x<grip?-1:m.x>width-grip?1:0
                                        }
                                        onPositionChanged:m=>{
                                            if (!pressed || trackRow.modelData.locked) return
                                            const layer=gradeBlock.modelData,span=layer.end-layer.begin
                                            const offset=Math.round((mapToItem(body,m.x,m.y).x-startX)/root.pixelsPerFrame)
                                            gradeBlock.delta=gradeBlock.edge===1 ? Math.max(1-span,offset) :
                                                Math.max(-layer.begin,gradeBlock.edge===-1?Math.min(span-1,offset):offset)
                                        }
                                        onCanceled:gradeBlock.delta=0
                                        onReleased:m=>{
                                            if (!gradeBlock.delta) return
                                            const list=root.seq.adjustments.map(a=>a.id!==gradeBlock.modelData.id?a:
                                                Object.assign({},a,{begin:gradeBlock.startFrame,end:gradeBlock.stopFrame}))
                                            gradeBlock.delta=0
                                            backend.saveLayer("",JSON.stringify(list),baseRevision,false)
                                        }
                                        onDoubleClicked:{
                                            const idx=root.seq.adjustments.findIndex(a=>a.id===gradeBlock.modelData.id)
                                            adjustmentEditor.start(true)
                                            if (idx>=0) adjustmentEditor.selectLayer(idx)
                                        }
                                    }
                                }
                            }
                            // During a zoom keep existing interactive clips and stretch their cached
                            // strips. Newly exposed cuts only need geometry until the wheel settles.
                            Canvas {
                                // Bound the work to the viewport, without creating a control per cut.
                                x: root.scrollX
                                width: body.width-root.nameWidth
                                height: parent.height
                                visible: root.zoomActive && (trackRow.modelData.clips || []).length >= 40
                                readonly property var labels: root.clipLabels
                                onLabelsChanged: if (visible) requestPaint()
                                readonly property real scaleX: root.pixelsPerFrame
                                onScaleXChanged: if (visible) requestPaint()
                                onXChanged: if (visible) requestPaint()
                                onVisibleChanged: if (visible) requestPaint()
                                onPaint: {
                                    const ctx = getContext("2d")
                                    ctx.clearRect(0,0,width,height)
                                    if (!visible) return
                                    const loaded = new Set(visibleClips.items.map(c => c.clipId))
                                    const selected = root.selectedClipIds
                                    const base = pane.video ? backend.displaySkin.clipVideo : backend.displaySkin.clipAudio
                                    for (const c of root.viewportClips(trackRow.modelData.clips,true)) {
                                        if (loaded.has(c.clipId)) continue
                                        const start = c.timeline.begin * scaleX - x
                                        const end = c.timeline.end * scaleX - x
                                        if (end < 0 || start > width) continue
                                        ctx.fillStyle = root.labelSwatch(c.clipId) || (selected.has(c.clipId) ? backend.displaySkin.clipSelected : base)
                                        ctx.fillRect(start,3,Math.max(1,end-start-1),height-6)
                                    }
                                }
                            }
                            Repeater {
                                id: visibleClips
                                readonly property var items: root.viewportClips(trackRow.modelData.clips || [])
                                // Numeric Repeater models recreate every delegate on a count change.
                                model: ListModel { id: slotsModel }
                                function syncSlots() {
                                    const n = items.length
                                    if (slotsModel.count > n) slotsModel.remove(n,slotsModel.count-n)
                                    while (slotsModel.count < n) slotsModel.append({slot:slotsModel.count})
                                }
                                onItemsChanged: if (slotsModel) syncSlots()
                                Component.onCompleted: syncSlots()
                                delegate: Rectangle {
                                    id: clipRect
                                    opacity: root.presentation && root.presentation.waiting("cut", "clip:" + clipData.clipId) ? 0 : 1
                                    enabled: opacity > 0
                                    objectName: "timelineClip." + clipData.clipId
                                    required property int index
                                    readonly property var clipData: visibleClips.items[index] || {clipId:"",timeline:{begin:0,end:0},audio:{}}
                                    readonly property var draft: root.trimDraft && root.sameGroup(clipData, root.trimDraft.clip) ? root.trimDraft : null
                                    readonly property int duration: clipData.timeline.end - clipData.timeline.begin
                                    readonly property int rippleShift: root.rippleTrim && root.trimDraft &&
                                        clipData.timeline.begin>=root.trimDraft.clip.timeline.end &&
                                        (clipData.trackId===root.trimDraft.clip.trackId ||
                                         (root.links.get(root.trimDraft.clip.linkGroupId)||[]).some(e=>e.track.trackId===clipData.trackId))
                                        ? root.trimDraft.delta : 0
                                    x: (clipData.timeline.begin + (draft ? draft.shift : rippleShift)) * root.pixelsPerFrame
                                    y: 3
                                    width: Math.max(8, (duration + (draft ? draft.delta : 0)) * root.pixelsPerFrame)
                                    height: trackRow.mediaHeight - 6
                                    readonly property bool selected: {
                                        const box = marquee.box
                                        if (box && !trackRow.modelData.locked && box.tracks.includes(trackRow.modelData.trackId) &&
                                            clipData.timeline.end > box.begin && clipData.timeline.begin < box.end) return true
                                        return (!box || box.additive) && (root.selectedClipIds.has(clipData.clipId) ||
                                                                         backend.selectedClipId === clipData.clipId)
                                    }
                                    readonly property bool audioClip: trackRow.modelData.kind === "audio"
                                    readonly property string labelSwatch: root.labelSwatch(clipData.clipId)
                                    readonly property string labelText: root.labelTextColor(clipData.clipId)
                                    color: labelSwatch
                                        ? labelSwatch
                                        : (selected ? backend.displaySkin.clipSelected : (audioClip ? backend.displaySkin.clipAudio : backend.displaySkin.clipVideo))
                                    border.color: labelSwatch || backend.displaySkin.clipBorder
                                    border.width: selected || !!labelSwatch ? 1 : 0
                                    Rectangle {
                                        anchors.fill: parent
                                        anchors.margins: 1
                                        visible: clipRect.audioClip
                                        color: backend.displaySkin.mediaMatte
                                    }
                                    // Keep the waveform and thumbnails readable under a translucent wash.
                                    // Audio tints the matte behind the waveform; video washes above thumbnails.
                                    Rectangle {
                                        objectName: "clipLabelTint"
                                        visible: !!clipRect.labelSwatch
                                        anchors.fill: parent
                                        anchors.margins: 1
                                        z: clipRect.audioClip ? 0 : 1
                                        color: clipRect.labelSwatch || "transparent"
                                        opacity: clipRect.audioClip ? 0.16 : 0.25
                                    }
                                    Item {
                                        anchors.fill: parent
                                        anchors.margins: 1
                                        id: previewViewport
                                        objectName: "previewViewport"
                                        clip: true
                                        // Move the original strip behind a changing scissor, never rescale
                                        // the source to the draft duration. Keep wheel zoom independent.
                                        readonly property real originX: clipRect.draft ? -clipRect.draft.head * root.pixelsPerFrame : 0
                                        readonly property real stripWidth: Math.max(6, clipRect.duration * root.pixelsPerFrame - 2)
                                        // Image height follows the square-root display scale of the cached envelope.
                                        readonly property real amplitude: gainOverlay.item ? Math.pow(10, gainOverlay.item.db / 40) : 1
                                        // Page both previews at display density. A waveform column maps to
                                        // one physical pixel inside the two one-pixel clip margins.
                                        readonly property real density: Math.max(1, Screen.devicePixelRatio)
                                        readonly property int fullPixels: Math.max(8, Math.round(
                                            (clipRect.duration * root.stripScale - 2) * density))
                                        readonly property real sampleScale: root.stripScale * density
                                        readonly property int sampleHeight: Math.max(16,Math.ceil(height*density/16)*16)
                                        readonly property int pagePixels: 1536
                                        readonly property real previewX: root.zoomActive ?
                                            clipRect.clipData.timeline.begin * root.stripScale : clipRect.x + originX
                                        readonly property int firstPage: Math.max(0,
                                            Math.floor((root.previewPage * root.pageSize - previewX) * density / pagePixels)-1)
                                        readonly property int endPage: Math.min(Math.ceil(fullPixels/pagePixels),
                                            Math.ceil(((root.previewPage+1)*root.pageSize + body.width - previewX)*density/pagePixels)+1)
                                        Repeater {
                                            model: Math.max(0,previewViewport.endPage-previewViewport.firstPage)
                                            delegate: Image {
                                                id: clipPreview
                                                required property int index
                                                objectName: "clipPreview"
                                                readonly property int offset: (previewViewport.firstPage+index)*previewViewport.pagePixels
                                                readonly property int pixels: Math.min(previewViewport.pagePixels,previewViewport.fullPixels-offset)
                                                anchors.verticalCenter: previewViewport.verticalCenter
                                                x: previewViewport.originX + offset * previewViewport.stripWidth / previewViewport.fullPixels
                                                width: Math.max(0,pixels) * previewViewport.stripWidth / previewViewport.fullPixels
                                                height: previewViewport.height * previewViewport.amplitude
                                                opacity: clipRect.audioClip && clipRect.clipData.audio.muted ? 0.4 : 1
                                                fillMode: Image.Stretch
                                                smooth: !clipRect.audioClip
                                                asynchronous: true
                                                retainWhileLoading: true
                                                cache: true
                                                property int refreshStrip: 0
                                                readonly property bool nearView:
                                                    previewViewport.previewX + (offset+pixels)/previewViewport.density >= (root.previewPage-1)*root.pageSize &&
                                                    previewViewport.previewX + offset/previewViewport.density <= (root.previewPage+2)*root.pageSize+body.width
                                                readonly property string requestedUrl: {
                                                    void refreshStrip
                                                    void clipRect.clipData.sourceStart
                                                    if (clipRect.audioClip) void clipRect.labelSwatch
                                                    if (pixels<=0 || (!clipRect.audioClip && trackRow.mediaHeight < 26)) return ""
                                                    if (!nearView) return ""
                                                    return backend.clipPreviewUrl(clipRect.clipData.clipId,pixels,previewViewport.sampleHeight,true,
                                                                                  offset,previewViewport.fullPixels,previewViewport.sampleScale)
                                                }
                                                // Retain a stretched single-page preview only for the same
                                                // unedited clip while a new resolution is being produced.
                                                property string lastUrl: ""
                                                property string lastKey: ""
                                                readonly property string previewKey: root.sequenceProject + ":" + clipRect.clipData.clipId + ":" + root.seq.revision
                                                readonly property bool whole: offset === 0 && pixels === previewViewport.fullPixels
                                                onRequestedUrlChanged: if (requestedUrl) {
                                                    lastKey = whole ? previewKey : ""
                                                    lastUrl = requestedUrl
                                                }
                                                source: requestedUrl || (whole && lastKey === previewKey && trackRow.mediaHeight >= 26 ? lastUrl : "")
                                                Connections {
                                                    target: backend
                                                    function onStripReady(id) {
                                                        if (id===clipRect.clipData.clipId) ++clipPreview.refreshStrip
                                                    }
                                                }
                                            }
                                        }
                                        // Decode only newly exposed pages, with stable keys across
                                        // mouse moves. No extra images are allocated during a crop.
                                        Loader {
                                            anchors.fill: parent
                                            active: !!clipRect.draft && clipRect.draft.delta>0 &&
                                                    (clipRect.audioClip || trackRow.mediaHeight>=26)
                                            sourceComponent: Item {
                                                id: extraPages
                                                readonly property bool head: !!clipRect.draft && clipRect.draft.head<0
                                                readonly property int pixels: 384
                                                readonly property real pageWidth: pixels / previewViewport.density
                                                readonly property real joinX: previewViewport.previewX + (head ? 0 : previewViewport.stripWidth)
                                                readonly property real startX: root.previewPage*root.pageSize
                                                readonly property real endX: startX+root.pageSize+body.width
                                                readonly property int first: Math.max(0,Math.floor(
                                                    (head ? joinX-endX : startX-joinX)/pageWidth)-1)
                                                readonly property int last: Math.min(
                                                    Math.ceil((clipRect.draft ? clipRect.draft.delta : 0)*root.pixelsPerFrame/pageWidth),
                                                    Math.ceil((head ? joinX-startX : endX-joinX)/pageWidth)+1)
                                                Repeater {
                                                    model: Math.max(0,extraPages.last-extraPages.first)
                                                    delegate: Image {
                                                        id: extension
                                                        required property int index
                                                        objectName: "trimPreviewExtension"
                                                        readonly property int page: extraPages.first+index
                                                        readonly property int offset: extraPages.head ? -(page+1)*extraPages.pixels
                                                            : previewViewport.fullPixels+page*extraPages.pixels
                                                        x: previewViewport.originX + (extraPages.head ? -(page+1)*width
                                                            : previewViewport.stripWidth+page*width)
                                                        width: extraPages.pageWidth
                                                        height: previewViewport.height * previewViewport.amplitude
                                                        anchors.verticalCenter: parent.verticalCenter
                                                        opacity: clipRect.audioClip && clipRect.clipData.audio.muted ? 0.4 : 1
                                                        smooth: !clipRect.audioClip
                                                        asynchronous: true
                                                        property int refreshStrip: 0
                                                        source: {
                                                            void refreshStrip
                                                            if (clipRect.audioClip) void clipRect.labelSwatch
                                                            return backend.clipPreviewUrl(clipRect.clipData.clipId,extraPages.pixels,
                                                                previewViewport.sampleHeight,true,offset,previewViewport.fullPixels,
                                                                previewViewport.sampleScale)
                                                        }
                                                        Connections {
                                                            target: backend
                                                            function onStripReady(id) {
                                                                if (id===clipRect.clipData.clipId) ++extension.refreshStrip
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    // The solid band remains visible inside the selection outline.
                                    Rectangle {
                                        objectName: "clipLabelBand"
                                        visible: !!clipRect.labelSwatch
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.bottom: parent.bottom
                                        anchors.margins: clipRect.selected ? 4 : 1
                                        height: Math.min(6, Math.max(3, Math.floor(parent.height / 6)))
                                        color: clipRect.labelSwatch || "transparent"
                                        z: 1
                                    }
                                    Rectangle {
                                        anchors.horizontalCenter: parent.horizontalCenter
                                        y: clipRect.audioClip ? 1 : (parent.height - height) / 2
                                        visible: !clipRect.audioClip || parent.height >= 30
                                        width: Math.min(parent.width - 2, clipLabel.implicitWidth + 8)
                                        height: clipLabel.implicitHeight + 2
                                        radius: 2
                                        z: 1
                                        color: clipRect.color
                                        clip: true
                                        Text {
                                            id: clipLabel
                                            anchors.fill: parent
                                            anchors.margins: 1
                                            horizontalAlignment: Text.AlignHCenter
                                            text: {
                                                void backend.labelRevision
                                                const base = backend.assetDisplayName(clipRect.clipData.assetVersionId || "") || clipRect.clipData.clipId || ""
                                                const hasSpd = Boolean(clipRect.clipData.speed && clipRect.clipData.speed.keys && clipRect.clipData.speed.keys.length > 0)
                                                if (!clipRect.audioClip && clipRect.duration * root.stripScale >= 150) {
                                                    const sfps = backend.sourceFpsForClip(clipRect.clipData.clipId || "")
                                                    if (sfps > 0.5) return (hasSpd ? "◆ " : "") + base + "  源 " + Math.round(sfps) + " fps → 工程 " + Math.round(root.frameRate) + " fps"
                                                }
                                                return (hasSpd ? "◆ " : "") + base
                                            }
                                            color: clipRect.labelText || (clipRect.selected
                                                ? backend.displaySkin.clipSelectedText
                                                : (clipRect.audioClip ? backend.displaySkin.clipAudioText : backend.displaySkin.clipVideoText))
                                            font.pixelSize: 9
                                            elide: Text.ElideRight
                                        }
                                    }
                                    Rectangle {
                                        objectName: "selectionOutline"
                                        visible: clipRect.selected || (!marquee.box && !!root.selectedLink && clipRect.clipData.linkGroupId===root.selectedLink)
                                        anchors.fill: parent
                                        z: 8
                                        color: "transparent"
                                        border.width: 3
                                        border.color: backend.displaySkin.accentFill
                                        Rectangle {
                                            anchors.fill: parent
                                            anchors.margins: 3
                                            color: "transparent"
                                            border.color: backend.displaySkin.mediaText
                                        }
                                    }
                                    MouseArea {
                                        anchors.fill: parent
                                        acceptedButtons: Qt.RightButton
                                        onClicked: mouse => {
                                            const pos=mapToItem(root,mouse.x,mouse.y)
                                            root.takeOver()
                                            root.forceActiveFocus()
                                            backend.activateMonitor("program")
                                            const id=clipRect.clipData.clipId
                                            if (backend.selectedClips.includes(id)) backend.focusSelectedClip(id)
                                            else backend.chooseClip(id,false,false)
                                            clipMenu.target=id
                                            clipMenu.targetBegin=clipRect.clipData.timeline.begin
                                            clipMenu.targetEnd=clipRect.clipData.timeline.end
                                            clipMenu.project=backend.projectPath
                                            clipMenu.revision=backend.revision
                                            clipMenu.popup(root,pos)
                                        }
                                    }
                                    ClipDragArea {
                                        id: clipBody
                                        gainLine: gainOverlay.item
                                        anchors.fill: parent
                                        anchors.leftMargin: 6
                                        anchors.rightMargin: 6
                                        gestureClip: clipRect.clipData
                                        originRow: trackRow
                                    }
                                    MarqueeArea {
                                        clipId: clipRect.clipData.clipId
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.leftMargin: 6
                                        anchors.rightMargin: 6
                                        height: Math.min(7, parent.height * 0.3)
                                    }
                                    ClipDragArea {
                                        width: 6
                                        height: parent.height
                                        anchors.left: parent.left
                                        cursorShape: Qt.SizeHorCursor
                                        edge: "in"
                                        gestureClip: clipRect.clipData
                                        originRow: trackRow
                                    }
                                    ClipDragArea {
                                        width: 6
                                        height: parent.height
                                        anchors.right: parent.right
                                        cursorShape: Qt.SizeHorCursor
                                        edge: "out"
                                        gestureClip: clipRect.clipData
                                        originRow: trackRow
                                    }
                                    Loader {
                                        // Keep both the trim edge and the lower curve control reachable.
                                        anchors.right: parent.right
                                        anchors.rightMargin: 9
                                        y: 1
                                        active: !!clipRect.clipData.transform?.transition?.id &&
                                                clipRect.width >= 56 && clipRect.height >= 36
                                        sourceComponent: MdButton {
                                            readonly property var fx: clipRect.clipData.transform?.transition
                                            text: ({"dissolve":"叠化","white":"淡白","black":"淡黑","wipe":"擦除","audio":"交叉"})[fx?.type] || "转场"
                                            tooltipText: text + " · " + (fx?.frames || 0) + " 帧"
                                            pixelSize: 11
                                            padding: 0
                                            leftPadding: 3
                                            rightPadding: 3
                                            width: 34
                                            height: 17
                                            onClicked: {
                                                const id=clipRect.clipData.clipId
                                                backend.chooseClip(id,false,false)
                                                if (backend.selectedClipId===id) dissolve.open()
                                            }
                                        }
                                    }
                                    Loader {
                                        id: gainOverlay
                                        anchors.fill: parent
                                        active: clipRect.audioClip
                                        clip: !!item && item.points.length > 0
                                        sourceComponent: AudioGainLine { area: clipBody }
                                    }
                                    Loader {
                                        // Leave trim grips and the audio fade handle accessible.
                                        anchors.right: parent.right
                                        anchors.rightMargin: clipRect.audioClip && clipRect.width > 32 ? 12 : 6
                                        anchors.bottom: parent.bottom
                                        anchors.bottomMargin: 1
                                        width: Math.max(0, Math.min(18, clipRect.width - anchors.rightMargin - 6, clipRect.height - 1))
                                        height: width
                                        active: width >= 11 && !trackRow.modelData.locked
                                        sourceComponent: MdIconButton {
                                            id: speedButton
                                            objectName: "timelineSpeedCurveBtn." + clipRect.clipData.clipId
                                            primary: root.speedClipId === clipRect.clipData.clipId
                                            tooltipText: primary ? "收起速度曲线" : "展开速度曲线"
                                            onClicked: root.toggleSpeedLane(trackRow, clipRect.clipData.clipId)
                                            contentItem: Rectangle {
                                                radius: 3
                                                color: speedButton.primary || speedButton.hovered ? "transparent" : backend.displaySkin.bgRaised
                                                Shape {
                                                    anchors.fill: parent
                                                    ShapePath {
                                                        strokeColor: speedButton.primary ? backend.displaySkin.accentText : backend.displaySkin.text
                                                        strokeWidth: 1.5
                                                        capStyle: ShapePath.RoundCap
                                                        fillColor: "transparent"
                                                        startX: speedButton.width * .16
                                                        startY: speedButton.height * .76
                                                        PathCubic {
                                                            control1X: speedButton.width * .58; control1Y: speedButton.height * .76
                                                            control2X: speedButton.width * .42; control2Y: speedButton.height * .24
                                                            x: speedButton.width * .84; y: speedButton.height * .24
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    Repeater {
                                        model:clipRect.selected && clipRect.audioClip && !trackRow.modelData.locked && clipRect.width>32 ? 2 : 0
                                        delegate:Rectangle {
                                            required property int index
                                            objectName:index?"fadeOutGrip":"fadeInGrip"
                                            readonly property var dataAudio:clipRect.clipData.audio
                                            readonly property int stored: (index ? dataAudio.fadeOutFrames : dataAudio.fadeInFrames) ?? 0
                                            property int proposed:0
                                            readonly property real delta:(grip.pressed?proposed:stored)*root.pixelsPerFrame
                                            width:10;height:10;radius:5
                                            x:Math.max(0,Math.min(clipRect.width-width,index ? clipRect.width-width-delta : delta))
                                            y: index ? clipRect.height-height-1 : 1
                                            color:backend.displaySkin.accentInk
                                            ToolTip.visible:grip.pressed || grip.containsMouse
                                            ToolTip.text:(index?"淡出 ":"淡入 ")+(grip.pressed?proposed:stored)+" 帧"
                                            MouseArea {
                                                id:grip
                                                anchors.fill:parent
                                                cursorShape:Qt.SizeHorCursor
                                                hoverEnabled:true
                                                preventStealing:true
                                                property real startX:0
                                                property int startRev:0
                                                onPressed:mouse=>{
                                                    startRev=backend.revision
                                                    startX=mapToItem(clipRect,mouse.x,0).x
                                                    parent.proposed=parent.stored
                                                }
                                                onPositionChanged:mouse=>{
                                                    if (!pressed) return
                                                    let delta=(mapToItem(clipRect,mouse.x,0).x-startX)/root.pixelsPerFrame
                                                    let t=clipRect.clipData.timeline
                                                    parent.proposed=Math.max(0,Math.min(t.end-t.begin,Math.round(parent.stored+(parent.index?-delta:delta))))
                                                }
                                                onReleased:{
                                                    if (startRev!==backend.revision || parent.stored===parent.proposed) return
                                                    const a=parent.dataAudio
                                                    backend.setMix(false,clipRect.clipData.clipId,a.gainDb,a.pan,a.muted,
                                                        parent.index?a.fadeInFrames:parent.proposed,parent.index?parent.proposed:a.fadeOutFrames)
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                    Rectangle {
                        width: root.nameWidth
                        height: trackRow.mediaHeight
                        color: backend.displaySkin.bgTrackName
                        Row {
                            id: trackHeader
                            readonly property var lane: trackRow.modelData
                            readonly property string key: lane.trackId
                            anchors.fill: parent
                            anchors.leftMargin: 3
                            anchors.rightMargin: 4
                            spacing: 2
                            TrackButton {
                                objectName: "trackActive." + trackHeader.key
                                width: 30
                                text: trackHeader.key
                                field: "excluded"
                                lane: trackHeader.lane
                                tooltipText: primary ? "已激活跟随选择，点击停用" : "点击激活跟随选择"
                            }
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                width: Math.max(0,trackHeader.width - (pane.video ? 66 : 80))
                                color: backend.displaySkin.text
                                font.pixelSize: 11
                                elide: Text.ElideRight
                                text: (trackHeader.lane.locked?"锁 ":"") + (trackHeader.lane.target?"▶":"") +
                                      (trackHeader.lane.name === trackHeader.key ? "" : trackHeader.lane.name || "")
                            }
                            TrackButton {
                                visible: !pane.video
                                objectName: "trackMute." + trackHeader.key
                                text: "M"
                                field: "muted"
                                lane: trackHeader.lane
                                tooltipText: primary ? "取消静音" : "静音"
                            }
                            TrackButton {
                                visible: !pane.video
                                objectName: "trackSolo." + trackHeader.key
                                text: "S"
                                field: "solo"
                                lane: trackHeader.lane
                                tooltipText: primary ? "取消独听" : "独听"
                            }
                            TrackButton {
                                visible: pane.video
                                objectName: "trackVideo." + trackHeader.key
                                width: 32
                                text: primary ? "显示" : "隐藏"
                                field: "hidden"
                                lane: trackHeader.lane
                                tooltipText: primary ? "关闭此轨画面，也影响导出" : "恢复此轨画面"
                            }
                        }
                        MouseArea {
                            anchors.fill: parent
                            acceptedButtons: Qt.RightButton
                            onClicked: {
                                root.editingTrack = Object.assign({}, trackRow.modelData,
                                    root.trackFlags[trackHeader.key] || {})
                                trackSettings.open()
                            }
                        }
                    }
                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: pane.video ? parent.top : undefined
                        anchors.bottom: pane.video ? undefined : parent.bottom
                        anchors.bottomMargin: trackRow.height - trackRow.mediaHeight
                        height: 1
                        color: backend.displaySkin.border
                        MouseArea {
                            objectName: "timelineTrackResize." + trackRow.modelData.trackId
                            anchors.fill: parent
                            anchors.topMargin: pane.video ? 0 : -4
                            anchors.bottomMargin: pane.video ? -4 : 0
                            cursorShape: Qt.SizeVerCursor
                            property real startY
                            property real startHeight
                            onPressed: function(mouse) {
                                startY = mapToItem(body, 0, mouse.y).y
                                startHeight = trackRow.preferred
                            }
                            onPositionChanged: function(mouse) {
                                if (!pressed) return
                                const dy = mapToItem(body, 0, mouse.y).y - startY
                                root.resizeTrack(trackRow.modelData.trackId, startHeight + (pane.video ? -dy : dy))
                            }
                            onReleased: backend.setLayoutValue("trackHeight." + trackRow.modelData.trackId, trackRow.preferred)
                            onCanceled: root.resizeTrack(trackRow.modelData.trackId, startHeight)
                        }
                    }
                }
            }
        }
    }

    component TimelineButton: MdButton {
        implicitHeight: 28
        pixelSize: 12
        leftPadding: 7
        rightPadding: 7
    }

    Column {
        anchors.fill: parent
        Item {
            id: timelineHead
            objectName: "timelineHead"
            width: parent.width
            height: headWrap.singleRow ? Math.max(44, editCluster.height + 12) : headWrap.sideHeight + editCluster.height + 16
            Rectangle { anchors.fill: parent; color: backend.displaySkin.bgRaised }
            Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom; height: 1; color: backend.displaySkin.border }

            Item {
                id: headWrap
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.leftMargin: 12
                anchors.rightMargin: 12

                property int gap: 8
                readonly property real sideHeight: Math.max(28, zoomCluster.height)
                readonly property real notesSpace: notesButton.width + gap
                readonly property real editWidth: Math.max(0, width - notesSpace)
                readonly property bool singleRow: width >= editCluster.naturalWidth
                    + 2 * (Math.max(timelineTitle.width, zoomCluster.width + notesSpace) + gap)

                Row {
                    id: timelineTitle
                    spacing: 4
                    TimelineButton {
                        text: "全览"
                        enabled: root.lastFrame>0
                        onClicked: backend.invokeAction("edit.timeline.fit")
                    }
                    TimelineButton {
                        text: "字幕"
                        enabled: !!backend.projectPath
                        onClicked: root.editCaption("")
                    }
                    TimelineButton {
                        text: "转场"
                        enabled: !!backend.selectedClipId
                        tooltipText: "选择前一个片段，在片尾添加转场"
                        onClicked: dissolve.open()
                    }
                    y: (headWrap.singleRow ? headWrap.height - height : headWrap.sideHeight - height) / 2
                        + (headWrap.singleRow ? 0 : 4)
                }

                Item {
                    id: editCluster
                    objectName: "timelineEditCluster"
                    readonly property real naturalWidth: editToolbar.width + propertiesCluster.width + headWrap.gap
                    // Keep the edit group centered. Only the last row shares space with Notes.
                    readonly property bool wrapped: naturalWidth + 2 * headWrap.notesSpace > headWrap.width
                    width: wrapped ? headWrap.width : naturalWidth
                    height: wrapped ? editToolbar.height + propertiesCluster.height + 4
                                    : Math.max(editToolbar.height, propertiesCluster.height)
                    x: (headWrap.width - width) / 2
                    y: headWrap.singleRow ? (headWrap.height - height) / 2 : headWrap.sideHeight + 8

                    Row {
                        id: editToolbar
                        objectName: "editToolbar"
                        spacing: 4
                        y: editCluster.wrapped ? 0 : (editCluster.height - height) / 2
                        x: editCluster.wrapped ? (editCluster.width - width) / 2 : 0
                        TimelineButton { objectName: "mdButton"; actionId: "edit.undo"; text: "撤销"; tooltipText: "撤销 "+root.actionKeys["edit.undo"]; onClicked: backend.invokeAction("edit.undo") }
                        TimelineButton { objectName: "mdButton"; actionId: "edit.redo"; text: "重做"; tooltipText: "重做 "+root.actionKeys["edit.redo"]; onClicked: backend.invokeAction("edit.redo") }
                        Rectangle { width: 1; height: 18; color: backend.displaySkin.border; anchors.verticalCenter: parent.verticalCenter }
                        TimelineButton {
                            text: "区间"
                            onClicked: rangeMenu.popup()
                            MdMenu {
                                id: rangeMenu
                                MenuItem {text:qsTr("片段音流与声道…");enabled:!!backend.selectedClipId;onTriggered:root.chooseAudio()}
                                MenuItem {text:"滚动修剪双画面";enabled:!!backend.selectedClipId;onTriggered:roll.showCut()}
                                MenuItem {text:"配乐避让对白";enabled:!!backend.selectedClipId;onTriggered:duck.open()}
                                MenuItem {text:"录制旁白";onTriggered:voice.open()}
                                MenuItem {text:"片尾叠化与交叉淡化";enabled:!!backend.selectedClipId;onTriggered:dissolve.open()}
                                MenuItem {
                                    text:backend.processingClip?"取消处理":"变速、倒放、定格与声音处理"
                                    enabled:backend.processingClip || !!backend.selectedClipId
                                    onTriggered:backend.processingClip?backend.cancelProcessing():processingDialog.open()
                                }
                                MenuItem { text: "画面与关键帧"; enabled: !!backend.selectedClipId; onTriggered:clipProperties.openVisual() }
                                MdMenu {
                                    title: "精剪与导航"
                                    MenuItem { text:"调整声音入点"; onTriggered:soundEdit.show("start") }
                                    MenuItem { text:"调整声音出点"; onTriggered:soundEdit.show("end") }
                                    MenuItem {text:(root.english ? "Add marker   " : "添加标记   ")+root.actionKeys["edit.timeline.marker"];onTriggered:backend.quickMarker()}
                                    MenuItem {text:root.english ? "Edit marker" : "编辑标记";onTriggered:marker.showAt(backend.playhead)}
                                    MenuItem {text:"上一标记   "+root.actionKeys["edit.timeline.prevMark"];onTriggered:backend.invokeAction("edit.timeline.prevMark")}
                                    MenuItem {text:"下一标记   "+root.actionKeys["edit.timeline.nextMark"];onTriggered:backend.invokeAction("edit.timeline.nextMark")}
                                    MenuItem { text: "滚动修剪 −1   "+root.actionKeys["edit.rollBack"]; onTriggered: backend.invokeAction("edit.rollBack") }
                                    MenuItem { text: "滚动修剪 +1   "+root.actionKeys["edit.rollForward"]; onTriggered: backend.invokeAction("edit.rollForward") }
                                    MenuItem { text: "向前波纹剪辑   "+root.actionKeys["edit.timeline.leftRipple"]; onTriggered: backend.invokeAction("edit.timeline.leftRipple") }
                                    MenuItem { text: "向后波纹剪辑   "+root.actionKeys["edit.timeline.rightRipple"]; onTriggered: backend.invokeAction("edit.timeline.rightRipple") }
                                    MenuItem { text: "波纹修剪 −1   "+root.actionKeys["edit.rippleBack"]; onTriggered: backend.invokeAction("edit.rippleBack") }
                                    MenuItem { text: "波纹修剪 +1   "+root.actionKeys["edit.rippleForward"]; onTriggered: backend.invokeAction("edit.rippleForward") }
                                    MenuItem { text: "上一剪点   "+root.actionKeys["edit.timeline.previous"]; onTriggered: backend.invokeAction("edit.timeline.previous") }
                                    MenuItem { text: "下一剪点   "+root.actionKeys["edit.timeline.next"]; onTriggered: backend.invokeAction("edit.timeline.next") }
                                    MenuItem { text: "全览   "+root.actionKeys["edit.timeline.fit"]; onTriggered: backend.invokeAction("edit.timeline.fit") }
                                    MenuItem { text: "选区缩放   "+root.actionKeys["edit.timeline.range"]; onTriggered: backend.invokeAction("edit.timeline.range") }
                                    MenuItem { text: "播放跟随   "+root.actionKeys["edit.timeline.follow"]; onTriggered: backend.invokeAction("edit.timeline.follow") }
                                    MenuItem { text: "滑移 −1   "+root.actionKeys["edit.slipBack"]; onTriggered: backend.invokeAction("edit.slipBack") }
                                    MenuItem { text: "滑移 +1   "+root.actionKeys["edit.slipForward"]; onTriggered: backend.invokeAction("edit.slipForward") }
                                    MenuItem { text: "滑动 −1   "+root.actionKeys["edit.slideBack"]; onTriggered: backend.invokeAction("edit.slideBack") }
                                    MenuItem { text: "滑动 +1   "+root.actionKeys["edit.slideForward"]; onTriggered: backend.invokeAction("edit.slideForward") }
                                }
                                MenuItem { text: "片段混音"; enabled: !!backend.selectedClipId; onTriggered: mix.load(JSON.parse(backend.selectedClipJson),false) }
                                MenuItem { text: "全选   "+root.actionKeys["edit.selectAll"]; onTriggered: backend.invokeAction("edit.selectAll") }
                                MenuItem { text: "向后全选   "+root.actionKeys["edit.selectForward"]; onTriggered: backend.invokeAction("edit.selectForward") }
                                MenuItem { text: "向前全选   "+root.actionKeys["edit.selectBackward"]; onTriggered: backend.invokeAction("edit.selectBackward") }
                                MenuItem { text: "复制   "+root.actionKeys["edit.copy"]; onTriggered: backend.invokeAction("edit.copy") }
                                MenuItem { text: "剪切   "+root.actionKeys["edit.cut"]; onTriggered: backend.invokeAction("edit.cut") }
                                MenuItem { text: "粘贴到播放头   "+root.actionKeys["edit.paste"]; onTriggered: backend.pasteImage(true, root.pasteTrack) }
                                MenuItem { text: "复制副本   "+root.actionKeys["edit.duplicate"]; onTriggered: backend.invokeAction("edit.duplicate") }
                                MenuItem { text: "编组   "+root.actionKeys["edit.group"]; onTriggered: backend.invokeAction("edit.group") }
                                MenuItem { text: "解组   "+root.actionKeys["edit.ungroup"]; onTriggered: backend.invokeAction("edit.ungroup") }
                                MenuItem { text: "重新关联   "+root.actionKeys["edit.relink"]; onTriggered: backend.invokeAction("edit.relink") }

                                MenuItem { text: "推移插入   "+root.actionKeys["edit.push"]; onTriggered: rangeDraft.present("push","推移插入") }
                                MenuItem { text: "提取选区   "+root.actionKeys["edit.extract"]; onTriggered: rangeDraft.present("extract","提取选区") }
                                MenuItem { text: "删除空隙   "+root.actionKeys["edit.closeGap"]; onTriggered: rangeDraft.present("gap","删除空隙") }
                            }
                        }
                        TimelineButton { objectName: "mdButton"; actionId: "edit.split"; text: "分割"; tooltipText: "在播放头分割 "+root.actionKeys["edit.split"]; onClicked: backend.invokeAction("edit.split") }
                        TimelineButton { objectName: "mdButton"; actionId: "edit.rippleDelete"; text: "波纹删除"; enabled: backend.editTargetKind === "clip" && !!backend.selectedClipId; tooltipText: "波纹删除 "+root.actionKeys["edit.rippleDelete"]; onClicked: backend.invokeAction("edit.rippleDelete") }
                        TimelineButton { objectName: "mdButton"; actionId: "edit.unlink"; text: "解绑"; tooltipText: "解除音画关联 "+root.actionKeys["edit.unlink"]; onClicked: backend.invokeAction("edit.unlink") }
                        TimelineButton { objectName: "timelineAddKeyframeBtn"; text: "速度 ◆"; tooltipText: "在播放头处添加速度关键帧"; onClicked: backend.addSpeedKeyAtPlayhead(backend.selectedClipId) }
                        TimelineButton {
                            id: gainKeyButton
                            objectName: "timelineAddGainKey"
                            readonly property var audio: clipProperties.audioOnly ? clipProperties.clip : null
                            readonly property var lane: audio && root.audioTracks.find(t => t.trackId === audio.trackId)
                            visible: !!audio
                            enabled: !!lane && !lane.locked && !root.clipCaptured && !root.pendingClipEdit &&
                                     backend.playhead >= audio.timeline.begin && backend.playhead < audio.timeline.end
                            text: "音量 ◆"
                            tooltipText: "在播放头处添加音量关键帧"
                            onClicked: {
                                root.takeOver()
                                backend.timelineGainKeys(audio.clipId, backend.revision, "add", -1,
                                                         backend.playhead - audio.timeline.begin, 0)
                            }
                        }
                        TimelineButton {
                            objectName: "timelineClipMix"
                            text: "片段混音"
                            visible: !!gainKeyButton.audio
                            enabled: !!gainKeyButton.lane && !gainKeyButton.lane.locked &&
                                     !root.clipCaptured && !root.pendingClipEdit
                            onClicked: {
                                const clip=gainKeyButton.audio
                                if (clip && clip.clipId===backend.selectedClipId) mix.load(clip,false)
                            }
                        }
                        TimelineButton {
                            objectName: "timelineRemoveSilence"
                            text: "去静音"
                            enabled: !!backend.projectPath && !root.clipCaptured && !root.pendingClipEdit
                            tooltipText: "选择一个或多个音频片段，分析静音并同步收拢画面"
                            onClicked: {
                                root.takeOver()
                                silenceDialog.present()
                            }
                        }
                    }

                    Row {
                        id: propertiesCluster
                        x: editCluster.wrapped ? Math.max(0, Math.min((editCluster.width - width) / 2, headWrap.editWidth - width))
                                               : editToolbar.width + headWrap.gap
                        y: editCluster.wrapped ? editToolbar.height + 4 : (editCluster.height - height) / 2
                        spacing: 4

                        MdInspector {
                            id: clipProperties
                            visible: !!backend.selectedClipId || root.height>=265
                            previewGainDb: root.activeGainLine ? root.activeGainLine.db : null
                            width: Math.max(0, Math.min(implicitWidth, headWrap.editWidth - snapButton.width - rippleSwitch.width - followButton.width - 12))
                            height: implicitHeight
                            showDivider: !editCluster.wrapped
                        }
                        TimelineButton {
                            id: rippleSwitch
                            objectName: "timelineRippleButton"
                            text: checked ? "波纹 开" : "波纹 关"
                            checkable: true
                            checked: root.rippleTrim
                            primary: checked
                            anchors.verticalCenter: parent.verticalCenter
                            tooltipText: checked ? "波纹已开启，拖边和删除会收拢，删除独立音频会同步删除同期画面" :
                                                   "波纹已关闭，普通删除保留空隙"
                            onToggled: {
                                root.rippleTrim = checked
                                backend.setLayoutValue("rippleTrim", checked)
                            }
                        }
                        TimelineButton {
                            id: followButton
                            anchors.verticalCenter: parent.verticalCenter
                            objectName: "timelineSelectionFollow"
                            text: "选区跟随播放头"
                            checkable: true
                            checked: root.selectionFollows
                            primary: checked
                            tooltipText: "自动选择播放头下最高的激活轨片段，点击轨号切换参与选择的轨道"
                            onToggled: {
                                root.selectionFollows = checked
                                backend.setLayoutValue("selectionFollowsPlayhead",checked)
                                root.syncSelection()
                            }
                        }
                        MdIconButton {
                            id: snapButton
                            framed: true
                            objectName: "timelineSnapButton"
                            width: 28
                            height: 28
                            kind: "magnet"
                            checkable: true
                            checked: root.snapEnabled
                            primary: checked
                            anchors.verticalCenter: parent.verticalCenter
                            tooltipText: checked ? "磁吸已开启" : "磁吸已关闭"
                            onToggled: {
                                root.snapEnabled = checked
                                backend.setLayoutValue("timelineSnap", checked)
                            }
                        }
                    }
                }

                Row {
                    id: zoomCluster
                    objectName: "zoomCluster"
                    spacing: 4
                    anchors.right: parent.right
                    anchors.rightMargin: headWrap.singleRow ? headWrap.notesSpace : 0
                    y: headWrap.singleRow ? (headWrap.height - height) / 2 : (headWrap.sideHeight - height) / 2 + 4
                    TimelineButton { objectName: "mdButton"; actionId: "track.addVideo"; text: "＋ 轨道"; tooltipText: "添加视频轨"; onClicked: backend.addVideoTrack() }
                    TimelineButton { objectName: "mdButton"; actionId: "track.addAudio"; text: "＋ 音轨"; onClicked: backend.addAudioTrack() }
                    TimelineButton { text: "－"; implicitWidth: 28; tooltipText: "缩小时间线"; onClicked: { root.zoomAt(root.pixelsPerFrame - 0.15, root.nameWidth) } }
                    Slider {
                        id: zoom
                        width: 70
                        implicitWidth: 70
                        from: 0.15
                        to: 8
                        value: root.pixelsPerFrame
                        anchors.verticalCenter: parent.verticalCenter
                        onMoved: { root.zoomAt(value, root.nameWidth) }
                    }
                    TimelineButton { text: "＋"; implicitWidth: 28; tooltipText: "放大时间线"; onClicked: { root.zoomAt(root.pixelsPerFrame + 0.15, root.nameWidth) } }
                }
                TimelineButton {
                    id: notesButton
                    objectName: "timelineNotesListButton"
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 8
                    text: (root.english ? "Notes (" : "便签列表 (") + root.notesModel.length + ")"
                    checkable: true
                    checked: root.noteListOpen
                    primary: checked
                    tooltipText: root.english ? "Show or hide timeline notes list" : "展开或收起当前时间线便签列表"
                    onClicked: root.noteListOpen = !root.noteListOpen
                }
            }
        }

        Item { width: parent.width; height: root.noteListHeight }

        Item {
            id: body
            objectName: "timelineBody"
            function panGesture(y, dx, dy) {
                if (root.Overlay.overlay.visible) return false
                root.takeOver()
                const pane = y < audioPane.mapToItem(body, 0, 0).y ? videoPane : audioPane
                root.panTo(root.scrollX - dx)
                pane.panTo(pane.contentY - dy)
                return true
            }
            Rectangle {
                id: marquee
                objectName: "timelineMarquee"
                property Item owner: null
                property point start
                property var box: null
                property int revision
                property string path
                property bool additive
                function updateBox(p) {
                    if (!box && Math.abs(start.x - p.x) + Math.abs(start.y - p.y) < 5) return
                    x = Math.min(start.x, p.x)
                    y = Math.min(start.y, p.y)
                    width = Math.max(1, Math.abs(start.x - p.x))
                    height = Math.max(1, Math.abs(start.y - p.y))
                    const bottom = Math.max(start.y, p.y)
                    const tracks = videoPane.intersectingTracks(y, bottom).concat(audioPane.intersectingTracks(y, bottom))
                    const begin = Math.max(0, Math.floor((x - root.nameWidth + root.scrollX) / root.pixelsPerFrame))
                    const end = Math.max(begin + 1, Math.ceil((Math.max(start.x, p.x) - root.nameWidth + root.scrollX) / root.pixelsPerFrame))
                    box = { tracks, begin, end, additive: marquee.additive }
                }
                function cancel() {
                    owner = null
                    box = null
                    if (root.reloadDeferred) releaseCapture.restart()
                    else root.clipCaptured = false
                }
                Shortcut { sequence: "Esc"; enabled: !!marquee.owner; onActivated: marquee.cancel() }
                Connections {
                    target: root.Window.window
                    function onActiveChanged() {
                        if (marquee.owner && !root.Window.window.active) marquee.cancel()
                    }
                }
                visible: !!box
                z: 200
                color: backend.displaySkin.accentFill
                opacity: 0.32
                border.color: backend.displaySkin.accentInk
            }
            width: Math.max(0, parent.width - root.noteListWidth)
            height: Math.max(0, parent.height - timelineHead.height - root.noteListHeight)
            clip: true

            // Behind the tracks and notes so their own context menus take priority.
            MouseArea {
                anchors.fill: parent
                anchors.topMargin: ruler.height
                acceptedButtons: Qt.RightButton
                onPressed: function(mouse) {
                    if (root.pendingClipEdit || root.assetGesture || root.clipCaptured || root.noteDrag) return
                    if (mouse.y < noteStrip.height && mouse.x < root.nameWidth) return
                    const pos = mapToItem(root, mouse.x, mouse.y)
                    root.takeOver()
                    root.forceActiveFocus()
                    backend.activateMonitor("program")
                    blankTimelineMenu.lockedBegin = backend.playhead
                    blankTimelineMenu.lockedEnd = root.defaultNoteEnd(blankTimelineMenu.lockedBegin)
                    blankTimelineMenu.popup(root, pos)
                }
            }

            Rectangle {
                id: noteStrip
                objectName: "timelineNoteStrip"
                visible: root.notesModel.length > 0
                y: ruler.height
                width: parent.width
                height: visible ? Math.min(3, Math.max(1, root.noteLayout.lanes)) * 30 + 6 : 0
                color: backend.displaySkin.bgSunken
                z: 4
                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 1
                    color: backend.displaySkin.border
                }
                Rectangle {
                    width: root.nameWidth
                    height: parent.height - 1
                    color: backend.displaySkin.bgRaised
                    z: 2
                    Rectangle { anchors.right: parent.right; anchors.top: parent.top; anchors.bottom: parent.bottom; width: 1; color: backend.displaySkin.border }
                    Text {
                        anchors.centerIn: parent
                        text: root.english ? "Notes" : "便签"
                        color: backend.displaySkin.accent
                        font.pixelSize: 12
                        font.bold: true
                    }
                }
                Flickable {
                    id: noteStripFlick
                    x: root.nameWidth
                    width: Math.max(0, parent.width - x)
                    height: parent.height - 1
                    contentWidth: width
                    contentHeight: Math.max(height, root.noteLayout.lanes * 30 + 4)
                    boundsBehavior: Flickable.StopAtBounds
                    clip: true
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                    Shortcut { sequence: "Esc"; enabled: !!root.noteDrag; onActivated: root.cancelNoteDrag() }
                    Connections {
                        target: root.Window.window
                        function onActiveChanged() {
                            if (root.noteDrag && !root.Window.window.active) root.cancelNoteDrag()
                        }
                    }
                    Repeater {
                        model: root.notesModel
                        delegate: Rectangle {
                            id: noteBlock
                            required property var modelData
                            objectName: "timelineNote." + modelData.id
                            readonly property bool draggingSelf: !!root.noteDrag && root.noteDrag.id === modelData.id
                            readonly property int drawBegin: draggingSelf ? root.noteDrag.begin : modelData.begin
                            readonly property int drawEnd: draggingSelf ? root.noteDrag.end : modelData.end
                            readonly property bool isSelected: root.selectedNoteId === modelData.id
                            readonly property bool isHovered: noteHover.hovered || root.hoveredNoteId === modelData.id
                            readonly property bool narrow: width < 78
                            readonly property bool tiny: width < 24
                            x: Math.round(drawBegin * root.pixelsPerFrame - root.scrollX)
                            y: 3 + (root.noteLayout.rowOf[modelData.id] || 0) * 30
                            width: Math.max(4, Math.round((drawEnd - drawBegin) * root.pixelsPerFrame))
                            height: 24
                            radius: 4
                            z: (isSelected || draggingSelf) ? 4 : isHovered ? 3 : 1
                            color: backend.displaySkin.clipOverlay
                            border.width: (isSelected || isHovered || draggingSelf) ? 2 : 1
                            border.color: (isSelected || isHovered || draggingSelf) ? backend.displaySkin.accent : "#9086a5"
                            HoverHandler {
                                id: noteHover
                                onHoveredChanged: {
                                    if (hovered) root.hoveredNoteId = noteBlock.modelData.id
                                    else if (root.hoveredNoteId === noteBlock.modelData.id) root.hoveredNoteId = ""
                                }
                            }
                            Row {
                                anchors.fill: parent
                                anchors.leftMargin: noteBlock.tiny ? 0 : 5
                                anchors.rightMargin: noteBlock.tiny ? 0 : 5
                                spacing: 4
                                clip: true
                                Text {
                                    anchors.verticalCenter: parent.verticalCenter
                                    visible: noteBlock.width >= 18
                                    text: (noteBlock.modelData.index < 10 ? "0" : "") + noteBlock.modelData.index
                                    color: "#ffffff"
                                    font.pixelSize: 11
                                    font.bold: true
                                }
                                Text {
                                    anchors.verticalCenter: parent.verticalCenter
                                    visible: !noteBlock.narrow
                                    width: Math.max(0, parent.width - 22)
                                    text: (noteBlock.modelData.text || "").trim().length > 0
                                        ? noteBlock.modelData.text.replace(/\r?\n/g, " ")
                                        : (root.english ? "Empty note" : "空便签")
                                    textFormat: Text.PlainText
                                    elide: Text.ElideRight
                                    color: (noteBlock.modelData.text || "").trim().length > 0 ? "#ffffff" : "#ddd6eb"
                                    font.pixelSize: 11
                                }
                            }
                            Rectangle {
                                visible: noteBlock.isSelected || noteBlock.isHovered || noteBlock.draggingSelf
                                x: noteBlock.tiny ? -6 : 1
                                anchors.verticalCenter: parent.verticalCenter
                                width: noteBlock.tiny ? 3 : 3
                                height: noteBlock.tiny ? 14 : 14
                                radius: 1.5
                                color: backend.displaySkin.accent
                            }
                            Rectangle {
                                visible: noteBlock.isSelected || noteBlock.isHovered || noteBlock.draggingSelf
                                x: noteBlock.tiny ? parent.width + 3 : parent.width - 4
                                anchors.verticalCenter: parent.verticalCenter
                                width: 3
                                height: 14
                                radius: 1.5
                                color: backend.displaySkin.accent
                            }
                            MouseArea {
                                id: noteArea
                                anchors.fill: parent
                                anchors.leftMargin: (noteBlock.isSelected && noteBlock.tiny) ? -9 : 0
                                anchors.rightMargin: (noteBlock.isSelected && noteBlock.tiny) ? -9 : 0
                                acceptedButtons: Qt.LeftButton | Qt.RightButton
                                hoverEnabled: true
                                preventStealing: true
                                property real startX: 0
                                property int origBegin: 0
                                property int origEnd: 0
                                property int dragMode: 0
                                property int baseRev: -1
                                property string basePath: ""
                                property bool moved: false
                                readonly property real grip: noteBlock.tiny ? 7 : Math.min(9, width * 0.28)
                                cursorShape: (mouseX < grip || mouseX > width - grip) ? Qt.SizeHorCursor
                                    : (pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor)
                                onPressed: function(mouse) {
                                    root.takeOver()
                                    root.forceActiveFocus()
                                    root.selectNote(noteBlock.modelData.id, true)
                                    if (mouse.button === Qt.RightButton) {
                                        noteMenu.targetNote = noteBlock.modelData
                                        noteMenu.popup(root, mapToItem(root, mouse.x, mouse.y))
                                        return
                                    }
                                    startX = mapToItem(body, mouse.x, mouse.y).x
                                    origBegin = noteBlock.modelData.begin
                                    origEnd = noteBlock.modelData.end
                                    dragMode = mouse.x < grip ? -1 : mouse.x > width - grip ? 1 : 0
                                    baseRev = backend.revision
                                    basePath = backend.projectPath
                                    moved = false
                                }
                                onPositionChanged: function(mouse) {
                                    if (!pressed || mouse.buttons !== Qt.LeftButton || basePath !== backend.projectPath) return
                                    const curX = mapToItem(body, mouse.x, mouse.y).x
                                    if (!moved) {
                                        if (Math.abs(curX - startX) < 3) return
                                        moved = true
                                        backend.beginTimelineGesture()
                                    }
                                    const rawDelta = Math.round((curX - startX) / root.pixelsPerFrame)
                                    const span = origEnd - origBegin
                                    let delta = rawDelta
                                    if (dragMode === 0) delta = Math.max(-origBegin, rawDelta)
                                    else if (dragMode === -1) delta = Math.max(-origBegin, Math.min(span - 1, rawDelta))
                                    else delta = Math.max(1 - span, rawDelta)
                                    root.snapGuideFrame = -1
                                    if (!(mouse.modifiers & Qt.AltModifier)) {
                                        const edges = dragMode === 0 ? [origBegin + delta, origEnd + delta]
                                            : [dragMode === -1 ? origBegin + delta : origEnd + delta]
                                        delta += root.snapOffset(edges, null, function(s) {
                                            if (dragMode === 0) return origBegin + delta + s >= 0
                                            if (dragMode === -1) return origBegin + delta + s >= 0 && origBegin + delta + s < origEnd
                                            return origEnd + delta + s > origBegin
                                        })
                                    }
                                    const nb = dragMode === 1 ? origBegin : Math.max(0, origBegin + delta)
                                    const ne = dragMode === -1 ? origEnd : Math.max(nb + 1, origEnd + delta)
                                    root.noteDrag = { id: noteBlock.modelData.id, begin: nb, end: ne, mode: dragMode, rev: baseRev }
                                }
                                onReleased: function(mouse) {
                                    if (!moved || !root.noteDrag) return
                                    const d = root.noteDrag
                                    root.noteDrag = null
                                    root.snapGuideFrame = -1
                                    backend.endTimelineGesture()
                                    if (d.rev === backend.revision && basePath === backend.projectPath &&
                                        (d.begin !== origBegin || d.end !== origEnd)) {
                                        backend.setTimelineNoteRange(d.id, d.begin, d.end, d.rev)
                                    }
                                }
                                onCanceled: root.cancelNoteDrag()
                                onDoubleClicked: function(mouse) {
                                    if (mouse.button !== Qt.LeftButton) return
                                    root.cancelNoteDrag()
                                    noteDialog.openEdit(noteBlock.modelData, root)
                                }
                            }
                        }
                    }
                }
            }

            Rectangle {
                id: noteDragBadge
                visible: !!root.noteDrag
                z: 60
                x: Math.max(root.nameWidth + 6, Math.min(body.width - width - 6, root.noteDrag ? root.xOf(root.noteDrag.begin) : 0))
                y: noteStrip.y + noteStrip.height + 4
                width: badgeLabel.implicitWidth + 14
                height: 22
                radius: 4
                color: backend.displaySkin.bgRaised
                border.color: backend.displaySkin.accent
                Text {
                    id: badgeLabel
                    anchors.centerIn: parent
                    color: backend.displaySkin.text
                    font.family: "Consolas"
                    font.pixelSize: 11
                    text: root.noteDrag ? (root.formatNoteTc(root.noteDrag.begin) + " – " + root.formatNoteTc(root.noteDrag.end)) : ""
                }
            }

            Item {
                id: noteGuideOverlay
                objectName: "timelineNoteGuideOverlay"
                x: root.nameWidth
                y: noteStrip.y + noteStrip.height - 1
                width: Math.max(0, body.width - x)
                height: Math.max(0, body.height - y)
                clip: true
                enabled: false
                z: 5
                visible: !!root.activeGuideNote && noteStrip.visible
                readonly property real leftPx: root.activeGuideNote ? Math.round(root.xOf(root.activeGuideNote.begin) - root.nameWidth) : 0
                readonly property real rightPx: root.activeGuideNote ? Math.round(root.xOf(root.activeGuideNote.end) - root.nameWidth) : 0
                Rectangle {
                    x: noteGuideOverlay.leftPx
                    width: Math.max(1, noteGuideOverlay.rightPx - noteGuideOverlay.leftPx)
                    height: parent.height
                    color: backend.displaySkin.accent
                    opacity: 0.08
                }
                Rectangle {
                    x: noteGuideOverlay.leftPx
                    width: 1
                    height: parent.height
                    color: backend.displaySkin.accent
                    opacity: 0.75
                }
                Rectangle {
                    x: noteGuideOverlay.rightPx - 1
                    width: 1
                    height: parent.height
                    color: backend.displaySkin.accent
                    opacity: 0.75
                }
            }

            MdSplit {
                id: trackSplit
                objectName: "timelineTrackSplit"
                anchors.fill: parent
                anchors.topMargin: ruler.height + noteStrip.height
                vertical: true
                showFirst: root.videoTracks.length > 0
                showSecond: root.audioTracks.length > 0
                readonly property real speedExtent: Math.min(Math.max(48, height - 28), 52 + timelineSpeedLaneItem.laneHeight)
                minFirst: videoPane.hasSpeed ? speedExtent : 18
                minSecond: audioPane.hasSpeed ? speedExtent : 18
                ratio: Number(backend.layoutValue("timelineTrackSplit", defaultRatio))
                defaultRatio: 0.52
                handleColor: backend.displaySkin.border
                emphasized: true
                onResizeFinished: backend.setLayoutValue("timelineTrackSplit", ratio)
                topItem: TrackPane { id: videoPane; tracks: root.videoTracks; video: true }
                bottomItem: TrackPane { id: audioPane; tracks: root.audioTracks; video: false }
            }
            MdSpeedLane {
                id: timelineSpeedLaneItem
                parent: root.speedRow || body
                visible: !!root.speedRow && !!root.speedClipId
                y: root.speedRow ? root.speedRow.mediaHeight : 0
                width: parent.width
                height: Math.min(laneHeight, Math.max(48, root.speedRow ? root.speedRow.trackPane.height - 48 : 0))
                nameWidth: root.nameWidth
                pixelsPerFrame: root.pixelsPerFrame
                scrollX: root.scrollX
                clipId: root.speedClipId
            }

            Rectangle {
                z: 3
                visible: root.snapGuideFrame >= 0 && x >= root.nameWidth && dragGhost.shown
                x: root.xOf(root.snapGuideFrame)
                y: ruler.height
                height: parent.height - y
                width: 1
                color: backend.displaySkin.accentInk
            }

            MdDragGhost {
                id: audioGhost
                objectName: "pairedAudioDrop"
                color: backend.displaySkin.clipAudio
                label: dragGhost.label
                z: 1
            }
            MdDragGhost {
                id: dragGhost
                objectName: "timelineDragGhost"
                z: 1
            }
            Item {
                anchors.fill: parent
                anchors.leftMargin: root.nameWidth
                clip: true
                z: 2
                readonly property real playheadX: root.xOf(backend.playhead) - root.nameWidth
                Rectangle {
                    objectName: "timelinePlayhead"
                    x: Math.round(parent.playheadX) - width / 2
                    y: ruler.height - 2
                    width: 2
                    height: body.height - y
                    color: backend.displaySkin.playhead
                }
            }

            Rectangle {
                id: ruler
                objectName: "timelineRuler"
                width: parent.width
                readonly property var layoutRows: {
                    const labels = [], offsets = [], rowLayers = [], keys = []
                    const caps = root.seq.captions || []
                    const tracks = new Map()
                    const occupiedLayers = new Set()
                    const entries = caps.map((c, i) => ({c, i})).sort((a, b) =>
                        (b.c.layer || 0) - (a.c.layer || 0) || a.c.begin - b.c.begin)
                    for (const {c, i} of entries) {
                        const layerNum = Math.max(0, Math.min(999, c.layer || 0))
                        occupiedLayers.add(layerNum)
                        const role = c.role === "name" ? "人名条" : c.role === "text" ? "文字" : c.title || c.role === "title" ? "标题" : "字幕"
                        const key = JSON.stringify([c.language || "zh", role, layerNum])
                        if (!tracks.has(key)) tracks.set(key, [])
                        const lanes = tracks.get(key)
                        let lane = lanes.find(t => t.end <= c.begin)
                        if (!lane) {
                            lane = {row: labels.length}
                            lanes.push(lane)
                            keys.push(key)
                            rowLayers.push(layerNum)
                            labels.push((role === "字幕" ? ("字幕 " + (c.language || "zh")) : role) + " · " + layerNum +
                                        (lanes.length > 1 ? " (" + lanes.length + ")" : ""))
                        }
                        lane.end = c.end
                        offsets[i] = lane.row
                    }
                    if (!labels.length) {
                        labels.push("图文 0")
                        rowLayers.push(0)
                        keys.push("[\"zh\",\"字幕\",0]")
                    }
                    let freeLayer = 0
                    while (occupiedLayers.has(freeLayer) && freeLayer <= 999) ++freeLayer
                    const showNewZone = !!cueGesture.pressInfo && cueGesture.axis === "layer" && freeLayer <= 999
                    return {labels, offsets, rowLayers, keys, freeLayer, showNewZone}
                }
                height: 14 + 20 * Math.min(4, layoutRows.labels.length + (layoutRows.showNewZone ? 1 : 0))
                color: backend.displaySkin.bgRaised
                z: 3
                Canvas {
                    id: ticks
                    objectName: "timelineTicks"
                    readonly property int frameStep: zoomScale >= 1 ? 1 : Math.ceil(2 / zoomScale)
                    anchors.fill: parent
                    anchors.bottomMargin: ruler.height-14
                    anchors.leftMargin: root.nameWidth
                    property real offset: root.scrollX
                    property real zoomScale: root.pixelsPerFrame
                    property real fps: root.frameRate
                    property color minorColor: backend.displaySkin.border
                    property color majorColor: backend.displaySkin.textMuted
                    onOffsetChanged: requestPaint()
                    onZoomScaleChanged: requestPaint()
                    onFpsChanged: requestPaint()
                    onMinorColorChanged: requestPaint()
                    onMajorColorChanged: requestPaint()
                    onWidthChanged: requestPaint()
                    onPaint: {
                        const ctx = getContext("2d")
                        ctx.clearRect(0, 0, width, height)
                        const first = Math.max(0, Math.floor(offset / zoomScale))
                        const last = Math.ceil((offset + width) / zoomScale)
                        const step = frameStep
                        ctx.fillStyle = minorColor
                        for (let f = Math.ceil(first / step) * step; f <= last; f += step) {
                            const h = f % 2 === 0 ? 4 : 2
                            ctx.fillRect(Math.round(f * zoomScale - offset), height - h, 1, h)
                        }
                        ctx.fillStyle = majorColor
                        ctx.font = "10px Consolas"
                        const secondsStep = Math.max(1, Math.ceil(70 / (zoomScale * fps)))
                        const firstLabel = Math.floor(first / fps / secondsStep) * secondsStep
                        for (let second = firstLabel; second <= Math.ceil(last / fps); second += secondsStep) {
                            const frame = Math.round(second * fps)
                            const x = Math.round(frame * zoomScale - offset)
                            ctx.fillRect(x, 1, 1, height - 1)
                            ctx.fillText(String(frame), x+3, height-4)
                        }
                    }
                }
                Canvas {
                    id: pointer
                    objectName: "timelinePlayheadPointer"
                    property color ink: backend.displaySkin.playhead
                    width: 8
                    height: 5
                    x: Math.round(root.xOf(backend.playhead)) - width / 2
                    visible: x + width / 2 >= root.nameWidth && x + width / 2 < ruler.width
                    onInkChanged: requestPaint()
                    onVisibleChanged: if (visible) requestPaint()
                    onPaint: {
                        const ctx = getContext("2d")
                        ctx.clearRect(0, 0, width, height)
                        ctx.fillStyle = ink
                        ctx.beginPath()
                        ctx.moveTo(0, 0)
                        ctx.lineTo(width, 0)
                        ctx.lineTo(width / 2, height)
                        ctx.closePath()
                        ctx.fill()
                    }
                }
                MouseArea {
                    anchors.fill: parent
                    anchors.leftMargin: root.nameWidth
                    hoverEnabled: true
                    cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                    function seek(mouse, dragging) { backend.scrubMonitor(true, root.frameAt(x + mouse.x), dragging) }
                    onPressed: function(mouse) { backend.activateMonitor("program"); seek(mouse, true) }
                    onPositionChanged: function(mouse) { if (pressed) seek(mouse, true) }
                    onReleased: function(mouse) { seek(mouse, false) }
                    onCanceled: backend.scrubMonitor(true, backend.playhead)
                }
                Repeater {
                    model: backend.timelineMarkers
                    delegate: Rectangle {
                        required property var modelData
                        x: root.xOf(modelData.frame)-4
                        visible:x>=root.nameWidth
                        width:9; height:12; radius:2; color:backend.displaySkin.accentFill
                        MouseArea {
                            id: markHover
                            anchors.fill:parent;hoverEnabled:true
                            onClicked:backend.setPlayhead(parent.modelData.frame)
                            onDoubleClicked:marker.showAt(parent.modelData.frame)
                        }
                        ToolTip.visible:markHover.containsMouse
                        ToolTip.text:modelData.name
                    }
                }
                Flickable {
                    id: captionLanes
                    objectName: "captionLanes"
                    property var picked: Array.from(backend.selectedCaptionIds || [])
                    property var preview: ({})
                    property int hoverRow: -1
                    function choose(ids, activeId) {
                        picked = ids
                        backend.selectCaptions(ids, activeId || (ids.length ? ids[0] : ""), backend.revision, root.seq.sequenceId || "")
                    }
                    Connections {
                        target: backend
                        function onCaptionSelectionChanged() {
                            captionLanes.picked = Array.from(backend.selectedCaptionIds || [])
                        }
                        function onProjectChanged() {
                            captionLanes.picked = []
                            cueGesture.abort()
                        }
                    }
                    y: 14
                    width: parent.width
                    height: parent.height - y
                    contentWidth: width
                    contentHeight: (ruler.layoutRows.labels.length + (ruler.layoutRows.showNewZone ? 1 : 0)) * 20
                    boundsBehavior: Flickable.StopAtBounds
                    clip: true
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                    Repeater {
                        model: ruler.layoutRows.labels
                        Rectangle {
                            required property int index
                            required property string modelData
                            z: 1
                            color: captionLanes.hoverRow === index ? backend.displaySkin.selectedRow : backend.displaySkin.bgRaised
                            width: root.nameWidth; height: 20; y: index * 20
                            Text {
                                anchors.fill: parent; anchors.leftMargin: 6
                                color: backend.displaySkin.text
                                font.pixelSize: 11
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                verticalAlignment: Text.AlignVCenter
                                text: parent.modelData
                            }
                        }
                    }
                    Rectangle {
                        visible: ruler.layoutRows.showNewZone
                        z: 1
                        y: ruler.layoutRows.labels.length * 20
                        width: captionLanes.width
                        height: 20
                        color: captionLanes.hoverRow === ruler.layoutRows.labels.length ? backend.displaySkin.selectedRow : backend.displaySkin.bgSunken
                        border.color: backend.displaySkin.accentFill
                        border.width: captionLanes.hoverRow === ruler.layoutRows.labels.length ? 1 : 0
                        Text {
                            x: 6
                            height: 20
                            verticalAlignment: Text.AlignVCenter
                            font.pixelSize: 11
                            color: backend.displaySkin.accentInk
                            text: "+ 新建层 · " + ruler.layoutRows.freeLayer
                        }
                    }
                    Repeater {
                        model: root.seq.captions || []
                        delegate: Rectangle {
                            required property int index
                            required property var modelData
                            objectName: "timelineCue." + modelData.id
                            readonly property var span: captionLanes.preview[modelData.id] || modelData
                            readonly property int drawRow: (span.row !== undefined) ? span.row : (ruler.layoutRows.offsets[index] ?? 0)
                            x: root.xOf(span.begin)
                            y: 20 * drawRow
                            width: Math.max(1, (span.end - span.begin) * root.pixelsPerFrame - 1)
                            height: 19
                            color: backend.displaySkin.border
                            border.width: captionLanes.picked.includes(modelData.id) ? 2 : 0
                            border.color: backend.displaySkin.accent
                            opacity: root.presentation && root.presentation.waiting("cut", "cue:" + index) ? 0 : modelData.visible ? 1 : .5
                            enabled: opacity > 0
                            Text {
                                anchors.fill: parent; anchors.leftMargin: 3
                                text: modelData.text.split("\n")[0]
                                textFormat: Text.PlainText; elide: Text.ElideRight; color: backend.displaySkin.text
                            }
                        }
                    }
                    MouseArea {
                        id: cueGesture
                        objectName: "captionGesture"
                        x: root.nameWidth
                        width: Math.max(0, captionLanes.width - x)
                        height: captionLanes.contentHeight
                        preventStealing: true
                        hoverEnabled: true
                        property var pressInfo: null
                        property bool moved: false
                        property string axis: "" // "time" | "layer"
                        readonly property var rows: root.seq.captions || []
                        function hit(px, py) {
                            const line = Math.floor(py / 20)
                            const frame = (px + root.scrollX) / root.pixelsPerFrame
                            return rows.findIndex((c, i) => ruler.layoutRows.offsets[i] === line &&
                                c.begin <= frame && frame < c.end)
                        }
                        function edge(i, px) {
                            if (i < 0) return "box"
                            const c = rows[i], a = root.xOf(c.begin) - x, b = root.xOf(c.end) - x
                            const grip = Math.min(5, (b - a) / 4)
                            return px - a < grip ? "begin" : b - px < grip ? "end" : "move"
                        }
                        cursorShape: {
                            const i = hit(mouseX, mouseY)
                            const mode = pressInfo ? pressInfo.mode : edge(i, mouseX)
                            if (axis === "layer") return Qt.SizeVerCursor
                            return mode === "box" ? Qt.CrossCursor : mode === "move" ?
                                (pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor) : Qt.SizeHorCursor
                        }
                        function abort() {
                            pressInfo = null
                            axis = ""
                            captionLanes.hoverRow = -1
                            captionLanes.preview = ({})
                            root.snapGuideFrame = -1
                        }
                        onPressed: mouse => {
                            const i = hit(mouse.x, mouse.y), c = rows[i]
                            moved = false
                            axis = ""
                            const mode = edge(i, mouse.x)
                            let ids = captionLanes.picked.slice()
                            let activeId = ""
                            if (c) {
                                if (mouse.modifiers & Qt.ControlModifier)
                                    ids = ids.includes(c.id) ? ids.filter(id => id !== c.id) : ids.concat(c.id)
                                else if (mode !== "move" || !ids.includes(c.id)) ids = [c.id]
                                activeId = c.id
                            } else if (!(mouse.modifiers & Qt.ControlModifier)) ids = []
                            // D1: Select caption target BEFORE moving playhead so follow-playhead never steals focus.
                            captionLanes.choose(ids, activeId)
                            pressInfo = {mode, x: mouse.x, y: mouse.y, index: i, ids, rev: backend.revision,
                                seq: root.seq.sequenceId || "",
                                key: ruler.layoutRows.keys[Math.floor(mouse.y / 20)], path: backend.projectPath,
                                startRow: i >= 0 ? (ruler.layoutRows.offsets[i] ?? 0) : -1}
                        }
                        onPositionChanged: mouse => {
                            const p = pressInfo
                            if (!pressed || !p) return
                            if (p.rev !== backend.revision || p.path !== backend.projectPath) { abort(); return }
                            const dx = mouse.x - p.x
                            const dy = mouse.y - p.y
                            if (!moved && Math.hypot(dx, dy) < 4) return
                            moved = true
                            if (p.mode === "box") {
                                const a = Math.min(p.x, mouse.x) + x, b = Math.max(p.x, mouse.x) + x
                                let ids = p.ids.slice()
                                rows.forEach((c, i) => {
                                    const line = ruler.layoutRows.offsets[i]
                                    if (c.visible && ruler.layoutRows.keys[line] === p.key &&
                                        line * 20 <= Math.max(p.y, mouse.y) && line * 20 + 20 > Math.min(p.y, mouse.y) &&
                                        root.xOf(c.begin) < b && root.xOf(c.end) > a && !ids.includes(c.id)) ids.push(c.id)
                                })
                                captionLanes.choose(ids)
                                return
                            }
                            const c = rows[p.index]
                            if (!c || !p.ids.includes(c.id)) return
                            if (!axis) {
                                axis = (p.mode === "move" && Math.abs(dy) > Math.abs(dx) * 1.2) ? "layer" : "time"
                            }
                            if (axis === "layer") {
                                const maxRow = ruler.layoutRows.labels.length // last slot = new layer zone
                                const targetRow = Math.max(0, Math.min(maxRow, Math.floor(mouse.y / 20)))
                                captionLanes.hoverRow = targetRow
                                const targetLayer = targetRow === maxRow
                                    ? ruler.layoutRows.freeLayer
                                    : (ruler.layoutRows.rowLayers[targetRow] ?? 0)
                                const layerDelta = targetLayer - (c.layer || 0)
                                const spans = Object.create(null)
                                for (const item of rows) if (p.ids.includes(item.id)) {
                                    spans[item.id] = {begin: item.begin, end: item.end, layer: (item.layer || 0) + layerDelta, row: targetRow}
                                }
                                captionLanes.preview = spans
                                // Auto-scroll vertical lane list near edges.
                                if (mouse.y < captionLanes.contentY + 12)
                                    captionLanes.contentY = Math.max(0, captionLanes.contentY - 8)
                                else if (mouse.y > captionLanes.contentY + captionLanes.height - 12)
                                    captionLanes.contentY = Math.min(Math.max(0, captionLanes.contentHeight - captionLanes.height), captionLanes.contentY + 8)
                                return
                            }
                            let delta = Math.round(dx / root.pixelsPerFrame)
                            if (p.mode === "begin") delta = Math.min(delta, c.end - c.begin - 1)
                            if (p.mode === "end") delta = Math.max(delta, 1 - c.end + c.begin)
                            const edges = p.mode === "move" ? [c.begin, c.end] : [c[p.mode]]
                            root.snapGuideFrame = -1
                            if (!(mouse.modifiers & Qt.AltModifier))
                                delta += root.snapOffset(edges.map(v => v + delta), null, v =>
                                    p.mode === "move" || (p.mode === "begin" ? c.begin + delta + v < c.end : c.end + delta + v > c.begin))
                            const spans = Object.create(null)
                            for (const item of rows) if (p.ids.includes(item.id)) {
                                spans[item.id] = {begin: item.begin + (p.mode === "end" ? 0 : delta),
                                                  end: item.end + (p.mode === "begin" ? 0 : delta)}
                            }
                            captionLanes.preview = spans
                        }
                        onReleased: mouse => {
                            const p = pressInfo, spans = captionLanes.preview, dragAxis = axis
                            abort()
                            if (!p || p.rev !== backend.revision || p.path !== backend.projectPath || p.index < 0) return
                            if (!moved) {
                                const c = rows[p.index]
                                if (c && (backend.playhead < c.begin || backend.playhead >= c.end))
                                    backend.setPlayhead(c.begin)
                                return
                            }
                            if (dragAxis === "layer") {
                                // Validate layer bounds (0..999) and reject group on overlap/bounds error.
                                const next = rows.map(c => spans[c.id] ? Object.assign({}, c, {layer: spans[c.id].layer}) : c)
                                if (next.some(c => (c.layer || 0) < 0 || (c.layer || 0) > 999)) return
                                let blocked = false
                                for (let i = 0; i < next.length && !blocked; ++i) {
                                    const a = next[i]
                                    if (!a.visible || !spans[a.id]) continue
                                    for (let j = 0; j < next.length; ++j) {
                                        if (i === j) continue
                                        const b = next[j]
                                        if (b.visible && a.language === b.language && (a.role || "subtitle") === (b.role || "subtitle") &&
                                            (a.layer || 0) === (b.layer || 0) && a.begin < b.end && b.begin < a.end) {
                                            blocked = true; break
                                        }
                                    }
                                }
                                if (blocked) return
                                if (next.some((c, i) => (c.layer || 0) !== (rows[i].layer || 0)))
                                    backend.saveCaptions(JSON.stringify(next), p.rev, p.seq)
                                return
                            }
                            const next = rows.map(c => spans[c.id] ? Object.assign({}, c, {begin: spans[c.id].begin, end: spans[c.id].end}) : c)
                            if (next.some((c, i) => c.begin !== rows[i].begin || c.end !== rows[i].end))
                                backend.saveCaptions(JSON.stringify(next), p.rev, p.seq)
                        }
                        onDoubleClicked: mouse => {
                            const i = hit(mouse.x, mouse.y)
                            abort()
                            if (i >= 0 && rows[i]) root.editCaption(rows[i].id)
                        }
                        onCanceled: abort()
                        Shortcut { sequence: "Esc"; enabled: !!cueGesture.pressInfo; onActivated: cueGesture.abort() }
                        Rectangle {
                            visible: cueGesture.pressInfo?.mode === "box" && cueGesture.moved
                            x: Math.min(cueGesture.pressInfo?.x ?? 0, cueGesture.mouseX)
                            y: Math.min(cueGesture.pressInfo?.y ?? 0, cueGesture.mouseY)
                            width: Math.abs((cueGesture.pressInfo?.x ?? 0) - cueGesture.mouseX)
                            height: Math.abs((cueGesture.pressInfo?.y ?? 0) - cueGesture.mouseY)
                            color: backend.displaySkin.accent
                            opacity: 0.3
                        }
                    }
                }
            }

            DragHandler {
                id: pan
                objectName: "timelinePan"
                target: null
                acceptedButtons: Qt.MiddleButton
                cursorShape: Qt.ClosedHandCursor
                property real startX
                property real startY
                property Item pane
                onActiveChanged: {
                    if (!active) return
                    root.takeOver()
                    startX = root.scrollX
                    pane = centroid.pressPosition.y < audioPane.mapToItem(body, 0, 0).y ? videoPane : audioPane
                    startY = pane.contentY
                }
                onActiveTranslationChanged: {
                    if (!active || !pane) return
                    root.panTo(startX - activeTranslation.x)
                    pane.panTo(startY - activeTranslation.y)
                }
            }

            HoverHandler {
                id: fitHover
                blocking: false
            }
            component ZoomWheel: WheelHandler {
                onWheel: function(event) {
                    const horizontal = orientation === Qt.Horizontal
                    const delta = horizontal ? event.angleDelta.x || event.pixelDelta.x * 2
                                             : event.angleDelta.y || event.pixelDelta.y * 2
                    if (delta)
                        root.zoomAt(root.pixelsPerFrame * Math.pow(1.15, delta / 120), event.x)
                    event.accepted = true
                }
            }
            ZoomWheel { acceptedModifiers: Qt.NoModifier }
            ZoomWheel { acceptedModifiers: Qt.AltModifier }
            // Qt on Windows maps Alt + WM_MOUSEWHEEL to the horizontal axis.
            ZoomWheel { acceptedModifiers: Qt.AltModifier; orientation: Qt.Horizontal }
            WheelHandler {
                acceptedModifiers: Qt.ShiftModifier
                onWheel: function(event) {
                    root.takeOver()
                    const row = root.rowAt(event.y)
                    if (row) {
                        const id = row.modelData.trackId
                        root.resizeTrack(id, row.preferred + (event.angleDelta.y > 0 ? 4 : -4))
                        backend.setLayoutValue("trackHeight." + id, row.preferred)
                    }
                    event.accepted = true
                }
            }

            DropArea {
                objectName: "timelineDrop"
                anchors.fill: parent
                keys: ["text/uri-list"]
                onEntered: function(drop) { root.takeOver(); root.previewAsset(drop.x, drop.y, "") }
                onPositionChanged: function(drop) { root.previewAsset(drop.x, drop.y, "") }
                onExited: root.cancelAssetDrag()
                onDropped: function(drop) {
                    const target = root.previewAsset(drop.x, drop.y, "")
                    root.cancelAssetDrag()
                    if (!target || !drop.hasUrls) return
                    const urls = Array.from(drop.urls)
                    drop.acceptProposedAction()
                    Qt.callLater(function() {
                        backend.queueImport(urls, target.frame, target.trackId)
                    })
                }
            }

            MouseArea {
                id: nameResize
                objectName: "timelineNameResize"
                x: root.nameWidth - width
                width: 6
                height: body.height
                cursorShape: Qt.SizeHorCursor
                z: 4
                onDoubleClicked: {
                    root.nameWidth = 88
                    backend.setLayoutValue("trackNameWidth", 88)
                }
                onPositionChanged: function(mouse) {
                    if (pressed) root.nameWidth = Math.max(88, Math.min(200, Math.round(mapToItem(body, mouse.x, 0).x)))
                }
                onReleased: backend.setLayoutValue("trackNameWidth", root.nameWidth)
            }
        }
    }

    Rectangle {
        id: notePanel
        objectName: "timelineNotesPanel"
        visible: root.noteListOpen
        x: root.notesWideLayout ? (root.width - width) : 0
        y: timelineHead.height
        width: root.notesWideLayout ? root.noteListWidth : root.width
        height: root.notesWideLayout ? Math.max(0, root.height - timelineHead.height) : root.noteListHeight
        color: backend.displaySkin.bgRaised
        z: 10
        Rectangle {
            visible: root.notesWideLayout
            anchors.left: parent.left; anchors.top: parent.top; anchors.bottom: parent.bottom
            width: 1; color: backend.displaySkin.border
        }
        Rectangle {
            visible: !root.notesWideLayout
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
            height: 1; color: backend.displaySkin.border
        }
        ColumnLayout {
            anchors.fill: parent
            anchors.leftMargin: root.notesWideLayout ? 1 : 0
            anchors.topMargin: root.notesWideLayout ? 0 : 1
            spacing: 0
            RowLayout {
                Layout.fillWidth: true
                Layout.preferredHeight: 36
                Layout.leftMargin: 10
                Layout.rightMargin: 6
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    text: (root.english ? "Notes (" : "便签列表 (") + root.notesModel.length + ")"
                    color: backend.displaySkin.text
                    font.pixelSize: 13
                    font.bold: true
                }
                MdButton {
                    objectName: "notesPanelAddBtn"
                    text: root.english ? "+ Add" : "+ 添加"
                    pixelSize: 11
                    implicitHeight: 24
                    leftPadding: 6; rightPadding: 6
                    enabled: !!backend.projectPath
                    onClicked: noteDialog.openNew(backend.playhead, root.defaultNoteEnd(backend.playhead), root)
                }
                MdButton {
                    objectName: "notesPanelCloseBtn"
                    text: "×"
                    flat: true
                    width: 24; height: 24
                    padding: 0
                    pixelSize: 16
                    onClicked: root.noteListOpen = false
                }
            }
            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: backend.displaySkin.border }
            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Text {
                    anchors.centerIn: parent
                    visible: root.notesModel.length === 0
                    text: root.english ? "No notes in this sequence" : "当前时间线没有便签"
                    color: backend.displaySkin.textMuted
                    font.pixelSize: 12
                }
                ListView {
                    id: notesListView
                    objectName: "timelineNotesListView"
                    anchors.fill: parent
                    visible: root.notesModel.length > 0
                    clip: true
                    model: root.notesModel
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                    delegate: Rectangle {
                        id: noteRow
                        required property var modelData
                        objectName: "timelineNoteListRow." + modelData.id
                        readonly property bool selected: root.selectedNoteId === modelData.id
                        width: ListView.view.width
                        height: 48
                        color: selected ? backend.displaySkin.buttonDown : (rowHover.hovered ? backend.displaySkin.buttonHover : "transparent")
                        activeFocusOnTab: true
                        Rectangle {
                            visible: noteRow.selected
                            anchors.left: parent.left; anchors.top: parent.top; anchors.bottom: parent.bottom
                            width: 3; color: backend.displaySkin.accent
                        }
                        Rectangle {
                            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                            height: 1; color: backend.displaySkin.border; opacity: 0.6
                        }
                        HoverHandler { id: rowHover }
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 10
                            anchors.rightMargin: 8
                            spacing: 8
                            Text {
                                text: (noteRow.modelData.index < 10 ? "0" : "") + noteRow.modelData.index
                                color: noteRow.selected ? backend.displaySkin.accent : "#cec6de"
                                font.pixelSize: 12
                                font.bold: true
                                Layout.preferredWidth: 22
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2
                                Text {
                                    Layout.fillWidth: true
                                    text: (noteRow.modelData.text || "").trim().length > 0
                                        ? noteRow.modelData.text.replace(/\r?\n/g, " ")
                                        : (root.english ? "Empty note" : "空便签")
                                    textFormat: Text.PlainText
                                    elide: Text.ElideRight
                                    color: (noteRow.modelData.text || "").trim().length > 0 ? backend.displaySkin.text : backend.displaySkin.textMuted
                                    font.pixelSize: 12
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: root.formatNoteTc(noteRow.modelData.begin) + " – " + root.formatNoteTc(noteRow.modelData.end)
                                    color: backend.displaySkin.textFaint
                                    font.family: "Consolas"
                                    font.pixelSize: 11
                                }
                            }
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: root.jumpToNote(noteRow.modelData.id)
                            onDoubleClicked: noteDialog.openEdit(noteRow.modelData, noteRow)
                        }
                        Keys.onPressed: function(event) {
                            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space) {
                                event.accepted = true
                                root.jumpToNote(noteRow.modelData.id)
                            }
                        }
                    }
                }
            }
        }
    }
}
