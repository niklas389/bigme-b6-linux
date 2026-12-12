// A row that opens a page or a choice: icon (optional), label, value (gray, right), chevron.
import QtQuick
import B6Ui

Item {
    id: r
    property string icon
    property string label
    property string value
    property bool chevron: true
    property bool enabled: true
    signal clicked()
    width: parent ? parent.width : 0
    height: 112
    opacity: enabled ? 1 : 0.4

    Rectangle { anchors.fill: parent; color: ma.pressed && r.enabled ? "black" : "white" }
    Icon {
        id: ic
        visible: r.icon !== ""
        x: Style.margin; anchors.verticalCenter: parent.verticalCenter
        width: 56; text: r.icon; size: 52
        color: ma.pressed && r.enabled ? "white" : "black"
    }
    Text {
        id: lb
        x: r.icon !== "" ? Style.margin + 84 : Style.margin
        anchors.verticalCenter: parent.verticalCenter
        width: Math.min(implicitWidth, parent.width - x - (vl.text ? vl.implicitWidth + 40 : 0) - 120)
        elide: Text.ElideRight
        text: r.label
        font.family: Style.font; font.pixelSize: Style.text
        color: ma.pressed && r.enabled ? "white" : "black"
    }
    Text {
        id: vl
        anchors.right: chev.visible ? chev.left : parent.right
        anchors.rightMargin: chev.visible ? 8 : Style.margin
        anchors.verticalCenter: parent.verticalCenter
        width: Math.min(implicitWidth, parent.width - lb.x - lb.implicitWidth - 120)
        horizontalAlignment: Text.AlignRight
        elide: Text.ElideRight
        text: r.value
        font.family: Style.font; font.pixelSize: Style.small
        color: ma.pressed && r.enabled ? "white" : Style.gray
    }
    Icon {
        id: chev
        visible: r.chevron
        anchors.right: parent.right; anchors.rightMargin: Style.margin - 12
        anchors.verticalCenter: parent.verticalCenter
        text: Icons.chevronRight; size: 52
        color: ma.pressed && r.enabled ? "white" : "black"
    }
    Rectangle { anchors.bottom: parent.bottom; x: Style.margin; width: parent.width - 2 * Style.margin; height: Style.line; color: "black" }
    MouseArea { id: ma; anchors.fill: parent; enabled: r.enabled; onClicked: r.clicked() }
}
