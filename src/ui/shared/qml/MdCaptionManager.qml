import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import Manduo

// R3 / D10 / S5 / S9 / S10: Single persistent real-time subtitle manager page.
// Reparented seamlessly between the left Bin/Subtitle tab slot and the frameless
// tool Window (captionManagerWin). Zero extra "Apply" step — live preview +
// 300ms debounced serial commit with IME preedit guard.
Item {
    id: mgr
    objectName: "captionManager"
    signal openRecognizeRequested()
    signal closeRequested()
    signal popoutRequested(bool detached)
    signal styleScopeChangedByUser(string scope)

    property bool detached: false
    property bool showEmbeddedHeader: true
    property bool fullTextMode: false
    property bool precisionExpanded: true
    property bool toolsExpanded: false
    property bool batchMode: false
    property string styleScope: "track" // "track" | "single" | "selected"
    property string langFilter: ""      // empty = all
    property string findText: ""
    property string replaceText: ""
    property int findCursor: -1
    property string notice: ""
    property bool errorState: false
    property var rows: []
    property int baseRevision: -1
    property string ownerPath: ""
    property string ownerSequence: ""
    property var presets: []
    property string fontSearch: ""
    property bool fontPopupOpen: false
    property bool pendingFlush: false
    onPendingFlushChanged: if (typeof backend !== "undefined" && backend) backend.setPendingCaptionEditFlag(pendingFlush)
    property string pendingCueId: ""
    property string pendingText: ""
    property int lastDeleteAt: 0
    property bool _syncingEditor: false
    property string _lastActiveCueId: ""
    property int gestureGen: 0

    readonly property var skin: backend.displaySkin
    readonly property color ink: skin.text
    readonly property string activeId: backend.activeCaptionId
    readonly property var selectedIds: Array.from(backend.selectedCaptionIds || [])
    readonly property var activeCue: rows.find(c => c.id === activeId) || null
    readonly property var visibleRows: {
        let out = rows.slice()
        if (langFilter.trim().length > 0) {
            out = out.filter(c => !isSubtitle(c) || c.language === langFilter.trim())
        }
        return out
    }
    function languageLabel(code) {
        const c = String(code || "").trim().toLowerCase()
        if (!c) return "全部"
        if (c === "zh" || c === "zh-cn" || c === "zh-hans") return "中文"
        if (c === "zh-tw" || c === "zh-hant") return "繁体中文"
        if (c === "en") return "英文"
        if (c === "ja") return "日文"
        if (c === "ko") return "韩文"
        if (c === "yue") return "粤语"
        return String(code || "").trim()
    }
    function languageFilterOptions() {
        const out = ["", "zh", "en"]
        for (const row of rows) {
            const code = String(row.language || "").trim()
            if (code && out.indexOf(code) < 0) out.push(code)
        }
        const cur = String(langFilter || "").trim()
        if (cur && out.indexOf(cur) < 0) out.push(cur)
        return out
    }
    readonly property var filteredFonts: {
        const all = backend.systemFontFamilies || []
        const q = fontSearch.trim().toLowerCase()
        const list = q ? all.filter(f => f.toLowerCase().indexOf(q) >= 0) : all
        return list.slice(0, 400)
    }
    readonly property int matchStatsCount: {
        if (!findText) return 0
        let total = 0
        for (const c of scopedBatchRows()) {
            total += (c.text || "").split(findText).length - 1
        }
        return total
    }
    readonly property int matchStatsCues: {
        if (!findText) return 0
        let n = 0
        for (const c of scopedBatchRows()) {
            if ((c.text || "").indexOf(findText) >= 0) ++n
        }
        return n
    }

    function isSubtitle(c) { return c && !c.title && (!c.role || c.role === "subtitle") }
    function sameTrack(a, b) {
        return a && b && isSubtitle(a) && isSubtitle(b) &&
               a.language === b.language && (a.layer || 0) === (b.layer || 0)
    }
    function trackAffectedCount(c) {
        if (!c) return 0
        if (styleScope === "single" || !isSubtitle(c)) return 1
        if (styleScope === "selected") return Math.max(1, selectedIds.length)
        return rows.filter(r => sameTrack(r, c)).length
    }
    function scopedBatchRows() {
        if (selectedIds.length > 0) {
            const set = new Set(selectedIds)
            return rows.filter(c => set.has(c.id))
        }
        if (activeCue && isSubtitle(activeCue)) return rows.filter(c => sameTrack(c, activeCue))
        return visibleRows.filter(c => isSubtitle(c))
    }

    function loadPresets() {
        try { presets = JSON.parse(backend.layoutValue("captionPresets", "[]")) }
        catch (e) { presets = [] }
    }

    function syncFromBackend(force) {
        if (pendingFlush && !force) return
        if (errorState && !force) return
        const nextPath = backend.projectPath || ""
        const nextSeq = backend.currentSequenceId || ""
        const changedProject = ownerPath && nextPath !== ownerPath
        if (changedProject && pendingFlush) {
            // Preserve unsaved input on error/switch so user can copy or retry.
            notice = "工程已切换，当前未提交内容已保留"
            errorState = true
            return
        }
        ownerPath = nextPath
        ownerSequence = nextSeq
        baseRevision = backend.revision
        try {
            rows = JSON.parse(backend.captionData() || "[]")
        } catch (e) {
            rows = []
        }
        errorState = false
        _syncingEditor = true
        if (activeCue && !bodyEdit.inputMethodComposing && !bodyEdit.activeFocus) {
            bodyEdit.text = activeCue.text || ""
        }
        _syncingEditor = false
    }

    function openCue(cueId, focusBody) {
        loadPresets()
        syncFromBackend(false)
        if (cueId && rows.some(c => c.id === cueId)) {
            selectSingle(cueId)
        }
        precisionExpanded = true
        if (focusBody) {
            bodyEdit.forceActiveFocus()
            bodyEdit.selectAll()
        }
    }

    function selectSingle(cueId, additive, range) {
        flushPending()
        if (!cueId) return
        const cue = rows.find(c => c.id === cueId)
        if (!cue) return
        let nextIds = [cueId]
        if (additive) {
            nextIds = selectedIds.includes(cueId)
                ? selectedIds.filter(id => id !== cueId)
                : selectedIds.concat([cueId])
        } else if (range && activeId) {
            const list = visibleRows
            const a = list.findIndex(c => c.id === activeId)
            const b = list.findIndex(c => c.id === cueId)
            if (a >= 0 && b >= 0) {
                const lo = Math.min(a, b), hi = Math.max(a, b)
                nextIds = list.slice(lo, hi + 1).map(c => c.id)
            }
        }
        // Reset style scope to whole subtitle track ONLY when actually switching to a different cue (S9 / D16).
        if (!additive && !range && cueId !== _lastActiveCueId) {
            styleScope = isSubtitle(cue) ? "track" : "single"
            _lastActiveCueId = cueId
            backend.setCaptionStyleScope(styleScope)
        }
        backend.selectCaptions(nextIds, cueId, baseRevision, ownerSequence)
        if (backend.playhead < cue.begin || backend.playhead >= cue.end) {
            backend.setPlayhead(cue.begin)
        }
        _syncingEditor = true
        bodyEdit.text = cue.text || ""
        _syncingEditor = false
    }

    function deleteSingleCard(cueId) {
        const now = Date.now()
        if (now - lastDeleteAt < 180) return // prevent rapid click-through onto shifted card
        lastDeleteAt = now
        flushPending()
        if (!cueId) return
        if (!backend.deleteCaptions([cueId], baseRevision, ownerSequence)) {
            notice = backend.statusText
            errorState = true
        } else {
            notice = "已删除该条字幕"
            syncFromBackend(true)
        }
    }

    function scheduleTextCommit(cueId, text) {
        pendingCueId = cueId
        pendingText = text
        pendingFlush = true
        // Immediate live preview on monitor while typing.
        const temp = rows.map(c => c.id === cueId ? Object.assign({}, c, {text: text}) : c)
        rows = temp
        backend.setCaptionPreview(JSON.stringify(temp), ++gestureGen)
        debounceTimer.restart()
    }

    function flushPending() {
        debounceTimer.stop()
        if (typeof Qt !== "undefined" && Qt.inputMethod) Qt.inputMethod.commit()
        if (!pendingFlush || !pendingCueId) return true
        const id = pendingCueId
        const text = pendingText
        pendingFlush = false
        pendingCueId = ""
        if (!text.trim()) {
            notice = "正文不能为空；如需移除请点击卡片右上 ×"
            errorState = true
            pendingCueId = id
            pendingText = text
            pendingFlush = true
            backend.clearCaptionPreview()
            return false
        }
        const next = rows.map(c => c.id === id ? Object.assign({}, c, {text: text}) : c)
        if (backend.saveCaptions(JSON.stringify(next), baseRevision, ownerSequence)) {
            notice = ""
            errorState = false
            syncFromBackend(true)
            return true
        } else {
            notice = backend.statusText || "写入失败，已保留本地输入"
            errorState = true
            pendingCueId = id
            pendingText = text
            pendingFlush = true
            return false
        }
    }

    function discardPendingIfUnrecoverable() {
        debounceTimer.stop()
        pendingFlush = false
        pendingCueId = ""
        pendingText = ""
        errorState = false
        backend.clearCaptionPreview()
    }

    function commitRowsImmediate(nextRows, label) {
        flushPending()
        if (backend.saveCaptions(JSON.stringify(nextRows), baseRevision, ownerSequence)) {
            notice = label || ""
            errorState = false
            syncFromBackend(true)
            return true
        }
        notice = backend.statusText || "写入失败，请刷新后重试"
        errorState = true
        return false
    }

    // Inline scrubbable numeric input: drag horizontally to adjust with live preview, or click to type.
    component ScrubNumber: Item {
        id: sn
        property int value: 0
        property int minValue: 0
        property int maxValue: 100
        property real dragScale: 0.45
        property string suffix: ""
        property bool enabled: true
        property bool dragging: false
        property bool editing: false
        property int startVal: 0
        property int liveVal: 0
        property real startGlobalX: 0

        signal previewed(int nextVal)
        signal committed(int nextVal)
        signal canceled()

        implicitWidth: 50
        implicitHeight: 26
        opacity: enabled ? 1 : 0.45

        function clampVal(v) { return Math.max(minValue, Math.min(maxValue, Math.round(v))) }

        Rectangle {
            anchors.fill: parent
            radius: 4
            color: mgr.skin.bgSunken
            border.width: 1
            border.color: (sn.dragging || sn.editing) ? mgr.skin.accentInk : mgr.skin.border
        }

        Text {
            anchors.fill: parent
            visible: !sn.editing
            text: String(sn.dragging ? sn.liveVal : sn.value) + sn.suffix
            color: mgr.ink
            font.pixelSize: 12
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }

        MouseArea {
            anchors.fill: parent
            visible: !sn.editing
            enabled: sn.enabled
            hoverEnabled: true
            preventStealing: true
            cursorShape: Qt.SizeHorCursor
            onPressed: mouse => {
                sn.startVal = sn.value
                sn.liveVal = sn.value
                sn.startGlobalX = mapToItem(null, mouse.x, mouse.y).x
                sn.dragging = false
                if (typeof backend !== "undefined" && backend) backend.prepareCaptionPreviewBase()
            }
            onPositionChanged: mouse => {
                if (!pressed) return
                const dx = mapToItem(null, mouse.x, mouse.y).x - sn.startGlobalX
                if (!sn.dragging && Math.abs(dx) < 3) return
                sn.dragging = true
                const next = sn.clampVal(sn.startVal + dx * sn.dragScale)
                if (next !== sn.liveVal) {
                    sn.liveVal = next
                    sn.previewed(next)
                }
            }
            onReleased: {
                if (sn.dragging) {
                    const finalV = sn.liveVal
                    const changed = (finalV !== sn.startVal)
                    sn.dragging = false
                    if (changed) sn.committed(finalV)
                    else sn.canceled()
                } else {
                    sn.editing = true
                    editInput.text = String(sn.value)
                    editInput.forceActiveFocus()
                    editInput.selectAll()
                }
            }
            onCanceled: {
                if (sn.dragging) {
                    sn.dragging = false
                    sn.canceled()
                }
            }
        }

        TextInput {
            id: editInput
            anchors.fill: parent
            anchors.leftMargin: 4
            anchors.rightMargin: 4
            visible: sn.editing
            color: mgr.ink
            font.pixelSize: 12
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            selectByMouse: true
            validator: IntValidator { bottom: sn.minValue; top: sn.maxValue }
            function finishEdit(accept) {
                if (!sn.editing) return
                sn.editing = false
                if (accept && acceptableInput) {
                    const next = sn.clampVal(Number(text))
                    if (next !== sn.value) sn.committed(next)
                }
            }
            onAccepted: finishEdit(true)
            onActiveFocusChanged: if (!activeFocus) finishEdit(true)
            Keys.onEscapePressed: finishEdit(false)
        }
    }

    function bgColorAlphaPercent(hex) {
        const s = String(hex || "#A2000000")
        if (s.length === 9 && s[0] === "#") {
            const a = parseInt(s.slice(1, 3), 16)
            if (!isNaN(a)) return Math.round((a / 255) * 100)
        }
        return 100
    }
    function bgColorRgb(hex) {
        const s = String(hex || "#A2000000")
        if (s.length === 9 && s[0] === "#") return ("#" + s.slice(3)).toUpperCase()
        if (s.length === 7 && s[0] === "#") return s.toUpperCase()
        return "#000000"
    }
    function composeBgColor(rgbHex, alphaPct) {
        const a = Math.max(0, Math.min(100, Math.round(alphaPct)))
        const byteVal = Math.max(0, Math.min(255, Math.round(a * 2.55)))
        const aa = byteVal.toString(16).padStart(2, "0").toUpperCase()
        const rgb = bgColorRgb(rgbHex).slice(1)
        return "#" + aa + rgb
    }
    function activeStyleTargetIds() {
        if (!activeCue) return []
        return backend.resolveStyleTargetIds(styleScope, activeCue.id, selectedIds)
    }

    function patchStyleField(field, value) {
        if (!activeCue) return
        flushPending()
        const err = backend.applySingleStyleField(styleScope, activeCue.id, selectedIds, field, value, baseRevision, ownerSequence)
        if (err) {
            notice = err
            errorState = true
        } else {
            notice = ""
            syncFromBackend(true)
        }
    }

    function appendCue(role) {
        flushPending()
        const title = role !== "subtitle"
        const lower = role === "name"
        const marked = backend.programOut > backend.programIn
        const f = marked ? backend.programIn : backend.playhead
        const seqObj = JSON.parse(backend.sequenceJson || "{}")
        const rate = seqObj.frameRate || {num: 25, den: 1}
        const newId = backend.allocateCaptionId("cue")
        const cue = {
            id: newId,
            begin: f,
            end: marked ? backend.programOut : f + Math.round(2 * rate.num / rate.den),
            language: langFilter.trim() || "zh",
            text: lower ? "人名" : role === "text" ? "文字" : title ? "标题" : "字幕",
            title: title,
            role: role,
            background: lower || !title,
            layer: title ? 1 : 0,
            align: lower ? "left" : "center",
            color: "#FFFFFF",
            outlineColor: "#000000",
            backgroundColor: "#A2000000",
            backgroundRadius: 0,
            size: role === "title" ? 80 : 52,
            spacing: 0,
            outline: 2,
            x: lower ? 8 : 50,
            y: lower ? 76 : title ? 50 : 88,
            font: "",
            visible: true,
            binding: "timeline",
            clipId: ""
        }
        if (commitRowsImmediate(rows.concat([cue]), "已新建")) {
            selectSingle(newId)
            bodyEdit.forceActiveFocus()
            bodyEdit.selectAll()
        }
    }

    function splitAtCursor() {
        if (!activeCue) return
        flushPending()
        const pos = bodyEdit.cursorPosition
        const res = backend.splitCaptionAtText(activeCue.id, pos, backend.playhead, baseRevision, ownerSequence)
        if (!res.ok) {
            notice = res.message || "无法拆分"
            return
        }
        notice = "已拆分"
        syncFromBackend(true)
        if (res.rightId) selectSingle(res.rightId)
    }

    function mergeGroup(targetIds, keepNewline) {
        flushPending()
        const list = rows.filter(c => targetIds.includes(c.id)).sort((a, b) => a.begin - b.begin)
        if (list.length < 2) { notice = "请至少选择两条可合并的字幕"; return }
        const first = list[0]
        for (let i = 1; i < list.length; ++i) {
            const c = list[i]
            if (c.language !== first.language || (c.layer || 0) !== (first.layer || 0) ||
                c.visible !== first.visible || (c.role || "subtitle") !== (first.role || "subtitle") ||
                (c.binding || "timeline") !== (first.binding || "timeline") ||
                (c.clipId || "") !== (first.clipId || "")) {
                notice = "语言、图层、可见性、角色或绑定不一致，未执行合并"
                return
            }
        }
        // Check adjacency on full track order (do not jump over hidden unselected cues).
        const trackAll = rows.filter(c => sameTrack(c, first)).sort((a, b) => a.begin - b.begin)
        const idSet = new Set(targetIds)
        const firstIdx = trackAll.findIndex(c => c.id === first.id)
        const lastIdx = trackAll.findIndex(c => c.id === list[list.length - 1].id)
        for (let i = firstIdx; i <= lastIdx; ++i) {
            if (!idSet.has(trackAll[i].id)) {
                notice = "所选条目间存在未选字幕（含隐藏项），未执行合并"
                return
            }
        }
        const merged = Object.assign({}, first, {
            begin: Math.min(...list.map(c => c.begin)),
            end: Math.max(...list.map(c => c.end)),
            text: list.map(c => c.text).join(keepNewline ? "\n" : "")
        })
        const dropSet = new Set(list.slice(1).map(c => c.id))
        const next = rows.filter(c => !dropSet.has(c.id)).map(c => c.id === first.id ? merged : c)
        if (commitRowsImmediate(next, "已合并 " + list.length + " 条")) {
            selectSingle(first.id)
        }
    }

    function mergeAdjacent(offset) {
        if (!activeCue) return
        const trackAll = rows.filter(c => sameTrack(c, activeCue)).sort((a, b) => a.begin - b.begin)
        const idx = trackAll.findIndex(c => c.id === activeCue.id)
        const other = trackAll[idx + offset]
        if (!other) { notice = offset < 0 ? "没有上一句" : "没有下一句"; return }
        mergeGroup([activeCue.id, other.id], true)
    }

    function mergeAllTrack() {
        const target = activeCue || visibleRows.find(c => isSubtitle(c))
        if (!target) return
        const ids = rows.filter(c => sameTrack(c, target)).map(c => c.id)
        mergeGroup(ids, true)
    }

    function mergeShortTrack() {
        const target = activeCue || visibleRows.find(c => isSubtitle(c))
        if (!target) return
        flushPending()
        const minC = Number(backend.layoutValue("subtitleMinChars", 6))
        const maxC = Number(backend.layoutValue("subtitleMaxChars", 16))
        const group = rows.filter(c => sameTrack(c, target)).sort((a, b) => a.begin - b.begin)
        const out = backend.mergeShortCaptionCues(JSON.stringify(group), minC, maxC)
        if (!out || !out.length || out.length === group.length) {
            notice = "没有满足条件（间隔≤100ms、无句末标点、合后≤" + maxC + "字）的短句可合并"
            return
        }
        // Rebuild group preserving first style/layer/language.
        const others = rows.filter(c => !sameTrack(c, target))
        const rebuilt = out.map((item, i) => Object.assign({}, group[0], {
            id: i === 0 ? group[0].id : backend.allocateCaptionId("cue"),
            begin: item.begin,
            end: item.end,
            text: item.text
        }))
        commitRowsImmediate(others.concat(rebuilt).sort((a, b) => a.begin - b.begin), "合并短句完成：" + group.length + " → " + rebuilt.length)
    }

    function replaceCurrentMatch() {
        if (!findText) return
        const targets = scopedBatchRows()
        let hitCue = null
        if (activeCue && targets.some(c => c.id === activeCue.id) && (activeCue.text || "").indexOf(findText) >= 0) {
            hitCue = activeCue
        } else {
            hitCue = targets.find(c => (c.text || "").indexOf(findText) >= 0) || null
        }
        if (!hitCue) { notice = "没有匹配项"; return }
        const pos = (hitCue.text || "").indexOf(findText)
        const after = hitCue.text.slice(0, pos) + replaceText + hitCue.text.slice(pos + findText.length)
        if (!after.trim()) {
            notice = "替换会清空整句，请改为点击卡片 × 删除"
            return
        }
        if (after === hitCue.text) return
        const next = rows.map(c => c.id === hitCue.id ? Object.assign({}, c, {text: after}) : c)
        if (commitRowsImmediate(next, "已替换本处")) selectSingle(hitCue.id)
    }

    function stepMatch(delta) {
        if (!findText) return
        const matches = scopedBatchRows().filter(c => (c.text || "").indexOf(findText) >= 0)
        if (!matches.length) { notice = "没有匹配项"; return }
        const curIdx = matches.findIndex(c => c.id === activeId)
        const nextIdx = curIdx < 0 ? 0 : (curIdx + delta + matches.length) % matches.length
        selectSingle(matches[nextIdx].id)
    }

    function rememberStylePreset() {
        const name = presetNameField.text.trim()
        if (!name || !activeCue) return
        if (presets.some(p => p.name === name)) { notice = "样式名已存在"; return }
        const copy = {}
        for (const k of ["font", "size", "outline", "spacing", "background", "color", "outlineColor", "backgroundColor", "backgroundRadius", "align", "x", "y"])
            copy[k] = activeCue[k]
        presets = presets.concat([{name: name, values: copy}])
        backend.setLayoutValue("captionPresets", JSON.stringify(presets))
        presetNameField.clear()
        notice = "已保存样式预设：" + name
    }

    function replaceAllMatches() {
        if (!findText) return
        const targets = scopedBatchRows()
        const targetIds = new Set(targets.map(c => c.id))
        let replaced = 0
        for (const c of targets) {
            const after = (c.text || "").split(findText).join(replaceText)
            if (!after.trim()) {
                notice = "替换会清空整句，请改为点击卡片 × 删除"
                return
            }
            if (after !== c.text) ++replaced
        }
        if (!replaced) { notice = "没有匹配项"; return }
        const next = rows.map(c => targetIds.has(c.id) ? Object.assign({}, c, {text: (c.text || "").split(findText).join(replaceText)}) : c)
        commitRowsImmediate(next, "已替换 " + replaced + " 条字幕")
    }

    function shiftTrackFrames(delta) {
        if (!delta) return
        const targets = scopedBatchRows()
        const ids = new Set(targets.map(c => c.id))
        const next = rows.map(c => ids.has(c.id) ? Object.assign({}, c, {begin: c.begin + delta, end: c.end + delta}) : c)
        if (next.some(c => c.begin < 0 || c.end > 2147483647)) {
            notice = "移帧超出时间线范围"
            return
        }
        commitRowsImmediate(next, "已移帧 " + delta)
    }

    function alignSelectedAudio() {
        if (!activeCue) return
        const tracks = JSON.parse(backend.sequenceJson || "{}").audioTracks || []
        const candidates = []
        for (const t of tracks) {
            if (t.muted) continue
            for (const c of (t.clips || [])) {
                if (c.enabled === false || c.audio?.muted) continue
                if (c.timeline.begin < activeCue.end && c.timeline.end > activeCue.begin) candidates.push(c)
            }
        }
        let match = candidates.find(c => c.clipId === backend.referenceClipId)
        if (!match && candidates.length === 1) match = candidates[0]
        if (!match) {
            notice = candidates.length ? "请先在时间线上明确选择一个参照片段" : "当前字幕没有相交的音频片段"
            return
        }
        const next = rows.map(c => c.id === activeCue.id ? Object.assign({}, c, {begin: match.timeline.begin, end: match.timeline.end}) : c)
        commitRowsImmediate(next, "已对齐音频片段")
    }

    function applyPreset(values) {
        if (!activeCue || !values) return
        const allowed = styleScope === "track"
            ? ["font", "size", "outline", "spacing", "background", "color", "outlineColor", "backgroundColor", "backgroundRadius", "align"]
            : ["font", "size", "outline", "spacing", "background", "color", "outlineColor", "backgroundColor", "backgroundRadius", "align", "x", "y"]
        flushPending()
        const next = rows.map(c => {
            const hit = styleScope === "single" ? c.id === activeCue.id
                : styleScope === "selected" ? selectedIds.includes(c.id)
                : (isSubtitle(activeCue) ? sameTrack(c, activeCue) : c.id === activeCue.id)
            if (!hit) return c
            const patch = {}
            for (const k of allowed) if (values[k] !== undefined) patch[k] = values[k]
            return Object.assign({}, c, patch)
        })
        commitRowsImmediate(next, "已套用样式预设")
    }

    Timer {
        id: debounceTimer
        interval: 300
        onTriggered: mgr.flushPending()
    }

    Connections {
        target: backend
        function onCaptionsChanged() { mgr.syncFromBackend(false) }
        function onProjectChanged() { mgr.syncFromBackend(false) }
        function onCaptionSelectionChanged() {
            const c = mgr.activeCue
            if (c && !bodyEdit.activeFocus && !bodyEdit.inputMethodComposing) {
                mgr._syncingEditor = true
                bodyEdit.text = c.text || ""
                mgr._syncingEditor = false
            }
            // D16 / S9: Only reset styleScope when actually switching to a different cue,
            // never when re-selecting the same cue or grabbing its corner handle.
            const nextId = backend.activeCaptionId || ""
            if (nextId !== mgr._lastActiveCueId) {
                mgr._lastActiveCueId = nextId
                if (c) {
                    mgr.styleScope = mgr.isSubtitle(c) ? "track" : "single"
                    backend.setCaptionStyleScope(mgr.styleScope)
                }
            }
        }
    }

    Component.onCompleted: {
        loadPresets()
        syncFromBackend(true)
    }

    function importCaptionsFile() {
        flushPending()
        const data = backend.importCaptions()
        if (!data) { notice = backend.statusText; return }
        const fresh = JSON.parse(data).map(c => Object.assign({}, c, {
            id: c.id || backend.allocateCaptionId("cue"),
            language: langFilter.trim() || c.language || "zh",
            binding: "timeline",
            clipId: ""
        }))
        if (commitRowsImmediate(rows.concat(fresh), "已导入 " + fresh.length + " 条") && fresh.length) {
            selectSingle(fresh[0].id)
        }
    }

    function closePopups() {
        if (fontPopup.opened) fontPopup.close()
        if (mgrLangMenu.opened) mgrLangMenu.close()
        if (stylePresetMenu.opened) stylePresetMenu.close()
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        anchors.topMargin: mgr.showEmbeddedHeader ? 0 : 10
        anchors.bottomMargin: 10
        spacing: 6

        // Embedded header shown only when host does not provide MdDialogHeader (detached window uses MdDialogFrame).
        RowLayout {
            visible: mgr.showEmbeddedHeader
            Layout.fillWidth: true
            Layout.preferredHeight: 36
            spacing: 6
            Text {
                text: "字幕管理"
                color: mgr.ink
                font.pixelSize: 15
                font.weight: Font.Bold
            }
            Text {
                visible: mgr.rows.length > 0
                text: mgr.rows.length + " 条"
                color: mgr.skin.textMuted
                font.pixelSize: 12
            }
            Item { Layout.fillWidth: true }
            MdButton {
                objectName: "captionMgrRecognize"
                text: "识别字幕"
                primary: true
                pixelSize: 12
                onClicked: { mgr.flushPending(); mgr.openRecognizeRequested() }
            }
            MdButton {
                objectName: "captionMgrPopout"
                text: mgr.detached ? "停回" : "弹出"
                pixelSize: 12
                onClicked: mgr.popoutRequested(!mgr.detached)
            }
            MdButton {
                objectName: "captionMgrClose"
                width: 32; height: 32; padding: 0; flat: true; pixelSize: 18
                text: "×"
                Accessible.name: "收起字幕管理"
                onClicked: { mgr.flushPending(); mgr.closeRequested() }
            }
        }

        // Empty state (R31 / D10): when zero captions exist, prioritize recognize, import, and create.
        Rectangle {
            objectName: "captionEmptyState"
            visible: mgr.rows.length === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: 6
            color: mgr.skin.bgSunken
            border.color: mgr.skin.border
            border.width: 1

            ColumnLayout {
                anchors.centerIn: parent
                width: Math.min(parent.width - 28, 300)
                spacing: 10

                Text {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    text: "当前时间线暂无字幕"
                    color: mgr.ink
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                }
                Text {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: "可语音识别自动生成，也可导入 SRT/VTT 或新建手动字幕。"
                    color: mgr.skin.textMuted
                    font.pixelSize: 12
                }
                RowLayout {
                    Layout.alignment: Qt.AlignHCenter
                    spacing: 8
                    MdButton {
                        objectName: "captionEmptyRecognize"
                        text: "识别字幕"
                        primary: true
                        pixelSize: 13
                        onClicked: { if (mgr.flushPending()) mgr.openRecognizeRequested() }
                    }
                    MdButton {
                        objectName: "captionEmptyImport"
                        text: "导入"
                        pixelSize: 13
                        onClicked: mgr.importCaptionsFile()
                    }
                    MdButton {
                        objectName: "captionEmptyAdd"
                        text: "+新建字幕"
                        pixelSize: 13
                        onClicked: mgr.appendCue("subtitle")
                    }
                }
                Flow {
                    Layout.alignment: Qt.AlignHCenter
                    spacing: 6
                    MdButton { text: "+标题"; pixelSize: 12; flat: true; onClicked: mgr.appendCue("title") }
                    MdButton { text: "+文字"; pixelSize: 12; flat: true; onClicked: mgr.appendCue("text") }
                    MdButton { text: "+人名"; pixelSize: 12; flat: true; onClicked: mgr.appendCue("name") }
                }
            }
        }

        // Create / Import / Mode bar (shown when captions exist)
        Flow {
            visible: mgr.rows.length > 0
            Layout.fillWidth: true
            spacing: 4
            MdButton { objectName: "captionMgrAddSub"; text: "+字幕"; pixelSize: 12; onClicked: mgr.appendCue("subtitle") }
            MdButton { text: "+标题"; pixelSize: 12; onClicked: mgr.appendCue("title") }
            MdButton { text: "+文字"; pixelSize: 12; onClicked: mgr.appendCue("text") }
            MdButton { text: "+人名"; pixelSize: 12; onClicked: mgr.appendCue("name") }
            MdButton { text: "导入"; pixelSize: 12; onClicked: mgr.importCaptionsFile() }
            MdButton {
                text: "导出SRT"
                pixelSize: 12
                enabled: mgr.visibleRows.length > 0
                onClicked: { mgr.flushPending(); backend.exportCaptions(JSON.stringify(mgr.visibleRows), "srt"); mgr.notice = backend.statusText }
            }
            MdButton {
                text: "导出VTT"
                pixelSize: 12
                enabled: mgr.visibleRows.length > 0
                onClicked: { mgr.flushPending(); backend.exportCaptions(JSON.stringify(mgr.visibleRows), "vtt"); mgr.notice = backend.statusText }
            }
            MdButton {
                objectName: "captionMgrFullTextToggle"
                text: mgr.fullTextMode ? "逐句" : "全文"
                pixelSize: 12
                primary: mgr.fullTextMode
                onClicked: { mgr.flushPending(); mgr.fullTextMode = !mgr.fullTextMode }
            }
        }

        // Batch / structure operations (shown when captions exist)
        Flow {
            visible: mgr.rows.length > 0
            Layout.fillWidth: true
            spacing: 4
            MdButton { text: "光标拆分"; pixelSize: 11; enabled: !!mgr.activeCue; onClicked: mgr.splitAtCursor() }
            MdButton { text: "合并上句"; pixelSize: 11; enabled: !!mgr.activeCue; onClicked: mgr.mergeAdjacent(-1) }
            MdButton { text: "合并下句"; pixelSize: 11; enabled: !!mgr.activeCue; onClicked: mgr.mergeAdjacent(1) }
            MdButton { text: "整轨合并"; pixelSize: 11; enabled: mgr.rows.length > 1; onClicked: mgr.mergeAllTrack() }
            MdButton { text: "合并短句"; pixelSize: 11; enabled: mgr.rows.length > 1; onClicked: mgr.mergeShortTrack() }
            MdButton {
                text: "插入换行"
                pixelSize: 11
                enabled: !!mgr.activeCue
                onClicked: {
                    const pos = bodyEdit.cursorPosition
                    const t = bodyEdit.text
                    const next = t.slice(0, pos) + "\n" + t.slice(pos)
                    bodyEdit.text = next
                    mgr.scheduleTextCommit(mgr.activeCue.id, next)
                    mgr.flushPending()
                }
            }
        }

        // Find / replace row (shown when captions exist)
        RowLayout {
            visible: mgr.rows.length > 0
            Layout.fillWidth: true
            spacing: 4
            TextField {
                id: findField
                objectName: "captionMgrFind"
                Layout.fillWidth: true
                Layout.preferredHeight: 28
                placeholderText: "查找"
                color: mgr.ink
                placeholderTextColor: mgr.skin.textMuted
                font.pixelSize: 12
                selectByMouse: true
                text: mgr.findText
                onTextChanged: mgr.findText = text
                background: Rectangle { color: mgr.skin.bgSunken; radius: 4; border.color: mgr.skin.border }
            }
            TextField {
                id: replaceField
                objectName: "captionMgrReplace"
                Layout.fillWidth: true
                Layout.preferredHeight: 28
                placeholderText: "替换为"
                color: mgr.ink
                placeholderTextColor: mgr.skin.textMuted
                font.pixelSize: 12
                selectByMouse: true
                text: mgr.replaceText
                onTextChanged: mgr.replaceText = text
                background: Rectangle { color: mgr.skin.bgSunken; radius: 4; border.color: mgr.skin.border }
            }
            MdButton {
                text: "上处"
                pixelSize: 11
                enabled: mgr.findText.length > 0 && mgr.matchStatsCount > 0
                onClicked: mgr.stepMatch(-1)
            }
            MdButton {
                text: "下处"
                pixelSize: 11
                enabled: mgr.findText.length > 0 && mgr.matchStatsCount > 0
                onClicked: mgr.stepMatch(1)
            }
            MdButton {
                text: "替换本处"
                pixelSize: 11
                enabled: mgr.findText.length > 0 && mgr.matchStatsCount > 0
                onClicked: mgr.replaceCurrentMatch()
            }
            MdButton {
                objectName: "captionMgrReplaceAll"
                text: "全部替换"
                pixelSize: 11
                enabled: mgr.findText.length > 0 && mgr.matchStatsCount > 0
                onClicked: mgr.replaceAllMatches()
            }
        }
        // Language filter & frame offset row (shown when captions exist)
        RowLayout {
            visible: mgr.rows.length > 0
            Layout.fillWidth: true
            spacing: 4
            Text { text: "语言"; color: mgr.skin.textMuted; font.pixelSize: 11 }
            MdButton {
                objectName: "captionMgrLangFilter"
                pixelSize: 11
                text: mgr.languageLabel(mgr.langFilter)
                onClicked: mgrLangMenu.popup()
                MdMenu {
                    id: mgrLangMenu
                    Instantiator {
                        model: mgr.languageFilterOptions()
                        delegate: MenuItem {
                            required property var modelData
                            text: mgr.languageLabel(modelData)
                            onTriggered: mgr.langFilter = String(modelData)
                        }
                        onObjectAdded: (index, object) => mgrLangMenu.insertItem(index, object)
                        onObjectRemoved: (index, object) => mgrLangMenu.removeItem(object)
                    }
                }
            }
            Text { text: "移帧"; color: mgr.skin.textMuted; font.pixelSize: 11 }
            TextField {
                id: offsetField
                Layout.preferredWidth: 52
                Layout.preferredHeight: 24
                text: "0"
                color: mgr.ink
                font.pixelSize: 11
                validator: IntValidator {}
                background: Rectangle { color: mgr.skin.bgSunken; radius: 4; border.color: mgr.skin.border }
            }
            MdButton {
                text: "应用"
                pixelSize: 11
                enabled: offsetField.acceptableInput && Number(offsetField.text) !== 0
                onClicked: mgr.shiftTrackFrames(Number(offsetField.text))
            }
            Item { Layout.fillWidth: true }
            MdButton {
                text: "全选本轨"
                pixelSize: 11
                enabled: mgr.visibleRows.some(c => mgr.isSubtitle(c))
                onClicked: {
                    const target = mgr.activeCue && mgr.isSubtitle(mgr.activeCue) ? mgr.activeCue : mgr.visibleRows.find(c => mgr.isSubtitle(c))
                    if (!target) return
                    const ids = mgr.rows.filter(c => mgr.sameTrack(c, target)).map(c => c.id)
                    if (ids.length) backend.selectCaptions(ids, target.id, mgr.baseRevision, mgr.ownerSequence)
                }
            }
        }
        Text {
            visible: mgr.findText.length > 0
            text: "匹配 " + mgr.matchStatsCount + " 处 / " + mgr.matchStatsCues + " 条"
            color: mgr.skin.textMuted
            font.pixelSize: 11
        }

        // List (per-cue cards or whole-text ID-delimited blocks)
        ListView {
            id: cueList
            objectName: "captionMgrList"
            visible: mgr.rows.length > 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 80
            clip: true
            spacing: 4
            model: mgr.visibleRows
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            delegate: Rectangle {
                required property int index
                required property var modelData
                readonly property bool isActive: modelData.id === mgr.activeId
                readonly property bool isSelected: mgr.selectedIds.includes(modelData.id)
                width: cueList.width
                height: mgr.fullTextMode ? Math.max(58, fullBlock.implicitHeight + 28) : 54
                radius: 5
                color: (isActive || isSelected) ? mgr.skin.selectedRow : mgr.skin.bgSunken
                border.color: isActive ? mgr.skin.accentInk : mgr.skin.border
                border.width: 1

                MouseArea {
                    anchors.fill: parent
                    onClicked: mouse => mgr.selectSingle(modelData.id, !!(mouse.modifiers & Qt.ControlModifier), !!(mouse.modifiers & Qt.ShiftModifier))
                }

                ColumnLayout {
                    anchors.left: parent.left
                    anchors.right: cardDelBtn.left
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.leftMargin: 8
                    anchors.rightMargin: 4
                    anchors.topMargin: 4
                    anchors.bottomMargin: 4
                    spacing: 2
                    Text {
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                        font.pixelSize: 11
                        color: (isActive || isSelected) ? mgr.skin.selectedRowText : mgr.skin.textMuted
                        text: (modelData.role === "name" ? "人名" : modelData.role === "text" ? "文字" : modelData.title || modelData.role === "title" ? "标题" : modelData.language)
                              + " · 层 " + (modelData.layer || 0) + "   " + modelData.begin + "–" + modelData.end
                              + (modelData.visible === false ? " (隐藏)" : "")
                    }
                    Text {
                        visible: !mgr.fullTextMode
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                        font.pixelSize: 13
                        color: (isActive || isSelected) ? mgr.skin.selectedRowText : mgr.ink
                        text: (modelData.text || "").split("\n")[0]
                    }
                    TextArea {
                        id: fullBlock
                        visible: mgr.fullTextMode
                        Layout.fillWidth: true
                        padding: 2
                        font.pixelSize: 13
                        color: mgr.ink
                        wrapMode: TextEdit.Wrap
                        text: modelData.text || ""
                        onTextChanged: if (activeFocus && !inputMethodComposing && text !== modelData.text) {
                            mgr.scheduleTextCommit(modelData.id, text)
                        }
                        onActiveFocusChanged: if (!activeFocus) mgr.flushPending()
                        background: Item {}
                    }
                }

                // D1/S5: Dedicated 28x28 close/delete button on EVERY card, never clicks through.
                MdButton {
                    id: cardDelBtn
                    objectName: "captionCardDelete." + modelData.id
                    anchors.top: parent.top
                    anchors.right: parent.right
                    anchors.topMargin: 4
                    anchors.rightMargin: 4
                    width: 28
                    height: 28
                    padding: 0
                    flat: true
                    pixelSize: 16
                    text: "×"
                    Accessible.name: "删除此段"
                    onClicked: mgr.deleteSingleCard(modelData.id)
                }
            }
        }

        // Precision editor (collapsible, real-time)
        Rectangle {
            visible: mgr.rows.length > 0 && mgr.precisionExpanded && !!mgr.activeCue
            Layout.fillWidth: true
            height: 1
            color: mgr.skin.border
        }
        ColumnLayout {
            Layout.fillWidth: true
            visible: mgr.precisionExpanded && !!mgr.activeCue
            spacing: 5
            RowLayout {
                Layout.fillWidth: true
                Text {
                    text: "精调 · " + (mgr.activeCue ? (mgr.activeCue.begin + "–" + mgr.activeCue.end + " 帧") : "")
                    color: mgr.ink
                    font.pixelSize: 12
                    font.bold: true
                }
                Item { Layout.fillWidth: true }
                MdButton { text: "对齐音频"; pixelSize: 11; onClicked: mgr.alignSelectedAudio() }
                MdButton {
                    text: mgr.activeCue?.visible === false ? "已隐藏" : "烧录"
                    pixelSize: 11
                    onClicked: {
                        if (!mgr.activeCue) return
                        const next = mgr.rows.map(c => c.id === mgr.activeCue.id ? Object.assign({}, c, {visible: c.visible === false}) : c)
                        mgr.commitRowsImmediate(next, "")
                    }
                }
                MdButton { text: "×"; width: 24; height: 24; padding: 0; flat: true; pixelSize: 15; onClicked: mgr.precisionExpanded = false }
            }

            TextArea {
                id: bodyEdit
                objectName: "captionMgrBody"
                Layout.fillWidth: true
                Layout.preferredHeight: 54
                padding: 6
                font.pixelSize: 14
                color: mgr.ink
                wrapMode: TextEdit.Wrap
                selectByMouse: true
                onTextChanged: {
                    if (mgr._syncingEditor || !activeFocus || inputMethodComposing || !mgr.activeCue) return
                    if (text !== mgr.activeCue.text) mgr.scheduleTextCommit(mgr.activeCue.id, text)
                }
                onInputMethodComposingChanged: {
                    if (!inputMethodComposing && activeFocus && mgr.activeCue && text !== mgr.activeCue.text) {
                        mgr.scheduleTextCommit(mgr.activeCue.id, text)
                    }
                }
                onActiveFocusChanged: if (!activeFocus) mgr.flushPending()
                background: Rectangle { color: mgr.skin.bgSunken; radius: 4; border.color: bodyEdit.activeFocus ? mgr.skin.accentInk : mgr.skin.border }
            }

            // S9 Style Scope
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                Text { text: "样式范围"; color: mgr.skin.textMuted; font.pixelSize: 12 }
                MdButton {
                    text: "整条字幕轨"
                    pixelSize: 11
                    primary: mgr.styleScope === "track"
                    enabled: mgr.isSubtitle(mgr.activeCue)
                    onClicked: { mgr.styleScope = "track"; backend.setCaptionStyleScope("track"); mgr.styleScopeChangedByUser("track") }
                }
                MdButton {
                    text: "仅此条"
                    pixelSize: 11
                    primary: mgr.styleScope === "single"
                    onClicked: { mgr.styleScope = "single"; backend.setCaptionStyleScope("single"); mgr.styleScopeChangedByUser("single") }
                }
                Text {
                    text: mgr.activeCue
                          ? (mgr.styleScope === "track" && mgr.isSubtitle(mgr.activeCue)
                             ? (mgr.activeCue.language + " · 层" + (mgr.activeCue.layer || 0) + " · " + mgr.trackAffectedCount(mgr.activeCue) + "条")
                             : (mgr.trackAffectedCount(mgr.activeCue) + "条"))
                          : ""
                    color: mgr.skin.textMuted
                    font.pixelSize: 11
                }
            }

            // D4 / S9 Searchable System Font Picker (explicit dark theme) + Scrubbable Size & Layer
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                Text { text: "字体"; color: mgr.skin.textMuted; font.pixelSize: 12 }
                MdButton {
                    id: fontBtn
                    objectName: "captionMgrFontPicker"
                    Layout.fillWidth: true
                    text: mgr.activeCue?.font ? mgr.activeCue.font : "默认字体"
                    pixelSize: 12
                    onClicked: {
                        backend.ensureSystemFontsLoaded()
                        mgr.fontSearch = ""
                        fontPopup.open()
                    }
                    Popup {
                        id: fontPopup
                        objectName: "captionFontPopup"
                        y: -height - 4
                        width: Math.max(250, fontBtn.width)
                        height: 270
                        padding: 6
                        background: Rectangle { color: mgr.skin.bgRaised; border.color: mgr.skin.border; border.width: 1; radius: 6 }
                        ColumnLayout {
                            anchors.fill: parent
                            spacing: 4
                            TextField {
                                Layout.fillWidth: true
                                placeholderText: "搜索中英文字体或输入族名"
                                placeholderTextColor: mgr.skin.textMuted
                                color: mgr.ink
                                font.pixelSize: 12
                                text: mgr.fontSearch
                                onTextChanged: mgr.fontSearch = text
                                onAccepted: {
                                    if (text.trim()) mgr.patchStyleField("font", text.trim())
                                    fontPopup.close()
                                }
                                background: Rectangle { color: mgr.skin.bgSunken; radius: 4; border.color: mgr.skin.border }
                            }
                            MdButton {
                                Layout.fillWidth: true
                                text: "默认字体（清空）"
                                pixelSize: 12
                                onClicked: { mgr.patchStyleField("font", ""); fontPopup.close() }
                            }
                            Rectangle {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                color: mgr.skin.bgSunken
                                border.color: mgr.skin.border
                                border.width: 1
                                radius: 4
                                clip: true
                                ListView {
                                    anchors.fill: parent
                                    anchors.margins: 2
                                    clip: true
                                    model: mgr.filteredFonts
                                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                                    delegate: ItemDelegate {
                                        id: fontItem
                                        required property string modelData
                                        readonly property bool isCurrent: (mgr.activeCue?.font || "") === modelData
                                        width: ListView.view.width
                                        height: 28
                                        background: Rectangle {
                                            radius: 4
                                            color: fontItem.hovered ? mgr.skin.buttonHover
                                                 : fontItem.isCurrent ? mgr.skin.buttonDown
                                                 : "transparent"
                                        }
                                        contentItem: Text {
                                            text: fontItem.modelData + "  样例"
                                            font.family: fontItem.modelData
                                            font.pixelSize: 12
                                            color: mgr.ink
                                            elide: Text.ElideRight
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                        onClicked: { mgr.patchStyleField("font", fontItem.modelData); fontPopup.close() }
                                    }
                                }
                            }
                        }
                    }
                }
                Text { text: "字号"; color: mgr.skin.textMuted; font.pixelSize: 12 }
                ScrubNumber {
                    objectName: "captionSizeScrub"
                    Layout.preferredWidth: 48
                    value: mgr.activeCue?.size ?? 52
                    minValue: 8
                    maxValue: 360
                    dragScale: 0.5
                    enabled: !!mgr.activeCue
                    onPreviewed: v => backend.previewCaptionDelta(mgr.activeStyleTargetIds(), {size: v}, ++mgr.gestureGen)
                    onCommitted: v => mgr.patchStyleField("size", v)
                    onCanceled: backend.clearCaptionPreview()
                }
                Text { text: "层"; color: mgr.skin.textMuted; font.pixelSize: 12 }
                ScrubNumber {
                    objectName: "captionLayerScrub"
                    Layout.preferredWidth: 42
                    value: mgr.activeCue?.layer ?? 0
                    minValue: 0
                    maxValue: 999
                    dragScale: 0.15
                    enabled: !!mgr.activeCue
                    onCommitted: v => {
                        if (!mgr.activeCue) return
                        const next = mgr.rows.map(c => c.id === mgr.activeCue.id ? Object.assign({}, c, {layer: v}) : c)
                        mgr.commitRowsImmediate(next, "")
                    }
                }
            }

            // Scrubbable Position, Spacing, Outline & Align
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                Text { text: "X%"; color: mgr.skin.textMuted; font.pixelSize: 11 }
                ScrubNumber {
                    objectName: "captionXScrub"
                    Layout.preferredWidth: 42
                    value: mgr.activeCue?.x ?? 50
                    minValue: 0
                    maxValue: 100
                    dragScale: 0.4
                    enabled: !!mgr.activeCue
                    onPreviewed: v => { if (mgr.activeCue) backend.previewCaptionDelta([mgr.activeCue.id], {x: v}, ++mgr.gestureGen) }
                    onCommitted: v => {
                        if (!mgr.activeCue) return
                        backend.moveCaptionPosition(mgr.activeCue.id, v, mgr.activeCue.y ?? 88, mgr.baseRevision, mgr.ownerSequence)
                    }
                    onCanceled: backend.clearCaptionPreview()
                }
                Text { text: "Y%"; color: mgr.skin.textMuted; font.pixelSize: 11 }
                ScrubNumber {
                    objectName: "captionYScrub"
                    Layout.preferredWidth: 42
                    value: mgr.activeCue?.y ?? 88
                    minValue: 0
                    maxValue: 100
                    dragScale: 0.4
                    enabled: !!mgr.activeCue
                    onPreviewed: v => { if (mgr.activeCue) backend.previewCaptionDelta([mgr.activeCue.id], {y: v}, ++mgr.gestureGen) }
                    onCommitted: v => {
                        if (!mgr.activeCue) return
                        backend.moveCaptionPosition(mgr.activeCue.id, mgr.activeCue.x ?? 50, v, mgr.baseRevision, mgr.ownerSequence)
                    }
                    onCanceled: backend.clearCaptionPreview()
                }
                Text { text: "距"; color: mgr.skin.textMuted; font.pixelSize: 11 }
                ScrubNumber {
                    objectName: "captionSpacingScrub"
                    Layout.preferredWidth: 36
                    value: mgr.activeCue?.spacing ?? 0
                    minValue: 0
                    maxValue: 60
                    dragScale: 0.35
                    enabled: !!mgr.activeCue
                    onPreviewed: v => backend.previewCaptionDelta(mgr.activeStyleTargetIds(), {spacing: v}, ++mgr.gestureGen)
                    onCommitted: v => mgr.patchStyleField("spacing", v)
                    onCanceled: backend.clearCaptionPreview()
                }
                Text { text: "边"; color: mgr.skin.textMuted; font.pixelSize: 11 }
                ScrubNumber {
                    objectName: "captionOutlineScrub"
                    Layout.preferredWidth: 36
                    value: mgr.activeCue?.outline ?? 2
                    minValue: 0
                    maxValue: 20
                    dragScale: 0.25
                    enabled: !!mgr.activeCue
                    onPreviewed: v => backend.previewCaptionDelta(mgr.activeStyleTargetIds(), {outline: v}, ++mgr.gestureGen)
                    onCommitted: v => mgr.patchStyleField("outline", v)
                    onCanceled: backend.clearCaptionPreview()
                }
                Item { Layout.fillWidth: true }
                MdButton { text: "左"; pixelSize: 11; flat: mgr.activeCue?.align !== "left"; onClicked: mgr.patchStyleField("align", "left") }
                MdButton { text: "中"; pixelSize: 11; flat: mgr.activeCue?.align !== "center"; onClicked: mgr.patchStyleField("align", "center") }
                MdButton { text: "右"; pixelSize: 11; flat: mgr.activeCue?.align !== "right"; onClicked: mgr.patchStyleField("align", "right") }
            }

            // Background settings: toggle, color swatches, opacity & corner radius
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                Text { text: "背景"; color: mgr.skin.textMuted; font.pixelSize: 11 }
                MdButton {
                    objectName: "captionBgToggle"
                    text: mgr.activeCue?.background !== false ? "开" : "关"
                    pixelSize: 11
                    implicitHeight: 24
                    primary: mgr.activeCue?.background !== false
                    enabled: !!mgr.activeCue
                    onClicked: mgr.patchStyleField("background", !(mgr.activeCue?.background !== false))
                }
                Repeater {
                    model: ["#000000", "#20242C", "#FFFFFF", "#10203A", "#3A2414"]
                    delegate: Rectangle {
                        required property string modelData
                        readonly property bool activeSwatch: mgr.bgColorRgb(mgr.activeCue?.backgroundColor) === modelData.toUpperCase()
                        width: 18; height: 18; radius: 4
                        color: modelData
                        border.width: activeSwatch ? 2 : 1
                        border.color: activeSwatch ? mgr.skin.accentInk : mgr.skin.border
                        opacity: mgr.activeCue?.background !== false ? 1 : 0.45
                        MouseArea {
                            anchors.fill: parent
                            enabled: !!mgr.activeCue
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                const alpha = mgr.bgColorAlphaPercent(mgr.activeCue?.backgroundColor)
                                const nextHex = mgr.composeBgColor(modelData, alpha)
                                mgr.patchStyleField("backgroundColor", nextHex)
                            }
                        }
                    }
                }
                Text { text: "透"; color: mgr.skin.textMuted; font.pixelSize: 11 }
                ScrubNumber {
                    objectName: "captionBgOpacityScrub"
                    Layout.preferredWidth: 46
                    value: mgr.bgColorAlphaPercent(mgr.activeCue?.backgroundColor)
                    minValue: 0
                    maxValue: 100
                    suffix: "%"
                    dragScale: 0.5
                    enabled: !!mgr.activeCue && mgr.activeCue?.background !== false
                    onPreviewed: v => {
                        if (!mgr.activeCue) return
                        const hex = mgr.composeBgColor(mgr.activeCue.backgroundColor, v)
                        backend.previewCaptionDelta(mgr.activeStyleTargetIds(), {backgroundColor: hex}, ++mgr.gestureGen)
                    }
                    onCommitted: v => {
                        if (!mgr.activeCue) return
                        const hex = mgr.composeBgColor(mgr.activeCue.backgroundColor, v)
                        mgr.patchStyleField("backgroundColor", hex)
                    }
                    onCanceled: backend.clearCaptionPreview()
                }
                Text { text: "圆角"; color: mgr.skin.textMuted; font.pixelSize: 11 }
                ScrubNumber {
                    objectName: "captionBgRadiusScrub"
                    Layout.preferredWidth: 40
                    value: mgr.activeCue?.backgroundRadius ?? 0
                    minValue: 0
                    maxValue: 60
                    dragScale: 0.35
                    enabled: !!mgr.activeCue && mgr.activeCue?.background !== false
                    onPreviewed: v => backend.previewCaptionDelta(mgr.activeStyleTargetIds(), {backgroundRadius: v}, ++mgr.gestureGen)
                    onCommitted: v => mgr.patchStyleField("backgroundRadius", v)
                    onCanceled: backend.clearCaptionPreview()
                }
            }

            // Style presets (excludes x/y on whole-track scope, S9)
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                TextField {
                    id: presetNameField
                    objectName: "captionPresetName"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 26
                    placeholderText: "样式名"
                    placeholderTextColor: mgr.skin.textMuted
                    color: mgr.ink
                    font.pixelSize: 11
                    background: Rectangle { color: mgr.skin.bgSunken; radius: 4; border.color: mgr.skin.border }
                }
                MdButton {
                    text: "保存样式"
                    pixelSize: 11
                    enabled: presetNameField.text.trim().length > 0 && !!mgr.activeCue
                    onClicked: mgr.rememberStylePreset()
                }
                MdButton {
                    text: "套用样式"
                    pixelSize: 11
                    enabled: mgr.presets.length > 0 && !!mgr.activeCue
                    onClicked: stylePresetMenu.popup()
                    MdMenu {
                        id: stylePresetMenu
                        Instantiator {
                            model: mgr.presets
                            delegate: MenuItem {
                                required property var modelData
                                text: modelData.name
                                onTriggered: mgr.applyPreset(modelData.values)
                            }
                            onObjectAdded: (index, object) => stylePresetMenu.insertItem(index, object)
                            onObjectRemoved: (index, object) => stylePresetMenu.removeItem(object)
                        }
                    }
                }
            }
        }

        // Status & Retry
        RowLayout {
            Layout.fillWidth: true
            visible: mgr.notice.length > 0 || mgr.errorState || (mgr.activeCue && mgr.activeCue.font && !backend.captionFontAvailable(mgr.activeCue.font))
            Text {
                Layout.fillWidth: true
                elide: Text.ElideRight
                font.pixelSize: 11
                color: mgr.errorState ? "#ff7a7a" : mgr.skin.textMuted
                text: mgr.notice || "字体未安装，将使用替代字体（保留原值）"
            }
            MdButton {
                visible: mgr.errorState
                text: "重新加载"
                pixelSize: 11
                onClicked: mgr.syncFromBackend(true)
            }
        }
    }
}
