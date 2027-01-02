import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import Manduo

// Shared frameless standalone tool-window frame (R3 / D9):
// Transparent outer Window hosts a 9px rounded (0px when maximized) bordered panel,
// 40px MdDialogHeader at y=0, 8-way startSystemResize grips, and edge-safe content slot.
Rectangle {
    id: frame
    objectName: "dialogWindowFrame"
    anchors.fill: parent

    required property Window targetWindow
    property string title: ""
    property string badgeText: ""
    property string closeLabel: "关闭" + title
    property string closeObjectName: "dialogCloseButton"
    property string dragObjectName: "dialogTitleDrag"
    property string titleObjectName: "dialogTitleText"
    property string headerBarObjectName: "dialogHeader"
    property bool showBack: false
    property string backLabel: "返回"
    property bool resizable: true
    property bool showClose: true
    property bool showDivider: true
    property bool padContent: true
    property int contentLeftMargin: 16
    property int contentRightMargin: 16
    property int contentTopMargin: 10
    property int contentBottomMargin: 10
    readonly property bool maximized: targetWindow && targetWindow.visibility === Window.Maximized

    property alias headerActions: headerBar.actionsData
    property alias contentItem: contentSlot
    default property alias contentData: contentSlot.data

    signal backClicked()
    signal closeClicked()
    signal titleDoubleClicked()

    color: backend.displaySkin.bgRaised
    border.width: 1
    border.color: backend.displaySkin.windowFrame || backend.displaySkin.border
    radius: maximized ? 0 : 9
    clip: true

    function toggleWindowMaximize() {
        if (!targetWindow || !resizable) return
        if (targetWindow.visibility === Window.Maximized) targetWindow.showNormal()
        else targetWindow.showMaximized()
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 1
        spacing: 0

        MdDialogHeader {
            id: headerBar
            objectName: frame.headerBarObjectName
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            title: frame.title
            badgeText: frame.badgeText
            closeLabel: frame.closeLabel
            closeObjectName: frame.closeObjectName
            dragObjectName: frame.dragObjectName
            titleObjectName: frame.titleObjectName
            showBack: frame.showBack
            backLabel: frame.backLabel
            showClose: frame.showClose
            showDivider: frame.showDivider
            useSystemMove: true
            targetWindow: frame.targetWindow
            maximized: frame.maximized
            onBackClicked: frame.backClicked()
            onCloseClicked: frame.closeClicked()
            onTitleDoubleClicked: {
                frame.toggleWindowMaximize()
                frame.titleDoubleClicked()
            }
        }

        Item {
            id: contentSlot
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: frame.padContent ? frame.contentLeftMargin : 0
            Layout.rightMargin: frame.padContent ? frame.contentRightMargin : 0
            Layout.topMargin: frame.padContent ? frame.contentTopMargin : 0
            Layout.bottomMargin: frame.padContent ? frame.contentBottomMargin : 0
            clip: true
        }
    }

    // 8-way native system resize zones placed along the outer 6px edge / 10px corners.
    Item {
        id: resizeGrips
        anchors.fill: parent
        z: 1000
        visible: frame.resizable && !frame.maximized
        readonly property int edge: 6
        readonly property int corner: 10

        MouseArea { anchors.left: parent.left; anchors.top: parent.top; width: resizeGrips.corner; height: resizeGrips.corner; cursorShape: Qt.SizeFDiagCursor; onPressed: frame.targetWindow.startSystemResize(Qt.LeftEdge | Qt.TopEdge) }
        MouseArea { anchors.right: parent.right; anchors.top: parent.top; width: resizeGrips.corner; height: resizeGrips.corner; cursorShape: Qt.SizeBDiagCursor; onPressed: frame.targetWindow.startSystemResize(Qt.RightEdge | Qt.TopEdge) }
        MouseArea { anchors.left: parent.left; anchors.bottom: parent.bottom; width: resizeGrips.corner; height: resizeGrips.corner; cursorShape: Qt.SizeBDiagCursor; onPressed: frame.targetWindow.startSystemResize(Qt.LeftEdge | Qt.BottomEdge) }
        MouseArea { anchors.right: parent.right; anchors.bottom: parent.bottom; width: resizeGrips.corner; height: resizeGrips.corner; cursorShape: Qt.SizeFDiagCursor; onPressed: frame.targetWindow.startSystemResize(Qt.RightEdge | Qt.BottomEdge) }
        MouseArea { anchors.left: parent.left; anchors.top: parent.top; anchors.topMargin: resizeGrips.corner; anchors.bottom: parent.bottom; anchors.bottomMargin: resizeGrips.corner; width: resizeGrips.edge; cursorShape: Qt.SizeHorCursor; onPressed: frame.targetWindow.startSystemResize(Qt.LeftEdge) }
        MouseArea { anchors.right: parent.right; anchors.top: parent.top; anchors.topMargin: resizeGrips.corner; anchors.bottom: parent.bottom; anchors.bottomMargin: resizeGrips.corner; width: resizeGrips.edge; cursorShape: Qt.SizeHorCursor; onPressed: frame.targetWindow.startSystemResize(Qt.RightEdge) }
        MouseArea { anchors.top: parent.top; anchors.left: parent.left; anchors.leftMargin: resizeGrips.corner; anchors.right: parent.right; anchors.rightMargin: resizeGrips.corner; height: resizeGrips.edge; cursorShape: Qt.SizeVerCursor; onPressed: frame.targetWindow.startSystemResize(Qt.TopEdge) }
        MouseArea { anchors.bottom: parent.bottom; anchors.left: parent.left; anchors.leftMargin: resizeGrips.corner; anchors.right: parent.right; anchors.rightMargin: resizeGrips.corner; height: resizeGrips.edge; cursorShape: Qt.SizeVerCursor; onPressed: frame.targetWindow.startSystemResize(Qt.BottomEdge) }
    }
}
