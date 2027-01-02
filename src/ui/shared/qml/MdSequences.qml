import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: dlg
    parent: Overlay.overlay
    objectName: "sequencesDialog"
    anchors.centerIn: parent
    heading: "序列"
    width: Math.min(parent.width-32,810)
    height: Math.min(parent.height-32,530)
    readonly property var skin: backend.displaySkin
    property var rows: []
    property var current: ({})
    property int expected: -1
    property string confirmId: ""
    property string error: ""
    function reload() {
        rows=backend.sequences()
        current=JSON.parse(backend.sequenceJson)
        expected=backend.revision
        confirmId=""
        error=""
        titleField.text=current.name
        w.text=current.width
        h.text=current.height
        num.text=current.frameRate.num
        den.text=current.frameRate.den
    }
    onAboutToShow: reload()
    function apply(action,values) {
        values.expectedRevision=expected
        if (!backend.sequenceAction(action,values)) { error=backend.statusText; return }
        if (["enter","back","switch","insert","compound","dissolve"].includes(action)) close()
        else reload()
    }
    function config() {
        return {name:titleField.text,width:Number(w.text),height:Number(h.text),fpsNum:Number(num.text),fpsDen:Number(den.text)}
    }
    component LabelText: Text {color:dlg.skin.text;font.pixelSize:14;elide:Text.ElideRight}
    component Field: TextField {
        selectByMouse:true
        color:dlg.skin.text
        Layout.preferredWidth:67
        background:Rectangle {color:dlg.skin.bgSunken;radius:4;border.color:dlg.skin.border}
    }
    component Num: Field {validator:IntValidator {bottom:1;top:1000000}}
    contentItem: ColumnLayout {
        spacing:12
        RowLayout {
            Field {id:titleField;objectName:"sequenceName";Layout.fillWidth:true;maximumLength:80}
            MdButton {text:"重命名";onClicked:dlg.apply("rename",{name:titleField.text})}
            MdButton {visible:backend.insideSequence;text:"返回上级";onClicked:dlg.apply("back",{})}
        }
        RowLayout {
            LabelText {text:"画幅"}
            Num {id:w}
            LabelText {text:"×"}
            Num {id:h}
            LabelText {text:"帧率";Layout.leftMargin:12}
            Num {id:num}
            LabelText {text:"/"}
            Num {id:den}
            Item {Layout.fillWidth:true}
            MdButton {text:"应用到当前序列";onClicked:dlg.apply("configure",dlg.config())}
        }
        RowLayout {
            MdButton {text:"新建";onClicked:dlg.apply("new",dlg.config())}
            MdButton {text:"复制为新序列";objectName:"copySequence";primary:true;onClicked:dlg.apply("copy",dlg.config())}
            MdButton {text:"合并所选为子序列";enabled:backend.selectedClips.length>0
                onClicked:dlg.apply("compound",{name:titleField.text})}
        }
        ListView {
            Layout.fillHeight:true
            Layout.fillWidth:true
            clip:true
            model:dlg.rows
            ScrollBar.vertical:ScrollBar {}
            delegate: RowLayout {
                id:row
                required property var modelData
                readonly property bool active:dlg.current.sequenceId===modelData.sequenceId
                width:ListView.view.width-14
                height:44
                LabelText {Layout.fillWidth:true;text:row.modelData.name;font.bold:row.active}
                LabelText {text:row.modelData.width+" × "+row.modelData.height+"   "+Number((row.modelData.fpsNum/row.modelData.fpsDen).toFixed(3))+" fps"}
                MdButton {text:row.active?"当前":"切换";enabled:!row.active
                    onClicked:dlg.apply("switch",{childId:row.modelData.sequenceId})}
                MdButton {text:"插入";enabled:!row.active && row.modelData.end>0
                    onClicked:dlg.apply("insert",{childId:row.modelData.sequenceId,begin:backend.playhead})}
                MdButton {text:dlg.confirmId===row.modelData.sequenceId
                        ? (row.modelData.noteCount>0 ? ("确认删除("+row.modelData.noteCount+"便签)") : "确认删除")
                        : "删除";enabled:!row.active
                    onClicked:if(dlg.confirmId===row.modelData.sequenceId)dlg.apply("delete",{childId:dlg.confirmId})
                              else dlg.confirmId=row.modelData.sequenceId}
            }
        }
        ListView {
            Layout.fillWidth:true
            Layout.preferredHeight:Math.min(contentHeight,105)
            model:dlg.current.nested || []
            clip:true
            ScrollBar.vertical:ScrollBar {}
            delegate: RowLayout {
                id:item
                required property var modelData
                height:36
                width:ListView.view.width-14
                LabelText {Layout.fillWidth:true;text:(dlg.rows.find(s=>s.sequenceId===item.modelData.childId)?.name || "缺失序列")+"   "+item.modelData.begin+" – "+item.modelData.end}
                MdButton {text:"进入";onClicked:dlg.apply("enter",{childId:item.modelData.childId})}
                MdButton {text:"移至播放头";onClicked:dlg.apply("move",{refId:item.modelData.id,begin:backend.playhead})}
                MdButton {text:"解散";onClicked:dlg.apply("dissolve",{refId:item.modelData.id})}
                MdButton {text:"移除引用";onClicked:dlg.apply("remove",{refId:item.modelData.id})}
            }
        }
        LabelText {Layout.fillWidth:true;text:dlg.error;visible:text.length>0;wrapMode:Text.Wrap}
    }
}
