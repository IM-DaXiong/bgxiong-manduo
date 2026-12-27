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
        function openProject() {
            panel.open()
            tryCompare(panel, "opened", true)
            finish({ok:true, actions:["motion.project.open","motion.packaging.plan.create",
                        "motion.packaging.preview","motion.packaging.preflight","motion.storage.reconcile"],
                    automaticAvailable:true, timelineVideoAssetIds:["video"], hostConnected:true,
                    projectId:"mp", sequenceId:"seq", expectedRevision:7})
            finish({ok:true,data:{references:[]}})
            finish({ok:true,data:{status:"notFound"}})
            const go=findChild(panel,"motionAutoPlace")
            verify(go && go.visible && go.enabled)
            verify(go.x+go.width<=panel.availableWidth+1)
            return go
        }
        function test_auto() {
            const go=openProject()
            findChild(panel,"motionAutoBrief").text="采访"
            mouseClick(go)
            compare(backend.last.action,"local.autoPlan")
            compare(backend.last.params.assetIds[0],"video")
            compare(backend.last.params.userBrief,"采访")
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
