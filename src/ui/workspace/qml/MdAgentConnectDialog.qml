import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: root
    objectName: "agentConnectDialog"
    property string selectedProfile: "lite"
    property var extraDirs: []
    property var statusData: ({})
    readonly property bool activeHttp: !!statusData.httpActive
    readonly property bool stopping: !!statusData.httpStopping
    readonly property bool ready: activeHttp ? !!statusData.endpoint && !stopping : !!statusData.valid
    property string notice: ""

    function refreshStatus() {
        notice = ""
        statusData = backend.agentConnectStatus(selectedProfile, extraDirs)
        configView.contentY = 0
    }
    function refreshAndOpen() {
        refreshStatus()
        open()
    }
    function copied(success, name) {
        notice = success ? "已复制" + name : "复制失败，请检查剪贴板后重试"
    }
    Connections {
        target: backend
        function onAgentHttpChanged() { root.refreshStatus() }
        function onProjectChanged() {
            if (root.visible && !root.activeHttp && backend.projectPath !== (root.statusData.projectDir || "").replace(/\\/g, "/"))
                root.refreshStatus()
        }
    }
    onOpened: if (copyConfig.enabled) copyConfig.forceActiveFocus()

    heading: "比格熊 · 外部智能体接入"
    width: Math.min(580, parent ? parent.width * 0.92 : 580)
    contentItem: ColumnLayout {
        spacing: 10
        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Text {
                text: "工具档位"
                color: backend.displaySkin.text
                font.pixelSize: 14
                Layout.fillWidth: true
            }
            Repeater {
                model: ["lite", "standard", "full"]
                delegate: MdButton {
                    text: modelData
                    primary: root.selectedProfile === modelData
                    enabled: !root.activeHttp
                    onClicked: {
                        root.selectedProfile = modelData
                        root.refreshStatus()
                    }
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Text {
                text: "授权目录"
                color: backend.displaySkin.text
                font.pixelSize: 14
                Layout.fillWidth: true
            }
            MdButton {
                text: "添加目录…"
                enabled: !root.activeHttp
                onClicked: {
                    const dirs = root.statusData.allowedDirs || []
                    const picked = backend.pickAgentAllowedDir(dirs.length ? dirs[dirs.length - 1] : "")
                    if (!picked) return
                    if (dirs.indexOf(picked) >= 0) {
                        root.notice = "目录已添加"
                        return
                    }
                    root.extraDirs = root.extraDirs.concat([picked])
                    root.refreshStatus()
                    dirList.positionViewAtEnd()
                }
            }
        }
        ListView {
            id: dirList
            visible: count > 0
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(3, count) * 28
            model: root.statusData.allowedDirs || []
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            delegate: RowLayout {
                width: dirList.width - 14
                height: 28
                Text {
                    text: modelData
                    textFormat: Text.PlainText
                    font.pixelSize: 13
                    color: backend.displaySkin.text
                    elide: Text.ElideMiddle
                    Layout.fillWidth: true
                }
                Text {
                    visible: modelData === root.statusData.projectDir
                    text: "工程"
                    font.pixelSize: 12
                    color: backend.displaySkin.textMuted
                }
                MdButton {
                    text: "移除"
                    pixelSize: 12
                    visible: modelData !== root.statusData.projectDir
                    enabled: !root.activeHttp
                    onClicked: {
                        root.extraDirs = root.extraDirs.filter(d => d !== modelData)
                        root.refreshStatus()
                    }
                }
            }
        }
        Rectangle {
            Layout.fillWidth: true
            radius: 6
            color: backend.displaySkin.bgScreens
            border.color: backend.displaySkin.border
            implicitHeight: statusCol.implicitHeight + 20
            ColumnLayout {
                id: statusCol
                anchors.fill: parent
                anchors.margins: 10
                spacing: 5
                Repeater {
                    model: ["比格熊语音识别（Any2Text）", "比格熊配乐与模板", "已安装剪辑风格"]
                    delegate: RowLayout {
                        Layout.fillWidth: true
                        Text {
                            text: modelData
                            color: backend.displaySkin.text
                            font.pixelSize: 13
                            Layout.fillWidth: true
                        }
                        Text {
                            text: index === 0 ? (root.statusData.asrReady ? "已发现" : "未发现")
                                 : index === 1 ? (root.statusData.creatorReady ? "已绑定" : "未绑定")
                                 : (root.statusData.skillCount ?? "—") + " 个"
                            color: backend.displaySkin.text
                            font.pixelSize: 13
                        }
                    }
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Text {
                text: root.stopping ? "正在停止…" : root.activeHttp ? (root.statusData.endpoint || "正在启动…") : "标准输入输出（stdio）"
                color: backend.displaySkin.text
                font.pixelSize: 13
                Layout.fillWidth: true
            }
            MdButton {
                text: root.activeHttp ? "停止 HTTP" : "启动本机 HTTP"
                enabled: !root.stopping && (root.activeHttp || root.ready)
                onClicked: root.activeHttp ? backend.stopAgentHttp() : backend.startAgentHttp(root.selectedProfile, root.extraDirs)
            }
        }
        Rectangle {
            Layout.fillWidth: true
            radius: 6
            color: backend.displaySkin.bgScreens
            border.color: backend.displaySkin.border
            implicitHeight: Math.min(136, Math.max(66, (root.parent ? root.parent.height : 720) - 530))
            visible: root.ready
            Flickable {
                id: configView
                anchors.fill: parent
                anchors.margins: 8
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                contentHeight: jsonText.implicitHeight
                ScrollBar.vertical: ScrollBar {}
                Text {
                    id: jsonText
                    width: configView.width - 14
                    text: root.statusData.mcpServersJson ? JSON.stringify(JSON.parse(root.statusData.mcpServersJson)) : ""
                    textFormat: Text.PlainText
                    color: backend.displaySkin.text
                    font.family: "Consolas"
                    font.pixelSize: 12
                    wrapMode: Text.WrapAnywhere
                }
            }
        }
        Text {
            Layout.fillWidth: true
            text: root.notice || root.statusData.error || ""
            color: backend.displaySkin.accentInk
            font.pixelSize: 13
            wrapMode: Text.Wrap
            Layout.minimumHeight: 18
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            MdButton {
                text: "复制引导词"
                enabled: root.ready
                onClicked: root.copied(backend.copyAgentHandoff(root.selectedProfile), "引导词")
            }
            Item { Layout.fillWidth: true }
            MdButton {
                text: "复制 HTTP 命令"
                visible: !root.activeHttp
                enabled: root.ready
                onClicked: {
                    root.refreshStatus()
                    if (root.ready) root.copied(backend.copyPlainText(root.statusData.httpCommand), "HTTP 命令")
                }
            }
            MdButton {
                id: copyConfig
                text: root.activeHttp ? "复制 HTTP JSON（含令牌）" : "复制 MCP JSON"
                enabled: root.ready
                primary: true
                onClicked: {
                    if (!root.activeHttp) root.refreshStatus()
                    if (root.ready) root.copied(root.activeHttp ? backend.copyAgentHttpConfig()
                                                              : backend.copyPlainText(root.statusData.mcpServersJson), "MCP 配置")
                }
            }
        }
    }
}
