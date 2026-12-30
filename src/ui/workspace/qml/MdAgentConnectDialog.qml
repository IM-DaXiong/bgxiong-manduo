import QtQuick
import QtQuick.Layouts
import Manduo

MdDialog {
    id: root
    objectName: "agentConnectDialog"
    property string selectedProfile: "lite"
    property string allowedDir: ""
    property var statusData: ({})
    signal copyRequested(string text)

    function refreshStatus() {
        root.statusData = backend.agentConnectStatus(root.selectedProfile, root.allowedDir)
    }

    function refreshAndOpen() {
        refreshStatus()
        open()
    }

    Component.onCompleted: refreshStatus()

    heading: "比格熊 · 外部智能体接入"
    width: Math.min(560, parent ? parent.width * 0.92 : 560)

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
                        root.refreshStatus()
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Text {
                text: "授权目录"
                color: backend.displaySkin.text
                font.pixelSize: 13
            }
            Rectangle {
                Layout.fillWidth: true
                height: 28
                radius: 4
                color: backend.displaySkin.bgSunken
                border.color: backend.displaySkin.border
                border.width: 1
                Text {
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideMiddle
                    font.pixelSize: 12
                    color: (root.statusData.allowedDir || "") ? backend.displaySkin.text : backend.displaySkin.textMuted
                    text: (root.statusData.allowedDir || "") ? root.statusData.allowedDir : "未限制（仅当前工程；可选择只读素材目录）"
                }
            }
            MdButton {
                text: "选择…"
                onClicked: {
                    const picked = backend.pickAgentAllowedDir(root.allowedDir || root.statusData.allowedDir || "")
                    if (picked && picked.length > 0) {
                        root.allowedDir = picked
                        root.refreshStatus()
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
                    text: "比格熊语音识别：" + (root.statusData.asrStatus || "按需发现")
                    color: backend.displaySkin.text
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }
                Text {
                    text: "比格熊配乐/模板：" + (root.statusData.creatorStatus || "按需发现")
                    color: backend.displaySkin.text
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }
                Text {
                    text: "已安装风格 Skill：" + (root.statusData.skillCount !== undefined ? root.statusData.skillCount : 0) + " 个（不指定时自动采用自由模式）"
                    color: backend.displaySkin.textMuted
                    font.pixelSize: 12
                    Layout.fillWidth: true
                }
                Text {
                    text: "命令：" + (root.statusData.stdioCommand || "")
                    color: backend.displaySkin.textMuted
                    font.family: "Consolas"
                    font.pixelSize: 11
                    elide: Text.ElideMiddle
                    Layout.fillWidth: true
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            radius: 6
            color: backend.displaySkin.bgSunken
            border.color: backend.displaySkin.border
            border.width: 1
            implicitHeight: Math.min(130, jsonText.implicitHeight + 12)
            clip: true
            Text {
                id: jsonText
                anchors.fill: parent
                anchors.margins: 6
                text: root.statusData.mcpServersJson || ""
                color: backend.displaySkin.textMuted
                font.family: "Consolas"
                font.pixelSize: 11
                wrapMode: Text.WrapAnywhere
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            MdButton {
                text: "复制引导词"
                onClicked: {
                    backend.copyAgentHandoff()
                    root.copyRequested("handoff")
                }
            }
            Item { Layout.fillWidth: true }
            MdButton {
                text: "复制 HTTP 命令"
                onClicked: {
                    const cmd = root.statusData.httpCommand || ""
                    backend.copyPlainText(cmd)
                    root.copyRequested(cmd)
                }
            }
            MdButton {
                text: "复制 MCP JSON"
                primary: true
                onClicked: {
                    const cfg = root.statusData.mcpServersJson || ""
                    backend.copyPlainText(cfg)
                    root.copyRequested(cfg)
                }
            }
        }
    }
}
