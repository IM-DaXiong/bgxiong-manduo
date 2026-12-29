import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: dlg
    objectName: "layerEditor"
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(parent ? parent.width-20 : 950,950)
    height: Math.min(parent ? parent.height-20 : 670,670)
    heading: layerMode ? "调整图层" : "蒙版与校色"
    property bool layerMode: false
    property int baseRevision: -1
    property string clipId: ""
    property var tracks: []
    property var layers: []
    property int current: -1
    property var tx: ({})
    property var fx: ({})
    property string status: ""
    property bool previewed: false
    property int tab: 0
    property string sample: ""
    property string channel: "luma"
    property int sourceFrame: 0
    property bool sampling: false
    property var pose: ({})
    property var resolution: ({width:1,height:1})
    property int beginFrame: 0
    property int endFrame: 1
    readonly property var layer: layers[current] || ({})
    readonly property var gradeNames: ["cropLeft","cropRight","cropTop","cropBottom","brightness","contrast","saturation","temperature"]
    readonly property color ink: backend.displaySkin.text
    readonly property color accent: backend.displaySkin.accent
    function copy(value) { return JSON.parse(JSON.stringify(value)) }
    function defaults() {return {scale:1,x:0,y:0,rotationDeg:0,contrast:1,saturation:1,effects:{}}}
    function load(value) {
        tx=copy(value || defaults())
        fx=Object.assign({blend:"normal",radius:12,feather:0,points:[],gradeKeys:[],shapeKeys:[],
                           strength:1,tolerance:.18,softness:.08},tx.effects || {})
        sample=""
        sampleKeys()
    }
    function start(asLayer) {
        backend.pause()
        status=""
        previewed=false
        layerMode=asLayer
        tab=asLayer ? 2:0
        current=-1
        clipId=""
        baseRevision=backend.revision
        let seq=JSON.parse(backend.sequenceJson || "{}")
        resolution={width:seq.width||1,height:seq.height||1}
        tracks=seq.videoTracks || []
        if (asLayer) {
            layers=seq.adjustments || []
            if (!layers.length) addLayer(false)
            else selectLayer(Math.max(0,layers.findIndex(a=>a.begin<=backend.playhead && backend.playhead<a.end)))
        } else {
            let c=JSON.parse(backend.selectedClipJson || "{}")
            if (!c.clipId || !tracks.some(t=>t.trackId===c.trackId)) {
                status="请先选择画面片段"
                open()
                return
            }
            clipId=c.clipId
            beginFrame=c.timeline.begin
            endFrame=c.timeline.end
            if (backend.playhead<beginFrame || backend.playhead>=endFrame) backend.setPlayhead(beginFrame)
            load(c.transform)
        }
        open()
    }
    function addLayer(duplicate) {
        storeCurrent()
        const marked=backend.programOut>backend.programIn
        const start=marked ? backend.programIn:backend.playhead
        const seq=JSON.parse(backend.sequenceJson || "{}")
        let end=tracks.reduce((last,t)=>t.clips.reduce((m,c)=>Math.max(m,c.timeline.end),last),start)
        if (end<=start) end=start+Math.round(3*(seq.frameRate?.num || 24)/(seq.frameRate?.den || 1))
        const value=duplicate ? Object.assign(copy(layer),{id:"",trackId:""}) :
            {id:"",trackId:"",begin:start,end:marked?backend.programOut:end,enabled:true,transform:defaults()}
        layers=layers.concat([value])
        current=-1
        selectLayer(layers.length-1)
    }
    function setLayer(changes) {
        let all=layers.slice()
        all[current]=Object.assign({},layer,changes)
        layers=all
        beginFrame=layer.begin;endFrame=layer.end
    }
    function storeCurrent() {
        if (current>=0) setLayer({transform:Object.assign({},tx,{effects:fx})})
    }
    function selectLayer(index) {
        storeCurrent()
        current=index
        if (current<0) return
        beginFrame=layer.begin;endFrame=layer.end
        if (backend.playhead<beginFrame || backend.playhead>=endFrame) backend.setPlayhead(beginFrame)
        load(layer.transform)
    }
    function removeLayer() {
        const index=current
        current=-1
        layers=layers.filter((a,i)=>i!==index)
        selectLayer(Math.min(index,layers.length-1))
    }
    function change(values) {fx=Object.assign({},fx,values)}
    function put(k,value) {
        let obj={};obj[k]=value;change(obj)
        if (!sampling && k==="points" && fx.shapeKeys.length) key("shapeKeys",false)
    }
    function grade(k,v) {
        let next=Object.assign({},tx);next[k]=v;tx=next
        if (!sampling && fx.gradeKeys.length) key("gradeKeys",false)
    }
    function setShape(kind) {
        if (kind!==fx.shape && fx.shapeKeys.length) {status="更换形状前请移除蒙版关键帧";return}
        change({shape:kind,local:kind?(fx.local || "mosaic"):"",
          points:!kind?[]:kind==="path"?[[.2,.2],[.8,.2],[.8,.8],[.2,.8]]:[[.25,.25],[.75,.75]]})
        status=""
    }
    function sampleKeys() {
        sampling=true
        sourceFrame=layerMode?Math.max(0,backend.playhead-beginFrame):backend.visualFrame()
        pose=layerMode?{}:JSON.parse(backend.visualDraft() || "{}")
        function between(list,fn) {
            if (!list?.length) return
            let i=list.findIndex(k=>k.frame>=sourceFrame)
            if (i<0) i=list.length-1
            const a=list[Math.max(0,i-1)],b=list[i]
            const f=Math.max(0,Math.min(1,(sourceFrame-a.frame)/Math.max(1,b.frame-a.frame)))
            fn(a,b,(x,y)=>x+(y-x)*f)
        }
        between(fx.shapeKeys,(a,b,mix)=>put("points",a.points.map((p,i)=>p.map((v,j)=>mix(v,b.points[i][j])))))
        between(fx.gradeKeys,(a,b,mix)=>{
            for (let n of gradeNames) grade(n,mix(a[n],b[n]))
        })
        sampling=false
    }
    function key(kind,remove) {
        const values=(fx[kind] || []).filter(k=>k.frame!==sourceFrame)
        let k={frame:sourceFrame}
        if (kind==="shapeKeys") k.points=copy(fx.points)
        else for (let n of gradeNames) k[n]=tx[n]??(n==="contrast" || n==="saturation"?1:0)
        if (!remove) values.push(k)
        put(kind,values.sort((a,b)=>a.frame-b.frame))
    }
    function apply(preview) {
        storeCurrent()
        let payload=JSON.stringify(layerMode?layers:Object.assign({},tx,{effects:fx}))
        if (!backend.saveLayer(clipId,payload,baseRevision,preview,current)) {status=backend.statusText;return}
        status=""
        previewed=preview
        if (!preview) close()
    }
    onClosed:if (previewed) backend.discardVisualPreview()
    onOpened:commitButton.forceActiveFocus()
    onFxChanged: { outline.requestPaint();curve.requestPaint() }
    component Ink: Text {color:dlg.ink;font.pixelSize:13}
    component Field: TextField {
        Layout.preferredWidth:76
        color:dlg.ink
        selectByMouse:true
        background:Rectangle {radius:4;color:backend.displaySkin.bgSunken;border.color:backend.displaySkin.border}
    }
    component ActionKey: RowLayout {
        required property string kind
        Ink {text:dlg.sourceFrame+" 帧 · "+(dlg.fx[parent.kind]?.length || 0)+" 个关键帧"}
        MdButton {text:"写入此帧";onClicked:dlg.key(parent.kind,false)}
        MdButton {text:"移除此帧";enabled:!!dlg.fx[parent.kind]?.some(k=>k.frame===dlg.sourceFrame);onClicked:dlg.key(parent.kind,true)}
    }
    component FxNumber: RowLayout {
        id: numberRow
        required property string label
        required property string name
        property int factor:100
        property real minimum:0
        property real maximum:100
        Ink {text:parent.label}
        Field {
            text:String(Math.round((dlg.fx[parent.name]??0)*parent.factor*100)/100)
            validator:DoubleValidator {locale:"C"; bottom:numberRow.minimum;top:numberRow.maximum;decimals:numberRow.factor===1?0:2}
            onEditingFinished:if (acceptableInput) dlg.put(numberRow.name,Number(text)/numberRow.factor)
        }
    }
    contentItem: ColumnLayout {
        spacing:8
        RowLayout {
            visible:dlg.layerMode
            MdButton {text:dlg.current>=0?"图层 "+(dlg.current+1)+" ▾":"图层";enabled:dlg.layers.length>0;onClicked:layerMenu.popup()
                MdMenu {
                    id:layerMenu
                    Repeater {
                        model:dlg.layers
                        MenuItem {
                            required property var modelData
                            required property int index
                            text:(index+1)+"  "+(modelData.trackId || "新轨")+"  "+modelData.begin+" – "+modelData.end
                            onTriggered:dlg.selectLayer(index)
                        }
                    }
                }
            }
            MdButton {text:"新建";onClicked:dlg.addLayer(false)}
            MdButton {text:"复制";enabled:dlg.current>=0;onClicked:dlg.addLayer(true)}
            MdButton {text:"删除";enabled:dlg.current>=0;onClicked:dlg.removeLayer()}
            MdButton {text:dlg.layer.enabled?"已启用":"已禁用";enabled:dlg.current>=0;onClicked:dlg.setLayer({enabled:!dlg.layer.enabled})}
            MdButton {text:(dlg.layer.trackId || "新建视频轨")+" ▾";enabled:dlg.current>=0;onClicked:trackMenu.popup()
                MdMenu {
                    id:trackMenu
                    MenuItem {text:"新建视频轨";onTriggered:dlg.setLayer({trackId:""})}
                    Repeater {
                        model:dlg.tracks
                        MenuItem {
                            required property var modelData
                            text:modelData.trackId+"  "+modelData.name
                            enabled:!modelData.locked
                            onTriggered:dlg.setLayer({trackId:modelData.trackId})
                        }
                    }
                }
            }
            Ink {text:"起帧"}
            Field {
                text:String(dlg.beginFrame);enabled:dlg.current>=0
                validator:IntValidator {bottom:0}
                onEditingFinished:if (acceptableInput) {dlg.setLayer({begin:Number(text)});dlg.sampleKeys()}
            }
            Ink {text:"止帧"}
            Field {
                text:String(dlg.endFrame);enabled:dlg.current>=0
                validator:IntValidator {bottom:1}
                onEditingFinished:if (acceptableInput) dlg.setLayer({end:Number(text)})
            }
        }
        RowLayout {
            Layout.fillHeight:true
            enabled:dlg.layerMode ? dlg.current>=0 : !!dlg.clipId
            ColumnLayout {
                Layout.fillWidth:true;Layout.fillHeight:true
                Item {
                    Layout.fillWidth:true;Layout.fillHeight:true
                    Image {
                        id:picture
                        anchors.centerIn:parent
                        width:Math.min(parent.width,parent.height*(sourceSize.width/Math.max(1,sourceSize.height)))
                        height:width*(sourceSize.height/Math.max(1,sourceSize.width))
                        cache:false
                        source:dlg.visible ? backend.programFrameUrl : ""
                        clip:true
                        Item {
                            id:sourcePlane
                            width:picture.width; height:picture.height
                            readonly property bool pick:!!dlg.sample
                            readonly property real ax:(dlg.tx.anchorX??.5)*width
                            readonly property real ay:(dlg.tx.anchorY??.5)*height
                            readonly property real zoom:(dlg.pose.scale || 1)*(dlg.tx.fill?
                                1/Math.max(.01,Math.min(1-(dlg.tx.cropLeft||0)-(dlg.tx.cropRight||0),
                                                         1-(dlg.tx.cropTop||0)-(dlg.tx.cropBottom||0))):1)
                            x:pick?0:(dlg.pose.x||0)*width/dlg.resolution.width
                            y:pick?0:(dlg.pose.y||0)*height/dlg.resolution.height
                            transform:[
                                Scale {
                                    origin.x:sourcePlane.ax;origin.y:sourcePlane.ay
                                    xScale:sourcePlane.pick?1:sourcePlane.zoom*(dlg.tx.mirror?-1:1)
                                    yScale:sourcePlane.pick?1:sourcePlane.zoom*(dlg.tx.flip?-1:1)
                                },
                                Rotation {
                                    origin.x:sourcePlane.ax;origin.y:sourcePlane.ay
                                    angle:sourcePlane.pick?0:dlg.pose.rotationDeg || 0
                                }
                            ]
                        Canvas {
                            id:outline
                            anchors.fill:parent
                            visible:!dlg.layerMode && dlg.tab===0 && !!dlg.fx.shape
                            onVisibleChanged:requestPaint()
                            onPaint:{
                                let ctx=getContext("2d");ctx.reset()
                                const points=dlg.fx.points
                                if (!points || points.length<2) return
                                ctx.strokeStyle=dlg.accent
                                ctx.lineWidth=2
                                ctx.beginPath()
                                const a=points[0],b=points[1]
                                if (dlg.fx.shape==="path") {
                                    points.forEach((p,i)=>i?ctx.lineTo(p[0]*width,p[1]*height):ctx.moveTo(p[0]*width,p[1]*height))
                                    ctx.closePath()
                                } else if (dlg.fx.shape==="ellipse") ctx.ellipse(a[0]*width,a[1]*height,(b[0]-a[0])*width,(b[1]-a[1])*height)
                                else ctx.rect(a[0]*width,a[1]*height,(b[0]-a[0])*width,(b[1]-a[1])*height)
                                ctx.stroke()
                                ctx.fillStyle=dlg.accent
                                for (let p of points) ctx.fillRect(p[0]*width-4,p[1]*height-4,8,8)
                            }
                        }
                        MouseArea {
                            id:shapeMouse
                            objectName:"shapeControl"
                            anchors.fill:parent
                            enabled:!!dlg.sample || outline.visible
                            acceptedButtons:Qt.LeftButton|Qt.RightButton
                            cursorShape:dlg.sample?Qt.CrossCursor:pressed?Qt.ClosedHandCursor:Qt.OpenHandCursor
                            property int hit: -1
                            property var old: []
                            property point origin
                            onPressed:m=>{
                                origin=Qt.point(m.x/width,m.y/height)
                                if (dlg.sample) {
                                    const color=backend.sampleProgramColor(origin.x,origin.y)
                                    if (color) dlg.put(dlg.sample,color)
                                    dlg.sample=""
                                    return
                                }
                                old=dlg.copy(dlg.fx.points)
                                hit=old.findIndex(p=>Math.hypot((p[0]-origin.x)*width,(p[1]-origin.y)*height)<13)
                                if (m.button===Qt.RightButton && hit>=0 && dlg.fx.shape==="path" && old.length>3 && !dlg.fx.shapeKeys.length)
                                    dlg.put("points",old.filter((p,i)=>i!==hit))
                            }
                            onPositionChanged:m=>{
                                if (!pressed || !old.length || !(pressedButtons & Qt.LeftButton)) return
                                let dx=m.x/width-origin.x,dy=m.y/height-origin.y
                                if (hit<0) for (let p of old) {
                                    dx=Math.max(-p[0],Math.min(dx,1-p[0]))
                                    dy=Math.max(-p[1],Math.min(dy,1-p[1]))
                                }
                                const clamp=v=>Math.max(0,Math.min(1,v))
                                dlg.put("points",old.map((p,i)=>hit>=0 && i!==hit?p:[clamp(p[0]+dx),clamp(p[1]+dy)]))
                            }
                            onReleased:old=[]
                        }
                        }
                    }
                }
                RowLayout {
                    MdButton {text:"−1";enabled:backend.playhead>dlg.beginFrame;onClicked:{backend.setPlayhead(backend.playhead-1);dlg.sampleKeys()}}
                    Slider {
                        Layout.fillWidth:true
                        from:dlg.beginFrame;to:Math.max(from,dlg.endFrame-1);stepSize:1
                        value:backend.playhead
                        onMoved:{backend.setPlayhead(Math.round(value));dlg.sampleKeys()}
                    }
                    MdButton {text:"+1";enabled:backend.playhead<dlg.endFrame-1;onClicked:{backend.setPlayhead(backend.playhead+1);dlg.sampleKeys()}}
                }
            }
            ColumnLayout {
                Layout.preferredWidth:396
                Layout.fillHeight:true
                RowLayout {
                    Repeater {
                        model:["蒙版","混合与抠像","裁边与校色","曲线与 LUT"]
                        MdButton {
                            required property string modelData
                            required property int index
                            visible:!dlg.layerMode || index>=2
                            objectName:"effects-tab-"+index
                            text:modelData;flat:dlg.tab!==index;pixelSize:12
                            onClicked:{dlg.tab=index;dlg.sample=""}
                        }
                    }
                }
                ColumnLayout {
                    visible:dlg.tab===0
                    RowLayout {
                        Repeater {
                            model:[["","无"],["rect","矩形"],["ellipse","椭圆"],["path","闭合路径"]]
                            MdButton {objectName:"shape-"+modelData[0];text:modelData[1];flat:(dlg.fx.shape || "")!==modelData[0];onClicked:dlg.setShape(modelData[0])}
                        }
                    }
                    RowLayout {
                        visible:!!dlg.fx.shape
                        Repeater {
                            model:[["alpha","遮罩"],["blur","模糊"],["mosaic","马赛克"]]
                            MdButton {text:modelData[1];flat:dlg.fx.local!==modelData[0];onClicked:dlg.put("local",modelData[0])}
                        }
                        MdButton {text:"反选";flat:!dlg.fx.inverted;onClicked:dlg.put("inverted",!dlg.fx.inverted)}
                    }
                    RowLayout {
                        visible:!!dlg.fx.shape
                        FxNumber {name:"feather";label:"羽化 %"}
                        FxNumber {name:"radius";label:"半径 px";visible:dlg.fx.local!=="alpha";factor:1;minimum:1;maximum:4096}
                    }
                    RowLayout {
                        visible:dlg.fx.shape==="path"
                        MdButton {
                            text:"添加控制点";enabled:!dlg.fx.shapeKeys?.length
                            onClicked:{
                                let pts=dlg.copy(dlg.fx.points),i=0,length=0
                                for (let j=0;j<pts.length;++j) {
                                    let a=pts[j],b=pts[(j+1)%pts.length],d=Math.hypot(a[0]-b[0],a[1]-b[1])
                                    if (d>length) {length=d;i=j}
                                }
                                let a=pts[i],b=pts[(i+1)%pts.length]
                                pts.splice(i+1,0,[(a[0]+b[0])/2,(a[1]+b[1])/2])
                                dlg.put("points",pts)
                            }
                        }
                        MdButton {text:"移除末点";enabled:!dlg.fx.shapeKeys?.length && dlg.fx.points?.length>3;onClicked:dlg.put("points",dlg.fx.points.slice(0,-1))}
                    }
                    ActionKey {kind:"shapeKeys";visible:!!dlg.fx.shape}
                }
                ColumnLayout {
                    visible:dlg.tab===1
                    RowLayout {
                        Repeater {
                            model:[["normal","正常"],["multiply","正片叠底"],["screen","滤色"],["overlay","叠加"]]
                            MdButton {text:modelData[1];flat:dlg.fx.blend!==modelData[0];onClicked:dlg.put("blend",modelData[0])}
                        }
                    }
                    RowLayout {
                        MdButton {text:dlg.sample==="chroma"?"点击画面取色":"抠像取色";onClicked:dlg.sample="chroma"}
                        Field {text:dlg.fx.chroma || "";onEditingFinished:dlg.put("chroma",text)}
                        MdButton {text:"绿幕";onClicked:dlg.put("chroma","#00ff00")}
                        MdButton {text:"清除";onClicked:dlg.put("chroma","")}
                    }
                    RowLayout {
                        FxNumber {name:"tolerance";label:"容差 %";maximum:200}
                        FxNumber {name:"softness";label:"边缘 %";maximum:200}
                    }
                }
                ColumnLayout {
                    visible:dlg.tab===2
                    GridLayout {
                        columns:2
                        Repeater {
                            model:["左裁","右裁","上裁","下裁","亮度","对比","饱和","色温"]
                            RowLayout {
                                required property int index
                                required property string modelData
                                readonly property string name:dlg.gradeNames[index]
                                Ink {text:parent.modelData+" %"}
                                Field {
                                    objectName:"grade-"+parent.name
                                    text:String(Math.round(10000*(dlg.tx[parent.name]??((parent.index===5||parent.index===6)?1:0)))/100)
                                    validator:DoubleValidator {locale:"C";bottom:-100;top:400}
                                    onEditingFinished:if (acceptableInput) dlg.grade(parent.name,Number(text)/100)
                                }
                            }
                        }
                    }
                    ActionKey {kind:"gradeKeys"}
                    RowLayout {
                        MdButton {text:dlg.sample==="whiteBalance"?"点击灰卡":"白平衡取样";onClicked:dlg.sample="whiteBalance"}
                        Field {text:dlg.fx.whiteBalance || "";onEditingFinished:dlg.put("whiteBalance",text)}
                        MdButton {text:"清除";onClicked:dlg.put("whiteBalance","")}
                    }
                }
                ColumnLayout {
                    visible:dlg.tab===3
                    RowLayout {
                        Repeater {
                            model:[["luma","亮度"],["red","红"],["green","绿"],["blue","蓝"]]
                            MdButton {text:modelData[1];flat:dlg.channel!==modelData[0];onClicked:{dlg.channel=modelData[0];curve.requestPaint()}}
                        }
                        MdButton {text:"复位";onClicked:dlg.put(dlg.channel,[])}
                    }
                    Canvas {
                        id:curve
                        Layout.preferredWidth:350
                        Layout.preferredHeight:Math.min(210,dlg.height*.28)
                        property var nodes:dlg.fx[dlg.channel]?.length?dlg.fx[dlg.channel]:[[0,0],[1,1]]
                        onVisibleChanged:requestPaint()
                        onNodesChanged:requestPaint()
                        onPaint:{
                            let ctx=getContext("2d");ctx.reset()
                            ctx.fillStyle=backend.displaySkin.bgSunken
                            ctx.fillRect(0,0,width,height)
                            ctx.strokeStyle=backend.displaySkin.border
                            for(let n=1;n<4;++n) {
                                ctx.beginPath();ctx.moveTo(width*n/4,0);ctx.lineTo(width*n/4,height)
                                ctx.moveTo(0,height*n/4);ctx.lineTo(width,height*n/4);ctx.stroke()
                            }
                            ctx.strokeStyle=dlg.accent;ctx.lineWidth=2
                            ctx.beginPath()
                            nodes.forEach((p,i)=>i?ctx.lineTo(width*p[0],height*(1-p[1])):ctx.moveTo(width*p[0],height*(1-p[1])))
                            ctx.stroke()
                            ctx.fillStyle=dlg.accent
                            for(let p of nodes) ctx.fillRect(width*p[0]-4,height*(1-p[1])-4,8,8)
                        }
                        MouseArea {
                            anchors.fill:parent
                            acceptedButtons:Qt.LeftButton|Qt.RightButton
                            property int hit:-1
                            onPressed:m=>{
                                const pts=dlg.copy(curve.nodes),x=m.x/width,y=1-m.y/height
                                hit=pts.findIndex(p=>Math.hypot((p[0]-x)*width,(p[1]-y)*height)<12)
                                if (m.button===Qt.RightButton) {
                                    if (hit>0 && hit<pts.length-1) pts.splice(hit,1)
                                    hit=-1
                                } else if (hit<0 && x>0 && x<1) {
                                    hit=pts.findIndex(p=>p[0]>x)
                                    if (hit>0 && x>pts[hit-1][0]) pts.splice(hit,0,[x,y])
                                }
                                dlg.put(dlg.channel,pts)
                            }
                            onPositionChanged:m=>{
                                if (!pressed || hit<0) return
                                const pts=dlg.copy(curve.nodes)
                                if (hit>0 && hit<pts.length-1)
                                    pts[hit][0]=Math.max(pts[hit-1][0]+.0001,Math.min(pts[hit+1][0]-.0001,m.x/width))
                                pts[hit][1]=Math.max(0,Math.min(1,1-m.y/height))
                                dlg.put(dlg.channel,pts)
                            }
                        }
                    }
                    RowLayout {
                        Field {id:filePath;Layout.fillWidth:true;visible:Qt.platform.os!=="windows";placeholderText:".cube"}
                        MdButton {
                            text:dlg.fx.cube?"重新选择 LUT":"导入 LUT"
                            onClicked:{
                                const result=backend.importColorCube(filePath.text)
                                if (result) {dlg.change(JSON.parse(result));dlg.status=""}
                                else dlg.status=backend.statusText
                            }
                        }
                        FxNumber {name:"strength";label:"强度 %"}
                        MdButton {text:"移除";enabled:!!dlg.fx.cube;onClicked:dlg.change({cube:"",cubeSha:""})}
                    }
                }
                Item {Layout.fillHeight:true}
            }
        }
        RowLayout {
            Ink {Layout.fillWidth:true;wrapMode:Text.Wrap;text:dlg.status}
            MdButton {objectName:"layerPreview";text:"预览";enabled:dlg.layerMode || !!dlg.clipId;onClicked:dlg.apply(true)}
            MdButton {text:"取消";onClicked:dlg.close()}
            MdButton {id:commitButton;objectName:"layerCommit";text:"确定";enabled:dlg.layerMode || !!dlg.clipId;primary:true;onClicked:dlg.apply(false)}
        }
    }
}
