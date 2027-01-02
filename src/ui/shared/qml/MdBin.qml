import QtQuick
import QtQuick.Window
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

Rectangle {
    id: root
    signal poolPressed()
    Item {
        anchors.fill: parent
        z: 10000
        PointHandler {
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onActiveChanged: if (active) root.poolPressed()
        }
    }
    component BinBackground: TapHandler {
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        onTapped: (eventPoint, button) => {
            const p = root.activeList.contentItem.mapFromItem(parent, eventPoint.position)
            if (root.activeList.indexAt(p.x, p.y) >= 0) return
            root.forceActiveFocus()
            if (button === Qt.RightButton) {
                blankMenu.project = backend.projectPath
                blankMenu.popup(root, root.mapFromItem(parent, eventPoint.position))
            }
        }
    }
    MdMenu {
        id: blankMenu
        objectName: "binPasteMenu"
        property string project
        Action {
            text: qsTr("粘贴图片")
            enabled: !!blankMenu.project && blankMenu.project === backend.projectPath && !backend.importing
            onTriggered: backend.pasteImage(false, "")
        }
    }
    Connections {
        target: backend
        function onImagePasted(id, binIndex) {
            root.resetFilters()
            root.scope = "current"
            backend.setLayoutValue("binScope", root.scope)
            root.selected = [id]
            root.refreshHits(Math.floor(binIndex / 60))
            root.followImport({id, binIndex}, true)
        }
    }
    required property int actionBarHeight
    required property var presentation
    readonly property var activeList: viewMode === "card" ? cardView : listView
    property string landedAssetId: ""
    readonly property bool landedThumbnailReady: landedVisible && cellFor(landedAssetId)?.picture.status === Image.Ready
    readonly property bool landedVisible: {
        if (!landedAssetId || !activeList) return false
        const view = activeList
        const y = view.contentY
        const cell = cellFor(landedAssetId)
        if (!cell || !cell.visible || cell.opacity <= 0) return false
        const top = cell.y + cell.picture.mapToItem(cell, 0, 0).y
        return top < y + view.height && top + cell.picture.height > y
    }
    NumberAnimation {
        id: followScroll
        target: root.activeList
        property: "contentY"
        duration: 100
        easing.type: Easing.OutCubic
    }
    function stopFollowing() {
        followScroll.stop()
        landedAssetId = ""
    }
    function takeOver() {
        stopFollowing()
        if (showBatch) presentation.skip()
    }
    function cellFor(id) {
        const index = hits.findIndex(h => h.assetVersionId === id)
        const cell = index < 0 ? null : activeList.itemAtIndex(index)
        return cell && cell.assetId === id ? cell : null
    }
    function reveal(id, animate = false) {
        const position = hits.findIndex(h => h.assetVersionId === id)
        if (position < 0) return
        const view = activeList
        followScroll.stop()
        view.forceLayout()
        const oldY = view.contentY
        const last = animate && landedVisible ? cellFor(landedAssetId) : null
        const previousBottom = last ? last.picture.mapToItem(view, 0, last.picture.height).y : 0
        const keep = last ? Math.min(last.picture.height / 2, view.height / 2) : 0
        view.positionViewAtIndex(position, ListView.Contain)
        const cell = view.itemAtIndex(position)
        if (cell && cell.height > view.height) view.positionViewAtIndex(position, ListView.Beginning)
        const newY = view.contentY
        // On a one-row viewport the next cell would push the only visible
        // asset out before its replacement arrives. Swap at landing instead.
        if (last && newY-oldY > previousBottom-keep) {
            view.contentY = oldY
        } else if (animate && Math.abs(newY-oldY) > 1 && Math.abs(newY-oldY) < view.height) {
            followScroll.from = oldY
            followScroll.to = newY
            followScroll.start()
        }
    }
    function followImport(item, landed) {
        if (!root.visible) {
            // D10: Skip visual follow/scroll animation when hidden behind the subtitle tab; keep hits fresh.
            const target = Math.floor(item.binIndex / 60)
            if (target !== page || !hits.some(h => h.assetVersionId === item.id)) {
                refreshHits(target)
            }
            return
        }
        const target = Math.floor(item.binIndex / 60)
        if (target !== page || !hits.some(h => h.assetVersionId === item.id)) {
            if (!landed && landedAssetId && target !== page) return
            refreshHits(target)
        }
        reveal(item.id, !landed)
        if (landed) landedAssetId = item.id
    }
    function restoreLanding() {
        if (root.visible && landedAssetId && !followScroll.running) reveal(landedAssetId)
    }
    onActiveListChanged: if (landedAssetId) {
        followScroll.stop()
        Qt.callLater(restoreLanding)
    }
    onHeightChanged: if (landedAssetId) Qt.callLater(restoreLanding)
    onWidthChanged: if (landedAssetId) Qt.callLater(restoreLanding)
    function targetRect(item, layer) {
        if (!root.visible) return Qt.rect(0, 0, 0, 0)
        const view = activeList
        const cell = cellFor(item.id)
        if (!cell) return Qt.rect(0, 0, 0, 0)
        const target = cell.picture
        const pos = target.mapToItem(view, 0, 0)
        const top = Math.max(0, pos.y)
        const bottom = Math.min(view.height, pos.y + target.height)
        if (bottom <= top) return Qt.rect(0, 0, 0, 0)
        return view.mapToItem(layer, pos.x, top, target.width, bottom-top)
    }
    readonly property bool draggingAsset: ghost.shown
    objectName: "mediaBin"
    color: backend.displaySkin.bgRaised
    border.color: (backend.agentRunActive && backend.agentFollowLive) ? backend.displaySkin.accentFill : backend.displaySkin.border
    border.width: (backend.agentRunActive && backend.agentFollowLive) ? 2 : 0
    property string scope: "current"
    readonly property string visibleScope: showBatch ? "current" : scope
    property string viewMode: "list"
    property var hits: []
    property string mediaFilter: ""
    signal assetDragMoved(point scenePosition, string alias, int duration, var info)
    signal assetDragFinished(point scenePosition, string assetId, string alias, int duration, var info)
    signal assetDragCanceled()
    signal openEpisodeContext()
    function openProxies() { queue.open() }
    Connections { target: backend; function onShowProxyQueue() { root.openProxies() } }

    property int page: 0
    property bool hasNext: false
    property var selected: []
    property string selectedProject: ""
    readonly property int hiddenSelection: selected.filter(id => !hits.some(h=>h.assetVersionId===id)).length
    readonly property string selectionLabel: "已选 " + selected.length + (hiddenSelection ? " · 隐藏 " + hiddenSelection : "")
    onSelectedChanged: if (selectedProject && selectedProject === backend.projectPath)
                           backend.saveBinSelection(selected)
    property var filters: ({})
    readonly property bool showBatch: presentation.inPool
    property var savedFilterView: null
    onShowBatchChanged: {
        if (showBatch) {
            stopFollowing()
            searchDelay.stop()
            if (scope !== "current" || mediaFilter || query.text || Object.keys(filters).length)
                savedFilterView = { page: page, y: activeList.contentY }
        } else if (savedFilterView && landedAssetId && scope === "history" &&
                   !mediaFilter && !query.text && !Object.keys(filters).length) {
            // Keep the last arrival on screen when history has no current items.
            scope = "current"
            backend.setLayoutValue("binScope", scope)
            savedFilterView = null
            restoreLanding()
        } else if (savedFilterView) {
            stopFollowing()
            refreshHits(savedFilterView.page)
            activeList.forceLayout()
            activeList.contentY = Math.max(activeList.originY, Math.min(savedFilterView.y,
                activeList.originY + activeList.contentHeight - activeList.height))
            savedFilterView = null
        }
    }
    function resetFilters() {
        fav.checked = used.checked = offline.checked = removed.checked = false
        folder.text = tag.text = shot.text = minSec.text = maxSec.text = query.text = ""
        mediaFilter = ""
        filters = {}
        searchDelay.stop()
    }
    function refreshHits(target = 0) {
        if (selectedProject !== backend.projectPath) {
            if (selectedProject) {
                resetFilters()
                savedFilterView = null
                stopFollowing()
                target = 0
            }
            selectedProject = backend.projectPath
            selected = Array.from(backend.binSelection())
            if (tree.visible) tree.close()
            if (manage.visible) manage.close()
            if (queue.visible) queue.close()
        }
        const opts = showBatch ? {} : Object.assign({}, filters, {kind: mediaFilter})
        const rows = JSON.parse(backend.binJson(showBatch ? "current" : scope, showBatch ? "" : query.text, 61, target*60, JSON.stringify(opts)))
        if (!rows.length && target > 0) { refreshHits(target-1); return }
        page = target
        hasNext = rows.length > 60
        hits = rows.slice(0,60)
        if (landedAssetId) {
            followScroll.stop()
            restoreLanding()
        }
    }
    function choose(id, modifiers) {
        stopFollowing()
        if (presentation.presenting) presentation.skip()
        let ids = selected.slice()
        if ((modifiers & Qt.ShiftModifier) && ids.length) {
            let a = hits.findIndex(r => r.assetVersionId === ids[0])
            let b = hits.findIndex(r => r.assetVersionId === id)
            const range = hits.slice(a < 0 ? 0 : Math.min(a,b),Math.max(a,b)+1).map(r => r.assetVersionId)
            ids = ids.filter(k=>!hits.some(r=>r.assetVersionId===k)).concat(range)
        } else if (modifiers & Qt.ControlModifier) {
            ids = ids.includes(id) ? ids.filter(k => k !== id) : ids.concat([id])
        } else ids = [id]
        selected = ids
        if (!ids.length) return
        const preview = !(modifiers & (Qt.ShiftModifier | Qt.ControlModifier))
        if (preview) {
            root.forceActiveFocus()
            backend.activateMonitor("source")
        }
        backend.selectAsset(ids.includes(id) ? id : ids[0])
        if (preview && (backend.selectedMediaKind === "video" || backend.selectedMediaKind === "audio"))
            backend.invokeAction("play.toggle")
    }
    function act(action, value = "") {
        if (backend.editBin(selected, action, value)) {
            if (action==="remove" || action==="restore") selected = []
            manage.close()
        }
    }
    Timer { id: searchDelay; interval: 160; onTriggered: root.refreshHits() }
    component BinField: TextField {
        Layout.fillWidth: true
        color: backend.displaySkin.text
        placeholderTextColor: backend.displaySkin.textMuted
        background: Rectangle { radius: 4; color: backend.displaySkin.bgSunken; border.color: backend.displaySkin.border }
    }
    MdDialog {
        id: queue
        objectName: "proxyQueue"
        parent: Overlay.overlay
        initialWidth: 730
        heading: "代理队列 · " + root.selectionLabel
        function jobLabel(job) {
            const title = job.label && job.label !== job.id ? job.label + " · " + job.id : job.id
            return (job.light ? "轻量 · " : "") + title + job.route
        }
        onOpened: addProxy.forceActiveFocus()
        contentItem: ColumnLayout {
            spacing: 8
            RowLayout {
                MdButton {
                    id: addProxy
                    text: "将已选视频加入队列"
                    enabled: !!root.selected.length
                    onClicked: backend.enqueueProxies(root.selected)
                }
                MdButton {
                    text: "生成轻量代理"
                    enabled: !!root.selected.length
                    onClicked: backend.enqueueLightProxies(root.selected)
                }
                Text { text: backend.proxyJobs.length + " 项"; color: backend.displaySkin.textMuted }
            }
            ListView {
                id: jobs
                clip: true
                Layout.fillWidth: true
                Layout.preferredHeight: 285
                model: backend.proxyJobs
                ScrollBar.vertical: BinScroll {}
                delegate: RowLayout {
                    required property var modelData
                    readonly property string stateName: modelData.status
                    readonly property bool busy: ["building","paused","queued"].includes(stateName)
                    width: jobs.width-15
                    height: 52
                    ColumnLayout {
                        Layout.fillWidth: true
                        Text {
                            Layout.fillWidth: true
                            text: queue.jobLabel(modelData)
                            color: backend.displaySkin.text
                            elide: Text.ElideMiddle
                        }
                        Text {
                            Layout.fillWidth: true
                            text: modelData.error || ({"queued":"等待中","building":"生成中 " + modelData.progress + "%",
                                "paused":"已暂停","ready":"已完成","cached":"待校验","failed":"失败"})[stateName] || ""
                            color: backend.displaySkin.textMuted
                            elide: Text.ElideRight
                        }
                    }
                    MdButton {
                        text: stateName==="paused" ? "继续" : busy ? "暂停" : stateName==="failed" ? "重试" : "使用"
                        onClicked: backend.proxyJobAction(modelData.key,stateName==="paused" ? "resume" : busy ? "pause" : stateName==="failed" ? "retry" : "use")
                    }
                    MdButton {
                        text: busy ? "取消" : modelData.canClean ? "清理" : "移出队列"
                        onClicked: backend.proxyJobAction(modelData.key,busy || !modelData.canClean ? "cancel":"clear")
                    }
                }
            }
        }
    }
    MdDialog {
        id: tree
        objectName: "binDirectories"
        parent: Overlay.overlay
        initialWidth: 520
        heading: "素材目录 · " + root.selectionLabel
        property string dir: ""
        property string moving: ""
        property var paths: []
        function reload() {
            paths = [""].concat(Array.from(backend.binDirectories()))
            if (!paths.includes(dir)) dir = ""
        }
        function path(name) { return (dir ? dir + "/" : "") + name }
        function change(action,value,next) {
            if (!backend.editBin([],action,value)) return
            if (action !== "mkdir" && root.filters.directory !== undefined) {
                const opts = Object.assign({},root.filters)
                delete opts.directory
                root.filters = opts
                root.refreshHits()
            }
            dir = next
            moving = ""
            leaf.text = ""
            reload()
        }
        onOpened: {
            moving = ""
            dir = root.filters.directory || ""
            reload()
            openDirectory.forceActiveFocus()
        }
        contentItem: ColumnLayout {
            spacing: 8
            ListView {
                id: directories
                clip: true
                Layout.fillWidth: true
                Layout.preferredHeight: 226
                model: tree.paths
                ScrollBar.vertical: BinScroll {}
                delegate: MdButton {
                    required property string modelData
                    width: directories.width-14
                    height: 32
                    text: modelData || "根目录"
                    flat: modelData !== tree.dir
                    contentItem: Text {
                        leftPadding: Math.min(width/2,(modelData ? modelData.split("/").length : 0)*16)
                        text: modelData ? "└  " + modelData.split("/").pop() : "根目录"
                        color: modelData === tree.dir ? backend.displaySkin.accentInk : backend.displaySkin.text
                        elide: Text.ElideMiddle
                        verticalAlignment: Text.AlignVCenter
                    }
                    onClicked: tree.dir = modelData
                }
            }
            Text {
                Layout.fillWidth: true
                color: backend.displaySkin.text
                text: (tree.moving ? tree.moving + " → " : "") + "/" + tree.dir
                elide: Text.ElideMiddle
            }
            RowLayout {
                BinField { id: leaf; placeholderText: "目录名称"; validator: RegularExpressionValidator { regularExpression: /[^\/\\]+/ } }
                MdButton { text: "新建子目录"; enabled: !!leaf.text.trim(); onClicked: tree.change("mkdir",tree.path(leaf.text.trim()),tree.path(leaf.text.trim())) }
                MdButton { text: "删空目录"; enabled: !!tree.dir && !tree.moving; onClicked: tree.change("rmdir",tree.dir,"") }
            }
            RowLayout {
                MdButton { text: tree.moving ? "取消移动" : "移动目录"; enabled: !!tree.moving || !!tree.dir; onClicked: tree.moving = tree.moving ? "" : tree.dir }
                MdButton {
                    text: "移到这里"
                    visible: !!tree.moving
                    onClicked: {
                        const to = tree.path(tree.moving.split("/").pop())
                        tree.change("moveDirectory",JSON.stringify({from:tree.moving,to:to}),to)
                    }
                }
                Item { Layout.fillWidth: true }
                MdButton {
                    visible: !tree.moving
                    text: "移入已选素材"
                    enabled: root.selected.length>0
                    onClicked: if (backend.editBin(root.selected,"directory",tree.dir)) tree.close()
                }
                MdButton {
                    id: openDirectory
                    text: "查看此目录"
                    onClicked: {
                        root.filters = Object.assign({},root.filters,{directory:tree.dir})
                        root.refreshHits()
                        tree.close()
                    }
                }
            }
        }
    }
    MdDialog {
        id: manage
        parent: Overlay.overlay
        initialWidth: 525
        heading: "素材管理 · " + root.selectionLabel
        onOpened: { tags.text = ""; apply.forceActiveFocus() }
        contentItem: ColumnLayout {
            spacing: 8
            RowLayout {
                MdButton { text: "素材目录"; onClicked: { manage.close(); tree.open() } }
                MdButton { text: "代理队列"; onClicked: { manage.close(); queue.open() } }
                MdButton {
                    text: ({"short":"时长从短到长","long":"时长从长到短"})[root.filters.sort] || "默认排序"
                    onClicked: {
                        root.filters = Object.assign({},root.filters,{sort:root.filters.sort==="short" ? "long" : root.filters.sort==="long" ? "" : "short"})
                        root.refreshHits()
                    }
                }
                MdButton { text: "清空选集"; enabled: !!root.selected.length; onClicked: root.selected=[] }
            }
            RowLayout {
                MdButton { id: fav; text: "仅收藏"; checkable: true; flat: !checked }
                MdButton { id: used; text: "已用"; checkable: true; flat: !checked }
                MdButton { id: offline; text: "离线"; checkable: true; flat: !checked }
                MdButton { id: removed; text: "已移出"; checkable: true; flat: !checked }
            }
            RowLayout {
                BinField { id: folder; placeholderText: "分组" }
                BinField { id: tag; placeholderText: "标签" }
                BinField { id: shot; placeholderText: "镜号"; validator: IntValidator { bottom: 0 } }
            }
            RowLayout {
                BinField { id: minSec; placeholderText: "最短秒数"; validator: DoubleValidator { bottom: 0 } }
                BinField { id: maxSec; placeholderText: "最长秒数"; validator: DoubleValidator { bottom: 0 } }
                MdButton {
                    id: apply
                    text: "应用筛选"
                    onClicked: {
                        root.filters = Object.assign({},root.filters,{ favorite:fav.checked, used:used.checked, offline:offline.checked, removed:removed.checked,
                            folder:folder.text.trim(), shot:shot.text, tag:tag.text.trim(), min:minSec.text, max:maxSec.text })
                        root.refreshHits()
                        manage.close()
                    }
                }
            }
            RowLayout {
                visible: root.selected.length > 0
                BinField { id: batchName; placeholderText: "别名或分组名称" }
                MdButton { text: "改别名"; enabled: batchName.text.trim().length>0; onClicked: root.act("rename",batchName.text) }
                MdButton { text: "设分组"; onClicked: root.act("folder",batchName.text) }
            }
            RowLayout {
                visible: root.selected.length > 0
                BinField {
                    id: tags
                    placeholderText: "自定义标签，以逗号分隔"
                    readonly property var items: text.split(/[,，、]/).map(t=>t.trim()).filter(t=>!!t)
                }
                MdButton { text: "添加"; enabled: !!tags.items.length; onClicked: root.act("addTags",JSON.stringify(tags.items)) }
                MdButton { text: "移除"; enabled: !!tags.items.length; onClicked: root.act("removeTags",JSON.stringify(tags.items)) }
                MdButton { text: "替换标签"; enabled: !!tags.items.length; onClicked: root.act("tags",JSON.stringify(tags.items)) }
            }
            RowLayout {
                visible: root.selected.length > 0
                MdButton { text: "收藏"; onClicked: root.act("favorite","1") }
                MdButton { text: "取消收藏"; onClicked: root.act("favorite","0") }
                MdButton { text: "定位文件"; enabled: root.selected.length===1; onClicked: root.act("locate") }
                MdButton { text: "查找引用"; onClicked: { backend.editBin(root.selected,"refs",""); manage.close() } }
            }
            RowLayout {
                MdButton {
                    visible: root.selected.length > 0
                    text: root.filters.removed ? "恢复到素材箱" : "移出素材箱"
                    onClicked: { root.act(root.filters.removed?"restore":"remove"); manage.close() }
                }
                Item { Layout.fillWidth: true }
                MdButton {
                    text: "清除筛选"
                    onClicked: {
                        root.resetFilters()
                        root.refreshHits()
                        manage.close()
                    }
                }
            }
        }
    }

    MdMenu {
        id: assetMenu
        objectName: "assetMenu"
        property var targets: []
        property string project
        property bool restoring
        Action {
            text: assetMenu.restoring ? qsTr("恢复到素材箱") : qsTr("移出素材箱")
            enabled: assetMenu.project === backend.projectPath && assetMenu.targets.length > 0
            onTriggered: if (backend.editBin(assetMenu.targets, assetMenu.restoring ? "restore" : "remove", "")) root.selected=[]
        }
        Action {
            text: qsTr("粘贴图片")
            enabled: assetMenu.project === backend.projectPath && !backend.importing
            onTriggered: backend.pasteImage(false, "")
        }
    }
    component BinScroll: ScrollBar {
        id: bar
        objectName: "binVerticalScroll"
        policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
        interactive: true
        width: 14
        padding: 2
        z: 10
        minimumSize: Math.min(1, 32 / Math.max(1,height))
        hoverEnabled: true
        onPressedChanged: if (pressed) root.takeOver()
        contentItem: Item {
            implicitWidth: 10
            Rectangle {
                objectName: "binScrollThumb"
                anchors.centerIn: parent
                width: bar.pressed || bar.hovered ? 6 : 4
                height: parent.height
                radius: width/2
                color: bar.pressed ? backend.displaySkin.accentFill : backend.displaySkin.textMuted
                opacity: bar.pressed || bar.hovered ? .95 : .55
            }
        }
        background: null
    }

    component AssetDragArea: MouseArea {
        id: area
        required property Item tile
        property point pressPoint
        property var info
        function abortDrag() {
            info=null
            ghost.shown=false
            root.assetDragCanceled()
        }
        Shortcut {sequence:"Esc";enabled:area.pressed && ghost.shown;onActivated:area.abortDrag()}
        Connections {
            target: area.Window.window
            function onActiveChanged() { if (area.pressed && !area.Window.window.active) area.abortDrag() }
        }
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        preventStealing: true
        hoverEnabled: true
        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor

        onPressed: function(mouse) {
            root.forceActiveFocus(Qt.MouseFocusReason)
            if (mouse.button === Qt.RightButton) {
                info = null
                const id = tile.assetId
                const point = area.mapToItem(root, mouse.x, mouse.y)
                root.takeOver()
                if (!root.selected.includes(id)) root.selected = [id]
                assetMenu.targets = root.selected.slice()
                assetMenu.project = backend.projectPath
                assetMenu.restoring = !!root.filters.removed
                assetMenu.popup(root, point)
                return
            }
            pressPoint = area.mapToItem(ghost.parent, mouse.x, mouse.y)
            info={projectId:backend.projectId,revision:backend.revision,audio:tile.modelData.mediaKind==="audio",
                  linked:tile.modelData.mediaKind!=="audio" && tile.modelData.hasAudio!==false
                         && tile.modelData.mediaKind!=="image",
                  duration:tile.modelData.durationFrames||0}
            ghost.assetId = tile.assetId
            ghost.label = tile.modelData.displayName || tile.modelData.alias || ""
        }
        onPositionChanged: function(mouse) {
            if (!pressed || !info) return
            const point = area.mapToItem(ghost.parent, mouse.x, mouse.y)
            if (!ghost.shown && Math.abs(point.x - pressPoint.x) + Math.abs(point.y - pressPoint.y) < 6)
                return
            ghost.x = point.x
            ghost.y = point.y
            ghost.shown = true
            info.noSnap=!!(mouse.modifiers & Qt.AltModifier)
            root.assetDragMoved(area.mapToItem(null, mouse.x, mouse.y), ghost.label, info.duration,info)
        }
        onReleased: function(mouse) {
            if (mouse.button !== Qt.LeftButton || !info) return
            if (!ghost.shown) {
                if (containsMouse) root.choose(tile.assetId,mouse.modifiers)
                return
            }
            ghost.shown = false
            info.noSnap=!!(mouse.modifiers & Qt.AltModifier)
            root.assetDragFinished(area.mapToItem(null, mouse.x, mouse.y), ghost.assetId, ghost.label, info.duration,info)
        }
        onCanceled: {
            ghost.shown = false
            root.assetDragCanceled()
        }
    }

    MdDragGhost {
        id: ghost
        objectName: "binDragGhost"
        visible: shown && !root.presentation.timeline.showingDrop
        parent: root.Window.window ? root.Window.window.contentItem : root
        property string assetId
        width: 120
        height: 28
        z: 100

    }

    DropArea {
        id: binDrop
        objectName: "binDrop"
        anchors.fill: parent
        enabled: root.visible
        keys: ["text/uri-list"]
        onEntered: function(d) { d.accepted = root.visible && d.hasUrls }
        onDropped: function(drop) {
            if (!root.visible) { drop.accepted = false; return }
            if (drop.hasUrls || (drop.urls && drop.urls.length)) backend.queueImport(drop.urls)
            drop.acceptProposedAction()
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 16
        anchors.rightMargin: 3
        anchors.topMargin: 8
        anchors.bottomMargin: root.actionBarHeight
        spacing: 0

        Item {
            id: filterBar
            objectName: "binFilterBar"
            Layout.fillWidth: true
            Layout.preferredHeight: 28
            // Other rows can have a larger minimum width than the narrowest bin.
            readonly property int available: Math.max(0, Math.min(width, root.width - 19))
            readonly property int divider: available < 200 ? 5 : 11
            readonly property int scopeText: Math.ceil(Math.max(metrics.advanceWidth("当前素材"),
                                                                metrics.advanceWidth("历史版本"))) + 14
            readonly property int typeText: Math.ceil(Math.max(...types.map(t => metrics.advanceWidth(t)))) + 16
            readonly property var types: ["全部", "视频", "音频", "图片"]
            readonly property bool iconTypes: available < 2 * scopeText + divider + 4 * typeText
            readonly property bool iconScopes: available < 2 * scopeText + divider + 4 * 24
            readonly property int scopeWidth: iconScopes ? Math.floor((available - divider) / 6) : scopeText
            readonly property real typeWidth: (available - 2 * scopeWidth - divider) / 4
            FontMetrics { id: metrics; font.pixelSize: 14 }

            Rectangle {
                x: 2 * filterBar.scopeWidth + Math.floor(filterBar.divider / 2)
                anchors.verticalCenter: parent.verticalCenter
                width: 1; height: 16
                color: backend.displaySkin.border
            }
            Repeater {
                model: ["当前素材", "历史版本"].concat(filterBar.types)
                AbstractButton {
                    id: filterButton
                    required property int index
                    required property string modelData
                    readonly property bool isScope: index < 2
                    readonly property string value: ["current", "history", "", "video", "audio", "image"][index]
                    readonly property bool compact: isScope ? filterBar.iconScopes : filterBar.iconTypes
                    objectName: ["binTabCurrent", "binTabHistory", "binFilterAll", "binFilterVideo",
                                 "binFilterAudio", "binFilterImage"][index]
                    x: isScope ? index * filterBar.scopeWidth :
                                 2 * filterBar.scopeWidth + filterBar.divider + Math.round((index - 2) * filterBar.typeWidth)
                    width: isScope ? filterBar.scopeWidth : Math.round((index - 1) * filterBar.typeWidth)
                                                           - Math.round((index - 2) * filterBar.typeWidth)
                    height: filterBar.height
                    text: modelData
                    Accessible.name: text
                    checked: isScope ? root.visibleScope === value : (root.showBatch ? "" : root.mediaFilter) === value
                    hoverEnabled: true
                    readonly property color ink: checked ? backend.displaySkin.accentInk :
                                                 hovered || !isScope ? backend.displaySkin.text : backend.displaySkin.textMuted
                    background: Rectangle {
                        radius: 4
                        color: filterButton.checked && !filterButton.isScope ? backend.displaySkin.selectedRow :
                               filterButton.hovered || filterButton.down ? backend.displaySkin.buttonHover : "transparent"
                        border.width: filterButton.visualFocus ? 1 : 0
                        border.color: backend.displaySkin.accentInk
                        Rectangle {
                            visible: filterButton.isScope && filterButton.checked
                            anchors { bottom: parent.bottom; left: parent.left; right: parent.right }
                            height: 2
                            color: filterButton.ink
                        }
                    }
                    contentItem: Item {
                        Text {
                            anchors.centerIn: parent
                            visible: !filterButton.compact
                            text: filterButton.text
                            color: filterButton.ink
                            font: metrics.font
                        }
                        MdChromeIcon {
                            anchors.centerIn: parent
                            visible: filterButton.compact
                            kind: ["binCurrent", "binHistory", "binAll", "binVideo", "binAudio", "binImage"][filterButton.index]
                            ink: filterButton.ink
                        }
                    }
                    MdToolTip {
                        anchorItem: filterButton
                        interested: filterButton.compact && (filterButton.hovered || filterButton.visualFocus)
                        pressed: filterButton.down
                        text: filterButton.text
                    }
                    HoverHandler { cursorShape: Qt.PointingHandCursor }
                    onClicked: {
                        root.takeOver()
                        if (isScope) {
                            root.scope = value
                            backend.setLayoutValue("binScope", value)
                        } else root.mediaFilter = value
                        root.refreshHits()
                    }
                }
            }
        }
        TextField {
            id: query
            objectName: "binSearch"
            Layout.fillWidth: true
            Layout.topMargin: 9
            placeholderText: "搜索别名、关键词、提示词或情绪"
            placeholderTextColor: backend.displaySkin.textMuted
            color: backend.displaySkin.text
            font.pixelSize: 13
            onTextChanged: if (root.selectedProject === backend.projectPath) { root.takeOver(); searchDelay.restart() }
            background: Rectangle {
                color: backend.displaySkin.bgSunken
                radius: 5
                border.color: backend.displaySkin.border
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 8
            Layout.bottomMargin: 4
            MdButton { text: "剧本"; implicitWidth: 44; flat: true; onClicked: root.openEpisodeContext() }
            MdButton { text: "管理"; implicitWidth: 44; flat: true; onClicked: { root.takeOver(); manage.open() } }
            MdButton { text: "‹"; visible: root.page>0; implicitWidth: 22; onClicked: { root.takeOver(); root.refreshHits(root.page-1) } }
            Text { visible: root.page>0 || root.hasNext; text: (root.page+1).toString(); color: backend.displaySkin.textMuted }
            MdButton { text: "›"; visible: root.hasNext; implicitWidth: 22; onClicked: { root.takeOver(); root.refreshHits(root.page+1) } }
            Item { Layout.fillWidth: true }
            Text { text: (root.presentation && root.presentation.inPool ? root.presentation.completed : root.hits.length) + " 项"; color: backend.displaySkin.textMuted; font.pixelSize: 12 }
            MdButton {
                id: listViewBtn
                objectName: "binViewList"
                flat: true
                text: "☰"
                implicitWidth: 26
                implicitHeight: 22
                tooltipText: "列表视图"
                background: Rectangle { color: root.viewMode !== "card" ? backend.displaySkin.selectedRow : "transparent"; radius: 2 }
                contentItem: Text { text: listViewBtn.text; color: root.viewMode !== "card" ? backend.displaySkin.accentInk : backend.displaySkin.textMuted; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                onClicked: { root.viewMode = "list"; backend.setLayoutValue("binView", "list") }
            }
            MdButton {
                id: cardViewBtn
                objectName: "binViewCards"
                flat: true
                text: "▦"
                implicitWidth: 26
                implicitHeight: 22
                tooltipText: "卡片视图"
                background: Rectangle { color: root.viewMode === "card" ? backend.displaySkin.selectedRow : "transparent"; radius: 2 }
                contentItem: Text { text: cardViewBtn.text; color: root.viewMode === "card" ? backend.displaySkin.accentInk : backend.displaySkin.textMuted; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                onClicked: { root.viewMode = "card"; backend.setLayoutValue("binView", "card") }
            }
        }

        RowLayout {
            visible: !!root.hiddenSelection || root.filters.directory !== undefined
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: (root.filters.directory !== undefined ? "/" + root.filters.directory + "  " : "") + root.selectionLabel
                elide: Text.ElideLeft
                color: backend.displaySkin.text
            }
            MdButton { text: "清空选集"; flat: true; visible: !!root.selected.length; onClicked: root.selected=[] }
        }
        // List view
        ListView {
            id: listView
            BinBackground {}
            ScrollBar.vertical: BinScroll {}
            WheelHandler { target: null; blocking: false; onWheel: root.takeOver() }
            onDragStarted: root.takeOver()
            cacheBuffer:0
            objectName: "binList"
            visible: root.viewMode !== "card"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: root.hits
            spacing: 2
            delegate: Rectangle {
                id: row
                readonly property alias picture: thumb
                opacity: root.presentation && root.presentation.waiting("pool", assetId) ? 0 : 1
                enabled: opacity > 0
                required property var modelData
                required property int index
                objectName: "binAsset"
                property string assetId: modelData.assetVersionId || ""
                HoverHandler { id: nameHover }
                property string probedDetails: ""
                readonly property string description: [modelData.versionLabel, (modelData.tags || []).join("、"), probedDetails || modelData.mediaDetails, modelData.mood]
                    .filter(value => !!value).join(" · ")
                MdToolTip { anchorItem: parent; text: (modelData.displayName || "") + "\n" + row.description; interested: nameHover.hovered && !ghost.visible; pressed: false }
                width: Math.max(0, ListView.view.width - 16)
                height: Math.max(52, details.implicitHeight + 32)
                color: (root.selected.length ? root.selected.includes(row.assetId) : backend.selectedAssetId === row.assetId) ? backend.displaySkin.selectedRow : (index % 2 ? backend.displaySkin.bgTrack : backend.displaySkin.bgSunken)
                Row {
                    anchors.fill: parent
                    anchors.leftMargin: 7
                    anchors.rightMargin: 7
                    anchors.topMargin: 6
                    anchors.bottomMargin: 6
                    spacing: 10
                    Item {
                        width: 68; height: 39
                        anchors.verticalCenter: parent.verticalCenter
                        Rectangle { anchors.fill: parent; radius: 3; color: backend.displaySkin.mediaMatte }
                        Image {
                            objectName: "binThumb"
                            anchors.fill: parent
                            id: thumb
                            readonly property string key: row.assetId
                            // A recycled cell may have missed thumbReady while it
                            // was outside the viewport. Reuse the flight's image.
                            property string loaded: ""
                            source: loaded || modelData.thumbUrl || ""
                            readonly property string wanted: listView.visible && row.y+row.height>listView.contentY &&
                                row.y<listView.contentY+listView.height ? key : ""
                            property string requested:""
                            function updateDemand() {
                                if (wanted===requested || !backend) return
                                if (requested) {
                                    backend.requestThumb(requested,false)
                                    backend.requestBinInfo(requested,false)
                                }
                                requested=wanted
                                if (requested) {
                                    backend.requestThumb(requested,true)
                                    backend.requestBinInfo(requested,true)
                                }
                            }
                            Component.onCompleted: {
                                loaded = root.presentation?.registered?.get(key)?.thumbUrl || ""
                                updateDemand()
                            }
                            onKeyChanged: row.probedDetails = ""
                            Timer { id: listDemand; interval: 0; onTriggered: thumb.updateDemand() }
                            onWantedChanged: listDemand.restart()
                            Component.onDestruction:if (backend && requested) {
                                backend.requestThumb(requested,false)
                                backend.requestBinInfo(requested,false)
                            }
                            Connections {
                                target: backend
                                function onBinInfoReady(id,info) { if (id===thumb.wanted) row.probedDetails=info }
                                function onThumbReady(id,url) { if (id===thumb.key) thumb.loaded=url }
                            }
                            fillMode: Image.PreserveAspectCrop
                            asynchronous: true
                            cache: true
                            visible: status === Image.Ready
                        }
                        Text {
                            anchors.left: parent.left; anchors.bottom: parent.bottom
                            anchors.margins: 2
                            text: (modelData.shotIndex !== undefined && modelData.shotIndex !== null) ? ("#" + modelData.shotIndex) : ""
                            color: "#eff6f8"
                            font.pixelSize: 9
                            style: Text.Outline
                            styleColor: "#000000"
                        }
                    }
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - 78
                        Text {
                            id: aliasLabel
                            visible: !aliasEdit.visible
                            width: parent.width
                            elide: Text.ElideMiddle
                            text: modelData.displayName || modelData.alias || ""
                            color: backend.displaySkin.text
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        }
                        TextInput {
                            id: aliasEdit
                            objectName: "aliasEdit"
                            visible: false
                            width: parent.width
                            color: backend.displaySkin.text
                            font.pixelSize: 12
                            text: modelData.alias || ""
                            selectByMouse: true
                            onAccepted: {
                                backend.renameAsset(row.assetId, text)
                                visible = false
                            }
                            Keys.onEscapePressed: { text = modelData.alias || ""; visible = false }
                            onFocusChanged: if (!focus) visible = false
                        }
                        Text {
                            id: details
                            objectName: "binMediaDetails"
                            width: parent.width
                            text: row.description.replace(/ · /g, "   ").replace(/ (fps|[Mk]b\/s)/g, "\u00a0$1")
                            color: backend.displaySkin.textMuted
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                        }
                    }
                }
                AssetDragArea {
                    anchors.fill: parent
                    tile: row
                    onDoubleClicked: mouse => {
                        if (mouse.button !== Qt.LeftButton) return
                        info = null
                        backend.selectAsset(row.assetId)
                        aliasEdit.text = row.modelData.alias || ""
                        aliasEdit.visible = true
                        aliasEdit.forceActiveFocus()
                        aliasEdit.selectAll()
                    }
                }
            }
        }

        // Card view
        GridView {
            id: cardView
            BinBackground {}
            ScrollBar.vertical: BinScroll {}
            WheelHandler { target: null; blocking: false; onWheel: root.takeOver() }
            onDragStarted: root.takeOver()
            cacheBuffer:0
            objectName: "binCards"
            visible: root.viewMode === "card"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            readonly property int cardGap: 8
            readonly property int minimumCellWidth: 112
            readonly property int columns: Math.max(1, Math.floor((width-16) / minimumCellWidth))
            readonly property real cardWidth: Math.max(0, cellWidth - cardGap)
            readonly property int thumbnailHeight: Math.round(Math.max(0, cardWidth - 12) * 9 / 16)
            // The last column needs no trailing gap.
            cellWidth: Math.max(1, (width - 16 + cardGap) / columns)
            cellHeight: thumbnailHeight + 56
            model: root.hits
            delegate: Rectangle {
                id: card
                readonly property alias picture: thumb
                opacity: root.presentation && root.presentation.waiting("pool", assetId) ? 0 : 1
                enabled: opacity > 0
                required property var modelData
                required property int index
                objectName: "binAsset"
                property string assetId: modelData.assetVersionId || ""
                HoverHandler { id: nameHover }
                MdToolTip { anchorItem: parent; text: modelData.displayName || ""; interested: nameHover.hovered && !ghost.visible; pressed: false }
                width: cardView.cardWidth
                height: cardView.cellHeight - cardView.cardGap
                color: (root.selected.length ? root.selected.includes(card.assetId) : backend.selectedAssetId === card.assetId) ? backend.displaySkin.clipVideo : backend.displaySkin.bgTrack
                border.color: backend.displaySkin.border
                radius: 4
                Column {
                    anchors.fill: parent
                    anchors.margins: 6
                    spacing: 4
                    Item {
                        width: parent.width
                        height: cardView.thumbnailHeight
                        Rectangle { anchors.fill: parent; radius: 3; color: backend.displaySkin.mediaMatte }
                        Image {
                            objectName: "binThumb"
                            anchors.fill: parent
                            id: thumb
                            readonly property string key: card.assetId
                            // A recycled cell may have missed thumbReady while it
                            // was outside the viewport. Reuse the flight's image.
                            property string loaded: ""
                            source: loaded || modelData.thumbUrl || ""
                            readonly property string wanted: cardView.visible && card.y+card.height>cardView.contentY &&
                                card.y<cardView.contentY+cardView.height ? key : ""
                            property string requested:""
                            function updateDemand() {
                                if (wanted===requested || !backend) return
                                if (requested) backend.requestThumb(requested,false)
                                requested=wanted
                                if (requested) backend.requestThumb(requested,true)
                            }
                            Component.onCompleted: {
                                loaded = root.presentation?.registered?.get(key)?.thumbUrl || ""
                                updateDemand()
                            }
                            Timer { id: cardDemand; interval: 0; onTriggered: thumb.updateDemand() }
                            onWantedChanged: cardDemand.restart()
                            Component.onDestruction:if (backend && requested) backend.requestThumb(requested,false)
                            Connections {
                                target: backend
                                function onThumbReady(id,url) { if (id===thumb.key) thumb.loaded=url }
                            }
                            fillMode: Image.PreserveAspectCrop
                            asynchronous: true
                            cache: true
                            visible: status === Image.Ready
                        }
                    }
                    Text { width: parent.width; elide: Text.ElideMiddle; text: modelData.displayName || modelData.alias || ""; color: backend.displaySkin.text; font.pixelSize: 11 }
                    Text { width: parent.width; text: modelData.versionLabel || ""; color: backend.displaySkin.textMuted; font.pixelSize: 10 }
                }
                AssetDragArea {
                    anchors.fill: parent
                    tile: card
                }
            }
        }
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: root.actionBarHeight
        color: backend.displaySkin.bgRaised
        Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top; height: 1; color: backend.displaySkin.border }
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 13
            anchors.rightMargin: 13
            spacing: 8
            Item { Layout.fillWidth: true }
            MdButton { objectName: "importDirectory"; text: "目录"; visible: root.width >= 286; pixelSize: 12; implicitHeight: 22; enabled: !backend.importing && !backend.canvasBusy; onClicked: backend.importDirectoryPrompt() }
            MdButton { objectName: "mdButton"; actionId: "media.import"; text: backend.importing ? "取消导入" : "导入"; pixelSize: 12; implicitHeight: 22; onClicked: backend.importing ? backend.cancelImport() : backend.invokeAction("media.import") }
            MdButton { objectName: "mdButton"; actionId: "media.syncCanvas"; visible: backend.canvasLinked; text: "同步画布"; pixelSize: 12; implicitHeight: 22; enabled: backend.canvasLinked && !backend.canvasBusy; onClicked: backend.syncCanvas() }
            MdButton { objectName: "arrangeByShotBtn"; actionId: "edit.arrangeByShot"; text: root.width < 266 ? "铺轨" : "按分镜铺轨"; pixelSize: 12; implicitHeight: 22; onClicked: backend.arrangeByShot() }
        }
    }

    Component.onCompleted: {
        const s = backend.layoutValue("binScope", "current")
        const v = backend.layoutValue("binView", "list")
        if (s) root.scope = "" + s
        if (v) root.viewMode = ("" + v === "card" || "" + v === "cards") ? "card" : "list"
        refreshHits()
    }
    Connections { target: backend; function onProjectChanged() { root.refreshHits(root.page) } function onSelectionChanged() { } }
}
