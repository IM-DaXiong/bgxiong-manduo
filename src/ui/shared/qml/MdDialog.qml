import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

// Shared workbench modal (S6): compact 40px header, single close button, title drag,
// double-click maximize/restore, 8-way resize, clamped to host overlay with >= 8px margin.
Dialog {
    id: root
    modal: true
    dim: true
    focus: true
    leftPadding: 16
    rightPadding: 16
    topPadding: 10
    bottomPadding: 10
    spacing: 0
    margins: 8
    property string heading: ""
    property string closeLabel: "关闭" + heading
    property real initialWidth: 420
    property real initialHeight: 0
    property real minDialogWidth: 320
    property real minDialogHeight: 200
    property bool resizable: true
    property bool draggable: true
    property bool userPositioned: false
    property bool maximized: false
    property rect restoreRect: Qt.rect(0, 0, 0, 0)
    property bool _applyingBounds: false
    title: heading
    standardButtons: Dialog.NoButton
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    implicitWidth: Math.min(Math.max(120, hostWidth() - 16), initialWidth > 0 ? initialWidth : 420)

    function hostItem() {
        if (parent) return parent
        const w = root.Window.window
        return w ? w.contentItem : null
    }
    function hostWidth() {
        const h = hostItem()
        return h && h.width > 0 ? h.width : 1280
    }
    function hostHeight() {
        const h = hostItem()
        return h && h.height > 0 ? h.height : 720
    }
    function availWidth() { return Math.max(120, hostWidth() - 16) }
    function availHeight() { return Math.max(100, hostHeight() - 16) }
    function effMinW() { return Math.min(minDialogWidth, availWidth()) }
    function effMinH() { return Math.min(minDialogHeight, availHeight()) }

    function applyInitialGeometry() {
        const aw = availWidth()
        const ah = availHeight()
        const w = Math.max(effMinW(), Math.min(aw, initialWidth > 0 ? initialWidth : 420))
        let h = initialHeight > 0 ? initialHeight : Math.max(effMinH(), implicitHeight)
        if (!(h > 0)) h = Math.min(ah, 300)
        h = Math.max(effMinH(), Math.min(ah, h))
        _applyingBounds = true
        maximized = false
        width = Math.round(w)
        if (initialHeight > 0 || h > 0) height = Math.round(h)
        x = Math.round((hostWidth() - width) / 2)
        y = Math.round((hostHeight() - height) / 2)
        clampToHost()
        _applyingBounds = false
    }

    function clampToHost() {
        const aw = availWidth()
        const ah = availHeight()
        _applyingBounds = true
        if (maximized) {
            x = 8
            y = 8
            width = aw
            height = ah
        } else {
            const nw = Math.max(effMinW(), Math.min(aw, width > 0 ? width : initialWidth))
            const nh = Math.max(effMinH(), Math.min(ah, height > 0 ? height : (initialHeight > 0 ? initialHeight : implicitHeight)))
            if (Math.abs(nw - width) > 0.5) width = Math.round(nw)
            if (nh > 0 && Math.abs(nh - height) > 0.5) height = Math.round(nh)
            const minX = 8
            const minY = 8
            const maxX = Math.max(minX, hostWidth() - width - 8)
            const maxY = Math.max(minY, hostHeight() - height - 8)
            x = Math.round(Math.max(minX, Math.min(maxX, x)))
            y = Math.round(Math.max(minY, Math.min(maxY, y)))
        }
        _applyingBounds = false
    }

    function toggleMaximize() {
        if (!resizable) return
        if (maximized) {
            maximized = false
            if (restoreRect.width > 0 && restoreRect.height > 0) {
                x = restoreRect.x
                y = restoreRect.y
                width = restoreRect.width
                height = restoreRect.height
            }
            clampToHost()
        } else {
            restoreRect = Qt.rect(x, y, width, height)
            maximized = true
            userPositioned = true
            clampToHost()
        }
    }

    onAboutToShow: {
        if (!userPositioned) {
            applyInitialGeometry()
        } else {
            clampToHost()
        }
    }

    Connections {
        target: root.Window.window
        ignoreUnknownSignals: true
        function onWidthChanged() { if (root.visible) root.clampToHost() }
        function onHeightChanged() { if (root.visible) root.clampToHost() }
    }
    Connections {
        target: root.parent
        ignoreUnknownSignals: true
        function onWidthChanged() { if (root.visible) root.clampToHost() }
        function onHeightChanged() { if (root.visible) root.clampToHost() }
    }

    Overlay.modal: Rectangle { color: "#99000000" }

    background: Rectangle {
        color: backend.displaySkin.bgRaised
        border.color: backend.displaySkin.border
        border.width: 1
        radius: 9

        // 8-way resize hit zones placed on the background frame so they never cover close/inputs/scrollbars.
        Item {
            id: resizeZones
            anchors.fill: parent
            visible: root.resizable && !root.maximized
            readonly property int edge: 6
            readonly property int corner: 10

            function beginDrag(mouse, edges) {
                startRect = Qt.rect(root.x, root.y, root.width, root.height)
                startPos = mapToItem(root.hostItem(), mouse.x, mouse.y)
                activeEdges = edges
                root.userPositioned = true
            }
            property rect startRect: Qt.rect(0, 0, 0, 0)
            property point startPos: Qt.point(0, 0)
            property int activeEdges: 0
            function updateDrag(mouse) {
                if (!activeEdges) return
                const p = mapToItem(root.hostItem(), mouse.x, mouse.y)
                const dx = p.x - startPos.x
                const dy = p.y - startPos.y
                let nx = startRect.x
                let ny = startRect.y
                let nw = startRect.width
                let nh = startRect.height
                const minW = root.effMinW()
                const minH = root.effMinH()
                const hw = root.hostWidth()
                const hh = root.hostHeight()
                if (activeEdges & Qt.LeftEdge) {
                    const right = startRect.x + startRect.width
                    nx = Math.max(8, Math.min(right - minW, startRect.x + dx))
                    nw = right - nx
                } else if (activeEdges & Qt.RightEdge) {
                    nw = Math.max(minW, Math.min(hw - 8 - startRect.x, startRect.width + dx))
                }
                if (activeEdges & Qt.TopEdge) {
                    const bottom = startRect.y + startRect.height
                    ny = Math.max(8, Math.min(bottom - minH, startRect.y + dy))
                    nh = bottom - ny
                } else if (activeEdges & Qt.BottomEdge) {
                    nh = Math.max(minH, Math.min(hh - 8 - startRect.y, startRect.height + dy))
                }
                root.x = Math.round(nx)
                root.y = Math.round(ny)
                root.width = Math.round(nw)
                root.height = Math.round(nh)
            }
            function endDrag() { activeEdges = 0 }

            MouseArea { anchors.left: parent.left; anchors.top: parent.top; width: resizeZones.corner; height: resizeZones.corner; cursorShape: Qt.SizeFDiagCursor; preventStealing: true; onPressed: m => resizeZones.beginDrag(m, Qt.LeftEdge | Qt.TopEdge); onPositionChanged: m => { if (pressed) resizeZones.updateDrag(m) }; onReleased: resizeZones.endDrag(); onCanceled: resizeZones.endDrag() }
            MouseArea { anchors.right: parent.right; anchors.top: parent.top; width: resizeZones.corner; height: resizeZones.corner; cursorShape: Qt.SizeBDiagCursor; preventStealing: true; onPressed: m => resizeZones.beginDrag(m, Qt.RightEdge | Qt.TopEdge); onPositionChanged: m => { if (pressed) resizeZones.updateDrag(m) }; onReleased: resizeZones.endDrag(); onCanceled: resizeZones.endDrag() }
            MouseArea { anchors.left: parent.left; anchors.bottom: parent.bottom; width: resizeZones.corner; height: resizeZones.corner; cursorShape: Qt.SizeBDiagCursor; preventStealing: true; onPressed: m => resizeZones.beginDrag(m, Qt.LeftEdge | Qt.BottomEdge); onPositionChanged: m => { if (pressed) resizeZones.updateDrag(m) }; onReleased: resizeZones.endDrag(); onCanceled: resizeZones.endDrag() }
            MouseArea { anchors.right: parent.right; anchors.bottom: parent.bottom; width: resizeZones.corner; height: resizeZones.corner; cursorShape: Qt.SizeFDiagCursor; preventStealing: true; onPressed: m => resizeZones.beginDrag(m, Qt.RightEdge | Qt.BottomEdge); onPositionChanged: m => { if (pressed) resizeZones.updateDrag(m) }; onReleased: resizeZones.endDrag(); onCanceled: resizeZones.endDrag() }
            MouseArea { anchors.left: parent.left; anchors.top: parent.top; anchors.topMargin: resizeZones.corner; anchors.bottom: parent.bottom; anchors.bottomMargin: resizeZones.corner; width: resizeZones.edge; cursorShape: Qt.SizeHorCursor; preventStealing: true; onPressed: m => resizeZones.beginDrag(m, Qt.LeftEdge); onPositionChanged: m => { if (pressed) resizeZones.updateDrag(m) }; onReleased: resizeZones.endDrag(); onCanceled: resizeZones.endDrag() }
            MouseArea { anchors.right: parent.right; anchors.top: parent.top; anchors.topMargin: resizeZones.corner; anchors.bottom: parent.bottom; anchors.bottomMargin: resizeZones.corner; width: resizeZones.edge; cursorShape: Qt.SizeHorCursor; preventStealing: true; onPressed: m => resizeZones.beginDrag(m, Qt.RightEdge); onPositionChanged: m => { if (pressed) resizeZones.updateDrag(m) }; onReleased: resizeZones.endDrag(); onCanceled: resizeZones.endDrag() }
            MouseArea { anchors.top: parent.top; anchors.left: parent.left; anchors.leftMargin: resizeZones.corner; anchors.right: parent.right; anchors.rightMargin: resizeZones.corner; height: resizeZones.edge; cursorShape: Qt.SizeVerCursor; preventStealing: true; onPressed: m => resizeZones.beginDrag(m, Qt.TopEdge); onPositionChanged: m => { if (pressed) resizeZones.updateDrag(m) }; onReleased: resizeZones.endDrag(); onCanceled: resizeZones.endDrag() }
            MouseArea { anchors.bottom: parent.bottom; anchors.left: parent.left; anchors.leftMargin: resizeZones.corner; anchors.right: parent.right; anchors.rightMargin: resizeZones.corner; height: resizeZones.edge; cursorShape: Qt.SizeVerCursor; preventStealing: true; onPressed: m => resizeZones.beginDrag(m, Qt.BottomEdge); onPositionChanged: m => { if (pressed) resizeZones.updateDrag(m) }; onReleased: resizeZones.endDrag(); onCanceled: resizeZones.endDrag() }
        }
    }

    header: Item {
        id: headerBar
        implicitHeight: 40
        height: 40
        implicitWidth: 200
        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 1
            color: backend.displaySkin.border
        }
        MouseArea {
            id: titleDrag
            objectName: "dialogTitleDrag"
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.right: closeButton.left
            anchors.topMargin: 5
            enabled: root.draggable
            cursorShape: pressed && !root.maximized ? Qt.ClosedHandCursor : Qt.ArrowCursor
            preventStealing: true
            property point pressOrigin: Qt.point(0, 0)
            property point dialogOrigin: Qt.point(0, 0)
            onPressed: mouse => {
                pressOrigin = mapToItem(root.hostItem(), mouse.x, mouse.y)
                dialogOrigin = Qt.point(root.x, root.y)
            }
            onPositionChanged: mouse => {
                if (!pressed || root.maximized) return
                const p = mapToItem(root.hostItem(), mouse.x, mouse.y)
                const nx = dialogOrigin.x + (p.x - pressOrigin.x)
                const ny = dialogOrigin.y + (p.y - pressOrigin.y)
                const maxX = Math.max(8, root.hostWidth() - root.width - 8)
                const maxY = Math.max(8, root.hostHeight() - root.height - 8)
                root.x = Math.round(Math.max(8, Math.min(maxX, nx)))
                root.y = Math.round(Math.max(8, Math.min(maxY, ny)))
                root.userPositioned = true
            }
            onDoubleClicked: root.toggleMaximize()
        }
        Text {
            anchors.left: parent.left
            anchors.leftMargin: 16
            anchors.right: closeButton.left
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            text: root.heading
            color: backend.displaySkin.text
            font.pixelSize: 19
            font.letterSpacing: 0.4
            elide: Text.ElideRight
        }
        MdButton {
            id: closeButton
            objectName: "dialogCloseButton"
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            width: 32
            height: 32
            flat: true
            padding: 0
            pixelSize: 20
            text: "×"
            Accessible.name: root.closeLabel
            onClicked: root.close()
        }
    }
}
