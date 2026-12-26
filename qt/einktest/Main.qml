// Q1 panel test: two tap targets (left: toggles black/white with the window's default refresh class; right: same
// with a full GC16 refresh requested), last key shown, Back quits, sleep screen while b6Sleeping. No animations.
import QtQuick
import QtQuick.Window

Window {
    id: win
    visible: true
    width: 1072
    height: 1384
    color: "white"
    title: "Qt test"

    property string b6Role: "app"
    property string b6Name: "einktest"
    property bool b6SleepAware: true
    property string b6RefreshNext: ""
    property bool b6Sleeping: false
    property bool b6Visible: true
    property int taps: 0
    property int fulls: 0
    property string lastKey: "-"

    onB6SleepingChanged: console.log("sleeping", b6Sleeping)

    Item {
        anchors.fill: parent
        focus: true
        Keys.onPressed: (e) => {
            win.lastKey = e.key === Qt.Key_Back ? "Back" : e.key === Qt.Key_Menu ? "Menu"
                        : e.key === Qt.Key_PageDown ? "Next" : e.key === Qt.Key_PageUp ? "Prev"
                        : "code " + e.nativeScanCode
            if (e.text !== "") win.lastKey = "text " + e.text
            console.log("key", win.lastKey)
            if (e.modifiers) console.log("mods", e.modifiers, "key", e.key)
            if (e.key === Qt.Key_Back) Qt.quit()
            e.accepted = true
        }
    }

    Rectangle {
        x: 96; y: 96; width: 400; height: 300
        color: win.taps % 2 ? "black" : "white"
        border.width: 6; border.color: "black"
        Text {
            anchors.centerIn: parent
            text: "Tap " + win.taps
            font.pixelSize: 56
            color: win.taps % 2 ? "white" : "black"
        }
        TapHandler { onTapped: { win.taps++; console.log("tap", win.taps) } }
    }
    Rectangle {
        x: 576; y: 96; width: 400; height: 300
        color: win.fulls % 2 ? "black" : "white"
        border.width: 6; border.color: "black"
        Text {
            anchors.centerIn: parent
            text: "Full " + win.fulls
            font.pixelSize: 56
            color: win.fulls % 2 ? "white" : "black"
        }
        TapHandler { onTapped: { win.b6RefreshNext = "full"; win.fulls++; console.log("full", win.fulls) } }
    }
    Column {
        x: 96; y: 480; spacing: 24
        Text { text: "Last key: " + win.lastKey; font.pixelSize: 48 }
        Text { text: "Back quits. Gray steps:"; font.pixelSize: 40 }
        Row {
            Repeater {
                model: 8
                Rectangle { width: 110; height: 110; color: Qt.rgba(index / 7, index / 7, index / 7, 1) }
            }
        }
    }
    Rectangle {
        anchors.fill: parent
        visible: win.b6Sleeping
        color: "white"
        Text { anchors.centerIn: parent; text: "Sleeping"; font.pixelSize: 96 }
    }
}
