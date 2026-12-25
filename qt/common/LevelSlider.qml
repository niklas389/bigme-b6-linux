// Slider 0..100 for the frontlight: icon button left (iconTapped), track, value right. The knob follows the
// finger with A2 updates; the value is applied on release (released(value)), rounded to `step`.
import QtQuick

Item {
    id: s
    property string icon
    property bool iconFilled: false
    property int value: 0
    property int step: 10
    property string valueText: value + "%"
    property int shown: dragging ? dragValue : value
    property bool dragging: false
    property int dragValue: 0
    signal iconTapped()
    signal released(int value)
    height: 100

    Item {
        id: ib
        width: 100
        height: 100
        Icon { anchors.centerIn: parent; text: s.icon; size: 56; filled: s.iconFilled }
        TapHandler { onTapped: s.iconTapped() }
    }
    Item {
        id: track
        anchors.left: ib.right
        anchors.leftMargin: 24
        anchors.right: val.left
        anchors.rightMargin: 24
        height: parent.height
        Rectangle { anchors.verticalCenter: parent.verticalCenter; width: parent.width; height: 4; color: "black" }
        Rectangle {
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width * s.shown / 100
            height: 14
            radius: 7
            color: "black"
        }
        Rectangle {
            x: parent.width * s.shown / 100 - width / 2
            anchors.verticalCenter: parent.verticalCenter
            width: 52
            height: 52
            radius: 26
            color: "white"
            border.width: 4
            border.color: "black"
        }
        MouseArea {
            anchors.fill: parent
            anchors.topMargin: -10
            anchors.bottomMargin: -10
            function at(x) { return Math.max(0, Math.min(100, Math.round(x * 100 / width / s.step) * s.step)) }
            onPressed: (m) => { s.dragging = true; s.dragValue = at(m.x); s.Window.window.b6Refresh = "a2" }
            onPositionChanged: (m) => { if (s.dragging) s.dragValue = at(m.x) }
            onReleased: (m) => {
                s.Window.window.b6Refresh = "ui"
                s.released(at(m.x))              // first: the owner takes the value over, then the knob
                s.dragging = false               // follows `value` again (else one frame at the old one)
            }
            onCanceled: { s.dragging = false; s.Window.window.b6Refresh = "ui" }
        }
    }
    Text {
        id: val
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        width: 110
        horizontalAlignment: Text.AlignRight
        text: s.dragging ? s.dragValue + "%" : s.valueText
        font.family: Style.font
        font.pixelSize: Style.small
    }
}
