import QtQuick
import QtQuick.Layouts
import Manduo

MdDialog {
    id: root
    objectName: "agentConnectDialog"
    property string selectedProfile: "lite"
    property int skillCount: 0
    property string asrStatus: "按需发现（不自动下载大模型）"
    property string creatorStatus: "按需发现（未绑定仍可独立剪本地素材）"
    property string mcpCommand: "manduo-mcp.exe --profile lite"
    signal copyRequested(string text)

    heading: "外部智能体接入"
    width: Math.min(480, parent ? parent.width * 0.92 : 480)

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Text {
                text: "工具档位"
                color: backend.displaySkin.text
                font.pixelSize: 13
                Layout.fillWidth: true
            }
            Repeater {
                model: ["lite", "standard", "full"]
                delegate: MdButton {
                    text: modelData
                    primary: root.selectedProfile === modelData
                    onClicked: {
                        root.selectedProfile = modelData
                        root.mcpCommand = "manduo-mcp.exe --profile " + modelData
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            radius: 6
            color: backend.displaySkin.bgSunken
            border.color: backend.displaySkin.border
            border.width: 1
            implicitHeight: statusCol.implicitHeight + 16
            ColumnLayout {
                id: statusCol
                anchors.fill: parent
                anchors.margins: 8
                spacing: 6
                Text {
                    text: "命令：" + root.mcpCommand
                    color: backend.displaySkin.textMuted
                    font.family: "Consolas"
                    font.pixelSize: 12
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
                Text {
                    text: "比格熊语音识别：" + root.asrStatus
                    color: backend.displaySkin.text
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }
                Text {
                    text: "比格熊配乐/模板：" + root.creatorStatus
                    color: backend.displaySkin.text
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }
                Text {
                    text: "已发现风格 Skill：" + root.skillCount + " 个（不指定时自动采用自由模式）"
                    color: backend.displaySkin.textMuted
                    font.pixelSize: 12
                    Layout.fillWidth: true
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            MdButton {
                text: "复制 HTTP 启动命令"
                onClicked: {
                    const cmd = root.mcpCommand + " --http --port 0"
                    backend.copyPlainText(cmd)
                    root.copyRequested(cmd)
                }
            }
            MdButton {
                text: "复制接入命令"
                primary: true
                onClicked: {
                    backend.copyPlainText(root.mcpCommand)
                    root.copyRequested(root.mcpCommand)
                }
            }
        }
    }
}
