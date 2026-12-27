import QtQuick
import QtQuick.Layouts
import Manduo

// Observe committed changes only. No business command depends on a frame, a target or a timer.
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
    property string project: ""
    property var previous: null
    readonly property bool inPool: phase === "pool"
    onInPoolChanged: backend.agentPoolBusy(inPool)
    onCompletedChanged: if (inPool) backend.agentPoolCompleted(completed)
    readonly property int expected: inPool && registering && batch.length && batch[0].discovered
        ? Math.max(total, batch[0].discovered - failedItems) : total
    readonly property string count: expected > 0 ? completed + " / " + expected : ""
    readonly property string summary: phase ? stage + "  " + count : ""
    readonly property bool presenting: phase !== "" && !skipped
    readonly property string operation: backend.preparingTrailer ? qsTr("粗剪") : inPool ? "媒体池" : phase === "cut" ? "时间线" :
        phase === "analysis" ? "素材分析" : preparingEdit ? qsTr("智能体") : "导入素材"

    function showPlanning() {
        if (!planningRun || phase || skipped || !backend.agentWatching || backend.playing) return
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
        endPlanning()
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
            bin.refreshHits(page)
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
        } else showPlanning()
    }

    function poolStage() {
        return failedItems ? qsTr("正在送入媒体池 · 已跳过 %1 项无法读取的素材").arg(failedItems) : qsTr("正在送入媒体池")
    }
    function registeredItem(item) {
        if (skipped || !backend.agentWatching || registered.has(item.id)) return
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
        if (step.phase !== "committed" || !backend.agentVisualRun) return
        const entries = []
        const seq = timeline.seq || {}
        const tracks = (seq.videoTracks || []).concat(seq.audioTracks || [])
        const seen = new Set()
        if (!skipped && backend.agentWatching) {
            for (const change of step.changes || []) {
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
            backend.agentLanded(step.runId, step.eventSeq, step.index || 0)
            return
        }
        liveStep = step
        if (inPool || phase === "prepare") deferred = entries
        else start(entries, "cut")
    }

    // A switch establishes a baseline. Reopening a saved project never replays its old edits.
    function sequenceChanged() {
        const path = backend.projectPath
        const seq = timeline.seq
        const baseline = previous
        previous = seq
        if (path !== project || !baseline) {
            project = path
            oldAssets = new Set()
            analysis = ""
            if (phase !== "prepare") clear()
            return
        }
        if (!path || skipped || backend.agentVisualRun || !backend.agentWatching) return
        const old = new Map(), additions = []
        for (const track of (baseline.videoTracks || []).concat(baseline.audioTracks || []))
            for (const clip of track.clips || []) old.set(clip.clipId, clip.assetVersionId)
        for (const track of (seq.videoTracks || []).concat(seq.audioTracks || [])) {
            for (const clip of track.clips || []) {
                if (old.get(clip.clipId) === clip.assetVersionId) continue
                const kind = track.kind === "audio" ? "audio" : "video"
                additions.push({ id:"clip:" + clip.clipId, trackId:track.trackId, kind,
                    begin:clip.timeline.begin, end:clip.timeline.end,
                    thumbUrl:backend.existingThumbUrl(clip.assetVersionId),
                    label:backend.assetDisplayName(clip.assetVersionId) })
            }
        }
        const cues = new Set((baseline.captions || []).map(c => JSON.stringify([c.language,c.begin,c.end,c.text,c.title])))
        ;(seq.captions || []).forEach((c,i) => {
            if (!cues.has(JSON.stringify([c.language,c.begin,c.end,c.text,c.title])))
                additions.push({ id:"cue:" + i, index:i, kind:"caption", begin:c.begin, end:c.end, label:c.text })
        })
        if (!additions.length) return
        if (phase === "prepare" || batch.length) {
            for (const e of additions) pending.set("cut/" + e.id, true)
            const queued = new Map(deferred.map(e => [e.id, e]))
            for (const entry of additions) queued.set(entry.id, entry)
            deferred = Array.from(queued.values())
            ++revision
        } else start(additions, "cut")
    }
    Connections {
        target: root.timeline
        function onSeqChanged() { root.sequenceChanged() }
    }
    Component.onCompleted: sequenceChanged()
    Connections {
        target: backend
        function onPlayingChanged() {
            if (backend.playing && (root.preparingEdit || backend.activeMonitor === "source") && root.presenting) root.skip()
        }
        function onAgentPresentationChanged() { root.presentStep(backend.agentStep) }
        function onAgentRunChanged() {
            if (root.planningRun && (!backend.agentRunActive || !backend.agentWatching ||
                                     backend.agentRunId !== root.planningRun)) root.endPlanning()
            if (!backend.agentWatching && (root.liveStep || root.inPool)) root.skip()
        }
        function onAgentFollowLiveChanged() {
            if (!backend.agentFollowLive) root.skip()
        }
        property int generation: 0
        function onAgentPreparing(active) {
            const token = ++generation
            if (!active) {
                // Let a synchronous scan take over the already spinning field.
                Qt.callLater(() => { if (token === generation && root.phase === "handoff") root.clear() })
            } else if (backend.agentFollowLive && !backend.playing && !root.phase) {
                root.skipped = false
                root.phase = "handoff"
                root.stage = qsTr("正在准备剪辑")
                effect.prepare(0)
            }
        }
        function onImportFlowStarted(message) {
            if (!backend.agentFollowLive && !backend.preparingTrailer) return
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
        function onAgentAnalysisProgress(message, done, size) {
            if (!backend.agentFollowLive) return
            root.analysis = message
            if (root.phase && root.phase !== "analysis" && !root.preparingEdit) return
            if (!message) {
                root.skipped = false
                root.clear()
                root.showPlanning()
                return
            }
            if (!root.phase) effect.prepare(size)
            root.phase = "analysis"
            root.stage = message
            root.total = size
            root.completed = done
        }
    }

    MdMotionFlow {
        id: effect
        anchors.fill: parent
        sourceItem: root.sourceScreen
        targetFor: function(index) {
            const item = root.batch[root.pageStart + index]
            if (!item) return Qt.rect(0,0,0,0)
            return root.inPool ? root.bin.targetRect(item, effect) : root.timeline.flowRect(item, effect, false)
        }
        onLaunching: index => {
            const item = root.batch[root.pageStart + index]
            if (root.inPool) root.bin.followImport(item)
            else {
                root.stage = "正在放入" + ({video:"视频",audio:"音频",caption:"字幕"})[item.kind]
                root.timeline.flowRect(item, effect, true)
            }
        }
        onLanded: index => {
            root.pending.delete(root.phase + "/" + root.batch[root.pageStart + index].id)
            ++root.completed
            ++root.revision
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

    Rectangle {
        id: panel
        parent: root.progressScreen
        anchors.fill: parent
        visible: root.presenting && !(root.liveStep && root.phase === "cut")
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
                text: root.stage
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
                text: root.analysis && root.phase !== "analysis" ? root.analysis :
                      root.inPool && root.completed < root.batch.length ? (root.batch[root.completed].label || "") :
                      root.phase === "prepare" && root.importName !== root.stage ? root.importName : ""
                visible: text.length > 0 && panel.height > 170
                color: backend.displaySkin.textMuted
                textFormat: Text.PlainText
                font.pixelSize: 13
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
                    width: parent.width * (root.expected ? root.completed / root.expected : .24)
                    x: root.total ? 0 : (parent.width - width) * sweep.value
                    QtObject {
                        id: sweep
                        property real value: 0
                        SequentialAnimation on value {
                            running: panel.visible && !root.total
                            loops: Animation.Infinite
                            NumberAnimation { from: 0; to: 1; duration: 690; easing.type: Easing.InOutSine }
                            NumberAnimation { from: 1; to: 0; duration: 690; easing.type: Easing.InOutSine }
                        }
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Text { text: root.count; color: backend.displaySkin.text; font.pixelSize: 14; Layout.fillWidth: true }
                MdButton { objectName: "skipMotion"; visible: !backend.preparingTrailer; text: "跳过动画"; pixelSize: 12; onClicked: root.skip() }
            }
        }
    }
}
