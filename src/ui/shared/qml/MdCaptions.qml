import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

// R3 / D11 / D12 / S1 / S3 / S8 / S11: Reusable in-window recognition page.
// Lives inside the single caption workspace host alongside MdCaptionManager.
// Closing, returning, docking, or popping out NEVER cancels or resets a running task.
Item {
    id: page
    objectName: "captionRecognizePage"

    signal backRequested()
    signal locateRequested()
    signal undoRequested()

    property string scope: "track"
    property var selectedTrackIds: []
    property var plan: ({})
    property string ownerPath: ""
    property string ownerSequence: ""
    property int baseRevision: -1
    property string notice: ""
    property string sourceId: "bigbear"
    property string modelId: ""
    property string configRevision: ""
    property var catalogModels: []
    property var customSources: []
    property int catalogRequest: 0
    property int sourcesRequest: 0
    property int draftToken: 0
    property bool catalogBusy: false
    property bool cloudConsent: false
    property bool allowChunking: false
    property bool creatingNew: false
    property string langText: "zh"
    property string minCharsText: "6"
    property string maxCharsText: "16"
    property string lengthError: ""

    readonly property color ink: backend.displaySkin.text
    readonly property var task: backend.recognitionTask || ({})
    readonly property bool taskActive: !!task.active
    readonly property bool hasTaskSummary: taskActive || (String(task.status || "idle") !== "idle" && !creatingNew)
    readonly property bool ownsDraft: ownerPath === backend.projectPath &&
                                      ownerSequence === backend.currentSequenceId

    function closePopups() {
        if (modelMenu.opened) modelMenu.close()
        if (scopeMenu.opened) scopeMenu.close()
        if (langMenu.opened) langMenu.close()
    }

    function parseLengthPrefs() {
        const minStr = minCharsText.trim()
        const maxStr = maxCharsText.trim()
        if (!minStr && !maxStr) {
            minCharsText = "6"
            maxCharsText = "16"
            lengthError = ""
            return {ok: true, min: 6, max: 16}
        }
        if (!minStr || !maxStr || !/^\d+$/.test(minStr) || !/^\d+$/.test(maxStr)) {
            lengthError = "请填写 1–120 之间的整数（双空恢复默认 6/16）"
            return {ok: false}
        }
        const mn = Number(minStr), mx = Number(maxStr)
        if (mn < 1 || mx < 1 || mn > 120 || mx > 120) {
            lengthError = "字数须在 1–120 之间"
            return {ok: false}
        }
        if (mn > mx) {
            lengthError = "建议最短不能大于最长字数"
            return {ok: false}
        }
        lengthError = ""
        return {ok: true, min: mn, max: mx}
    }

    function updateMixdownPlan() {
        if (!backend.projectPath) return
        const m = selectedModel()
        const req = {
            scope: scope,
            trackIds: selectedTrackIds,
            clipId: scope === "clip" ? backend.referenceClipId : "",
            sequenceId: ownerSequence,
            expectedRevision: baseRevision,
            beginFrame: backend.programIn,
            endFrame: backend.programOut,
            maxInputBytes: m && m.maxInputBytes ? m.maxInputBytes : 0,
            maxDurationMs: m && m.maxDurationMs ? m.maxDurationMs : 0
        }
        plan = backend.planCaptionMixdown(req) || ({})
    }

    function preselectTracks() {
        const p = backend.planCaptionMixdown({scope: "track", trackIds: [], sequenceId: ownerSequence, expectedRevision: baseRevision})
        const avail = (p.tracks || []).filter(t => t.available)
        if (avail.length === 1) selectedTrackIds = [avail[0].trackId]
        else selectedTrackIds = []
        plan = p
        updateMixdownPlan()
    }

    function prepareDraft(forceNew) {
        if (taskActive) {
            creatingNew = false
            return
        }
        const st = String(task.status || "idle")
        if (!forceNew && st !== "idle") {
            creatingNew = false
            return
        }
        creatingNew = true
        ++draftToken
        baseRevision = backend.revision
        ownerPath = backend.projectPath
        ownerSequence = backend.currentSequenceId
        scope = "track"
        cloudConsent = false
        allowChunking = false
        notice = ""
        minCharsText = String(backend.layoutValue("subtitleMinChars", 6))
        maxCharsText = String(backend.layoutValue("subtitleMaxChars", 16))
        parseLengthPrefs()
        const remembered = backend.rememberedSubtitleChoice()
        sourceId = remembered.sourceId || "bigbear"
        preselectTracks()
        refreshCatalog()
    }

    function refreshCatalog() {
        if (taskActive) return
        catalogBusy = true
        notice = ""
        catalogModels = []
        modelId = ""
        cloudConsent = false
        const tok = ++draftToken
        sourcesRequest = backend.loadCustomSubtitleSources()
        catalogRequest = backend.loadSubtitleCatalog(sourceId)
        catalogRequestToken = tok
    }
    property int catalogRequestToken: 0

    function selectedModel() {
        return catalogModels.find(m => m.id === modelId) || null
    }

    function languageLabel(code) {
        const c = String(code || "").trim().toLowerCase()
        if (c === "zh" || c === "zh-cn" || c === "zh-hans") return "中文"
        if (c === "zh-tw" || c === "zh-hant") return "繁体中文"
        if (c === "en") return "英文"
        if (c === "ja") return "日文"
        if (c === "ko") return "韩文"
        if (c === "yue") return "粤语"
        if (c === "fr") return "法文"
        if (c === "de") return "德文"
        if (c === "es") return "西班牙文"
        return String(code || "").trim() || "中文"
    }

    function languageOptions() {
        const out = ["zh", "en"]
        const m = selectedModel()
        const langs = (m && Array.isArray(m.languages)) ? m.languages : []
        for (const raw of langs) {
            const code = String(raw || "").trim()
            if (!code || code.toLowerCase() === "auto") continue
            if (out.indexOf(code) < 0) out.push(code)
        }
        const cur = String(page.langText || "").trim()
        if (cur && out.indexOf(cur) < 0) out.push(cur)
        return out
    }

    function needsCloudConsent() {
        const m = selectedModel()
        return !!(m && (m.location === "cloud" || m.runtimeScope === "cloud"))
    }

    function revokeConsent() {
        cloudConsent = false
        allowChunking = false
    }

    function startRecognize(runScope) {
        if (taskActive) return
        if (runScope === "retry") {
            creatingNew = false
            const ok = backend.recognizeCaptions(
                langText.trim(), "retry", sourceId, modelId, configRevision,
                cloudConsent, selectedTrackIds, 6, 16, false, 0, 0
            )
            notice = ok ? "" : backend.statusText
            return
        }
        if (!ownsDraft) { notice = "工程或序列已变化，请重新进入识别页"; return }
        if (backend.revision !== baseRevision) { notice = "工程有新编辑，请重新打开识别配置"; return }
        if (catalogBusy) { notice = "正在读取识别模型"; return }
        if (!modelId) { notice = catalogModels.length ? "请先选择识别模型" : "当前来源没有可用模型"; return }
        const len = parseLengthPrefs()
        if (!len.ok) { notice = lengthError; return }
        if ((runScope === "track" || runScope === "range") && selectedTrackIds.length === 0) {
            notice = "请至少勾选一条有效声音轨"; return
        }
        if (runScope === "clip" && !backend.referenceClipId) {
            notice = "片段模式下请先在时间线明确选择一个声音片段"; return
        }
        if (plan.exceedsSingleLimit && !allowChunking) {
            notice = "超出单次传输上限，请缩短选区或勾选按停顿分窗"; return
        }
        if (needsCloudConsent() && !cloudConsent) {
            notice = "请确认将所选音频发送到该服务后再识别"; return
        }
        backend.setLayoutValue("subtitleMinChars", len.min)
        backend.setLayoutValue("subtitleMaxChars", len.max)
        backend.rememberSubtitleChoice(sourceId, modelId)
        creatingNew = false
        const m = selectedModel()
        const ok = backend.recognizeCaptions(
            langText.trim(),
            runScope,
            sourceId,
            modelId,
            configRevision,
            cloudConsent,
            selectedTrackIds,
            len.min,
            len.max,
            allowChunking,
            m && m.maxInputBytes ? m.maxInputBytes : 0,
            m && m.maxDurationMs ? m.maxDurationMs : 0
        )
        notice = ok ? "" : backend.statusText
    }

    Connections {
        target: backend
        function onCaptionRecognitionFinished(committed, message, addedCount, addedIds) {
            page.cloudConsent = false
            if (committed) page.baseRevision = backend.revision
            page.notice = message || ""
        }
        function onSubtitleCatalogLoaded(requestId, catalog) {
            if (requestId !== page.catalogRequest || page.taskActive || page.hasTaskSummary) return
            page.catalogBusy = false
            if (!catalog.ok) {
                page.catalogModels = []
                page.modelId = ""
                page.notice = catalog.message || "无法读取识别模型"
                return
            }
            page.catalogModels = catalog.models || []
            page.configRevision = catalog.configRevision || ((page.catalogModels[0] && page.catalogModels[0].configRevision) || "")
            const remembered = backend.rememberedSubtitleChoice()
            let chosen = ""
            if (!remembered.followDefault && remembered.modelId && page.catalogModels.some(m => m.id === remembered.modelId))
                chosen = remembered.modelId
            else {
                const defaults = page.catalogModels.filter(m => m.isDefault)
                if (defaults.length === 1) chosen = defaults[0].id
            }
            page.modelId = chosen
            page.updateMixdownPlan()
            if (!page.catalogModels.length) page.notice = "当前来源没有可识别且带时间码的模型"
            else if (!chosen) page.notice = "没有唯一默认模型，请先选择"
            else page.notice = ""
        }
        function onSubtitleSourcesLoaded(requestId, sources, error) {
            if (requestId !== page.sourcesRequest || page.taskActive) return
            page.customSources = sources || []
            if (error) { page.catalogBusy = false; page.notice = error; return }
            if (page.sourceId !== "bigbear" && !page.customSources.some(s => s.id === page.sourceId)) {
                page.sourceId = "bigbear"
                if (!page.hasTaskSummary) page.refreshCatalog()
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        anchors.topMargin: 10
        anchors.bottomMargin: 10
        spacing: 10

        // Active / Recent task view (D12 / D13 / S11)
        ScrollView {
            visible: page.hasTaskSummary
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth

            ColumnLayout {
                width: parent.width
                spacing: 10

                MdRecognitionTask {
                    Layout.fillWidth: true
                    compact: false
                    onLocateRequested: page.locateRequested()
                    onUndoRequested: page.undoRequested()
                    onRetryRequested: page.startRecognize("retry")
                    onNewTaskRequested: {
                        backend.dismissRecognitionResult()
                        page.prepareDraft(true)
                    }
                }

                Text {
                    visible: page.taskActive
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: backend.displaySkin.textMuted
                    font.pixelSize: 12
                    text: "关闭此窗口或返回字幕管理不会停止识别。右上角「任务」可随时查看进度或停止。"
                }
            }
        }

        // Configuration form (shown only when creating a new task)
        ScrollView {
            visible: !page.hasTaskSummary
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth

            ColumnLayout {
                width: parent.width
                spacing: 10

                // Source & Model row
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    Text { text: "来源"; color: backend.displaySkin.textMuted; font.pixelSize: 13; verticalAlignment: Text.AlignVCenter; height: 30 }
                    MdButton {
                        objectName: "captionSourceBigbear"
                        text: "比格熊"
                        primary: page.sourceId === "bigbear"
                        onClicked: { page.sourceId = "bigbear"; page.refreshCatalog() }
                    }
                    MdButton {
                        objectName: "captionSourceCustom"
                        text: "自配服务"
                        primary: page.sourceId !== "bigbear"
                        onClicked: {
                            page.sourceId = page.customSources.length ? page.customSources[0].id : "custom"
                            page.refreshCatalog()
                        }
                    }
                    MdButton {
                        objectName: "captionModelPicker"
                        enabled: page.catalogModels.length > 0
                        text: {
                            const m = page.selectedModel()
                            return m ? m.name : (page.catalogBusy ? "读取中…" : "选择模型")
                        }
                        onClicked: modelMenu.popup()
                        MdMenu {
                            id: modelMenu
                            Instantiator {
                                model: page.catalogModels
                                delegate: MenuItem {
                                    required property var modelData
                                    text: modelData.name + (modelData.isDefault ? " · 默认" : "")
                                    onTriggered: {
                                        page.modelId = modelData.id
                                        page.configRevision = modelData.configRevision || page.configRevision
                                        page.revokeConsent()
                                        page.updateMixdownPlan()
                                    }
                                }
                                onObjectAdded: (index, object) => modelMenu.insertItem(index, object)
                                onObjectRemoved: (index, object) => modelMenu.removeItem(object)
                            }
                        }
                    }
                    MdButton {
                        objectName: "captionRefreshCatalog"
                        enabled: !page.catalogBusy
                        text: page.catalogBusy ? "读取中" : "刷新"
                        onClicked: page.refreshCatalog()
                    }
                    MdButton {
                        visible: page.sourceId !== "bigbear" && !page.customSources.length
                        text: "复制给智能体"
                        onClicked: page.notice = backend.copyAgentHandoff("lite", [], "subtitle-config") ? "已复制，粘贴给智能体即可" : backend.statusText
                    }
                }

                // Scope & Language row
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    Text { text: "范围"; color: backend.displaySkin.textMuted; font.pixelSize: 13; height: 30; verticalAlignment: Text.AlignVCenter }
                    MdButton {
                        objectName: "captionScopeBtn"
                        text: page.scope === "clip" ? "所选片段" : page.scope === "range" ? "时间线选区" : "所选整轨"
                        onClicked: scopeMenu.popup()
                        MdMenu {
                            id: scopeMenu
                            MenuItem { text: "所选整轨"; onTriggered: { page.scope = "track"; page.revokeConsent(); page.updateMixdownPlan() } }
                            MenuItem { text: "时间线选区"; onTriggered: { page.scope = "range"; page.revokeConsent(); page.updateMixdownPlan() } }
                            MenuItem { text: "所选片段"; onTriggered: { page.scope = "clip"; page.revokeConsent(); page.updateMixdownPlan() } }
                        }
                    }
                    Text { text: "语言"; color: backend.displaySkin.textMuted; font.pixelSize: 13; height: 30; verticalAlignment: Text.AlignVCenter }
                    MdButton {
                        objectName: "captionLangBtn"
                        text: page.languageLabel(page.langText)
                        onClicked: langMenu.popup()
                        MdMenu {
                            id: langMenu
                            Instantiator {
                                model: page.languageOptions()
                                delegate: MenuItem {
                                    required property var modelData
                                    text: page.languageLabel(modelData)
                                    onTriggered: { page.langText = String(modelData) }
                                }
                                onObjectAdded: (index, object) => langMenu.insertItem(index, object)
                                onObjectRemoved: (index, object) => langMenu.removeItem(object)
                            }
                        }
                    }
                    MdButton {
                        visible: page.scope !== "clip"
                        text: "全选有效轨"
                        onClicked: {
                            page.selectedTrackIds = (page.plan.tracks || []).filter(t => t.available).map(t => t.trackId)
                            page.revokeConsent()
                            page.updateMixdownPlan()
                        }
                    }
                    MdButton {
                        visible: page.scope !== "clip"
                        text: "清空"
                        onClicked: {
                            page.selectedTrackIds = []
                            page.revokeConsent()
                            page.updateMixdownPlan()
                        }
                    }
                }

                // Multi-track checklist (S3 / D5)
                Rectangle {
                    visible: page.scope !== "clip"
                    Layout.fillWidth: true
                    implicitHeight: Math.min(180, Math.max(48, trackCol.implicitHeight + 12))
                    color: backend.displaySkin.bgSunken
                    border.color: backend.displaySkin.border
                    radius: 6
                    clip: true
                    ScrollView {
                        anchors.fill: parent
                        anchors.margins: 6
                        contentWidth: availableWidth
                        ColumnLayout {
                            id: trackCol
                            width: parent.width
                            spacing: 4
                            Repeater {
                                model: page.plan.tracks || []
                                delegate: Rectangle {
                                    required property var modelData
                                    readonly property bool checked: page.selectedTrackIds.includes(modelData.trackId)
                                    Layout.fillWidth: true
                                    height: 32
                                    radius: 4
                                    color: checked ? backend.displaySkin.selectedRow : "transparent"
                                    MouseArea {
                                        anchors.fill: parent
                                        enabled: modelData.available
                                        onClicked: {
                                            const id = modelData.trackId
                                            page.selectedTrackIds = checked
                                                ? page.selectedTrackIds.filter(x => x !== id)
                                                : page.selectedTrackIds.concat([id])
                                            page.revokeConsent()
                                            page.updateMixdownPlan()
                                        }
                                    }
                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: 8
                                        anchors.rightMargin: 8
                                        spacing: 8
                                        Rectangle {
                                            width: 16; height: 16; radius: 3
                                            border.color: checked ? backend.displaySkin.accentInk : backend.displaySkin.border
                                            color: checked ? backend.displaySkin.accentFill : "transparent"
                                        }
                                        Text { text: modelData.label; color: page.ink; font.bold: true; font.pixelSize: 13; Layout.preferredWidth: 32 }
                                        Text { text: modelData.name; color: page.ink; font.pixelSize: 13; elide: Text.ElideRight; Layout.fillWidth: true }
                                        Text { text: modelData.clipCount + " 段"; color: backend.displaySkin.textMuted; font.pixelSize: 12 }
                                        Text {
                                            text: modelData.available ? ((modelData.durationMs / 1000).toFixed(1) + "s") : modelData.reason
                                            color: modelData.available ? backend.displaySkin.textMuted : "#ff9977"
                                            font.pixelSize: 12
                                        }
                                    }
                                }
                            }
                            Text {
                                visible: !(page.plan.tracks || []).length
                                text: "当前时间线没有可用音轨"
                                color: backend.displaySkin.textMuted
                                font.pixelSize: 12
                            }
                        }
                    }
                }

                // Mixdown input summary (single continuous audio, S7)
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: mixInfoCol.implicitHeight + 14
                    color: backend.displaySkin.bgSunken
                    border.color: page.plan.exceedsSingleLimit ? "#ff9955" : backend.displaySkin.border
                    radius: 6
                    ColumnLayout {
                        id: mixInfoCol
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 4
                        Text {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            font.pixelSize: 12
                            color: page.ink
                            text: page.plan.ok
                                ? ("一份连续混音 · " + (page.plan.selectedTrackIds || []).length + " 轨 · 区间 [" + page.plan.beginFrame + ", " + page.plan.endFrame + ") · "
                                   + (page.plan.durationMs / 1000).toFixed(1) + " 秒 · 约 " + (page.plan.estimatedBytes / 1024 / 1024).toFixed(2) + " MB · 预计 " + page.plan.estimatedRequests + " 次提交")
                                : (page.plan.message || "请选择轨道预览混音输入")
                        }
                        Text {
                            visible: !!page.plan.ok && (page.plan.selectedTrackIds || []).length > 1
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            font.pixelSize: 11
                            color: backend.displaySkin.textMuted
                            text: "提示：多轨同时进入同一份连续混音，重叠人声可能互相影响；剪辑点不决定分句。"
                        }
                        CheckBox {
                            visible: !!page.plan.exceedsSingleLimit
                            text: "超出单次传输上限，确认按混音停顿分窗（约 " + (page.plan.estimatedRequests || 1) + " 次请求）"
                            checked: page.allowChunking
                            onCheckedChanged: page.allowChunking = checked
                        }
                    }
                }

                // S8 Subtitle length settings (default 6 / 16)
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    Text { text: "建议最短"; color: backend.displaySkin.textMuted; font.pixelSize: 13; height: 28; verticalAlignment: Text.AlignVCenter }
                    TextField {
                        objectName: "captionMinChars"
                        width: 60; height: 28
                        color: page.ink; font.pixelSize: 13
                        text: page.minCharsText
                        onTextChanged: { page.minCharsText = text; page.parseLengthPrefs() }
                        background: Rectangle { color: backend.displaySkin.bgSunken; radius: 4; border.color: backend.displaySkin.border }
                    }
                    Text { text: "最长"; color: backend.displaySkin.textMuted; font.pixelSize: 13; height: 28; verticalAlignment: Text.AlignVCenter }
                    TextField {
                        objectName: "captionMaxChars"
                        width: 60; height: 28
                        color: page.ink; font.pixelSize: 13
                        text: page.maxCharsText
                        onTextChanged: { page.maxCharsText = text; page.parseLengthPrefs() }
                        background: Rectangle { color: backend.displaySkin.bgSunken; radius: 4; border.color: backend.displaySkin.border }
                    }
                    Text { text: "字"; color: backend.displaySkin.textMuted; font.pixelSize: 13; height: 28; verticalAlignment: Text.AlignVCenter }
                    MdButton {
                        text: "恢复默认"
                        pixelSize: 12
                        onClicked: { page.minCharsText = "6"; page.maxCharsText = "16"; page.parseLengthPrefs() }
                    }
                    MdButton {
                        visible: backend.canRelayoutLastRecognition()
                        text: "重新排版"
                        pixelSize: 12
                        onClicked: {
                            const len = page.parseLengthPrefs()
                            if (!len.ok) { page.notice = page.lengthError; return }
                            const r = backend.relayoutLastRecognition(len.min, len.max)
                            page.notice = r.ok ? ("已重排：新增 " + r.addedCount + " 条（拆 " + r.splitCount + " / 合 " + r.mergedCount + "）") : r.message
                        }
                    }
                }
                Text {
                    visible: page.lengthError.length > 0
                    text: page.lengthError
                    color: "#ff7a7a"
                    font.pixelSize: 12
                }

                // Cloud consent row (frozen to current selection snapshot)
                RowLayout {
                    visible: page.needsCloudConsent()
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: backend.displaySkin.textMuted
                        font.pixelSize: 12
                        text: "将把所选混音发送到外部服务（可能产生费用），变更轨道或模型需重新确认"
                    }
                    MdButton {
                        text: page.cloudConsent ? "已同意" : "同意发送"
                        primary: !page.cloudConsent
                        onClicked: page.cloudConsent = true
                    }
                }
            }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: backend.displaySkin.border }

        // Fixed footer bar
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideRight
                color: backend.displaySkin.textMuted
                font.pixelSize: 12
                text: page.hasTaskSummary ? "" : (!page.ownsDraft ? "序列已切换，请重新打开" : (page.notice || page.lengthError))
            }
            MdButton {
                objectName: "captionRecognizeBack"
                text: "返回"
                onClicked: page.backRequested()
            }
            MdButton {
                objectName: "captionRecognize"
                visible: !page.hasTaskSummary
                primary: true
                text: "开始识别"
                enabled: page.ownsDraft && !page.lengthError && !!page.plan.ok
                onClicked: page.startRecognize(page.scope)
            }
        }
    }
}
