import QtQuick
import QtQuick.Controls
import QtTest
import Manduo

// Only the QML event sequence is isolated here. Real model and export acceptance
// uses the signed-in host, independent Manduo projects and the production CLI.
Item {
    width: 760
    height: 680
    property QtObject backend: QtObject {
        property var displaySkin: ({
            accentHover:"#777", tooltipBorder:"#eee", selectedRowText:"#eee", buttonBorder:"#555",
            text:"#fff", bgRaised:"#222", tooltipText:"#fff", accentFill:"#e93", border:"#555",
            buttonDown:"#444", accentHoverText:"#fff", accentInk:"#333", bgSunken:"#181818",
            buttonHover:"#666", button:"#333", accentText:"#fff", textMuted:"#aaa",
            tooltipSurface:"#333", selectedRow:"#444"
        })
        property int calls: 0
        property var last: null
        signal motionFinished(int ticket, string response)
        function requestMotion(t, body) { ++calls; last=JSON.parse(body) }
    }
    MdMotionProject { id: panel; width: 500; x: 12; y: 12 }
    TestCase {
        name: "AutomaticMotion"
        when: windowShown
        function finish(result) {
            backend.motionFinished(panel.token, JSON.stringify(result))
            wait(15)
        }
        function openProject(capabilities) {
            panel.open()
            tryCompare(panel, "opened", true)
            finish({ok:true, actions:["motion.project.open","motion.packaging.plan.create",
                        "motion.packaging.preview","motion.packaging.preflight","motion.storage.reconcile","motion.packaging.capabilities"],
                    automaticAvailable:true, timelineVideoAssetIds:["video"], hostConnected:true,
                    projectId:"mp", sequenceId:"seq", expectedRevision:7})
            compare(backend.last.action,"motion.packaging.capabilities")
            const loading=backend.calls
            panel.applyAutomatically()
            compare(backend.calls,loading)
            finish({ok:true,data:capabilities || {}})
            finish({ok:true,data:{references:[]}})
            finish({ok:true,data:{status:"notFound"}})
            const go=findChild(panel,"motionAutoPlace")
            verify(go && go.visible)
            verify(go.x+go.width<=panel.availableWidth+1)
            return go
        }
        function test_auto() {
            const go=openProject()
            verify(go.enabled)
            findChild(panel,"motionAutoBrief").text="采访"
            mouseClick(go)
            compare(backend.last.action,"local.autoPlan")
            compare(backend.last.params.assetIds[0],"video")
            compare(backend.last.params.userBrief,"采访")
            verify(!("visionEnabled" in backend.last.params))
            verify(!go.enabled)
            const n=backend.calls
            panel.applyAutomatically()
            compare(backend.calls,n)
            finish({ok:true,data:{status:"zeroCandidates"}})
            verify(go.enabled)
            compare(backend.calls,n)
            mouseClick(go)
            const p={motionProjectId:"a",sourceId:"s",packagingPlanId:"p",draftRevision:1,planRevision:1,localSnapshot:"frozen"}
            finish({ok:true,data:{plan:{cards:{card:{props:{title:"采访"}}}}},draft:{latestValidRevision:1},previewParams:p})
            compare(backend.last.action,"motion.packaging.preview")
            compare(backend.last.params.localSnapshot,"frozen")
            finish({ok:true,data:{status:"ready",bundleId:"b",scenes:[{}]}})
            compare(backend.last.action,"local.place")
            compare(backend.last.params.confirmedBundleId,"b")
            compare(backend.last.params.localSnapshot,"frozen")
            compare(backend.last.expectedRevision,7)
            finish({ok:true,revision:8})
            compare(backend.last.action,"motion.storage.reconcile")
            compare(backend.last.expectedRevision,8)
            finish({ok:true,data:{references:[{},{}]}})
            verify(panel.status.includes("已添加"))
            panel.close()
            tryCompare(panel,"opened",false)
        }
        function test_explicit_render_retry() {
            const go=openProject()
            mouseClick(go)
            const p={motionProjectId:"m",sourceId:"s",packagingPlanId:"p",planRevision:1,draftRevision:3,
                     localSnapshot:"unchanged",requestId:"initial",previewFailureStatus:true}
            finish({ok:true,data:{plan:{cards:{one:{props:{title:"测试"}}}}},draft:{latestValidRevision:3},previewParams:p})
            const n=backend.calls
            finish({ok:true,data:{status:"failed",jobId:"failed-job",retryScope:"render"}})
            compare(n,backend.calls)
            const retry=findChild(panel,"previewMotionPlan")
            tryCompare(retry,"visible",true)
            compare(retry.text,"重试渲染")
            verify(retry.enabled)
            mouseClick(retry)
            compare(backend.last.action,"motion.packaging.preview")
            compare(backend.last.params.localSnapshot,"unchanged")
            compare(backend.last.params.retryFailedJobId,"failed-job")
            compare(backend.last.params.previewFailureStatus,true)
            verify(backend.last.params.requestId!=="initial")
            panel.previewOrRetry()
            compare(backend.calls,n+1)
            finish({ok:true,data:{status:"rendering",jobId:"child"}})
            tryCompare(backend,"calls",n+2,3500)
            compare(backend.last.action,"motion.packaging.preview")
            verify(!backend.last.params.retryFailedJobId)
            compare(backend.last.params.draftRevision,3)
            finish({ok:true,data:{status:"ready",jobId:"child",bundleId:"b",scenes:[{}]}})
            compare(backend.calls,n+2)
            compare(panel.ready.bundleId,"b")
            panel.close()
            tryCompare(panel,"opened",false)
        }
        function test_render_changed_or_closed() {
            const go=openProject()
            mouseClick(go)
            const p={motionProjectId:"m",sourceId:"s",packagingPlanId:"p",planRevision:1,draftRevision:3,localSnapshot:"f"}
            finish({ok:true,data:{plan:{cards:{one:{props:{}}}}},draft:{latestValidRevision:3},previewParams:p})
            finish({ok:true,data:{status:"rendering",jobId:"a"}})
            const n=backend.calls
            tryCompare(backend,"calls",n+1,3500)
            finish({ok:true,data:{status:"ready",jobId:"b",bundleId:"other",scenes:[{}]}})
            compare(backend.calls,n+1)
            verify(!panel.ready && !panel.autoApplying && !panel.failedRender)
            mouseClick(go)
            finish({ok:true,data:{plan:{cards:{one:{props:{}}}}},draft:{latestValidRevision:3},previewParams:p})
            finish({ok:true,data:{status:"rendering",jobId:"c"}})
            panel.close()
            tryCompare(panel,"opened",false)
            const finalCount=backend.calls
            wait(1900)
            compare(backend.calls,finalCount)
        }
        function test_default_vision() {
            const go=openProject({defaultVision:true,defaultModelLabel:"Vision QA"})
            const label=findChild(panel,"motionChooseDirector")
            const warning=findChild(panel,"motionSampleNotice")
            verify(go.enabled && warning.visible && warning.text.includes("发送视频采样画面"))
            verify(label.text.includes("默认模型") && label.text.includes("Vision QA") && label.text.includes("识别画面"))
            findChild(panel,"motionAutoBrief").text="采访对比"
            for (const item of [["MOTION_REVIEW_MODEL_REQUIRED","请选择模型"], ["MOTION_DUPLICATE_SHOT","片段重复"],
                                ["motion_duplicate_shot","片段重复"], ["MOTION_DUPLICATE_KEYWORD","关键词重复"]]) {
                mouseClick(go)
                compare(backend.last.action,"local.autoPlan")
                compare(backend.last.params.visionEnabled,true)
                verify(!("director" in backend.last.params) && !("templateSequence" in backend.last.params))
                compare(backend.last.params.userBrief,"采访对比")
                finish({ok:false,code:item[0]})
                verify(panel.status.includes(item[1]))
            }
            panel.close()
            tryCompare(panel,"opened",false)
        }
        function test_missing_default() {
            const go=openProject({defaultVision:false,defaultModelLabel:""})
            verify(!go.enabled)
            verify(findChild(panel,"motionChooseDirector").text.includes("不可用"))
            verify(!findChild(panel,"motionSampleNotice").visible)
            panel.chosenDirector={bindingId:"manual",modelId:"id",supportsVision:true}
            verify(go.enabled)
            mouseClick(go)
            compare(backend.last.params.director.modelId,"id")
            verify(!("visionEnabled" in backend.last.params))
            finish({ok:true,data:{status:"zeroCandidates"}})
            panel.close()
            tryCompare(panel,"opened",false)
        }
        function test_ordered_selection() {
            const go=openProject({templateSequence:true,defaultVision:true,defaultModelLabel:"Vision QA",
                templates:[{templateId:"first",displayName:"One",sequenceEligible:true,spec:{slots:[]}},
                           {templateId:"shot",displayName:"Two",sequenceEligible:true,spec:{slots:["video"]}},
                           {templateId:"other",displayName:"Other",sequenceEligible:false,spec:{slots:[]}}],
                directors:[{bindingId:"engine",modelId:"vision",displayName:"Local",supportsVision:true}]})
            const t=findChild(panel,"motionChooseTemplate")
            const d=findChild(panel,"motionChooseDirector")
            verify(t.enabled && d.enabled)
            mouseClick(t)
            function pick(id) {
                const item=findChild(panel,id)
                verify(!!item,id)
                tryCompare(item,"visible",true)
                // Items now exist before opening, so visibility alone does
                // not prove that the popup is ready for pointer input.
                tryCompare(item.menu,"opened",true)
                waitForRendering(item,1000)
                // Wait for the dynamically inserted row to move below the default entry.
                if (id.startsWith("motionDirector-")) tryVerify(() => item.y>0)
                verify(item.enabled)
                mouseClick(item)
                wait(80)
            }
            verify(!findChild(panel,"motionTemplate-other"))
            pick("motionTemplate-first")
            compare(panel.orderedTemplates.length,1)
            verify(!findChild(panel,"motionSampleNotice").visible)
            mouseClick(t)
            pick("motionTemplate-shot")
            verify(!go.enabled)
            mouseClick(t)
            pick("motionTemplate-first")
            mouseClick(findChild(panel,"motionRemoveTemplate"))
            compare(panel.orderedTemplates.length,2)
            mouseClick(d)
            pick("motionDirector-engine/vision")
            verify(go.enabled)
            mouseClick(go)
            compare(backend.last.params.templateSequence,["first","shot"])
            compare(backend.last.params.visionEnabled,true)
            compare(backend.last.params.director.modelId,"vision")
            finish({ok:false,code:"motion_template_sequence_changed"})
            verify(!panel.autoApplying)
            compare(panel.orderedTemplates.length,2)
            panel.close()
            tryCompare(panel,"opened",false)
        }
        function test_close() {
            mouseClick(openProject())
            compare(backend.last.action,"local.autoPlan")
            const old=panel.token
            const n=backend.calls
            panel.close()
            tryCompare(panel,"opened",false)
            backend.motionFinished(old,JSON.stringify({ok:true,data:{status:"ready"}}))
            compare(backend.calls,n)
        }
    }
}
