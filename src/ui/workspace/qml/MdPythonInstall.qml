import QtQuick
import QtQuick.Layouts
import Manduo

MdDialog {
    id: dialog
    property bool approved: false
    property bool zh: Qt.locale().name.startsWith("zh")
    heading: zh ? "安装 Python 3.12.13" : "Install Python 3.12.13"
    closeLabel: zh ? "关闭" : "Close"
    width: Math.min(400, parent.width - 16)
    onOpened: { approved = false; ok.forceActiveFocus() }
    onClosed: backend.pythonAnswer(approved)
    contentItem: ColumnLayout {
        spacing: 16
        Text {
            color: backend.displaySkin.text
            text: dialog.zh ? "下载 45,928,901 字节" : "Download 45,928,901 bytes"
        }
        RowLayout {
            Layout.alignment: Qt.AlignHCenter
            MdButton { text: dialog.zh ? "暂不安装" : "Later"; onClicked: dialog.close() }
            MdButton {
                id: ok
                primary: true
                text: dialog.zh ? "安装" : "Install"
                onClicked: { dialog.approved = true; dialog.close() }
            }
        }
    }
}
