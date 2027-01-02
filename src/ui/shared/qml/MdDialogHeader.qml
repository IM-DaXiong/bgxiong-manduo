import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

// Shared dialog / tool-window header bar (R3 / D9):
// 40px height, y=20 optical centerline, 15px/700 title, single vector close button (32x32).
Item {
    id: hdr
    objectName: "dialogHeader"
    implicitHeight: 40
    height: 40
    implicitWidth: 200

    property string title: ""
    property string badgeText: ""
    property string closeLabel: "关闭" + title
    property string closeObjectName: "dialogCloseButton"
    property string dragObjectName: "dialogTitleDrag"
    property string titleObjectName: "dialogTitleText"
    property bool showBack: false
    property string backLabel: "返回"
    property bool showClose: true
    property bool draggable: true
    property bool useSystemMove: false
    property Window targetWindow: null
    property bool maximized: false
    property bool showDivider: true
    default property alias actionsData: actionsRow.data

    signal backClicked()
    signal closeClicked()
    signal titleDoubleClicked()
    signal dragStarted(real sceneX, real sceneY)
    signal dragMoved(real sceneX, real sceneY)
    signal dragEnded()

    // Bottom 1px divider inside the 40px header
    Rectangle {
        visible: hdr.showDivider
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: backend.displaySkin.border
    }

    MouseArea {
        id: dragArea
        objectName: hdr.dragObjectName
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.right: rightCluster.left
        enabled: hdr.draggable
        cursorShape: pressed && !hdr.maximized && !hdr.useSystemMove ? Qt.ClosedHandCursor : Qt.ArrowCursor
        preventStealing: true
        onPressed: mouse => {
            if (hdr.useSystemMove && hdr.targetWindow) {
                hdr.targetWindow.startSystemMove()
            } else {
                const pt = mapToItem(null, mouse.x, mouse.y)
                hdr.dragStarted(pt.x, pt.y)
            }
        }
        onPositionChanged: mouse => {
            if (!pressed || hdr.useSystemMove || hdr.maximized) return
            const pt = mapToItem(null, mouse.x, mouse.y)
            hdr.dragMoved(pt.x, pt.y)
        }
        onReleased: hdr.dragEnded()
        onCanceled: hdr.dragEnded()
        onDoubleClicked: hdr.titleDoubleClicked()
    }

    // Left cluster: optional back button, 15px/700 title, optional badge
    RowLayout {
        id: leftCluster
        anchors.left: parent.left
        anchors.leftMargin: hdr.showBack ? 8 : 16
        anchors.right: rightCluster.left
        anchors.rightMargin: 8
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.bottomMargin: hdr.showDivider ? 1 : 0
        spacing: 6
        z: 1

        MdButton {
            id: backBtn
            objectName: "dialogBackButton"
            visible: hdr.showBack
            Layout.preferredWidth: 28
            Layout.preferredHeight: 28
            Layout.alignment: Qt.AlignVCenter
            flat: true
            padding: 0
            text: "‹"
            pixelSize: 20
            Accessible.name: hdr.backLabel
            tooltipText: hdr.backLabel
            onClicked: hdr.backClicked()
        }

        Text {
            id: titleText
            objectName: hdr.titleObjectName
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.alignment: Qt.AlignVCenter
            text: hdr.title
            textFormat: Text.PlainText
            color: backend.displaySkin.text
            font.pixelSize: 15
            font.weight: Font.Bold
            elide: Text.ElideRight
            maximumLineCount: 1
            Accessible.name: hdr.title
            HoverHandler { id: titleHover }
            MdToolTip {
                anchorItem: titleText
                interested: titleHover.hovered && titleText.truncated
                pressed: false
                text: hdr.title
            }
        }

        Text {
            visible: hdr.badgeText.length > 0
            Layout.alignment: Qt.AlignVCenter
            text: hdr.badgeText
            textFormat: Text.PlainText
            color: backend.displaySkin.textMuted
            font.pixelSize: 12
            maximumLineCount: 1
        }
    }

    // Right cluster: optional caller actions + single 32x32 vector close button (y=20 center, top/bottom 4px)
    RowLayout {
        id: rightCluster
        anchors.right: parent.right
        anchors.rightMargin: 8
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.bottomMargin: hdr.showDivider ? 1 : 0
        spacing: 4
        z: 2

        RowLayout {
            id: actionsRow
            Layout.alignment: Qt.AlignVCenter
            spacing: 4
        }

        Rectangle {
            id: closeBtn
            objectName: hdr.closeObjectName
            visible: hdr.showClose
            Layout.preferredWidth: 32
            Layout.preferredHeight: 32
            Layout.alignment: Qt.AlignVCenter
            radius: 5
            color: closeHover.hovered ? backend.displaySkin.bgLocked : "transparent"
            Accessible.role: Accessible.Button
            Accessible.name: hdr.closeLabel

            MdChromeIcon {
                objectName: "windowGlyph"
                anchors.centerIn: parent
                width: 12
                height: 12
                kind: "winClose"
                ink: closeHover.hovered ? backend.displaySkin.danger : backend.displaySkin.textMuted
            }
            HoverHandler { id: closeHover }
            MouseArea {
                id: closePress
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton
                hoverEnabled: false
                cursorShape: Qt.PointingHandCursor
                onClicked: hdr.closeClicked()
            }
            MdToolTip {
                anchorItem: closeBtn
                interested: closeHover.hovered
                pressed: closePress.pressed
                text: hdr.closeLabel
            }
        }
    }
}
