// Q0 smoke test: B6 panel size, black text on white, a black bar (no animations: e-ink).
import QtQuick
import QtQuick.Window

Window {
    width: 1072
    height: 1448
    visible: true
    color: "white"
    title: "b6-qt-hello"

    Rectangle {
        width: parent.width
        height: 64
        color: "black"
    }
    Text {
        anchors.centerIn: parent
        text: "B6 Qt"
        font.pixelSize: 96
        color: "black"
    }
}
