import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: dialog
    property var info: ({})
    property bool approved: false
    property bool zh: Qt.locale().name.startsWith("zh")
    property bool save: info.kind === "workflow.save"
    heading: save ? (zh ? "保存个人工作流" : "Save private workflow") : (zh ? "停用工作流" : "Disable workflow")
    closeLabel: zh ? "关闭" : "Close"
    width: Math.min(720, parent.width - 16)
    height: Math.min(520, parent.height - 16)
    onOpened: { approved = false; ok.forceActiveFocus() }
    onClosed: backend.pythonAnswer(approved)
    contentItem: ColumnLayout {
        spacing: 12
        Text {
            Layout.fillWidth: true
            color: backend.displaySkin.text
            textFormat: Text.PlainText
            elide: Text.ElideRight
            text: (dialog.info.name || "") + " v" + (dialog.info.version || "") + "  " + backend.projectName
        }
        Flickable {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentHeight: view.implicitHeight
            ScrollBar.vertical: ScrollBar {}
            TextEdit {
                id: view
                width: parent.width - 12
                textFormat: TextEdit.PlainText
                readOnly: true
                selectByMouse: true
                color: backend.displaySkin.text
                wrapMode: TextEdit.WrapAnywhere
                text: [dialog.info.digest, dialog.info.schema, dialog.info.previous ? (dialog.zh ? "原版" : "Previous") + "\n" + dialog.info.previous : "",
                       dialog.info.source].join("\n\n")
            }
        }
        RowLayout {
            Layout.alignment: Qt.AlignHCenter
            MdButton { text: dialog.zh ? "取消" : "Cancel"; onClicked: dialog.close() }
            MdButton {
                id: ok
                primary: true
                text: dialog.zh ? "确定" : "Confirm"
                onClicked: { dialog.approved = true; dialog.close() }
            }
        }
    }
}
