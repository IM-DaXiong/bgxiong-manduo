import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: panel
    objectName: "motionProjectDialog"
    property bool english: false
    function label(zh, en) { return english ? en : zh }
    heading: label("动态模板", "Motion templates")
    closeLabel: label("关闭", "Close ") + heading
    property int token: 0
    property string busy: ""
    // Keep both messages for the same response. Switching language never
    // submits another project action or reopens the current draft.
    property var notice: ["", ""]
    readonly property string status: notice[english ? 1 : 0]
    property var caps: ({})
    property var draft: null
    property var rows: []
    property string selected: ""
    property int draftRevision: 0
    property int planRevision: 0
    property string activePlan: ""
    property string targetBinding: ""
    property bool sharedDraft: false
    property var previewParams: null
    property var replacement: null
    property string failedRender: ""
    property var ready: null
    property var media: []
    property string renderingJob: ""
    property bool edited: false
    property bool autoApplying: false
    property var chosenVideos: null
    property var packaging: null
    readonly property var eligibleTemplates: (packaging?.templates || []).filter(t => t.sequenceEligible === true)
    property var orderedTemplates: []
    property var chosenDirector: null
    property string pendingMenu: ""
    readonly property bool wantsShots: orderedTemplates.some(t => (t.spec?.slots || []).length > 0)
    readonly property bool useDefault: !chosenDirector && !orderedTemplates.length
    readonly property string defaultName: (packaging?.defaultModelLabel || "").trim()
    readonly property bool defaultMissing: useDefault && packaging?.defaultVision === false && !defaultName
    readonly property bool sendSamples: useDefault && packaging?.defaultVision === true && !!defaultName
    readonly property bool canGenerate: !!packaging && !defaultMissing && (!wantsShots || !!chosenDirector?.supportsVision)
    function choose(menu) {
        pendingMenu = menu
        if (!packaging) run("motion.packaging.capabilities")
        else openOptions()
    }
    function openOptions() {
        if (pendingMenu === "order" && packaging?.templateSequence && eligibleTemplates.length)
            orderMenu.open()
        else if (pendingMenu === "director" && packaging?.directors?.length)
            directorMenu.open()
        else notice = pendingMenu === "director" ? ["请先在比格熊启用模型", "Enable a model in BGXiong first."]
                                                 : ["请在比格熊检查已安装模板", "Check installed templates in BGXiong."]
        pendingMenu = ""
    }
    function appendTemplate(item) {
        if (item.spec?.slots?.length && !chosenDirector?.supportsVision) chosenDirector = null
        orderedTemplates = orderedTemplates.concat([item])
    }
    function directorLabel() {
        if (chosenDirector) return chosenDirector.displayName || chosenDirector.modelId
        if (defaultMissing) return label("默认模型不可用，请选择模型", "Default unavailable. Choose a model")
        if (sendSamples) return label("默认模型 · 识别画面 · ", "Default · Vision · ") + defaultName
        if (useDefault && defaultName) return label("默认模型 · ", "Default · ") + defaultName
        return wantsShots ? label("选择视觉模型", "Choose vision model") : label("默认模型", "Default model")
    }
    readonly property var automaticVideos: chosenVideos !== null ? chosenVideos : (caps.timelineVideoAssetIds || [])
    function applyAutomatically() {
        if (busy || autoApplying || edited || sharedDraft || !automaticVideos.length || !canGenerate) return
        resetPreview()
        autoApplying = true
        let params = {requestId:"manduo-auto-"+Date.now()+"-"+token,
            assetIds:automaticVideos, userBrief:autoBrief.text.trim()}
        if (orderedTemplates.length) params.templateSequence = orderedTemplates.map(t => t.templateId)
        if (chosenDirector) {
            params.director = {bindingId:chosenDirector.bindingId, modelId:chosenDirector.modelId}
            if (typeof chosenDirector.thinking === "boolean") params.director.thinking = chosenDirector.thinking
        }
        if (wantsShots || sendSamples) params.visionEnabled = true
        run("local.autoPlan", params)
    }
    function resetPreview() {
        autoApplying = false
        poll.stop()
        ready = null
        previewParams = null
        replacement = null
        failedRender = ""
        renderingJob = ""
    }
    function previewOrRetry() {
        if (busy || autoApplying || edited || poll.running) return
        if (failedRender && previewParams) {
            if (replacement) autoApplying = true
            const job = failedRender
            failedRender = ""
            renderingJob = ""
            // Send the explicit retry once. Polls and placement do not carry it.
            run("motion.packaging.preview", Object.assign({}, previewParams,
                {previewFailureStatus:true, retryFailedJobId:job, requestId:"manduo-render-"+Date.now()+"-"+token}))
            return
        }
        resetPreview()
        previewParams={motionProjectId:projectInput.text,sourceId:sourceInput.text,packagingPlanId:plan.text.trim(),
            draftRevision:draftRevision,planRevision:planRevision}
        if (targetBinding) previewParams.targetBindingId=targetBinding
        pendingMenu = ""
        if (!packaging && can("motion.packaging.capabilities")) run("motion.packaging.capabilities")
        else startPreview()
    }
    function startPreview() {
        if (packaging?.previewFailureStatus) previewParams.previewFailureStatus = true
        run("motion.packaging.preview",previewParams)
    }
    property string syncText: ""
    function saveTitle() {
        resetPreview()
        let changes = [{cardId:selected,op:"setProp",path:"/title",value:titleInput.text}]
        if (subtitleInput.text.length || (draft?.state?.cards?.[selected]?.props?.subtitle || "").length)
            changes.push({cardId:selected,op:"setProp",path:"/subtitle",value:subtitleInput.text})
        let args = {motionProjectId:projectInput.text,sourceId:sourceInput.text,
            expectedRevision:draftRevision,requestId:"manduo-"+Date.now()+"-"+token,
            changes:changes}
        if (activePlan) {
            args.packagingPlanId = activePlan
            args.expectedPlanRevision = planRevision
            run("motion.packaging.plan.update",args)
        } else run("motion.project.save",args)
    }
    function loadPlan() {
        resetPreview()
        run("motion.packaging.plan.get",{motionProjectId:projectInput.text,sourceId:sourceInput.text,
            packagingPlanId:plan.text.trim()})
    }
    Timer {
        id:poll
        interval:1800
        onTriggered:if (panel.visible && panel.previewParams && !panel.busy)
            panel.run("motion.packaging.preview",panel.previewParams)
    }

    function can(name) { return !busy && !autoApplying && !!caps.actions?.includes(name) }
    property bool checkingAfterAdd: false
    function run(action, params, afterAdd) {
        if (busy) return
        checkingAfterAdd = action === "motion.storage.reconcile" && afterAdd === true
        busy = action
        notice = checkingAfterAdd ? ["已更新时间线，正在核对素材…", "Timeline updated. Checking media…"] :
            action === "local.autoPlan" ? ["正在选片和编排图卡…", "Selecting clips and planning cards…"] :
            action === "local.place" ? (replacement ? ["正在更新图卡…", "Updating card…"] : ["正在添加…", "Adding to timeline…"]) :
            action === "motion.packaging.preview" ? ["正在制作预览…", "Preparing preview…"] :
            action.endsWith(".save") || action.endsWith(".update") ? ["正在保存…", "Saving…"] : ["正在读取…", "Loading…"]
        let input = {action:action,params:params || {}}
        if (action !== "capabilities") {
            input.projectId = caps.projectId
            input.sequenceId = caps.sequenceId
            input.expectedRevision = caps.expectedRevision
        }
        backend.requestMotion(++token,JSON.stringify(input))
    }
    function reload() {
        caps = ({})
        draft = null
        rows = []
        resetPreview()
        media = []
        chosenVideos = null
        orderedTemplates = []
        chosenDirector = null
        packaging = null
        pendingMenu = ""
        sharedDraft = false
        edited = false
        activePlan = ""
        targetBinding = ""
        planRevision = 0
        plan.clear()
        selected = ""
        run("capabilities")
    }
    function readDraft(data) {
        if (!data.project?.motionProjectId || !data.source?.sourceId || !data.draft) {
            notice = ["没有可用草稿，请核对项目和来源", "No draft available. Check the project and source."]
            return
        }
        resetPreview()
        activePlan = data.source.activePlanId || ""
        plan.text = activePlan
        targetBinding = ""
        planRevision = 0
        sharedDraft = data.project.hostKind !== "manduo"
            || data.project.externalProjectUid !== caps.externalProjectUid || data.project.timelineUid !== caps.sequenceId
        draft = data.draft
        edited = false
        projectInput.text = data.project.motionProjectId
        sourceInput.text = data.source.sourceId
        draftRevision = draft.latestValidRevision
        rows = Object.keys(draft.state?.cards || {})
        selected = rows.includes(selected) ? selected : (rows[0] || "")
        titleInput.text = draft.state?.cards?.[selected]?.props?.title || ""
        subtitleInput.text = draft.state?.cards?.[selected]?.props?.subtitle || ""
        notice = ["草稿版本 " + draftRevision + " · " + rows.length + " 张图卡",
                  "Draft " + draftRevision + " · Cards: " + rows.length]
        if (activePlan && can("motion.packaging.plan.get")) loadPlan()
    }
    function getDraft() {
        resetPreview()
        draft = null
        run("motion.project.get",{motionProjectId:projectInput.text.trim(),sourceId:sourceInput.text.trim()})
    }
    onOpened: {
        autoBrief.clear()
        projectInput.clear()
        sourceInput.clear()
        reload()
    }
    onClosed: { ++token; busy = ""; draft = null; resetPreview() }
    Connections {
        target: backend
        function onMotionFinished(ticket, response) {
            if (ticket !== panel.token || !panel.visible) return
            const action = panel.busy
            panel.busy = ""
            const r = JSON.parse(response)
            if (action === "local.sync") {
                const data = r.data || {}
                panel.syncText = !r.ok ? panel.label("同步失败，请刷新后重试", "Sync failed. Refresh and retry.")
                    : data.conflict ? panel.label("同步冲突，请刷新后重试", "Sync conflict. Refresh and retry.")
                    : (data.pending > 0 ? panel.label("待同步 " + data.pending, "Pending sync " + data.pending)
                                        : panel.label("已同步", "Synced"))
                panel.run("local.references")
                return
            }
            if (action === "motion.packaging.capabilities" && panel.pendingMenu === "initial") {
                panel.pendingMenu = ""
                // Only a successful reply can enable submission. Older hosts
                // return capabilities without the two default model fields.
                if (r.ok) panel.packaging = r.data
                panel.run("local.sync")
                return
            }
            if (panel.checkingAfterAdd) {
                panel.checkingAfterAdd = false
                panel.notice = r.ok && !r.pending ? ["已更新时间线", "Timeline updated"] :
                    ["已更新时间线，请重新核对素材", "Timeline updated. Check media again."]
                return
            }
            if (!r.ok) {
                panel.autoApplying = false
                const reasons = [r.code, r.error?.code, r.error?.message, r.error, r.message].filter(x => typeof x === "string")
                const has = code => reasons.some(x => x.toUpperCase().includes(code))
                panel.notice = has("MOTION_REVIEW_MODEL_REQUIRED") ? ["请选择模型，或在比格熊设置默认文本模型后刷新", "Choose a model or set the default text model in BGXiong and refresh."] :
                               has("MOTION_DUPLICATE_SHOT") ? ["选中的片段重复，请更换视频或减少用片要求", "Clips overlap. Choose different videos or request fewer clips."] :
                               has("MOTION_DUPLICATE_KEYWORD") ? ["关键词重复，请指定不同的关键词或减少关键词卡", "Use distinct keywords or request fewer keyword cards."] :
                               r.code === "motion_sequence_unsupported" ? ["请更新比格熊以使用模板顺序", "Update BGXiong to use the template order."] :
                               r.code === "motion_invalid_template_sequence" ? ["请刷新并重新选择已安装模板", "Refresh and choose installed templates again."] :
                               r.code === "motion_template_sequence_changed" ? ["图卡与所选模板不符，未添加", "Cards do not match your selection. Nothing added."] :
                               r.code === "motion_invalid_binding" || r.code === "motion_visual_evidence_missing" ? ["分镜依据不完整，未添加", "Shot evidence incomplete. Nothing added."] :
                               r.code === "motion_visual_model_required" ? ["请选择支持画面分析的模型", "Choose a vision model."] :
                               r.code === "motion_existing_placement" ? ["时间线已有图卡，请先检查原投放", "Check the cards already on the timeline."] :
                               r.code === "motion_caption_outside_video" ? ["请检查超出视频范围的字幕", "Check captions outside the video."] :
                               r.code === "motion_asset_excluded" ? ["请重新选择可用视频", "Select available videos again."] :
                               r.code === "motion_revision_changed" ? ["工程已变化，请刷新", "Project changed. Refresh to continue."] :
                               r.code === "motion_overlapping_clip" ? ["图卡与已有片段重叠，请调整图卡时间", "Card overlaps an existing clip. Adjust the card timing."] :
                               r.code === "motion_read_only" ? ["当前为只读", "Read-only access"] :
                               r.code === "motion_outcome_unknown" ? ["结果待确认，请重新读取", "Result unconfirmed. Load again to check."] :
                               r.pending ? ["素材待核对，请连接比格熊后重试", "Connect to BGXiong and retry the media check."] : ["未完成，请核对连接和项目版本", "Check your connection and project version."]
                return
            }
            if (action === "capabilities") {
                panel.caps = r
                if (r.automaticAvailable && panel.can("motion.packaging.capabilities")) {
                    panel.pendingMenu = "initial"
                    panel.run("motion.packaging.capabilities")
                } else panel.run("local.references")
            } else if (action === "local.references") {
                const state = !panel.caps.hostConnected ? ["离线", "Offline"]
                            : panel.caps.readOnly ? ["只读", "Read-only"] : ["已连接", "Connected"]
                const count = r.data.references.length
                panel.notice = [state[0] + " · " + count + " 项素材关联" + (r.pending ? "待核对" : ""),
                                state[1] + " · Media links: " + count + (r.pending ? " (pending)" : "")]
                refresh.forceActiveFocus()
                if (panel.can("motion.project.open") && !projectInput.text)
                    panel.run("motion.project.open",{createIfMissing:false})
            } else if (action === "motion.storage.reconcile") {
                panel.notice = ["已核对 " + r.data.references.length + " 项素材关联",
                                "Media links checked: " + r.data.references.length]
            } else if (action === "motion.project.save" || action === "motion.packaging.plan.update") {
                const target = r.localReplacement
                if (action === "motion.packaging.plan.update" && target?.cardId === panel.selected &&
                    (!panel.sharedDraft || panel.targetBinding) && panel.can("motion.packaging.preview") &&
                    panel.can("motion.packaging.preflight")) {
                    panel.draftRevision = r.data.draftRevision
                    panel.planRevision = r.data.planRevision
                    panel.edited = false
                    if (panel.draft?.state?.cards && r.data.plan?.cards?.[panel.selected])
                        panel.draft.state.cards[panel.selected] = r.data.plan.cards[panel.selected]
                    panel.replacement = target
                    panel.autoApplying = true
                    panel.previewParams = {motionProjectId:projectInput.text, sourceId:sourceInput.text,
                        packagingPlanId:panel.activePlan, draftRevision:panel.draftRevision, planRevision:panel.planRevision}
                    if (panel.targetBinding) panel.previewParams.targetBindingId = panel.targetBinding
                    panel.startPreview()
                } else panel.getDraft()
            } else if (action === "motion.project.open" || action === "motion.project.get") {
                if (r.data.status === "bound" && r.data.targetBindingId &&
                    r.data.draftRevision === panel.draftRevision && r.data.planRevision === panel.planRevision) {
                    panel.targetBinding = r.data.targetBindingId
                    panel.notice = ["已绑定当前时间线", "Current timeline linked"]
                } else if (r.data.status === "notFound") panel.notice = ["当前工程暂无草稿", "No draft for this project yet."]
                else panel.readDraft(r.data)
            } else if (action === "local.media") {
                panel.media = r.data.items.filter(x => x.readability === "ready" && !x.assetId.startsWith("motion-"))
                panel.notice = ["本地可用素材 " + panel.media.length,
                                "Local media available: " + panel.media.length]
                if (panel.media.length) mediaMenu.popup()
            } else if (action === "motion.packaging.media.index") {
                panel.chosenVideos = r.data.items.filter(x => x.readability === "ready" && x.mediaKind === "video").map(x => x.assetId)
                const count = r.data.items.filter(x => x.readability === "ready").length
                panel.notice = ["可用素材 " + count, "Media available: " + count]
            } else if (action === "motion.packaging.plan.get") {
                if (r.data.draftRevision !== panel.draftRevision) {
                    panel.notice = ["方案版本已变化，请重新读取", "Plan changed. Load it again."]
                    return
                }
                panel.planRevision = r.data.planRevision
                panel.activePlan = r.data.packagingPlanId
                panel.rows = Object.keys(r.data.plan?.cards || {}).filter(k =>
                    r.data.plan.cards[k].packagingPlanId === panel.activePlan)
                if (panel.rows.length && !panel.rows.includes(panel.selected)) {
                    panel.selected = panel.rows[0]
                    titleInput.text = r.data.plan.cards[panel.selected]?.props?.title || ""
                }
                panel.notice = ["草稿版本 " + panel.draftRevision + " · 方案版本 " + panel.planRevision,
                                "Draft " + panel.draftRevision + " · Plan " + panel.planRevision]
            } else if (action === "motion.packaging.capabilities") {
                panel.packaging = r.data
                panel.notice = ["", ""]
                if (panel.pendingMenu) panel.openOptions()
                else if (panel.previewParams) panel.startPreview()
            } else if (action === "local.autoPlan") {
                if (r.data.status === "zeroCandidates") {
                    panel.resetPreview()
                    panel.notice = ["没有适合添加的图卡", "No suitable cards"]
                    return
                }
                const params = r.previewParams
                panel.draft = r.draft
                projectInput.text = params.motionProjectId
                sourceInput.text = params.sourceId
                panel.draftRevision = params.draftRevision
                panel.planRevision = params.planRevision
                plan.text = panel.activePlan = params.packagingPlanId
                panel.rows = Object.keys(r.data.plan.cards)
                panel.selected = panel.rows[0] || ""
                titleInput.text = r.data.plan.cards[panel.selected]?.props?.title || ""
                panel.previewParams = params
                panel.run("motion.packaging.preview", params)
            } else if (action === "motion.packaging.preview") {
                if (panel.renderingJob && panel.renderingJob !== r.data.jobId) {
                    panel.resetPreview()
                    panel.notice = ["渲染任务已变化，请重新预演", "Render changed. Preview the plan again."]
                    return
                }
                if (r.data.status === "ready") {
                    if (panel.autoApplying) {
                        const args = Object.assign({},panel.previewParams,{confirmedBundleId:r.data.bundleId})
                        if (panel.replacement) args.localReplacement = panel.replacement
                        panel.run("local.place",args)
                        return
                    }
                    panel.ready = r.data
                    panel.notice = [r.data.scenes.length + " 张图卡可添加",
                                "Cards ready to add: " + r.data.scenes.length]
                } else if (r.data.status === "failed" && r.data.retryScope === "render" &&
                           typeof r.data.jobId === "string" && r.data.jobId.length && panel.previewParams) {
                    panel.autoApplying = false
                    panel.ready = null
                    panel.failedRender = r.data.jobId
                    panel.notice = ["渲染失败，可保留方案重试", "Render failed. You can retry this plan."]
                } else if (r.data.status === "rendering" && typeof r.data.jobId === "string" && r.data.jobId.length) {
                    panel.renderingJob = r.data.jobId
                    panel.notice = ["正在制作预览…", "Preparing preview…"]
                    poll.restart()
                } else {
                    panel.autoApplying = false
                    panel.notice = ["预览尚未完成，请稍后再查", "Preview not ready. Check again later."]
                }
            } else if (action === "local.place") {
                const replaced = !!panel.replacement
                panel.resetPreview()
                panel.caps.expectedRevision = r.revision
                panel.notice = replaced ? ["已更新图卡", "Card updated"] : ["已添加到时间线", "Added to timeline"]
                if (panel.can("motion.storage.reconcile")) panel.run("motion.storage.reconcile", {}, true)
            }
        }
    }
    component Field: TextField {
        Layout.fillWidth: true
        selectByMouse: true
        enabled: !panel.busy && !panel.autoApplying
        color: backend.displaySkin.text
        placeholderTextColor: backend.displaySkin.textMuted
        background: Rectangle { color: backend.displaySkin.bgSunken; radius: 4; border.color: backend.displaySkin.border }
    }
    ColumnLayout {
        width: panel.availableWidth
        spacing: 12
        Flow {
            Layout.fillWidth: true
            Layout.preferredHeight: implicitHeight
            spacing: 6
            MdButton { id:refresh; text:panel.label("刷新", "Refresh"); enabled:!panel.busy && !panel.autoApplying; onClicked:panel.reload() }
            MdButton {
                text:panel.draft && panel.can("motion.packaging.media.index") ? panel.label("添加本地素材", "Add local media") : panel.label("本地素材", "Local media")
                enabled:!panel.busy && !panel.autoApplying
                onClicked:panel.run("local.media")
                MdMenu {
                    id:mediaMenu
                    MenuItem {
                        text:panel.label("添加全部可用素材", "Add all available media")
                        enabled:!!panel.draft && panel.can("motion.packaging.media.index")
                        visible:panel.media.length > 1
                        height:visible ? implicitHeight : 0
                        onTriggered:panel.run("motion.packaging.media.index",{motionProjectId:projectInput.text,
                            assetIds:panel.media.map(item=>item.assetId)})
                    }
                    Instantiator {
                        model:panel.media
                        delegate:MenuItem {
                            required property var modelData
                            text:modelData.displayName
                            enabled:!!panel.draft && panel.can("motion.packaging.media.index")
                            onTriggered:panel.run("motion.packaging.media.index",{motionProjectId:projectInput.text,assetIds:[modelData.assetId]})
                        }
                        onObjectAdded:function(i,o){mediaMenu.insertItem(i+1,o)}
                        onObjectRemoved:function(i,o){mediaMenu.removeItem(o)}
                    }
                }
            }
            MdButton { text:panel.label("核对素材", "Check media"); enabled:panel.can("motion.storage.reconcile"); onClicked:panel.run("motion.storage.reconcile") }
            MdButton { text:panel.label("打开当前工程草稿", "Open project draft"); enabled:panel.can("motion.project.open")
                onClicked:panel.run("motion.project.open",{createIfMissing:true,displayName:panel.caps.projectId}) }
            MdButton {
                objectName: "motionLanguage"
                text: panel.label("English", "中文")
                onClicked: panel.english = !panel.english
            }
        }
        RowLayout {
            visible:panel.caps.automaticAvailable === true && !panel.sharedDraft
            MdButton {
                objectName:"motionChooseTemplate"
                text:panel.label("添加模板","Add template")
                enabled:panel.can("motion.packaging.capabilities")
                onClicked:panel.choose("order")
                MdMenu {
                    id:orderMenu
                    Instantiator {
                        model:panel.eligibleTemplates
                        delegate:MenuItem {
                            required property var modelData
                            objectName:"motionTemplate-" + modelData.templateId
                            text:modelData.displayName || modelData.templateId
                            onTriggered:panel.appendTemplate(modelData)
                        }
                        onObjectAdded:function(i,o){orderMenu.insertItem(i,o)}
                        onObjectRemoved:function(i,o){orderMenu.removeItem(o)}
                    }
                }
            }
            MdButton {
                objectName:"motionChooseDirector"
                Layout.fillWidth:true
                Layout.minimumWidth:80
                text:panel.directorLabel()
                tooltipText:text
                primary:!panel.canGenerate
                enabled:panel.can("motion.packaging.capabilities")
                onClicked:panel.choose("director")
                MdMenu {
                    id:directorMenu
                    width:Math.min(panel.availableWidth,400)
                    MenuItem {
                        text:panel.label("默认模型","Default model")
                        enabled:!panel.wantsShots
                        onTriggered:panel.chosenDirector=null
                    }
                    Instantiator {
                        model:panel.packaging?.directors || []
                        delegate:MenuItem {
                            required property var modelData
                            enabled:!panel.wantsShots || !!modelData.supportsVision
                            objectName:"motionDirector-" + modelData.bindingId + "/" + modelData.modelId
                            text:modelData.displayName || modelData.modelId
                            onTriggered:panel.chosenDirector=modelData
                        }
                        onObjectAdded:function(i,o){directorMenu.insertItem(i+1,o)}
                        onObjectRemoved:function(i,o){directorMenu.removeItem(o)}
                    }
                }
            }
        }
        RowLayout {
            visible:panel.caps.automaticAvailable === true && !panel.sharedDraft && panel.orderedTemplates.length>0
            Text {
                Layout.fillWidth:true
                Layout.minimumWidth:60
                text:panel.orderedTemplates.map(t => t.displayName || t.templateId).join("  ›  ")
                textFormat:Text.PlainText
                elide:Text.ElideLeft
                color:backend.displaySkin.text
                font.pixelSize:14
            }
            MdButton {
                objectName:"motionRemoveTemplate"
                text:panel.label("移除末项","Remove last")
                enabled:!panel.busy && !panel.autoApplying
                onClicked:panel.orderedTemplates=panel.orderedTemplates.slice(0,-1)
            }
        }
        Text {
            objectName:"motionSampleNotice"
            Layout.fillWidth:true
            visible:panel.caps.automaticAvailable === true && !panel.sharedDraft && panel.sendSamples
            text:panel.label("一键包装将向默认模型发送视频采样画面，用于选片。", "Auto-placement sends sampled video frames to the default model for clip selection.")
            textFormat:Text.PlainText
            wrapMode:Text.Wrap
            color:backend.displaySkin.text
            font.pixelSize:14
        }
        RowLayout {
            visible:panel.caps.automaticAvailable === true && !panel.sharedDraft
            Field {
                id:autoBrief
                objectName:"motionAutoBrief"
                placeholderText:panel.chosenVideos !== null ? panel.label("用所选视频包装", "Use selected videos")
                                                         : panel.label("用时间线视频包装", "Use timeline videos")
            }
            MdButton {
                objectName:"motionAutoPlace"
                text:panel.label("一键包装入轨", "Auto-place cards")
                primary:true
                enabled:panel.can("motion.packaging.plan.create") && !panel.edited && !poll.running && panel.automaticVideos.length>0 && panel.canGenerate
                onClicked:panel.applyAutomatically()
            }
        }
        RowLayout {
            Field { id:projectInput; objectName:"motionProjectId"; placeholderText:panel.label("动态模板项目 ID", "Motion project ID"); onTextEdited:{panel.draft=null;panel.resetPreview()} }
            Field { id:sourceInput; objectName:"motionSourceId"; placeholderText:panel.label("来源 ID", "Source ID"); onTextEdited:{panel.draft=null;panel.resetPreview()} }
            MdButton { objectName:"readMotionDraft"; text:panel.label("读取", "Load"); enabled:panel.can("motion.project.get") && projectInput.text.trim().length>0 && sourceInput.text.trim().length>0
                onClicked:panel.getDraft() }
        }
        RowLayout {
            visible:!!panel.draft
            Field { id:card; text:panel.selected; placeholderText:panel.label("图卡 ID", "Card ID")
                onTextEdited: { panel.edited=false; panel.resetPreview(); panel.selected=text; titleInput.text=panel.draft?.state?.cards?.[text]?.props?.title || ""; subtitleInput.text=panel.draft?.state?.cards?.[text]?.props?.subtitle || "" } }
            Field { id:titleInput; objectName:"motionTitle"; placeholderText:panel.label("图卡标题", "Card title")
                onTextEdited:{panel.edited=true; panel.resetPreview()}
            }
            Field { id:subtitleInput; objectName:"motionSubtitle"; placeholderText:panel.label("副标题", "Subtitle")
                onTextEdited:{panel.edited=true; panel.resetPreview()}
            }
            MdButton { objectName:"saveMotionDraft"; text:panel.label("保存", "Save"); primary:true
                enabled:(panel.activePlan ? (panel.planRevision>0 && panel.can("motion.packaging.plan.update"))
                                         : panel.can("motion.project.save")) && panel.selected.trim().length>0 && !!panel.draft
                onClicked:panel.saveTitle()
            }
        }
        RowLayout {
            visible:!!panel.draft && !!panel.caps.actions?.includes("motion.packaging.plan.get")
            Field { id:plan; placeholderText:panel.label("包装方案 ID", "Plan ID"); onTextEdited:{panel.targetBinding=""; panel.planRevision=0; panel.resetPreview()} }
            MdButton { text:panel.label("读取方案", "Load plan"); enabled:!panel.busy && plan.text.trim().length>0; onClicked:panel.loadPlan() }
        }
        RowLayout {
            visible:!!panel.draft && panel.planRevision>0
            MdButton {
                objectName:"bindMotionTarget"
                visible:panel.sharedDraft
                text:panel.targetBinding ? panel.label("已绑定", "Linked") : panel.label("绑定当前时间线", "Link timeline")
                enabled:!panel.edited && !panel.targetBinding && panel.can("motion.project.open")
                onClicked:{
                    panel.resetPreview()
                    panel.run("motion.project.open",{bindFrom:{motionProjectId:projectInput.text,sourceId:sourceInput.text,
                        packagingPlanId:plan.text.trim(),draftRevision:panel.draftRevision,
                        planRevision:panel.planRevision,confirmed:true}})
                }
            }
            MdButton { objectName:"previewMotionPlan"
                text:panel.failedRender ? panel.label("重试渲染", "Retry render") : panel.label("预演", "Preview")
                enabled:(!panel.sharedDraft || !!panel.targetBinding) && !panel.edited && panel.can("motion.packaging.preview") && panel.planRevision>0 && !poll.running
                onClicked:panel.previewOrRetry()
            }
            MdButton {
                primary:true; text:panel.label("添加到时间线", "Add to timeline")
                enabled:!!panel.ready && !panel.edited && !!panel.draft
                        && panel.can("motion.packaging.preview") && panel.can("motion.packaging.preflight")
                onClicked:panel.run("local.place",Object.assign({},panel.previewParams,{confirmedBundleId:panel.ready.bundleId}))
            }
        }
        Image {
            objectName:"motionThumbnail"
            visible:!!panel.ready && !!panel.draft
            Layout.fillWidth:true
            Layout.preferredHeight:140
            fillMode:Image.PreserveAspectFit
            asynchronous:true
            source:panel.ready?.thumbnail || ""
        }
        RowLayout {
            MdButton { objectName:"syncMotionChanges"; text:panel.label("同步", "Sync"); enabled:!panel.busy
                onClicked:panel.run("local.sync") }
            Text { text:panel.syncText; color:backend.displaySkin.text; textFormat:Text.PlainText; Layout.fillWidth:true; wrapMode:Text.Wrap }
        }
        Text { text:panel.status; color:backend.displaySkin.text; textFormat:Text.PlainText; Layout.fillWidth:true; wrapMode:Text.Wrap }
    }
}
