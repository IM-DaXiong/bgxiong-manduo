import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

// R2.1 / S1 / S3 / S6 / S8: Dedicated ASR recognition dialog.
// Editing moved to MdCaptionManager; this dialog handles source/model selection,
// multi-track continuous mixdown preview, length preferences, consent, and progress.
MdDialog {
    id: dlg
    objectName: "captionsDialog"
    heading: "语音识别字幕"
    initialWidth: 760
    initialHeight: 480
    minDialogWidth: 340
    minDialogHeight: 260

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
    property bool catalogBusy: false
    property bool cloudConsent: false
    property bool allowChunking: false
    property bool retryAvailable: false
    property int elapsedSec: 0
    property string langText: "zh"
    property string minCharsText: "6"
    property string maxCharsText: "16"
    property string lengthError: ""

    readonly property color ink: backend.displaySkin.text
    readonly property bool ownsDraft: visible && ownerPath === backend.projectPath &&
                                      ownerSequence === backend.currentSequenceId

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
        if (!visible || !backend.projectPath) return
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

    function openRecognize() {
        baseRevision = backend.revision
        ownerPath = backend.projectPath
        ownerSequence = backend.currentSequenceId
        scope = "track"
        retryAvailable = false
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
        open()
    }

    // Compatibility shim for callers passing an index or cueId.
    function editCue(target) {
        if (target === -1 || target === "" || target === undefined || target === null) {
            openRecognize()
        } else {
            openRecognize()
        }
    }

    function refreshCatalog() {
        catalogBusy = true
        notice = ""
        catalogModels = []
        modelId = ""
        cloudConsent = false
        sourcesRequest = backend.loadCustomSubtitleSources()
        catalogRequest = backend.loadSubtitleCatalog(sourceId)
    }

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
        const cur = String(dlg.langText || "").trim()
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
        if (!ownsDraft) { notice = "工程或序列已变化，请重新打开"; return }
        if (backend.revision !== baseRevision) { notice = "工程有新编辑，请重新打开"; return }
        if (catalogBusy) { notice = "正在读取识别模型"; return }
        if (!modelId) { notice = catalogModels.length ? "请先选择识别模型" : "当前来源没有可用模型"; return }
        const len = parseLengthPrefs()
        if (!len.ok) { notice = lengthError; return }
        if (runScope !== "retry") {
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
        }
        backend.setLayoutValue("subtitleMinChars", len.min)
        backend.setLayoutValue("subtitleMaxChars", len.max)
        backend.rememberSubtitleChoice(sourceId, modelId)
        retryAvailable = false
        elapsedSec = 0
        elapsedTimer.start()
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
        notice = ok ? "正在准备混音与识别" : backend.statusText
        if (!backend.recognizing) elapsedTimer.stop()
    }

    onAboutToHide: {
        if (backend.recognizing) backend.cancelRecognition()
        backend.clearCaptionRetry()
        elapsedTimer.stop()
    }

    Timer {
        id: elapsedTimer
        interval: 1000
        repeat: true
        onTriggered: if (backend.recognizing) dlg.elapsedSec += 1
    }

    Connections {
        target: backend
        function onCaptionRecognitionFinished(committed, message, addedCount, addedIds) {
            if (!dlg.ownsDraft) return
            elapsedTimer.stop()
            dlg.notice = message
            dlg.retryAvailable = backend.canRetryCaptions()
            dlg.cloudConsent = false
            if (!committed) return
            dlg.baseRevision = backend.revision
            dlg.close()
        }
        function onSubtitleCatalogLoaded(requestId, catalog) {
            if (requestId !== dlg.catalogRequest) return
            dlg.catalogBusy = false
            if (!catalog.ok) {
                dlg.catalogModels = []
                dlg.modelId = ""
                dlg.notice = catalog.message || "无法读取识别模型"
                return
            }
            dlg.catalogModels = catalog.models || []
            dlg.configRevision = catalog.configRevision || ((dlg.catalogModels[0] && dlg.catalogModels[0].configRevision) || "")
            const remembered = backend.rememberedSubtitleChoice()
            let chosen = ""
            if (!remembered.followDefault && remembered.modelId && dlg.catalogModels.some(m => m.id === remembered.modelId))
                chosen = remembered.modelId
            else {
                const defaults = dlg.catalogModels.filter(m => m.isDefault)
                if (defaults.length === 1) chosen = defaults[0].id
            }
            dlg.modelId = chosen
            dlg.updateMixdownPlan()
            if (!dlg.catalogModels.length) dlg.notice = "当前来源没有可识别且带时间码的模型"
            else if (!chosen) dlg.notice = "没有唯一默认模型，请先选择"
            else dlg.notice = ""
        }
        function onSubtitleSourcesLoaded(requestId, sources, error) {
            if (requestId !== dlg.sourcesRequest) return
            dlg.customSources = sources || []
            if (error) { dlg.catalogBusy = false; dlg.notice = error; return }
            if (dlg.sourceId !== "bigbear" && !dlg.customSources.some(s => s.id === dlg.sourceId)) {
                dlg.sourceId = "bigbear"
                dlg.refreshCatalog()
            }
        }
    }

    contentItem: ColumnLayout {
        spacing: 10

        ScrollView {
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
                        enabled: !backend.recognizing
                        text: "比格熊"
                        primary: dlg.sourceId === "bigbear"
                        onClicked: { dlg.sourceId = "bigbear"; dlg.refreshCatalog() }
                    }
                    MdButton {
                        objectName: "captionSourceCustom"
                        enabled: !backend.recognizing
                        text: "自配服务"
                        primary: dlg.sourceId !== "bigbear"
                        onClicked: {
                            dlg.sourceId = dlg.customSources.length ? dlg.customSources[0].id : "custom"
                            dlg.refreshCatalog()
                        }
                    }
                    MdButton {
                        objectName: "captionModelPicker"
                        enabled: !backend.recognizing && dlg.catalogModels.length > 0
                        text: {
                            const m = dlg.selectedModel()
                            return m ? m.name : (dlg.catalogBusy ? "读取中…" : "选择模型")
                        }
                        onClicked: modelMenu.popup()
                        MdMenu {
                            id: modelMenu
                            Instantiator {
                                model: dlg.catalogModels
                                delegate: MenuItem {
                                    required property var modelData
                                    text: modelData.name + (modelData.isDefault ? " · 默认" : "")
                                    onTriggered: {
                                        dlg.modelId = modelData.id
                                        dlg.configRevision = modelData.configRevision || dlg.configRevision
                                        dlg.revokeConsent()
                                        dlg.updateMixdownPlan()
                                    }
                                }
                                onObjectAdded: (index, object) => modelMenu.insertItem(index, object)
                                onObjectRemoved: (index, object) => modelMenu.removeItem(object)
                            }
                        }
                    }
                    MdButton {
                        objectName: "captionRefreshCatalog"
                        enabled: !backend.recognizing && !dlg.catalogBusy
                        text: dlg.catalogBusy ? "读取中" : "刷新"
                        onClicked: dlg.refreshCatalog()
                    }
                    MdButton {
                        visible: dlg.sourceId !== "bigbear" && !dlg.customSources.length
                        text: "复制给智能体"
                        onClicked: dlg.notice = backend.copyAgentHandoff("lite", [], "subtitle-config") ? "已复制，粘贴给智能体即可" : backend.statusText
                    }
                }

                // Scope & Language row
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    Text { text: "范围"; color: backend.displaySkin.textMuted; font.pixelSize: 13; height: 30; verticalAlignment: Text.AlignVCenter }
                    MdButton {
                        objectName: "captionScopeBtn"
                        enabled: !backend.recognizing
                        text: dlg.scope === "clip" ? "所选片段" : dlg.scope === "range" ? "时间线选区" : "所选整轨"
                        onClicked: scopeMenu.popup()
                        MdMenu {
                            id: scopeMenu
                            MenuItem { text: "所选整轨"; onTriggered: { dlg.scope = "track"; dlg.revokeConsent(); dlg.updateMixdownPlan() } }
                            MenuItem { text: "时间线选区"; onTriggered: { dlg.scope = "range"; dlg.revokeConsent(); dlg.updateMixdownPlan() } }
                            MenuItem { text: "所选片段"; onTriggered: { dlg.scope = "clip"; dlg.revokeConsent(); dlg.updateMixdownPlan() } }
                        }
                    }
                    Text { text: "语言"; color: backend.displaySkin.textMuted; font.pixelSize: 13; height: 30; verticalAlignment: Text.AlignVCenter }
                    MdButton {
                        objectName: "captionLangBtn"
                        enabled: !backend.recognizing
                        text: dlg.languageLabel(dlg.langText)
                        onClicked: langMenu.popup()
                        MdMenu {
                            id: langMenu
                            Instantiator {
                                model: dlg.languageOptions()
                                delegate: MenuItem {
                                    required property var modelData
                                    text: dlg.languageLabel(modelData)
                                    onTriggered: {
                                        dlg.langText = String(modelData)
                                    }
                                }
                                onObjectAdded: (index, object) => langMenu.insertItem(index, object)
                                onObjectRemoved: (index, object) => langMenu.removeItem(object)
                            }
                        }
                    }
                    MdButton {
                        visible: dlg.scope !== "clip"
                        enabled: !backend.recognizing
                        text: "全选有效轨"
                        onClicked: {
                            dlg.selectedTrackIds = (dlg.plan.tracks || []).filter(t => t.available).map(t => t.trackId)
                            dlg.revokeConsent()
                            dlg.updateMixdownPlan()
                        }
                    }
                    MdButton {
                        visible: dlg.scope !== "clip"
                        enabled: !backend.recognizing
                        text: "清空"
                        onClicked: {
                            dlg.selectedTrackIds = []
                            dlg.revokeConsent()
                            dlg.updateMixdownPlan()
                        }
                    }
                }

                // Multi-track checklist (S3 / D5)
                Rectangle {
                    visible: dlg.scope !== "clip"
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
                                model: dlg.plan.tracks || []
                                delegate: Rectangle {
                                    required property var modelData
                                    readonly property bool checked: dlg.selectedTrackIds.includes(modelData.trackId)
                                    Layout.fillWidth: true
                                    height: 32
                                    radius: 4
                                    color: checked ? backend.displaySkin.selectedRow : "transparent"
                                    MouseArea {
                                        anchors.fill: parent
                                        enabled: modelData.available && !backend.recognizing
                                        onClicked: {
                                            const id = modelData.trackId
                                            dlg.selectedTrackIds = checked
                                                ? dlg.selectedTrackIds.filter(x => x !== id)
                                                : dlg.selectedTrackIds.concat([id])
                                            dlg.revokeConsent()
                                            dlg.updateMixdownPlan()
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
                                        Text { text: modelData.label; color: dlg.ink; font.bold: true; font.pixelSize: 13; Layout.preferredWidth: 32 }
                                        Text { text: modelData.name; color: dlg.ink; font.pixelSize: 13; elide: Text.ElideRight; Layout.fillWidth: true }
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
                                visible: !(dlg.plan.tracks || []).length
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
                    border.color: dlg.plan.exceedsSingleLimit ? "#ff9955" : backend.displaySkin.border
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
                            color: dlg.ink
                            text: dlg.plan.ok
                                ? ("一份连续混音 · " + (dlg.plan.selectedTrackIds || []).length + " 轨 · 区间 [" + dlg.plan.beginFrame + ", " + dlg.plan.endFrame + ") · "
                                   + (dlg.plan.durationMs / 1000).toFixed(1) + " 秒 · 约 " + (dlg.plan.estimatedBytes / 1024 / 1024).toFixed(2) + " MB · 预计 " + dlg.plan.estimatedRequests + " 次提交")
                                : (dlg.plan.message || "请选择轨道预览混音输入")
                        }
                        Text {
                            visible: !!dlg.plan.ok && (dlg.plan.selectedTrackIds || []).length > 1
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            font.pixelSize: 11
                            color: backend.displaySkin.textMuted
                            text: "提示：多轨同时进入同一份连续混音，重叠人声可能互相影响；剪辑点不决定分句。"
                        }
                        CheckBox {
                            visible: !!dlg.plan.exceedsSingleLimit
                            text: "超出单次传输上限，确认按混音停顿分窗（约 " + (dlg.plan.estimatedRequests || 1) + " 次请求）"
                            checked: dlg.allowChunking
                            onCheckedChanged: dlg.allowChunking = checked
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
                        color: dlg.ink; font.pixelSize: 13
                        text: dlg.minCharsText
                        onTextChanged: { dlg.minCharsText = text; dlg.parseLengthPrefs() }
                        background: Rectangle { color: backend.displaySkin.bgSunken; radius: 4; border.color: backend.displaySkin.border }
                    }
                    Text { text: "最长"; color: backend.displaySkin.textMuted; font.pixelSize: 13; height: 28; verticalAlignment: Text.AlignVCenter }
                    TextField {
                        objectName: "captionMaxChars"
                        width: 60; height: 28
                        color: dlg.ink; font.pixelSize: 13
                        text: dlg.maxCharsText
                        onTextChanged: { dlg.maxCharsText = text; dlg.parseLengthPrefs() }
                        background: Rectangle { color: backend.displaySkin.bgSunken; radius: 4; border.color: backend.displaySkin.border }
                    }
                    Text { text: "字"; color: backend.displaySkin.textMuted; font.pixelSize: 13; height: 28; verticalAlignment: Text.AlignVCenter }
                    MdButton {
                        text: "恢复默认"
                        pixelSize: 12
                        onClicked: { dlg.minCharsText = "6"; dlg.maxCharsText = "16"; dlg.parseLengthPrefs() }
                    }
                    MdButton {
                        visible: backend.canRelayoutLastRecognition() && !backend.recognizing
                        text: "重新排版"
                        pixelSize: 12
                        onClicked: {
                            const len = dlg.parseLengthPrefs()
                            if (!len.ok) { dlg.notice = dlg.lengthError; return }
                            const r = backend.relayoutLastRecognition(len.min, len.max)
                            dlg.notice = r.ok ? ("已重排：新增 " + r.addedCount + " 条（拆 " + r.splitCount + " / 合 " + r.mergedCount + "）") : r.message
                        }
                    }
                }
                Text {
                    visible: dlg.lengthError.length > 0
                    text: dlg.lengthError
                    color: "#ff7a7a"
                    font.pixelSize: 12
                }

                // Cloud consent row (frozen to current selection snapshot)
                RowLayout {
                    visible: dlg.needsCloudConsent() && !backend.recognizing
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
                        text: dlg.cloudConsent ? "已同意" : "同意发送"
                        primary: !dlg.cloudConsent
                        onClicked: dlg.cloudConsent = true
                    }
                }

                // Progress row
                RowLayout {
                    visible: backend.recognizing
                    Layout.fillWidth: true
                    spacing: 8
                    BusyIndicator { running: backend.recognizing; Layout.preferredWidth: 20; Layout.preferredHeight: 20 }
                    Text {
                        color: dlg.ink
                        font.pixelSize: 13
                        text: (backend.recognitionStage === "mix" ? "正在连续混音"
                               : backend.recognitionStage === "write" ? "正在写入字幕"
                               : backend.recognitionStage === "recognize" ? "正在识别"
                               : "正在准备")
                              + (backend.recognitionTotal > 0 ? ("  " + backend.recognitionDone + "/" + backend.recognitionTotal) : "")
                              + "  " + dlg.elapsedSec + " 秒"
                    }
                }
            }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: backend.displaySkin.border }

        // Footer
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
                text: !dlg.ownsDraft ? "序列已切换，请重新打开" : (dlg.notice || dlg.lengthError)
            }
            MdButton {
                visible: dlg.ownsDraft && dlg.retryAvailable && !backend.recognizing
                text: "重试失败窗口"
                onClicked: dlg.startRecognize("retry")
            }
            MdButton {
                text: "关闭"
                onClicked: dlg.close()
            }
            MdButton {
                objectName: "captionRecognize"
                primary: true
                text: backend.recognizing ? "停止等待" : "识别字幕"
                enabled: backend.recognizing || (dlg.ownsDraft && !dlg.lengthError && !!dlg.plan.ok)
                onClicked: {
                    if (backend.recognizing) {
                        backend.cancelRecognition()
                        dlg.notice = "已停止等待，服务端任务可能仍在运行"
                        return
                    }
                    dlg.startRecognize(dlg.scope)
                }
            }
        }
    }
}
