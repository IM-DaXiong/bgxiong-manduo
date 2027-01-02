import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

Item {
    id: root
    readonly property bool draggingSource: previewDrag.pressed && previewDrag.moved
    property string title: "监视器"
    property int playhead: 0
    property real frameRate: 24
    signal chooseAudio()
    property bool program: false
    property var reviewWindow: null
    property bool safeFrame: false
    property bool thirds: false
    property bool customGuides: false
    property real guideX: .5
    property real guideY: .5
    property var beforeReview: null
    function showReview() {
        if (!root.program || !reviewWindow || review.visible) return
        beforeReview=reviewWindow.activeFocusItem
        review.showFullScreen()
        review.requestActivate()
    }
    component Guides: Item {
        visible: root.program
        Rectangle {
            anchors.centerIn: parent
            visible:root.safeFrame
            width:parent.width*.9;height:parent.height*.9
            color:"transparent";border.color:"#ccffffff"
        }
        Rectangle {
            anchors.centerIn:parent
            visible:root.safeFrame
            width:parent.width*.8;height:parent.height*.8
            color:"transparent";border.color:"#ccffffff"
        }
        Repeater {
            model:root.thirds ? [1/3,2/3] : []
            Item {
                required property real modelData
                anchors.fill: parent
                Rectangle { x:parent.width*parent.modelData; width:1;height:parent.height;color:"#99ffffff" }
                Rectangle { y:parent.height*parent.modelData;height:1;width:parent.width;color:"#99ffffff" }
            }
        }
        Rectangle { visible:root.customGuides; x:parent.width*root.guideX; width:1; height:parent.height;color:backend.displaySkin.accent }
        Rectangle { visible:root.customGuides; y:parent.height*root.guideY; height:1; width:parent.width;color:backend.displaySkin.accent }
    }
    MdLayerEditor { id: layerEditor }
    MdDialog {
        id: guidesDialog
        parent:Overlay.overlay
        heading:"审片辅助线"
        onOpened:closeGuides.forceActiveFocus()
        contentItem:ColumnLayout {
            RowLayout {
                MdButton {text:"安全框";flat:!root.safeFrame;onClicked:root.safeFrame=!root.safeFrame}
                MdButton {text:"三分线";flat:!root.thirds;onClicked:root.thirds=!root.thirds}
                MdButton {text:"自定义";flat:!root.customGuides;onClicked:root.customGuides=!root.customGuides}
            }
            RowLayout {
                visible:root.customGuides
                Repeater {
                    model:["X %","Y %"]
                    RowLayout {
                        required property string modelData
                        required property int index
                        Text {text:parent.modelData;color:backend.displaySkin.text}
                        TextField {
                            Layout.preferredWidth:78
                            text:String(Math.round((parent.index ? root.guideY:root.guideX)*1000)/10)
                            validator:DoubleValidator {bottom:0;top:100;locale:"C"}
                            color:backend.displaySkin.text
                            background:Rectangle {radius:4;color:backend.displaySkin.bgSunken}
                            onTextEdited:if (acceptableInput) {
                                if (parent.index) root.guideY=Number(text)/100
                                else root.guideX=Number(text)/100
                            }
                        }
                    }
                }
            }
            MdButton {id:closeGuides;text:"确定";primary:true;Layout.alignment:Qt.AlignHCenter;onClicked:guidesDialog.close()}
        }
    }
    Shortcut {
        sequence:"F11"
        enabled:root.program && !review.visible && !layerEditor.visible && !guidesDialog.visible
        onActivated:root.showReview()
    }
    Window {
        id:review
        objectName:"programReviewWindow"
        transientParent: root.reviewWindow
        color:backend.displaySkin.mediaMatte
        visible:false
        flags:Qt.Window | Qt.FramelessWindowHint
        onVisibleChanged:if (!visible && root.reviewWindow) {
            root.reviewWindow.requestActivate()
            if (root.beforeReview) root.beforeReview.forceActiveFocus()
        }
        Shortcut {sequences:["F11","Esc"];enabled:review.visible;onActivated:review.hide()}
        Shortcut {sequence:"Space";enabled:review.visible;onActivated:{root.activated();backend.invokeAction("play.toggle")}}
        Image {
            anchors.fill:parent
            cache:false
            fillMode:Image.PreserveAspectFit
            source:review.visible ? backend.programFrameUrl : ""
            Guides { anchors.centerIn:parent;width:parent.paintedWidth;height:parent.paintedHeight }
            MouseArea { anchors.fill:parent;onDoubleClicked:review.hide() }
        }
    }
    property bool transformMode: false
    readonly property var targetClip: program && transformMode ? JSON.parse(backend.selectedClipJson || "{}") : ({})
    function focusVideo() {
        if (!program || !transformMode || backend.playing) return
        const c=targetClip
        if (!c.timeline || !String(c.trackId).startsWith("V")) return
        if (playhead<c.timeline.begin || playhead>=c.timeline.end) backend.setPlayhead(c.timeline.begin)
    }
    Connections {
        target: backend
        function onFitProgramViewRequested() {
            if (root.program && !box.gesture) viewer.resetView()
        }
        function onSelectionChanged() {
            if (root.transformMode && backend.selectedClipId!==box.lastSelection) {
                box.lastSelection=backend.selectedClipId
                Qt.callLater(root.focusVideo)
            }
        }
    }
    property bool english: false
    onTransformModeChanged: {
        if (transformMode && programPointer.captionGesture) {
            programPointer.cancelCaptionGesture()
        }
    }
    readonly property alias screenItem: viewer
    property int timelineEnd: -1
    property int sourceEnd: {
        void backend.selectedAssetId
        void backend.revision
        return backend.sourceDurationFrames() - 1
    }
    readonly property int endFrame: program ? timelineEnd : sourceEnd
    readonly property bool focusedDeck: backend.activeMonitor === (program ? "program" : "source")
    readonly property int rangeBegin: program ? backend.programIn : backend.markIn
    readonly property int rangeEnd: program ? backend.programOut : backend.markOut
    readonly property bool marked: (program || backend.hasSourceMarks) && rangeEnd > rangeBegin
    onMarkedChanged: if (!marked && cycle === 2) { cycle = 0; applyOptions() }
    function jump(position) {
        root.activated()
        backend.scrubMonitor(program, Math.min(Math.max(0,endFrame),Math.max(0,position)), false)
    }
    property int cycle: 0
    property bool silent: false
    property int lastVolume: 75
    function applyOptions() { backend.monitorOptions(program, cycle, Math.round(level.value), silent) }
    signal activated()
    signal editCaptionRequested(string cueId)
    signal flushCaptionPendingRequested()
    signal sourceDragging(point position, var info)
    signal sourceReleased(point position, var info)
    signal sourceCanceled()

    function tc(frame) {
        var fps = Math.max(1, Math.round(root.frameRate))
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
        anchors.fill: parent
        color: "transparent"
        border.width: 1
        border.color: root.focusedDeck ? backend.displaySkin.accentFill : backend.displaySkin.border

        ColumnLayout {
            anchors.fill: parent
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            anchors.topMargin: 6
            anchors.bottomMargin: 5
            spacing: 0

            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                id: viewer
                Layout.minimumHeight: 80
                color: root.program && (root.transformMode || zoom!==1) ?
                       backend.displaySkin.bgRaised : backend.displaySkin.mediaMatte
                radius: 3
                objectName: root.program ? "programViewport" : "sourceViewport"
                // Viewing the program never changes the selected clip or its keyframes.
                property real zoom: 1
                property real panX: 0
                property real panY: 0
                readonly property real inset: root.program && root.transformMode ? Math.min(15,height*.08) : 0
                readonly property real ratio: frame.sourceSize.height>0 ? frame.sourceSize.width/frame.sourceSize.height : 0
                function resetView() { zoom=1; panX=0; panY=0 }
                function keepInReach(x,y) {
                    const limitX=Math.max(0,(width+frame.width)/2-32)
                    const limitY=Math.max(0,(height+frame.height)/2-32)
                    panX=Math.max(-limitX,Math.min(limitX,x))
                    panY=Math.max(-limitY,Math.min(limitY,y))
                }
                function zoomAt(px,py,delta) {
                    if (box.gesture || programPointer.captionGesture || !delta) return
                    const next=Math.min(16,Math.max(.05,zoom*Math.pow(1.15,delta)))
                    const scale=next/zoom
                    zoom=next
                    keepInReach(panX*scale+(px-width/2)*(1-scale),
                                panY*scale+(py-height/2)*(1-scale))
                }
                property string project: backend.projectPath
                onProjectChanged: resetView()
                onWidthChanged: keepInReach(panX,panY)
                onHeightChanged: keepInReach(panX,panY)
                Item {
                    anchors.fill: parent
                    clip: true
                    Image {
                        id: frame
                        objectName: root.program ? "programCanvas" : "sourceCanvas"
                        x: (parent.width-width)/2+viewer.panX
                        y: (parent.height-height)/2+viewer.panY
                        width: Math.max(0,Math.min(parent.width-2*viewer.inset,
                                   (parent.height-2*viewer.inset)*viewer.ratio))*viewer.zoom
                        height: viewer.ratio>0 ? width/viewer.ratio : 0
                        asynchronous: false
                        cache: false
                        visible: status === Image.Ready
                        source: root.program ? backend.programFrameUrl : backend.sourceFrameUrl
                        Guides {anchors.fill:parent}
                    }

                    // R3 / D16: Pure visual caption overlay (border + 4 corner squares).
                    // ALL left-button hit-testing and drag gestures live on the stable sibling
                    // programPointer MouseArea so Repeater refreshes never break an active grab.
                    Item {
                        id: captionOverlay
                        objectName: "programCaptionOverlay"
                        visible: root.program && !root.transformMode && frame.visible &&
                                 backend.programVideoWidth > 0 && backend.programVideoHeight > 0
                        x: frame.x
                        y: frame.y
                        width: frame.width
                        height: frame.height
                        z: 5

                        property int previewGen: 0
                        property var boxes: []

                        function refreshBoxes() {
                            if (!root.program || !backend.projectPath || programPointer.captionGesture) return
                            boxes = backend.captionBoxesAt(backend.playhead) || []
                        }
                        function scaleX() { return backend.programVideoWidth > 0 ? width / backend.programVideoWidth : 1 }
                        function scaleY() { return backend.programVideoHeight > 0 ? height / backend.programVideoHeight : 1 }

                        Connections {
                            target: backend
                            function onPlayheadChanged() {
                                if (programPointer.captionGesture) programPointer.cancelCaptionGesture()
                                captionOverlay.refreshBoxes()
                            }
                            function onCaptionsChanged() {
                                if (programPointer.captionGesture) programPointer.cancelCaptionGesture()
                                captionOverlay.refreshBoxes()
                            }
                            function onCaptionSelectionChanged() { captionOverlay.refreshBoxes() }
                            function onProjectChanged() {
                                if (programPointer.captionGesture) programPointer.cancelCaptionGesture()
                                captionOverlay.refreshBoxes()
                            }
                        }
                        Component.onCompleted: refreshBoxes()

                        Shortcut {
                            sequence: "Esc"
                            enabled: !!programPointer.captionGesture
                            onActivated: programPointer.cancelCaptionGesture()
                        }

                        Repeater {
                            model: captionOverlay.boxes
                            delegate: Item {
                                id: boxItem
                                required property var modelData
                                readonly property bool isActive: modelData.id === backend.activeCaptionId
                                readonly property real sx: captionOverlay.scaleX()
                                readonly property real sy: captionOverlay.scaleY()
                                objectName: "programCaptionBox." + modelData.id
                                x: modelData.x * sx
                                y: modelData.y * sy
                                width: Math.max(12, modelData.w * sx)
                                height: Math.max(12, modelData.h * sy)

                                Rectangle {
                                    anchors.fill: parent
                                    color: "transparent"
                                    border.width: boxItem.isActive ? 1.5 : 0
                                    border.color: backend.displaySkin.accentFill
                                }

                                Repeater {
                                    model: boxItem.isActive ? [
                                        {cx: 0, cy: 0},
                                        {cx: 1, cy: 0},
                                        {cx: 0, cy: 1},
                                        {cx: 1, cy: 1}
                                    ] : []
                                    delegate: Rectangle {
                                        required property var modelData
                                        required property int index
                                        objectName: "programCaptionCorner." + boxItem.modelData.id + "." + index
                                        width: 8; height: 8; radius: 1
                                        color: "#ffffff"
                                        border.color: backend.displaySkin.accentFill
                                        border.width: 1
                                        x: modelData.cx * boxItem.width - 4
                                        y: modelData.cy * boxItem.height - 4
                                    }
                                }
                            }
                        }
                    }
                }
                Text {
                    anchors.centerIn: parent
                    color: backend.displaySkin.mediaText
                    visible: !frame.visible
                    text: root.program ? "时间线监视器（等待 MLT 帧）" : "原素材监视器（等待 MLT 帧）"
                }
                Rectangle {
                    readonly property var point: backend.agentStep.target
                    visible: !root.program && backend.agentWatching && backend.agentStep.phase === "observe"
                        && point?.assetVersionId === backend.selectedAssetId && !!point?.sourceStart && !!point?.sourceEnd
                    anchors.left: parent.left
                    anchors.bottom: parent.bottom
                    anchors.margins: 6
                    width: Math.min(parent.width - 12, portion.implicitWidth + 16)
                    height: 24
                    color: backend.displaySkin.bgRaised
                    radius: 4
                    Text {
                        id: portion
                        anchors.centerIn: parent
                        width: parent.width - 12
                        color: backend.displaySkin.text
                        font.pixelSize: 12
                        elide: Text.ElideRight
                        function tcAt(t) { return root.tc(Math.round(t.pts*t.timeBase.num*root.frameRate/t.timeBase.den)) }
                        text: parent.visible ? (root.english ? "Source  " : "原片  ") +
                            tcAt(parent.point.sourceStart) + " – " + tcAt(parent.point.sourceEnd) : ""
                    }
                }
                // Source-monitor-only drag area (never covers program monitor caption interactions).
                MouseArea {
                    id: previewDrag
                    objectName: "sourceImage"
                    enabled: !root.program
                    visible: !root.program
                    anchors.fill: parent
                    preventStealing: true
                    property string pressedAsset
                    property point origin
                    property bool moved: false
                    property var info: null
                    cursorShape: moved ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                    onPressed: mouse => {
                        backend.pauseAgentFollow(true)
                        pressedAsset=backend.selectedAssetId
                        origin=mapToItem(null,mouse.x,mouse.y)
                        moved=false
                        info=null
                    }
                    onPositionChanged: mouse => {
                        if (!pressed) return
                        const p=mapToItem(null,mouse.x,mouse.y)
                        if (!moved && Math.abs(p.x-origin.x)+Math.abs(p.y-origin.y)>=Qt.styleHints.startDragDistance) {
                            moved=true
                            if (pressedAsset===backend.selectedAssetId) info=backend.beginSourceDrag()
                        }
                        if (info && info.token) { info.noSnap=!!(mouse.modifiers & Qt.AltModifier); root.sourceDragging(p,info) }
                    }
                    onReleased: mouse => {
                        if (!moved) root.activated()
                        else if (info && info.token) { info.noSnap=!!(mouse.modifiers & Qt.AltModifier); root.sourceReleased(mapToItem(null,mouse.x,mouse.y),info) }
                        info=null
                        moved=false
                    }
                    function abortDrag() {
                        if (info) root.sourceCanceled()
                        info=null
                    }
                    onCanceled: abortDrag()
                    Shortcut {sequence:"Esc";enabled:root.draggingSource;onActivated:previewDrag.abortDrag()}
                    Connections {
                        target: previewDrag.Window.window
                        function onActiveChanged() { if (!previewDrag.Window.window.active) previewDrag.abortDrag() }
                    }
                }
                // R3 / D16: Unified stable program viewport pointer handler.
                // Hit-test order (frame coords, excluding matte):
                //   1. Active caption 4 corner handles (>=16px hit target, nearest wins on tiny boxes)
                //   2. Visible caption boxes in reverse paint order
                //   3. Blank area -> activate program monitor
                MouseArea {
                    id: programPointer
                    objectName: "programImage"
                    enabled: root.program && !root.transformMode
                    visible: root.program && !root.transformMode
                    anchors.fill: parent
                    hoverEnabled: true
                    preventStealing: true
                    acceptedButtons: Qt.LeftButton
                    property var captionGesture: null
                    property int hoverCursor: Qt.ArrowCursor
                    cursorShape: captionGesture
                        ? (captionGesture.mode === "move" ? Qt.ClosedHandCursor : captionGesture.cursor)
                        : hoverCursor

                    function hitTest(ptInFrame) {
                        if (!frame.visible || frame.width <= 0 || frame.height <= 0 ||
                            backend.programVideoWidth <= 0 || backend.programVideoHeight <= 0) return null
                        const sx = captionOverlay.scaleX()
                        const sy = captionOverlay.scaleY()
                        const px = ptInFrame.x
                        const py = ptInFrame.y
                        const boxes = captionOverlay.boxes || []
                        const activeId = backend.activeCaptionId || ""

                        // Allow generous handle grab slightly past frame border for edge captions.
                        const activeBox = boxes.find(b => b.id === activeId)
                        if (activeBox) {
                            const bx = activeBox.x * sx
                            const by = activeBox.y * sy
                            const bw = Math.max(12, activeBox.w * sx)
                            const bh = Math.max(12, activeBox.h * sy)
                            const corners = [
                                {cx: bx,      cy: by,      sx: -1, sy: -1, cur: Qt.SizeFDiagCursor},
                                {cx: bx + bw, cy: by,      sx:  1, sy: -1, cur: Qt.SizeBDiagCursor},
                                {cx: bx,      cy: by + bh, sx: -1, sy:  1, cur: Qt.SizeBDiagCursor},
                                {cx: bx + bw, cy: by + bh, sx:  1, sy:  1, cur: Qt.SizeFDiagCursor}
                            ]
                            const hitRadius = 9 // >= 18px clickable box
                            // Reserve inner center drag zone for tiny captions.
                            const inCenter = (bw < 36 || bh < 36) &&
                                Math.abs(px - (bx + bw * 0.5)) < Math.max(4, bw * 0.25) &&
                                Math.abs(py - (by + bh * 0.5)) < Math.max(4, bh * 0.25)
                            if (!inCenter) {
                                let best = null
                                let bestDist = 1e9
                                for (const c of corners) {
                                    if (Math.abs(px - c.cx) <= hitRadius && Math.abs(py - c.cy) <= hitRadius) {
                                        const d = Math.hypot(px - c.cx, py - c.cy)
                                        if (d < bestDist) { bestDist = d; best = c }
                                    }
                                }
                                if (best) return {kind: "corner", box: activeBox, sx: best.sx, sy: best.sy, cur: best.cur, bw: bw, bh: bh}
                            }
                        }
                        // Reject body hits outside the actual rendered video frame (letterbox matte).
                        if (px < 0 || py < 0 || px > frame.width || py > frame.height) return null
                        for (let i = boxes.length - 1; i >= 0; --i) {
                            const b = boxes[i]
                            const bx = b.x * sx
                            const by = b.y * sy
                            const bw = Math.max(12, b.w * sx)
                            const bh = Math.max(12, b.h * sy)
                            if (px >= bx && px <= bx + bw && py >= by && py <= by + bh) {
                                return {kind: "body", box: b, bw: bw, bh: bh}
                            }
                        }
                        return null
                    }

                    function cancelCaptionGesture() {
                        if (!captionGesture) return
                        captionGesture = null
                        backend.clearCaptionPreview()
                        captionOverlay.refreshBoxes()
                    }

                    function applyMoveAt(pt) {
                        const g = captionGesture
                        const dx = pt.x - g.startPt.x
                        const dy = pt.y - g.startPt.y
                        const nx = Math.max(0, Math.min(100, Math.round(g.origX + (dx / Math.max(1, g.frameW)) * 100)))
                        const ny = Math.max(0, Math.min(100, Math.round(g.origY + (dy / Math.max(1, g.frameH)) * 100)))
                        g.lastX = nx
                        g.lastY = ny
                        captionOverlay.boxes = backend.previewCaptionDelta(g.targetIds, {x: nx, y: ny}, ++captionOverlay.previewGen)
                    }

                    function applySizeAt(pt) {
                        const g = captionGesture
                        const dx = pt.x - g.startPt.x
                        const dy = pt.y - g.startPt.y
                        const W = Math.max(g.boxW, 12)
                        const H = Math.max(g.boxH, 12)
                        const factor = Math.max(0.05, 1 + g.sx * dx / W + g.sy * dy / H)
                        const nextSize = Math.max(8, Math.min(360, Math.round(g.origSize * factor)))
                        g.lastSize = nextSize
                        captionOverlay.boxes = backend.previewCaptionDelta(g.targetIds, {size: nextSize}, ++captionOverlay.previewGen)
                    }

                    onPositionChanged: mouse => {
                        const pt = mapToItem(frame, mouse.x, mouse.y)
                        if (!pressed || !captionGesture) {
                            const hit = hitTest(pt)
                            hoverCursor = !hit ? Qt.ArrowCursor : (hit.kind === "corner" ? hit.cur : Qt.OpenHandCursor)
                            return
                        }
                        const g = captionGesture
                        if (backend.revision !== g.rev || backend.currentSequenceId !== g.seq ||
                            backend.playhead !== g.frame || backend.projectPath !== g.projectPath) {
                            cancelCaptionGesture()
                            return
                        }
                        const dx = pt.x - g.startPt.x
                        const dy = pt.y - g.startPt.y
                        if (!g.moved && Math.hypot(dx, dy) < 2) return
                        g.moved = true
                        if (g.mode === "move") applyMoveAt(pt)
                        else applySizeAt(pt)
                    }

                    onPressed: mouse => {
                        root.activated()
                        backend.pauseAgentFollow(true)
                        const pt = mapToItem(frame, mouse.x, mouse.y)
                        const hit = hitTest(pt)
                        if (!hit) {
                            cancelCaptionGesture()
                            if (backend.editTargetKind === "caption") backend.clearEditTarget()
                            return
                        }
                        root.flushCaptionPendingRequested()
                        if (backend.playing) backend.pause()
                        backend.prepareCaptionPreviewBase()
                        const rev = backend.revision
                        const seq = backend.currentSequenceId
                        const curFrame = backend.playhead
                        const proj = backend.projectPath
                        const wasActive = (hit.box.id === backend.activeCaptionId)
                        const inSelection = Array.from(backend.selectedCaptionIds || []).includes(hit.box.id)
                        // D16 / S9: Do NOT re-select when clicking an already active cue or grabbing a corner
                        // inside the current selection — prevents resetting styleScope.
                        if (!wasActive && !(hit.kind === "corner" && inSelection)) {
                            backend.selectCaptions([hit.box.id], hit.box.id, rev, seq)
                        }
                        let cues = []
                        try { cues = JSON.parse(backend.captionData() || "[]") } catch (e) { cues = [] }
                        const orig = cues.find(c => c.id === hit.box.id)
                        if (!orig) return
                        if (hit.kind === "corner") {
                            const scope = backend.captionStyleScope || "track"
                            const selIds = Array.from(backend.selectedCaptionIds || [])
                            const targetIds = backend.resolveStyleTargetIds(scope, orig.id, selIds)
                            const origSizes = {}
                            for (const c of cues) if (targetIds.includes(c.id)) origSizes[c.id] = c.size || 52
                            captionGesture = {
                                mode: "size", id: orig.id, origSize: orig.size || 52, lastSize: orig.size || 52,
                                origSizes: origSizes, scope: scope, selectedIds: selIds, targetIds: targetIds,
                                sx: hit.sx, sy: hit.sy, boxW: hit.bw, boxH: hit.bh, cursor: hit.cur,
                                startPt: pt, rev: rev, seq: seq, frame: curFrame, projectPath: proj,
                                frameW: frame.width, frameH: frame.height, moved: false
                            }
                        } else {
                            const scope = backend.captionStyleScope || "track"
                            const selIds = Array.from(backend.selectedCaptionIds || [])
                            const targetIds = backend.resolveStyleTargetIds(scope, orig.id, selIds)
                            captionGesture = {
                                mode: "move", id: orig.id, origX: orig.x, origY: orig.y, lastX: orig.x, lastY: orig.y,
                                scope: scope, selectedIds: selIds, targetIds: targetIds,
                                startPt: pt, rev: rev, seq: seq, frame: curFrame, projectPath: proj,
                                frameW: frame.width, frameH: frame.height, cursor: Qt.ClosedHandCursor, moved: false
                            }
                        }
                    }

                    onReleased: mouse => {
                        const g = captionGesture
                        if (!g) return
                        const pt = mapToItem(frame, mouse.x, mouse.y)
                        const valid = (backend.revision === g.rev && backend.currentSequenceId === g.seq &&
                                       backend.playhead === g.frame && backend.projectPath === g.projectPath)
                        if (!g.moved || !valid) {
                            cancelCaptionGesture()
                            return
                        }
                        if (g.mode === "move") {
                            applyMoveAt(pt)
                            const fx = g.lastX, fy = g.lastY
                            captionGesture = null
                            if (fx === g.origX && fy === g.origY) {
                                backend.clearCaptionPreview()
                                captionOverlay.refreshBoxes()
                                return
                            }
                            if (!backend.moveCaptionPosition(g.id, fx, fy, g.rev, g.seq, g.scope, g.selectedIds)) {
                                backend.clearCaptionPreview()
                            } else {
                                backend.clearCaptionPreview()
                            }
                            captionOverlay.refreshBoxes()
                        } else {
                            applySizeAt(pt)
                            const finalSize = g.lastSize
                            let anyChanged = false
                            for (const tid of g.targetIds) {
                                if (g.origSizes[tid] !== finalSize) { anyChanged = true; break }
                            }
                            captionGesture = null
                            if (!anyChanged) {
                                backend.clearCaptionPreview()
                                captionOverlay.refreshBoxes()
                                return
                            }
                            const err = backend.applySingleStyleField(g.scope, g.id, g.selectedIds, "size", finalSize, g.rev, g.seq)
                            backend.clearCaptionPreview()
                            captionOverlay.refreshBoxes()
                            if (err) console.warn("caption size commit failed:", err)
                        }
                    }

                    onDoubleClicked: mouse => {
                        const pt = mapToItem(frame, mouse.x, mouse.y)
                        const hit = hitTest(pt)
                        cancelCaptionGesture()
                        if (hit) root.editCaptionRequested(hit.box.id)
                    }

                    onCanceled: cancelCaptionGesture()

                    Connections {
                        target: programPointer.Window.window
                        function onActiveChanged() {
                            if (programPointer.Window.window && !programPointer.Window.window.active) {
                                programPointer.cancelCaptionGesture()
                            }
                        }
                    }
                }
                Item {
                    id: box
                    objectName: "programTransform"
                    anchors.fill: parent
                    clip: true
                    property string lastSelection
                    readonly property var selectedVideo: root.targetClip
                    readonly property var size: { void backend.projectPath; void backend.revision; return backend.sequenceSize() }
                    readonly property real w: frame.width
                    readonly property real h: frame.height
                    visible: root.program && root.transformMode && !backend.playing && w>0 && h>0 &&
                             !!selectedVideo.timeline && String(selectedVideo.trackId).startsWith("V") &&
                             root.playhead>=selectedVideo.timeline.begin && root.playhead<selectedVideo.timeline.end
                    property var gesture: null
                    property var draft: null
                    readonly property var value: {
                        if (draft) return draft
                        if (!visible) return ({})
                        void root.playhead
                        void backend.revision
                        void selectedVideo.clipId
                        return JSON.parse(backend.visualDraft())
                    }
                    function valid() {
                        return visible && gesture && gesture.id===backend.selectedClipId &&
                            gesture.rev===backend.revision && gesture.path===backend.projectPath && gesture.at===root.playhead
                    }
                    property bool reuseGeometry: false
                    function finish(apply) {
                        if (!gesture) return
                        const g=gesture
                        const next=apply && valid() ? draft : null
                        gesture=null
                        if (next) {
                            if (next.keys?.length) {
                                const key=Object.assign({},next.keys.find(k=>k.frame===g.frame)||{},
                                    {frame:g.frame,x:next.x,y:next.y,scale:next.scale,rotationDeg:next.rotationDeg,
                                     opacity:next.opacity,gainDb:next.gainDb,easing:next.easing})
                                next.keys=next.keys.filter(k=>k.frame!==g.frame).concat([key]).sort((a,b)=>a.frame-b.frame)
                            }
                            // The gesture commits geometry alone. Keep the same
                            // decoded layers over the synchronous revision change.
                            reuseGeometry=prepared && !next.keys?.length
                            backend.setVisual(JSON.stringify(next),false,true)
                            reuseGeometry=false
                        }
                        draft=null
                    }
                    // One paused frame, split into a background, the selected
                    // clip and a foreground. Only scene geometry moves on drag.
                    // A flattened above/below pair cannot reproduce a cross-layer
                    // grade or non-normal blend. Retain the actual program pixels.
                    readonly property bool combined: {
                        if (!visible) return false
                        const seq=JSON.parse(backend.sequenceJson || "{}")
                        return (seq.adjustments || []).some(a=>a.enabled && a.begin<=root.playhead && root.playhead<a.end) ||
                            (seq.videoTracks || []).some(t=>t.clips.some(c=>c.enabled && c.timeline.begin<=root.playhead &&
                                root.playhead<c.timeline.end && (c.transform?.effects?.blend || "normal")!=="normal"))
                    }
                    readonly property string layerKey: visible && !combined ?
                        JSON.stringify([backend.projectPath,backend.revision,backend.selectedClipId,root.playhead]) : ""
                    property int ticket: 0
                    property string readyKey: ""
                    property bool hasAbove: false
                    readonly property bool prepared: !!layerKey && (readyKey===layerKey || reuseGeometry)
                    onLayerKeyChanged: {
                        if (gesture && !valid()) finish(false)
                        if (reuseGeometry && layerKey) readyKey=layerKey
                        else resetLayers()
                    }
                    function resetLayers() {
                        if (!root.program) return
                        readyKey=""
                        ticket=backend.prepareTransformPreview(false)
                        if (layerKey) prepare.restart()
                        else prepare.stop()
                    }
                    Timer {
                        id: prepare
                        interval: 45
                        onTriggered: if (box.layerKey) {
                            const pixels=Math.ceil(Math.max(frame.width,frame.height)*viewer.Screen.devicePixelRatio)
                            box.ticket=backend.prepareTransformPreview(true,pixels)
                        }
                    }
                    Connections {
                        target: backend
                        function onTransformPreviewInvalidated() {
                            if (box.layerKey && !box.reuseGeometry) box.resetLayers()
                        }
                        function onTransformPreviewReady(token,hasAbove) {
                            if (box.ticket!==token || !box.layerKey) return
                            box.hasAbove=hasAbove
                            box.readyKey=box.layerKey
                        }
                    }
                    Connections {
                        target: box.Window.window
                        function onActiveChanged() { if (!box.Window.window.active) box.finish(false) }
                    }
                    Shortcut { sequence:"Esc"; enabled: !!box.gesture; onActivated: box.finish(false) }
                    component LayerImage: Image {
                        required property string layerName
                        x: frame.x; y: frame.y
                        width: box.w; height: box.h
                        cache: false
                        source: box.prepared && (layerName!=="above" || box.hasAbove) ?
                            "image://monitor/transform/"+layerName+"/"+box.ticket : ""
                    }
                    LayerImage { layerName: "below" }
                    // Match the renderer's crop, anchor, fill, flip and rotation.
                    readonly property real leftCrop: value.cropLeft || 0
                    readonly property real topCrop: value.cropTop || 0
                    readonly property real cropW: 1-leftCrop-(value.cropRight || 0)
                    readonly property real cropH: 1-topCrop-(value.cropBottom || 0)
                    readonly property real factor: (value.scale || 1)*(value.fill ? Math.max(1/cropW,1/cropH) : 1)
                    readonly property real ax: (value.anchorX ?? .5)*w
                    readonly property real ay: (value.anchorY ?? .5)*h
                    readonly property real pivotX: frame.x+ax+(value.x||0)*w/Math.max(1,size.width)
                    readonly property real pivotY: frame.y+ay+(value.y||0)*h/Math.max(1,size.height)
                    readonly property real cropX: pivotX+(value.mirror ? ax-(leftCrop+cropW)*w : leftCrop*w-ax)*factor
                    readonly property real cropY: pivotY+(value.flip ? ay-(topCrop+cropH)*h : topCrop*h-ay)*factor
                    LayerImage {
                        layerName: "subject"
                        objectName: "movingPicture"
                        x: box.pivotX-box.ax
                        y: box.pivotY-box.ay
                        transform: [
                            Scale {
                                origin.x: box.ax; origin.y: box.ay
                                xScale: box.factor*(box.value.mirror ? -1 : 1)
                                yScale: box.factor*(box.value.flip ? -1 : 1)
                            },
                            Rotation { origin.x: box.ax; origin.y: box.ay; angle: box.value.rotationDeg || 0 }
                        ]
                    }
                    LayerImage { layerName: "above" }
                    // Dim only the overscan. The thin pale line is the exact export boundary.
                    Repeater {
                        model: box.prepared ? 4 : 0
                        delegate: Rectangle {
                            required property int index
                            color: Qt.alpha(backend.displaySkin.bgRaised,.58)
                            x: index===1 ? frame.x+frame.width : index<2 ? 0 : frame.x
                            y: index===3 ? frame.y+frame.height : 0
                            width: Math.max(0,index===0 ? frame.x : index===1 ? box.width-x : frame.width)
                            height: Math.max(0,index===2 ? frame.y : index===3 ? box.height-y : box.height)
                        }
                    }
                    Rectangle {
                        id: outline
                        objectName: "transformOutline"
                        visible: box.prepared
                        width: box.w*box.factor*box.cropW
                        height: box.h*box.factor*box.cropH
                        x: box.cropX
                        y: box.cropY
                        transform: Rotation {
                            origin.x: box.pivotX-outline.x
                            origin.y: box.pivotY-outline.y
                            angle: box.value.rotationDeg || 0
                        }
                        color: "transparent"
                        border.width: 2
                        border.color: backend.displaySkin.accentFill
                        Rectangle { anchors.fill: parent; anchors.margins: 2; color: "transparent"; border.color: backend.displaySkin.mediaMatte }
                        Repeater {
                            model: box.visible ? 5 : 0
                            delegate: MouseArea {
                                required property int index
                                objectName: "transformGrip"+index
                                readonly property bool rightGrip: index===2 || index===4
                                readonly property bool bottomGrip: index>=3
                                width: index ? 18 : outline.width
                                height: index ? 18 : outline.height
                                x: rightGrip ? outline.width-width : 0
                                y: bottomGrip ? outline.height-height : 0
                                cursorShape: !index ? Qt.SizeAllCursor : rightGrip===bottomGrip ? Qt.SizeFDiagCursor : Qt.SizeBDiagCursor
                                preventStealing: true
                                Rectangle {
                                    visible: parent.index!==0
                                    anchors.centerIn: parent
                                    width: 11; height: 11; radius: 2
                                    color: backend.displaySkin.mediaText
                                    border.color: backend.displaySkin.accentFill
                                }
                                onPressed: mouse => {
                                    root.activated()
                                    backend.pauseAgentFollow(true)
                                    const p=mapToItem(box,mouse.x,mouse.y)
                                    const center=Qt.point(box.pivotX,box.pivotY)
                                    box.gesture={id:backend.selectedClipId,rev:backend.revision,path:backend.projectPath,
                                        at:root.playhead,frame:backend.visualFrame(),base:box.value,p,center}
                                }
                                onPositionChanged: mouse => {
                                    if (!pressed || !box.gesture) return
                                    const g=box.gesture, p=mapToItem(box,mouse.x,mouse.y)
                                    const t=Object.assign({},g.base)
                                    if (index) {
                                        const radius=q=>Math.hypot(q.x-g.center.x,q.y-g.center.y)
                                        t.scale=Math.max(.01,Math.min(100,g.base.scale*radius(p)/Math.max(1,radius(g.p))))
                                    } else {
                                        t.x=g.base.x+(p.x-g.p.x)*box.size.width/box.w
                                        t.y=g.base.y+(p.y-g.p.y)*box.size.height/box.h
                                    }
                                    box.draft=t
                                }
                                onReleased: box.finish(true)
                                onCanceled: box.finish(false)
                            }
                        }
                    }
                }
                Item {
                    anchors.fill: parent
                    clip: true
                    visible: root.program && frame.visible && (root.transformMode || viewer.zoom!==1)
                    Rectangle {
                        objectName: "programCanvasBorder"
                        x: frame.x-2; y: frame.y-2
                        width: frame.width+4; height: frame.height+4
                        color: "transparent"
                        border.color: backend.displaySkin.mediaText
                        Rectangle {
                            anchors.fill: parent; anchors.margins: 1
                            color: "transparent"; border.color: backend.displaySkin.mediaMatte
                        }
                    }
                }
                MouseArea {
                    objectName: "programNavigation"
                    anchors.fill: parent
                    visible: root.program && frame.visible
                    acceptedButtons: Qt.MiddleButton
                    preventStealing: true
                    property point from
                    onPressed: mouse => { from=Qt.point(mouse.x-viewer.panX,mouse.y-viewer.panY) }
                    onPositionChanged: mouse => {
                        if (pressed && !box.gesture) viewer.keepInReach(mouse.x-from.x,mouse.y-from.y)
                    }
                    onDoubleClicked: viewer.resetView()
                    onWheel: wheel => {
                        viewer.zoomAt(wheel.x,wheel.y,wheel.angleDelta.y ? wheel.angleDelta.y/120 : wheel.pixelDelta.y/60)
                        wheel.accepted=true
                    }
                }
                MdButton {
                    objectName: "resetProgramView"
                    visible: root.program && frame.visible && (Math.abs(viewer.zoom-1)>.0001 ||
                             Math.abs(viewer.panX)>.01 || Math.abs(viewer.panY)>.01)
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.top: parent.top
                    anchors.topMargin: resolution.visible && resolution.x < (viewer.width+width)/2+6
                                       ? programCache.y+programCache.height+4 : 4
                    pixelSize: 11
                    text: Math.round(viewer.zoom*100)+"%"
                    readonly property string binding: root.reviewWindow?.actionBindings?.["preview.fit"]?.join(" / ") || ""
                    tooltipText: (root.english ? "Fit to viewer" : "适应窗口") + (binding ? "  " + binding : "")
                    onClicked: backend.invokeAction("preview.fit")
                }
                MdButton {
                    id: resolution
                    objectName: root.program ? "programPreviewResolution" : ""
                    visible: programCache.visible
                    anchors.right: programCache.left
                    anchors.rightMargin: 4
                    anchors.verticalCenter: programCache.verticalCenter
                    height: programCache.height
                    width: Math.min(implicitWidth, Math.max(0,programCache.x-10))
                    pixelSize: programCache.pixelSize
                    readonly property int limit: root.program ? backend.previewLimit : 0
                    readonly property int longEdge: Math.max(box.size.width,box.size.height)
                    readonly property bool is4K: (longEdge===3840 || longEdge===4096) &&
                                                 Math.min(box.size.width,box.size.height)===2160
                    function dimensions(cap) {
                        const scale=cap>0 && longEdge>cap ? cap/longEdge : 1
                        return Math.round(box.size.width*scale)+"×"+Math.round(box.size.height*scale)
                    }
                    function label(cap) {
                        if (cap===0) return (root.english?"Original":"原始")+(is4K?" 4K":"")
                        return cap===2560 ? "2K" : cap===1920 ? "1080p" : "720p"
                    }
                    // A cap above the project size must never suggest an upscale.
                    readonly property string summary: limit>0 && limit<=longEdge ? label(limit)
                        : is4K ? "4K" : dimensions(0)
                    text: summary+" ▾"
                    tooltipText: (root.english?"Preview resolution · ":"预览分辨率 · ")+
                                 label(limit)+" · "+dimensions(limit)+
                                 (root.english?"\nPreview only. Export is unchanged.":"\n仅调整节目预览，不影响导出。")
                    onClicked: resolutionMenu.popup(resolution,Qt.point(width-resolutionMenu.width,height+4))
                    component ResolutionChoice: MenuItem {
                        required property int cap
                        objectName: root.program ? "programPreviewResolution."+cap : ""
                        text: (resolution.limit===cap ? "✓  " : "    ")+resolution.label(cap)+
                              (cap>0 && cap>resolution.longEdge ? (root.english?" max":" 上限") : "")+
                              "    "+resolution.dimensions(cap)
                        onTriggered: backend.previewLimit=cap
                    }
                    MdMenu {
                        id: resolutionMenu
                        objectName: root.program ? "programPreviewResolutionMenu" : ""
                        width: 244
                        ResolutionChoice { cap: 0 }
                        ResolutionChoice { cap: 2560 }
                        ResolutionChoice { cap: 1920 }
                        ResolutionChoice { cap: 1280 }
                    }
                }
                MdButton {
                    id: programCache
                    objectName: "programPreviewCache"
                    visible: root.program && root.endFrame>0 && !root.transformMode && !(sound.expanded && viewer.height < 220)
                    anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 6
                    pixelSize: 12
                    readonly property string status: backend.previewCacheState
                    readonly property bool busy: status.endsWith("%")
                    readonly property bool activeCache: status==="active" || status==="ready"
                    readonly property string cacheLabel: busy ? (root.english?"Caching ":"缓存 ")+status :
                          status==="ready" ? (root.english?"Cache ready":"缓存已就绪") :
                          activeCache ? (root.english?"Cached":"缓存已启用") : (root.english?"Preview cache":"预览缓存")
                    text: viewer.width>=240 ? cacheLabel : busy ? status : (root.english?"Cache":"缓存")
                    tooltipText: cacheLabel
                    onClicked: cacheMenu.popup()
                    MdMenu {
                        id: cacheMenu
                        MenuItem { text:root.english?"Use or build cache":"使用或生成缓存"; enabled:!programCache.busy && !programCache.activeCache; onTriggered:backend.previewCacheAction("use") }
                        MenuItem { text:root.english?"Disable cache":"停用缓存";enabled:programCache.activeCache;onTriggered:backend.previewCacheAction("off") }
                        MenuItem { text:root.english?"Rebuild cache":"重建缓存"; enabled:!programCache.busy && !programCache.activeCache;onTriggered:backend.previewCacheAction("build") }
                        MenuItem { text:root.english?"Cancel":"取消生成";enabled:programCache.busy;onTriggered:backend.previewCacheAction("cancel") }
                        MenuItem { text:root.english?"Clear cache":"清理时间线缓存";enabled:!programCache.busy;onTriggered:backend.previewCacheAction("clear") }
                    }
                }
                MdButton {
                    objectName: "sourceProxyMenu"
                    visible: !root.program && backend.selectedMediaKind==="video" && !(sound.expanded && viewer.height < 220)
                    anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 6
                    pixelSize: 12
                    text: backend.proxyState==="building" ? (root.english?"Proxy ":"代理 ")+backend.proxyProgress+"%" :
                          ({"light":root.english?"Light proxy":"轻量代理","proxy":"代理","original":"原片","paused":"代理已暂停"})[backend.proxyState] || "原片"
                    onClicked: proxyMenu.popup()
                    MdMenu {
                        id: proxyMenu
                        property bool busy: ["paused","building"].includes(backend.proxyState)
                        MenuItem { text:"显示原片"; enabled:!proxyMenu.busy;onTriggered:backend.proxyAction("original") }
                        MenuItem { text:"使用代理"; enabled:!proxyMenu.busy;onTriggered:backend.proxyAction("use") }
                        MenuItem { text:root.english?"Light proxy · 960":"轻量代理 · 960";enabled:!proxyMenu.busy;onTriggered:backend.proxyAction("light") }
                        MenuItem { text:"重建代理"; enabled:!proxyMenu.busy;onTriggered:backend.proxyAction("build") }
                        MenuItem { text:"代理队列";onTriggered:backend.openProxyQueue() }
                        MenuItem { text:backend.proxyState==="paused"?"继续生成":"暂停生成";enabled:proxyMenu.busy;onTriggered:backend.proxyAction(backend.proxyState==="paused"?"resume":"pause") }
                        MenuItem { text:"取消生成";enabled:proxyMenu.busy;onTriggered:backend.proxyAction("cancel") }
                        MenuItem { text:"清理本版本代理";enabled:!proxyMenu.busy;onTriggered:backend.proxyAction("clear") }
                    }
                }
                Rectangle {
                    id: sound
                    visible: !box.visible
                    objectName: "monitorSound"
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.margins: 6
                    width: 38
                    height: expanded ? Math.min(174,viewer.height-12) : 32
                    radius: 8
                    color: Qt.alpha(backend.displaySkin.mediaMatte,0.86)
                    property bool expanded: false
                    function reveal() { expanded=true; hideSound.restart() }
                    HoverHandler {
                        id: soundHover
                        onHoveredChanged: if (hovered) sound.reveal(); else hideSound.restart()
                    }
                    Timer {
                        id: hideSound
                        interval: 1100
                        onTriggered: if (!soundHover.hovered && !level.pressed && !level.activeFocus) sound.expanded=false
                    }
                    MdTransportButton {
                        id: speaker
                        objectName: "muteControl"
                        floating: true
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 2
                        width: 34
                        kind: root.silent ? "muted" : "speaker"
                        tooltipText: root.silent ? "取消静音" : "静音"
                        onHoveredChanged: if (hovered) sound.reveal()
                        onClicked: {
                            sound.reveal()
                            root.silent = !root.silent
                            if (!root.silent && !level.value) level.value=root.lastVolume
                            root.applyOptions()
                        }
                        Keys.onUpPressed: { sound.reveal(); level.increase(); level.moved() }
                        Keys.onDownPressed: { sound.reveal(); level.decrease(); level.moved() }
                    }
                    Text {
                        id: percent
                        visible: sound.expanded && sound.height>=110
                        anchors.top: parent.top; anchors.topMargin: 5
                        anchors.horizontalCenter: parent.horizontalCenter
                        text: (root.silent ? 0 : Math.round(level.value)) + "%"
                        color: backend.displaySkin.mediaText
                        font.pixelSize: 11
                    }
                    Slider {
                        id: level
                        objectName: "monitorVolumeControl"
                        visible: sound.expanded
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.top: parent.top; anchors.topMargin: percent.visible ? 20 : 2
                        anchors.bottom: speaker.top; anchors.bottomMargin: 2
                        width: parent.width
                        padding: 6
                        orientation: Qt.Vertical
                        Accessible.name: "监听音量"
                        from: 0; to: 100; value: 75; stepSize: 1
                        focusPolicy: Qt.TabFocus
                        onActiveFocusChanged: if (!activeFocus) hideSound.restart()
                        onPressedChanged: if (!pressed) hideSound.restart()
                        onMoved: {
                            root.silent = Math.round(value) === 0
                            if (!root.silent) root.lastVolume=Math.round(value)
                            root.applyOptions()
                            hideSound.restart()
                        }
                        background: Rectangle {
                            x: (level.width-width)/2; y: level.topPadding
                            height: level.availableHeight; width: 4; radius: 2
                            color: backend.displaySkin.seekTrack
                            Rectangle {
                                width: parent.width; height: level.position * parent.height
                                anchors.bottom: parent.bottom; radius: 2
                                color: backend.displaySkin.accentFill
                            }
                        }
                        handle: Rectangle {
                            x: (level.width-width)/2
                            y: level.topPadding + level.visualPosition*(level.availableHeight-height)
                            width: 12; height: 12; radius: 6
                            color: backend.displaySkin.mediaText
                        }
                    }
                }
            }

            Item {
                id: deckInfo
                objectName: "monitorDeckInfo"
                Layout.fillWidth: true
                Layout.preferredHeight: 28
                Layout.topMargin: 4
                readonly property bool compact: width < (root.program ? 480 : 448)
                Rectangle {
                    id: clockBox
                    width: deckInfo.compact ? 92 : 88
                    height: 22
                    radius: 4
                    x: deckInfo.compact ? 5 : 0
                    y: deckInfo.compact ? -32 : 3
                    color: deckInfo.compact ? Qt.alpha(backend.displaySkin.mediaMatte,.8) : "transparent"
                    TextInput {
                        id: deckClock
                        anchors.horizontalCenter: parent.horizontalCenter
                        objectName: "monitorClock"
                        Accessible.name: "定位时码"
                        selectByMouse: true
                        enabled: root.endFrame >= 0
                        maximumLength: 12
                        onActiveFocusChanged: if (activeFocus) { root.activated(); selectAll() }
                        onEditingFinished: {
                            let parts = text.split(":").map(Number)
                            const fps = Math.max(1, Math.round(root.frameRate))
                            if (parts.length === 4 && parts.every(v => Number.isInteger(v) && v >= 0)
                                    && parts[1]<60 && parts[2]<60 && parts[3]<fps)
                                root.jump(((parts[0]*60+parts[1])*60+parts[2])*fps+parts[3])
                            text = Qt.binding(function() { return root.tc(root.playhead) })
                            focus = false
                        }
                        Keys.onEscapePressed: { text = root.tc(root.playhead); focus = false }
                        anchors.verticalCenter: parent.verticalCenter
                        text: root.tc(root.playhead)
                        color: backend.displaySkin.accentInk
                        font.family: "Consolas"
                        font.pixelSize: 12
                        font.bold: true
                    }

                }
                Text {
                    visible: !deckInfo.compact
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.tc(root.endFrame+1)
                    font.family: "Consolas"; font.pixelSize: 12
                    color: backend.displaySkin.textMuted
                }
                Row {
                    id: transport
                    objectName: "monitorTransport"
                    anchors.centerIn: parent
                    height: 28
                    spacing: Math.max(0,Math.min(5,Math.floor((deckInfo.width-(deckInfo.compact?0:164)-(root.program?284:256))/9)))
                    MdTransportButton {
                        objectName: "toggleProgramTransform"
                        visible: root.program
                        kind: "transform"
                        highlighted: root.transformMode
                        tooltipText: qsTr("调整画面位置和大小")
                        onClicked: {
                            root.activated()
                            backend.pause()
                            root.transformMode=!root.transformMode
                            if (root.transformMode) {
                                const tracks=JSON.parse(backend.sequenceJson || "{}").videoTracks || []
                                const videos=tracks.reduce((all,t)=>all.concat(t.clips || []),[])
                                const target=videos.find(c=>c.clipId===backend.selectedClipId) ||
                                    videos.find(c=>c.timeline.begin<=root.playhead && c.timeline.end>root.playhead)
                                if (target) backend.chooseClip(target.clipId,false,false)
                                root.focusVideo()
                            }
                        }
                    }
                    MdTransportButton {
                        kind: "first"; tooltipText: "首帧"
                        visible: deckInfo.width>=(root.program?284:256)
                        onClicked: root.jump(0)
                    }
                    MdTransportButton {
                        kind: "in"; actionId: "source.markIn"
                        visible: deckInfo.width>=(root.program?228:200)
                        onClicked: { root.activated(); backend.invokeAction(actionId) }
                    }
                    MdTransportButton {
                        kind: "prev"; actionId: "play.stepBack"
                        onClicked: { root.activated(); backend.invokeAction(actionId) }
                    }
                    MdTransportButton {
                        kind: "play"; actionId: "play.toggle"
                        paused: !(backend.playing && root.focusedDeck)
                        onClicked: { root.activated(); backend.invokeAction(actionId) }
                    }
                    MdTransportButton {
                        kind: "next"; actionId: "play.stepForward"
                        onClicked: { root.activated(); backend.invokeAction(actionId) }
                    }
                    MdTransportButton {
                        kind: "out"; actionId: "source.markOut"
                        visible: deckInfo.width>=(root.program?228:200)
                        onClicked: { root.activated(); backend.invokeAction(actionId) }
                    }
                    MdTransportButton {
                        kind: "last"; tooltipText: "尾帧"
                        visible: deckInfo.width>=(root.program?284:256)
                        onClicked: root.jump(root.endFrame)
                    }
                    MdTransportButton {
                        objectName: "loopModeControl"
                        kind: root.cycle===2 ? "loopRange" : "loop"
                        highlighted: root.cycle!==0
                        tooltipText: ["循环关","整段循环","选区循环"][root.cycle]
                        onClicked: { root.cycle=(root.cycle+1)%(root.marked?3:2); root.applyOptions() }
                    }
                    MdTransportButton {
                        objectName: "monitorMore"
                        kind: "more"; tooltipText: "更多播放选项"
                        onClicked: deckMenu.popup()
                        MdMenu {
                            id: deckMenu
                            MenuItem {text:"全屏审片    F11";visible:root.program;onTriggered:root.showReview()}
                            MenuItem {text:"辅助线…";visible:root.program;onTriggered:guidesDialog.open()}
                            MenuItem {text:"调整图层…";visible:root.program;enabled:!!backend.projectPath;onTriggered:layerEditor.start(true)}
                            MenuItem {text:"蒙版与校色…";visible:root.program;enabled:!!backend.selectedClipId;onTriggered:layerEditor.start(false)}
                            MenuItem {
                                text:root.program ? qsTr("片段音流与声道…") : qsTr("原片音流与声道…")
                                enabled:root.program ? !!backend.selectedClipId : !!backend.selectedAssetId
                                onTriggered:root.chooseAudio()
                            }
                            MenuItem { text: "首帧"; onTriggered: root.jump(0) }
                            MenuItem { text: "尾帧  "+root.tc(Math.max(0,root.endFrame)); onTriggered: root.jump(root.endFrame) }
                            MenuItem { text: "设置入点"; onTriggered: {root.activated();backend.invokeAction("source.markIn")} }
                            MenuItem { text: "设置出点"; onTriggered: {root.activated();backend.invokeAction("source.markOut")} }
                            MenuItem { text: "到入点"; enabled:root.marked; onTriggered: root.jump(root.rangeBegin) }
                            MenuItem { text: "到出点"; enabled:root.marked; onTriggered: root.jump(root.rangeEnd-1) }
                            MenuItem { text: "清除标记"; enabled:root.marked; onTriggered: root.program ? backend.clearProgramMarks() : backend.clearMarks() }
                            MenuItem {
                                objectName: "auditionAction"
                                readonly property string actionId: "preview.audition"
                                text: "试听当前片段"
                                visible: root.program
                                onTriggered: { root.activated(); backend.invokeAction(actionId) }
                            }
                            MenuItem { text: "音频输出"; onTriggered: volumePopup.open() }
                        }
                    }
                }
                Popup {
                    id: volumePopup
                    y: -height
                    width: Math.min(root.width,320)
                    x: parent.width-width
                    property var devices: []
                    onAboutToShow: devices = [""].concat(Array.from(backend.outputDevices()))
                    background: Rectangle { color: backend.displaySkin.bgRaised; radius: 4 }
                    contentItem: ColumnLayout {
                        Text {
                            Layout.fillWidth: true
                            visible: root.focusedDeck && backend.playing
                            color: backend.busPeak>=1 ? backend.displaySkin.playhead : backend.displaySkin.text
                            wrapMode:Text.Wrap
                            text: "总线峰值 "+(backend.busPeak>0?(20*Math.log10(backend.busPeak)).toFixed(1):"−∞")+" dBFS  "+
                            (backend.busLufs> -150?backend.busLufs.toFixed(1):"—")+" LUFS-M"+(backend.busPeak>=1?"  削波风险":"")
                        }
                        Column {
                            Layout.fillWidth: true
                            spacing: 2
                            Repeater {
                                model: 2
                                Rectangle {
                                    required property int index
                                    width: parent.width
                                    height: 5
                                    color: backend.displaySkin.mediaMatte
                                    readonly property real amplitude: root.focusedDeck ? (index ? backend.rightPeak : backend.leftPeak) : 0
                                    Rectangle {
                                        height: parent.height
                                        width: parent.width * Math.min(1,Math.max(0,1+Math.log10(Math.max(0.001,parent.amplitude))/3))
                                        color: parent.amplitude>=1 ? backend.displaySkin.accentHover : backend.displaySkin.accentFill
                                    }
                                }
                            }
                        }
                        Repeater {
                            model: volumePopup.devices
                            MdButton {
                                required property string modelData
                                Layout.fillWidth: true
                                Layout.maximumWidth: volumePopup.availableWidth
                                text: modelData || "系统默认输出"
                                primary: backend.outputDevice === modelData
                                pixelSize: 11
                                onClicked: { backend.selectOutputDevice(modelData); volumePopup.close() }
                            }
                        }

                    }
                }
            }
            Item {
                id: seekRow
                objectName: "monitorSeek"
                Layout.fillWidth: true
                Layout.preferredHeight: 14
                Layout.topMargin: 1

                Item {
                    id: sourceMarks
                    objectName: "sourceMarks"
                    anchors.fill: parent
                    z: 0
                    property int dur: Math.max(1, seek.to)
                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width
                        height: 4
                        radius: 2
                        color: backend.displaySkin.seekTrack
                    }
                    Rectangle {
                        visible: root.marked
                        anchors.verticalCenter: parent.verticalCenter
                        height: 4
                        radius: 2
                        width: Math.max(2, ((root.rangeEnd - 1 - root.rangeBegin) / Math.max(1, sourceMarks.dur)) * parent.width)
                        x: (root.rangeBegin / Math.max(1, sourceMarks.dur)) * parent.width
                        color: backend.displaySkin.accentFill
                        opacity: 0.35
                    }
                    Rectangle {
                        visible: root.marked
                        width: 2
                        height: parent.height
                        x: (root.rangeBegin / Math.max(1, sourceMarks.dur)) * parent.width
                        color: backend.displaySkin.accentFill
                    }
                    Rectangle {
                        visible: root.marked
                        width: 2
                        height: parent.height
                        x: (Math.max(0,root.rangeEnd-1) / Math.max(1, sourceMarks.dur)) * parent.width
                        color: backend.displaySkin.accentFill
                    }
                }

                Slider {
                    id: seek
                    anchors.fill: parent
                    objectName: "monitorScrubber"
                    z: 1
                    from: 0
                    to: Math.max(0,root.endFrame)
                    enabled: root.endFrame > 0
                    value: root.playhead
                    background: Item { }
                    handle: Rectangle {
                        implicitWidth: 10
                        implicitHeight: 10
                        radius: 5
                        color: (seek.pressed || scrubMouse.pressed) ? backend.displaySkin.accentHover : backend.displaySkin.accentFill
                        scale: (seek.pressed || scrubMouse.pressed) ? 1.25 : 1
                        y: Math.round((seek.availableHeight - height) / 2)
                        x: seek.leftPadding + seek.visualPosition * (seek.availableWidth - width)
                    }
                    function scrubTo(frame, dragging) {
                        root.activated()
                        backend.scrubMonitor(root.program, Math.round(frame), dragging)
                    }
                    onMoved: scrubTo(value, false)
                    MouseArea {
                        id: scrubMouse
                        objectName: "monitorScrubMouse"
                        anchors.fill: parent
                        hoverEnabled: true
                        preventStealing: true
                        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor

                        function scrubAt(x, dragging) {
                            const handleWidth = seek.handle.width
                            const span = Math.max(1, seek.availableWidth - handleWidth)
                            const ratio = Math.max(0, Math.min(1, (x - seek.leftPadding - handleWidth / 2) / span))
                            seek.scrubTo(seek.from + (seek.to - seek.from) * (seek.mirrored ? 1 - ratio : ratio), dragging)
                        }

                        property bool restorePlay: false
                        onPressed: function(mouse) {
                            restorePlay = backend.playing && backend.activeMonitor === (root.program ? "program" : "source")
                            seek.forceActiveFocus(Qt.MouseFocusReason)
                            scrubAt(mouse.x, true)
                        }
                        onPositionChanged: function(mouse) { if (pressed) scrubAt(mouse.x, true) }
                        onReleased: function(mouse) { scrubAt(mouse.x, false); if (restorePlay && !backend.playing) backend.togglePlay() }
                        onCanceled: backend.scrubMonitor(root.program, root.playhead)
                    }
                }
            }

        }
    }
}
