// Round toggle with a label below (quick menu, power menu): on = black disc with a white filled icon, off = ring.
// busy: switching (ring dashed look: label shows "…").
import QtQuick

Item {
    id: t
    property string icon
    property string label
    property bool on: false
    property bool busy: false
    signal clicked()
    width: 220
    height: Style.toggle + 64

    Rectangle {
        id: disc
        anchors.horizontalCenter: parent.horizontalCenter
        width: Style.toggle
        height: Style.toggle
        radius: width / 2
        color: t.on ? "black" : "white"
        border.width: Style.border
        border.color: "black"
        Icon {
            anchors.centerIn: parent
            text: t.icon
            size: Style.toggleIcon
            filled: t.on
            color: t.on ? "white" : "black"
        }
    }
    Text {
        anchors.top: disc.bottom
        anchors.topMargin: 12
        anchors.horizontalCenter: parent.horizontalCenter
        text: t.busy ? t.label + " …" : t.label
        font.family: Style.font
        font.pixelSize: Style.small
    }
    TapHandler { onTapped: t.clicked() }
}
