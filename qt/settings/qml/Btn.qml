// Pill button: outlined; primary = black with white text; pressed inverted.
import QtQuick
import B6Ui

Rectangle {
    id: b
    property string text
    property bool primary: false
    property bool enabled: true
    signal clicked()
    width: Math.max(240, t.implicitWidth + 80)
    height: Style.pill
    radius: height / 2
    readonly property bool dark: (primary && !ma.pressed) || (!primary && ma.pressed)
    color: dark ? "black" : "white"
    border.width: Style.border; border.color: "black"
    opacity: enabled ? 1 : 0.4
    Text {
        id: t
        anchors.centerIn: parent
        text: b.text
        color: b.dark ? "white" : "black"
        font.family: Style.font; font.pixelSize: Style.small
    }
    MouseArea { id: ma; anchors.fill: parent; enabled: b.enabled; onClicked: b.clicked() }
}
