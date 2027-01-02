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
    property bool settingsOpen: false
    property string purpose: "connect"

    function refreshStatus() {
        notice = ""
        statusData = backend.agentConnectStatus(selectedProfile, extraDirs)
        if (!(statusData.allowedDirs || []).length) settingsOpen = true
    }
    function refreshAndOpen() {
        purpose = "connect"
        refreshStatus()
        open()
    }
    function refreshAndOpenForSubtitles() {
        purpose = "subtitle-config"
        refreshStatus()
        open()
    }
    Connections {
        target: backend
        function onAgentHttpChanged() { root.refreshStatus() }
        function onProjectChanged() {
            if (root.visible && !root.activeHttp && backend.projectPath !== (root.statusData.projectDir || "").replace(/\\/g, "/"))
                root.refreshStatus()
        }
    }
    onOpened: if (copyAgent.enabled) copyAgent.forceActiveFocus()

    heading: "比格熊 · 外部智能体接入"
    width: Math.min(580, parent ? parent.width * 0.92 : 580)
    contentItem: ColumnLayout {
        spacing: 10
        Text {
            Layout.fillWidth: true
            text: root.stopping ? "正在停止…" : root.activeHttp ? "本机 HTTP 已启动" : (root.ready ? "可以复制给智能体" : (root.statusData.error || "请先完成接入设置"))
            color: backend.displaySkin.text
            font.pixelSize: 14
            wrapMode: Text.Wrap
        }
        MdButton {
            text: root.settingsOpen ? "收起接入设置" : "接入设置"
            flat: true
            onClicked: root.settingsOpen = !root.settingsOpen
        }
        ColumnLayout {
            visible: root.settingsOpen
            Layout.fillWidth: true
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
            Item { Layout.fillWidth: true }
            MdButton {
                id: copyAgent
                objectName: "copyAgentHandoff"
                text: "复制给智能体"
                enabled: root.ready
                primary: true
                onClicked: {
                    root.refreshStatus()
                    if (!root.ready) {
                        root.settingsOpen = true
                        root.notice = root.statusData.error || "请先完成接入设置"
                        return
                    }
                    const ok = backend.copyAgentHandoff(root.selectedProfile, root.extraDirs, root.purpose)
                    root.notice = ok ? "已复制，粘贴给智能体即可" : (backend.statusText || "复制失败，请重试")
                }
            }
            Item { Layout.fillWidth: true }
        }
    }
}
