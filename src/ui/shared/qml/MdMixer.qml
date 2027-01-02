import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: mixer
    objectName: "mixerDialog"
    parent: Overlay.overlay
    anchors.centerIn: parent
    heading: "混音台"
    width: Math.min(parent.width - 28, 855)
    height: Math.min(parent.height - 28, 494)
    readonly property var skin: backend.displaySkin
    readonly property var sequence: visible ? JSON.parse(backend.sequenceJson || "{}") : ({})
    readonly property var tracks: sequence.audioTracks || []
    readonly property var levels: visible ? backend.mixLevels : ({})
    property string error: ""
    onAboutToShow: {
        error=""
        backend.activateMonitor("program")
    }
    onClosed: backend.cancelMixerEdit()

    function edit(track,field,value,revision,commit) {
        if (!backend.mixerEdit(track,field,value,revision,commit)) {
            error=revision!==backend.revision ? "工程已更改，请重新调整" : backend.statusText
            return false
        }
        error=""
        return true
    }

    component Fader: Item {
        id: fader
        required property string channelId
        required property string parameter
        required property real saved
        required property real minimum
        required property real maximum
        property real draft: 0
        property int revision: -1
        property string owner: ""
        readonly property string context: backend.projectPath + "/" + (mixer.sequence.sequenceId || "")
        readonly property real shown: drag.pressed ? draft : saved
        readonly property real position: Math.max(0,Math.min(1,(shown-minimum)/(maximum-minimum)))
        implicitHeight: 30
        implicitWidth: 174
        opacity: enabled?1:.5
        activeFocusOnTab: true
        Accessible.role: Accessible.Slider
        Accessible.name: (channelId || "总线")+(parameter==="gain"?" 增益":" 声像")
        Accessible.description: String(shown)
        function valueAt(x) {
            const amount=Math.max(0,Math.min(1,(x-7)/Math.max(1,width-14)))
            const value=Math.round((minimum+amount*(maximum-minimum))*100)/100
            return parameter==="gain" ? Math.round(value*10)/10 : value
        }
        function setValue(x) {
            draft=valueAt(x)
            mixer.edit(channelId,parameter,draft,revision,false)
        }
        function nudge(direction) {
            const step=parameter==="gain"?.5:.01
            mixer.edit(channelId,parameter,Math.max(minimum,Math.min(maximum,saved+direction*step)),backend.revision,true)
        }
        Keys.onLeftPressed: nudge(-1)
        Keys.onRightPressed: nudge(1)
        Rectangle {
            anchors.verticalCenter:parent.verticalCenter
            x:7; width:parent.width-14; height:5; radius:3
            color:mixer.skin.bgDeep
            Rectangle {
                height:parent.height;radius:3
                x:fader.parameter==="gain"?0:Math.min(.5,fader.position)*parent.width
                width:Math.abs(fader.position-(fader.parameter==="gain"?0:.5))*parent.width
                color:mixer.skin.accentFill
            }
            Rectangle {
                x:(-fader.minimum)/(fader.maximum-fader.minimum)*parent.width
                width:1;height:14;anchors.verticalCenter:parent.verticalCenter
                color:mixer.skin.textMuted
            }
        }
        Rectangle {
            x:(parent.width-14)*fader.position
            anchors.verticalCenter:parent.verticalCenter
            width:14;height:22;radius:4
            border.color:fader.activeFocus?mixer.skin.accentFill:mixer.skin.buttonBorder
            color:drag.pressed?mixer.skin.accentFill:mixer.skin.text
        }
        MouseArea {
            id: drag
            anchors.fill:parent
            preventStealing:true
            cursorShape:pressed?Qt.ClosedHandCursor:Qt.OpenHandCursor
            onPressed: mouse=>{
                fader.forceActiveFocus()
                fader.owner=fader.context
                fader.revision=backend.revision
                fader.setValue(mouse.x)
            }
            onPositionChanged: mouse=>{ if(pressed && fader.owner===fader.context) fader.setValue(mouse.x) }
            onReleased: mouse=>{
                if (fader.owner!==fader.context) { backend.cancelMixerEdit(); return }
                // The last move may have been coalesced before release.
                mixer.edit(fader.channelId,fader.parameter,fader.valueAt(mouse.x),fader.revision,true)
            }
            onCanceled: backend.cancelMixerEdit()
        }
    }
    component Strip: RowLayout {
        id: strip
        required property var row
        property bool master:false
        readonly property string key: master?"":row.trackId
        readonly property var peaks:mixer.levels[key] || [0,0]
        readonly property real maxSignal:Math.max(peaks[0],peaks[1])
        readonly property bool clipping: maxSignal>=1 || (master && backend.busPeak>=1)
        spacing:10
        implicitHeight:58
        Text {
            Layout.preferredWidth:Math.max(52,Math.min(106,mixer.width*.122))
            color:mixer.skin.text
            font.pixelSize:14
            font.bold:strip.master
            text:strip.master?"总线":(strip.row.name || strip.key)
            elide:Text.ElideRight
        }
        MdButton {
            text:"静音";pixelSize:12
            opacity:strip.master?0:1;enabled:!strip.master
            primary:!!(backend.timelineTrackFlags[strip.key]?.muted ?? strip.row.muted)
            onClicked:mixer.edit(strip.key,"mute",primary?0:1,backend.revision,true)
        }
        MdButton {
            text:"独听";pixelSize:12
            opacity:strip.master?0:1;enabled:!strip.master
            primary:!!(backend.timelineTrackFlags[strip.key]?.solo ?? strip.row.solo)
            onClicked:mixer.edit(strip.key,"solo",primary?0:1,backend.revision,true)
        }
        ColumnLayout {
            Layout.fillWidth:true
            Layout.minimumWidth:95
            spacing:0
            Fader {
                id: gain
                objectName: "mixGain-"+(strip.key || "master")
                Layout.fillWidth:true
                channelId:strip.key;parameter:"gain"
                saved:strip.row.gainDb || 0;minimum:-96;maximum:24
                enabled:!strip.row.locked
            }
            MdButton {
                Layout.alignment:Qt.AlignHCenter;pixelSize:12;flat:true
                text:gain.shown.toFixed(1)+" dB";enabled:gain.enabled
                tooltipText:"复位增益"
                onClicked:mixer.edit(strip.key,"gain",0,backend.revision,true)
            }
        }
        ColumnLayout {
            Layout.preferredWidth:Math.min(145,mixer.width*.15)
            spacing:0
            Fader {
                id: pan
                objectName:"mixPan-"+strip.key
                visible:!strip.master
                enabled:!strip.row.locked
                Layout.fillWidth:true
                channelId:strip.key;parameter:"pan"
                saved:strip.row.pan || 0;minimum:-1;maximum:1
            }
            MdButton {
                Layout.alignment:Qt.AlignHCenter;pixelSize:12;flat:true
                visible:!strip.master;enabled:pan.enabled
                text:pan.shown===0?"居中":(pan.shown<0?"左 ":"右 ")+Math.round(Math.abs(pan.shown)*100)
                tooltipText:"复位声像"
                onClicked:mixer.edit(strip.key,"pan",0,backend.revision,true)
            }
            Text {
                visible:strip.master
                Layout.alignment:Qt.AlignHCenter
                text:(backend.busLufs> -150?backend.busLufs.toFixed(1):"—")+" LUFS-M"
                color:mixer.skin.text
                font.pixelSize:12
            }
        }
        ColumnLayout {
            Layout.preferredWidth:Math.min(190,mixer.width*.21)
            spacing:3
            Repeater {
                model:2
                RowLayout {
                    required property int index
                    readonly property real signal:strip.peaks[index]
                    Text {
                        text:parent.index?"R":"L"
                        font.pixelSize:12
                        color:mixer.skin.textMuted
                    }
                    Rectangle {
                        Layout.fillWidth:true;Layout.preferredHeight:7
                        color:mixer.skin.bgDeep
                        radius:3
                        Rectangle {
                            height:parent.height;radius:3
                            width:parent.width*Math.min(1,Math.max(0,1+Math.log10(Math.max(.001,parent.parent.signal))/3))
                            color:parent.parent.signal>=1?mixer.skin.playhead:mixer.skin.accentFill
                        }
                    }
                }
            }
            Text {
                Layout.alignment:Qt.AlignRight
                text:strip.clipping?"削波风险":(strip.maxSignal>0?(20*Math.log10(strip.maxSignal)).toFixed(1):"−∞")+" dBFS"
                color:strip.clipping?mixer.skin.playhead:mixer.skin.textMuted
                font.pixelSize:12
            }
        }
    }

    contentItem:ColumnLayout {
        spacing:8
        ListView {
            id: tracksView
            Layout.fillWidth:true;Layout.fillHeight:true
            clip:true
            spacing:8
            model:mixer.tracks
            ScrollBar.vertical:ScrollBar {}
            delegate:Strip {
                required property var modelData
                width:tracksView.width-14
                row:modelData
            }
        }
        Rectangle {Layout.fillWidth:true;Layout.preferredHeight:1;color:mixer.skin.border}
        Strip {
            Layout.fillWidth:true;Layout.rightMargin:14
            master:true
            row:({gainDb:mixer.sequence.masterGainDb || 0})
        }
        RowLayout {
            Text {
                Layout.fillWidth:true
                text:mixer.error
                color:mixer.skin.text;elide:Text.ElideRight
            }
            MdButton {
                text:backend.playing?"暂停":"播放"
                onClicked:{backend.activateMonitor("program");backend.invokeAction("play.toggle")}
            }
            MdButton {text:"关闭";onClicked:mixer.close()}
        }
    }
}
