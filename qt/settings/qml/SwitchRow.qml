// A row with an on/off switch: label (and a smaller second line), switch right. Tapping anywhere toggles.
import QtQuick
import B6Ui

Item {
    id: r
    property string label
    property string sub
    property bool checked: false
    property bool busy: false
    signal toggled(bool on)
    width: parent ? parent.width : 0
    height: sub ? 136 : 112

    Column {
        x: Style.margin
        anchors.verticalCenter: parent.verticalCenter
        width: parent.width - 2 * Style.margin - 150
        spacing: 4
        Text { width: parent.width; wrapMode: Text.Wrap; text: r.label; font.family: Style.font; font.pixelSize: Style.text }
        Text {
            visible: r.sub !== ""
            width: parent.width; wrapMode: Text.Wrap
            text: r.sub; font.family: Style.font; font.pixelSize: Style.small - 4; color: Style.gray
        }
    }
    Rectangle {                                   // switch: on = black track, knob right
        anchors.right: parent.right; anchors.rightMargin: Style.margin
        anchors.verticalCenter: parent.verticalCenter
        width: 120; height: 64; radius: 32
        color: r.checked ? "black" : "white"
        border.width: Style.border; border.color: "black"
        Rectangle {
            x: r.checked ? parent.width - width - 8 : 8
            anchors.verticalCenter: parent.verticalCenter
            width: 48; height: 48; radius: 24
            color: r.checked ? "white" : "black"
        }
        Text {
            visible: r.busy
            anchors.right: parent.left; anchors.rightMargin: 12; anchors.verticalCenter: parent.verticalCenter
            text: "…"; font.family: Style.font; font.pixelSize: Style.text
        }
    }
    Rectangle { anchors.bottom: parent.bottom; x: Style.margin; width: parent.width - 2 * Style.margin; height: Style.line; color: "black" }
    MouseArea { anchors.fill: parent; onClicked: r.toggled(!r.checked) }
}
