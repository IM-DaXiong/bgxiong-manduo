import QtQuick
import QtQuick.Layouts
import Manduo

// Read notifications are presentation only. Only edit receipts can move clips.
Item {
    id: root
    required property var bin
    required property var timeline
    required property Item sourceScreen
    required property Item progressScreen
    property string phase: ""
    property string stage: ""
    property string planningRun: ""
    readonly property bool preparingEdit: phase === "handoff" || phase === "planning"
    Timer { id: planTimeout; interval: 120000; onTriggered: root.endPlanning() }
    property string analysis: ""
    property bool agentAnalysis: false
    property bool agentImport: false
    readonly property bool timelineEdit: phase === "timeline" || phase === "cut"
    readonly property bool followingAgent: preparingEdit || timelineEdit ||
        (phase === "analysis" ? agentAnalysis : (phase === "prepare" || inPool) && agentImport)
    required property string taskLabel
    property string dismissedTask: ""
    onTaskLabelChanged: dismissedTask = ""
    readonly property bool backgroundWait: !!taskLabel && taskLabel !== dismissedTask &&
        !phase && !manualEdit && !backend.playing
    readonly property bool loading: effect.running || waitField.active
    property int completed: 0
    property int total: 0
    property bool skipped: false
    property var batch: []
    property int pageStart: 0
    property int pageEnd: 0
    property var oldAssets: new Set()
    property string importName: ""
    property var deferred: []
    property var liveStep: null
    property bool registering: false
    property var registered: new Map()
    property int failedItems: 0
    property var pending: new Map()
    property int revision: 0
    readonly property bool manualEdit: timeline.assetGesture || timeline.clipCaptured || !!timeline.pendingClipEdit
    onManualEditChanged: if (manualEdit && (phase || reads.calls)) skip()
    readonly property bool inPool: phase === "pool"
    onInPoolChanged: backend.agentPoolBusy(inPool)
    onCompletedChanged: if (inPool) backend.agentPoolCompleted(completed)
    readonly property int expected: inPool && registering && batch.length && batch[0].discovered
        ? Math.max(total, batch[0].discovered - failedItems) : total
    readonly property string count: expected > 0 ? completed + " / " + expected : ""
    // Don't put reads on the edit queue. A read may start while a clip is still
    // landing, and its completion must never acknowledge or interrupt the edit.
    QtObject {
        id: reads
        property int calls: 0
        property string source: ""
        property string label: ""
        property string target: ""
        property string result: ""
        property string previous: ""
        readonly property string action: result ? label : qsTr("正在") + label
        readonly property string ordinal: qsTr("第 %1 次").arg(calls)
        function reset() {
            readHold.stop()
            calls = 0
            previous = ""
        }
    }
    Timer { id: readHold; interval: 1600; onTriggered: reads.reset() }
    readonly property bool reading: reads.calls > 0 && (!phase || preparingEdit) && !backgroundWait
    readonly property string readSummary: !reads.calls ? "" :
        [reads.source, reads.action, reads.target, reads.result, reads.ordinal].filter(Boolean).join(" · ")
    readonly property string displayPhase: reading ? "read" : phase
    readonly property string summary: reading || (reads.calls && !reads.result) ? readSummary :
        phase ? stage + "  " + count : backgroundWait ? taskLabel : ""
    readonly property bool presenting: (phase !== "" && !skipped) || backgroundWait || reading
    readonly property string operation: reading ? qsTr("智能体 · %1").arg(reads.source) :
        backgroundWait ? qsTr("处理中") : backend.preparingTrailer ? qsTr("粗剪") : inPool ? "媒体池" : timelineEdit ? "时间线" :
        phase === "analysis" ? "素材分析" : preparingEdit ? qsTr("智能体") : "导入素材"
    onPhaseChanged: if (phase && !preparingEdit && reads.calls && reads.result) reads.reset()

    // Short edits can finish between two frames. Hold only the display, never the
    // transaction or a run's acknowledgement. A live tool keeps the field up longer.
    property bool timelineBusy: false
    Timer {
        id: timelineHold
        interval: 700
        onTriggered: if (!root.timelineBusy && root.phase === "timeline") root.clear()
    }
    function showTimeline() {
        if (manualEdit || backend.playing || !backend.agentWatching ||
            (phase && phase !== "timeline" && !preparingEdit)) return
        endPlanning()
        skipped = false
        phase = "timeline"
        stage = qsTr("智能体正在剪辑时间线")
        if (!effect.running) effect.prepare(0)
        timelineHold.restart()
    }

    function showPlanning() {
        if (!planningRun || phase || skipped || manualEdit || !backend.agentWatching || backend.playing) return
        stage = qsTr("正在准备剪辑")
        phase = "planning"
        effect.prepare(0)
    }
    function endPlanning() {
        planningRun = ""
        planTimeout.stop()
        if (phase === "planning") clear()
    }

    function waiting(area, id) {
        const changed = revision
        if (!presenting) return false
        if (area === "pool" && phase === "prepare") return !oldAssets.has(id)
        return pending.has(area + "/" + id)
    }
    function clear() {
        timelineHold.stop()
        effect.stop()
        phase = ""
        completed = total = 0
        batch = []
        registering = false
        registered = new Map()
        failedItems = 0
        liveStep = null
        oldAssets = new Set()
        importName = ""
        pending = new Map()
        deferred = []
        ++revision
    }
    function skip() {
        reads.reset()
        if (backgroundWait) {
            dismissedTask = taskLabel
            return
        }
        endPlanning()
        timelineBusy = false
        if (inPool) bin.stopFollowing()
        const muted = registering || phase === "prepare" || phase === "analysis"
        const step = liveStep
        clear()
        skipped = muted
        if (step) backend.agentLanded(step.runId, step.eventSeq, step.index || 0)
    }
    function start(entries, area) {
        phase = area
        stage = area === "pool" ? poolStage() : qsTr("正在放入时间线")
        completed = 0
        total = entries.length
        batch = entries
        for (const item of entries) pending.set(area + "/" + item.id, true)
        ++revision
        playPage(0)
    }
    function playPage(first) {
        pageStart = first
        pageEnd = batch.length
        if (inPool) {
            const page = Math.floor(batch[first].binIndex / 60)
            for (let i = first+1; i < batch.length; ++i) {
                if (Math.floor(batch[i].binIndex / 60) !== page) { pageEnd=i; break }
            }
            // Keep the previous page visible until the next page's first
            // item arrives. The streaming importer can also extend a page.
            if (!first) bin.refreshHits(page)
        }
        effect.play(batch.slice(first,pageEnd),batch.length)
    }
    function advance() {
        const next = deferred
        const step = liveStep
        clear()
        if (next.length) {
            liveStep = step
            start(next, "cut")
        }
        else if (analysis) {
            phase = "analysis"
            stage = analysis
            effect.prepare(0)
        } else if (timelineBusy) showTimeline()
        else showPlanning()
    }

    function poolStage() {
        return failedItems ? qsTr("正在送入媒体池 · 已跳过 %1 项无法读取的素材").arg(failedItems) : qsTr("正在送入媒体池")
    }
    function registeredItem(item) {
        if (skipped || manualEdit || (agentImport && !backend.agentWatching) || (!inPool && phase !== "prepare") || registered.has(item.id)) return
        registering = true
        registered.set(item.id, item)
        if (!inPool) {
            start([item], "pool")
            return
        }
        pending.set("pool/" + item.id, true)
        batch.push(item)
        total = batch.length
        ++revision
        if (!effect.running) playPage(completed)
    }

    // A registered run is consumed from its receipt only. A snapshot may
    // already be several revisions newer when a queued step is presented.
    function presentStep(step) {
        if (!step || !step.phase || step.locateOnly) {
            if (liveStep) clear()
            return
        }
        if (step.phase === "ready" && backend.agentVisualRun && backend.agentRunActive && backend.agentWatching) {
            planningRun = step.runId
            planTimeout.restart()
            if (phase === "handoff") phase = "planning"
            showPlanning()
        } else if (step.phase !== "ready") {
            endPlanning()
            if (phase === "handoff") clear()
        }
        if (!backend.agentVisualRun) return
        if (step.phase === "preview") showTimeline()
        if (step.phase !== "committed") return
        presentChanges(step.changes, step)
    }

    function presentChanges(changes, step) {
        const entries = []
        const seq = timeline.seq || {}
        const tracks = (seq.videoTracks || []).concat(seq.audioTracks || [])
        const seen = new Set()
        if (!skipped && !manualEdit && backend.agentWatching && !backend.playing) {
            for (const change of changes || []) {
                const span = change.after
                if (!span) continue
                if (change.object === "captions" || change.trackId === "captions") {
                    const cues = seq.captions || []
                    const index = cues.findIndex((c,i) => c.begin === span.begin && c.end === span.end && !seen.has("cue:" + i))
                    if (index < 0) continue
                    seen.add("cue:" + index)
                    entries.push({id:"cue:" + index, order:change.order, index, kind:"caption", begin:span.begin, end:span.end, label:cues[index].text})
                    continue
                }
                if (change.op !== "insertClip" && change.op !== "replaceClip") continue
                const track = tracks.find(t => t.trackId === change.trackId)
                const clip = track && (track.clips || []).find(c => c.clipId === change.clipId)
                const asset = change.assetVersionId || (clip && clip.assetVersionId)
                if (!asset) continue
                entries.push({id:"clip:" + change.clipId, order:change.order, trackId:change.trackId,
                    kind:track && track.kind === "audio" ? "audio" : "video",
                    begin:span.begin, end:span.end, thumbUrl:backend.existingThumbUrl(asset),
                    label:backend.assetDisplayName(asset)})
            }
        }
        if (!entries.length) {
            if (step) {
                // Moves, trims, gain changes and removals have no arriving card.
                if (!skipped) showTimeline()
                backend.agentLanded(step.runId, step.eventSeq, step.index || 0)
            }
            return
        }
        if (!step && phase === "cut") {
            deferred = deferred.concat(entries)
            return
        }
        liveStep = step
        if (inPool || phase === "prepare") deferred = deferred.concat(entries)
        else start(entries, "cut")
    }

    // A sequence refresh has no actor identity. Only an agent receipt may
    // schedule a flight, including after a manual undo or a project switch.
    property string projectPath: backend.projectPath
    onProjectPathChanged: {
        reads.reset()
        if (bin) bin.stopFollowing()
        analysis = ""
        timelineBusy = false
        if (phase !== "prepare") clear()
    }
    Connections {
        target: backend
        function onPlayingChanged() {
            if (backend.playing) reads.reset()
            if (backend.playing && (root.preparingEdit || root.timelineEdit || backend.activeMonitor === "source") && root.presenting) root.skip()
        }
        function onAgentReadActivity(source, label, target, started, outcome) {
            if (!backend.agentWatching || backend.playing || root.manualEdit) return
            if (started) {
                if (reads.calls && (source !== reads.source || label !== reads.label || target !== reads.target))
                    reads.previous = [reads.source, reads.label, reads.target].filter(Boolean).join(" · ")
                ++reads.calls
            } else if (!reads.calls) return // skipped or taken over
            readHold.stop()
            reads.source = source
            reads.label = label
            reads.target = target
            reads.result = outcome === "done" ? qsTr("已完成") : outcome === "failed" ? qsTr("未完成") :
                outcome === "interrupted" ? qsTr("已中断") : ""
            if (reads.result) readHold.restart()
        }
        function onAgentTimelineActivity(active) {
            root.timelineBusy = active && backend.agentWatching && !backend.playing && !root.manualEdit
            if (root.timelineBusy) root.showTimeline()
            else if (root.phase === "timeline" && !timelineHold.running) root.clear()
        }
        function onAgentTimelineCommitted(changes) {
            // Once skipped or taken over, a late receipt must not restart the animation.
            if (root.timelineBusy && !root.liveStep && (root.timelineEdit || root.inPool || root.phase === "prepare"))
                root.presentChanges(changes, null)
        }
        function onAgentPresentationChanged() { root.presentStep(backend.agentStep) }
        function onAgentRunChanged() {
            if (!backend.agentWatching) reads.reset()
            if (root.planningRun && (!backend.agentRunActive || !backend.agentWatching ||
                                     backend.agentRunId !== root.planningRun)) root.endPlanning()
            if (!backend.agentWatching && root.followingAgent && root.presenting) root.skip()
        }
        function onAgentFollowLiveChanged() {
            if (!backend.agentFollowLive) reads.reset()
            if (!backend.agentFollowLive && root.followingAgent) root.skip()
        }
        property int generation: 0
        function onAgentPreparing(active) {
            const token = ++generation
            if (!active) {
                // Let a synchronous scan take over the already spinning field.
                Qt.callLater(() => { if (token === generation && root.phase === "handoff") root.clear() })
            } else if (backend.agentWatching && !root.manualEdit && !backend.playing && !root.phase) {
                root.skipped = false
                root.phase = "handoff"
                root.stage = qsTr("正在准备剪辑")
                effect.prepare(0)
            }
        }
        function onImportFlowStarted(message,byAgent) {
            if (root.manualEdit || backend.playing || (byAgent && !backend.agentWatching)) return
            root.agentImport = byAgent
            if (root.phase !== "prepare") {
                if (root.phase !== "handoff") root.clear()
                root.oldAssets = new Set(root.bin.hits.map(row=>row.assetVersionId))
                root.skipped = false
            }
            root.importName = message
            root.phase = "prepare"
            root.stage = message
            if (!root.skipped && !effect.running) effect.prepare(0)
        }
        function onSyncProgressChanged() {
            if (root.phase === "prepare" && backend.syncProgress) root.stage = backend.syncProgress
        }
        function onImportRegistered(item) { root.registeredItem(item) }
        function onImportSkipped(index, reason) {
            ++root.failedItems
            root.stage = root.inPool ? root.poolStage() : reason + qsTr(" · 已跳过 %1 项").arg(root.failedItems)
        }
        function onThumbReady(id,url) {
            const item = root.registered.get(id)
            if (!item || !url) return
            item.thumbUrl = url
            effect.updateThumb(id,url)
        }
        function onImportRowsFinished(cancelled) {
            root.registering = false
            root.skipped = false
            if (cancelled) root.clear()
            else if (!effect.running || root.phase === "prepare") root.advance()
        }
        function onImportThumbsPrepared(items) {
            // Empty replies also close canvas imports that were declined
            // before registration. Nonempty completions never replay items.
            if (!items.length && root.phase === "prepare") root.advance()
        }
        function onAgentAnalysisProgress(message, done, size, byAgent) {
            if (message && ((byAgent && !backend.agentWatching) || root.manualEdit || backend.playing)) return
            // A skipped import must not mute the next independent analysis.
            // Keep skip in effect for subsequent updates of the same analysis.
            if (message && !root.analysis && !root.phase) root.skipped = false
            root.agentAnalysis = byAgent
            root.analysis = message
            if (root.phase && root.phase !== "analysis" && !root.preparingEdit) return
            if (!message) {
                root.skipped = false
                root.clear()
                root.showPlanning()
                return
            }
            if (!root.skipped && !effect.running) effect.prepare(size)
            root.phase = "analysis"
            root.stage = message
            root.total = size
            root.completed = done
        }
    }

    // A long-running task or a gap between two registered files has
    // no cards to animate. Keep its spinner independent of flight receipts.
    Loader {
        id: waitField
        anchors.fill: parent
        active: (root.reading && !root.phase) || root.backgroundWait ||
                (root.inPool && root.registering && !effect.running && !root.manualEdit)
        sourceComponent: MdMotionFlow {
            sourceItem: root.sourceScreen
            targetFor: () => Qt.rect(0,0,0,0)
            Component.onCompleted: prepare(0)
        }
    }

    MdMotionFlow {
        id: effect
        poolImport: root.inPool
        anchors.fill: parent
        sourceItem: root.sourceScreen
        targetFor: function(index) {
            const item = root.batch[root.pageStart + index]
            if (!item) return Qt.rect(0,0,0,0)
            return root.inPool ? root.bin.targetRect(item, effect) : root.timeline.flowRect(item, effect, false)
        }
        onLaunching: index => {
            if (root.inPool) return
            const item = root.batch[root.pageStart + index]
            root.stage = "正在放入" + ({video:"视频",audio:"音频",caption:"字幕"})[item.kind]
            root.timeline.flowRect(item, effect, true)
        }
        onApproaching: index => {
            if (root.inPool) root.bin.followImport(root.batch[root.pageStart + index], false)
        }
        onLanded: index => {
            const item = root.batch[root.pageStart + index]
            root.pending.delete(root.phase + "/" + item.id)
            ++root.revision
            if (root.inPool) root.bin.followImport(item, true)
            ++root.completed
            const step = root.liveStep
            if (step && root.phase === "cut")
                backend.agentSubstep(step.runId, step.eventSeq, root.completed, root.total,
                    root.batch[root.pageStart + index].order)
        }
        onFinished: {
            if (root.pageEnd < root.batch.length && root.completed === root.pageEnd)
                root.playPage(root.pageEnd)
            else if (!root.inPool || !root.registering) {
                const step = root.phase === "cut" ? root.liveStep : null
                root.advance()
                if (step) backend.agentLanded(step.runId, step.eventSeq, step.index || 0)
            }
        }
    }

    // Keep the program frame visible while the source monitor shows the star field.
    Rectangle {
        parent: root.progressScreen
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
        height: Math.min(parent.height, 40)
        visible: root.presenting && root.timelineEdit
        z: 50
        color: backend.displaySkin.bgRaised
        clip: true
        RowLayout {
            anchors { fill: parent; leftMargin: 10; rightMargin: 8 }
            Text {
                Layout.fillWidth: true
                text: root.stage
                elide: Text.ElideRight
                color: backend.displaySkin.text
                font.pixelSize: 13
            }
            Text { text: root.count; visible: !!text; color: backend.displaySkin.textMuted; font.pixelSize: 12 }
            MdButton { text: qsTr("跳过动画"); pixelSize: 12; onClicked: root.skip() }
        }
        Rectangle {
            height: 2
            color: backend.displaySkin.accentFill
            width: parent.width * (root.total ? root.completed / root.total : .24)
            x: root.total ? 0 : (parent.width - width) * sweep.value
        }
    }

    Rectangle {
        id: panel
        parent: root.progressScreen
        anchors.fill: parent
        visible: root.presenting && !root.timelineEdit
        z: 50
        color: backend.displaySkin.mediaMatte
        ColumnLayout {
            anchors.centerIn: parent
            width: Math.max(0, parent.width - Math.min(68, parent.width * .14))
            spacing: Math.max(3, Math.min(15, (parent.height - 110) / 4))
            RowLayout {
                visible: panel.height > 130
                Layout.fillWidth: true
                Text { text: root.operation; font.pixelSize: 13; color: backend.displaySkin.accentInk }
                Text {
                    text: backend.projectName
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignRight
                    elide: Text.ElideMiddle
                    textFormat: Text.PlainText
                    font.pixelSize: 12
                    color: backend.displaySkin.textMuted
                }
            }
            Text {
                text: root.reading ? (panel.height > 130 ? "" : reads.source + " · ") + reads.action +
                    (panel.height > 170 || !reads.target ? "" : " · " + reads.target) :
                    root.backgroundWait ? root.taskLabel : root.stage
                textFormat: Text.PlainText
                color: backend.displaySkin.text
                Layout.fillWidth: true
                font.pixelSize: panel.width > 320 && panel.height > 150 ? 20 : 15
                font.weight: Font.DemiBold
                wrapMode: Text.WrapAnywhere
                maximumLineCount: panel.height > 130 ? 2 : 1
                elide: Text.ElideRight
            }
            Text {
                Layout.fillWidth: true
                text: root.reading ? reads.target : root.analysis && root.phase !== "analysis" ? root.analysis :
                      root.inPool && root.completed < root.batch.length ? (root.batch[root.completed].label || "") :
                      root.phase === "prepare" && root.importName !== root.stage ? root.importName : ""
                visible: text.length > 0 && panel.height > 170
                color: root.reading ? backend.displaySkin.text : backend.displaySkin.textMuted
                textFormat: Text.PlainText
                font.pixelSize: root.reading ? 15 : 13
                elide: Text.ElideMiddle
            }
            Text {
                Layout.fillWidth: true
                visible: root.reading && !!reads.previous && panel.height > 235
                text: qsTr("上次") + "  " + reads.previous
                color: backend.displaySkin.textMuted
                textFormat: Text.PlainText
                font.pixelSize: 12
                elide: Text.ElideRight
            }
            Rectangle {
                Layout.fillWidth: true
                height: 4
                radius: 2
                clip: true
                color: backend.displaySkin.border
                Rectangle {
                    height: parent.height
                    radius: 2
                    color: backend.displaySkin.accentFill
                    width: root.reading && reads.result ? parent.width :
                        parent.width * (root.expected ? root.completed / root.expected : .24)
                    x: root.total || (root.reading && reads.result) ? 0 : (parent.width - width) * sweep.value
                    QtObject {
                        id: sweep
                        property real value: 0
                        SequentialAnimation on value {
                            running: root.presenting && !root.total && !(root.reading && reads.result)
                            loops: Animation.Infinite
                            NumberAnimation { from: 0; to: 1; duration: 690; easing.type: Easing.InOutSine }
                            NumberAnimation { from: 1; to: 0; duration: 690; easing.type: Easing.InOutSine }
                        }
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Text {
                    text: root.reading ? [reads.ordinal, reads.result].filter(Boolean).join(" · ") : root.count
                    color: backend.displaySkin.text
                    font.pixelSize: 14
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }
                MdButton { objectName: "skipMotion"; visible: !backend.preparingTrailer && root.loading; text: "跳过动画"; pixelSize: 12; onClicked: root.skip() }
            }
        }
    }
}
