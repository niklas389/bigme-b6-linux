// Row of choice pills; model: [[label, value], ...]; current = the selected value.
import QtQuick

Row {
    id: r
    property var model: []
    property string current
    property int pillWidth: 180
    signal picked(string value)
    spacing: 12

    Repeater {
        model: r.model
        Rectangle {
            required property var modelData
            readonly property bool sel: modelData[1] === r.current
            objectName: "pill-" + modelData[1]
            width: r.pillWidth
            height: Style.pill
            radius: height / 2
            color: sel ? "black" : "white"
            border.width: Style.border
            border.color: "black"
            Text {
                anchors.centerIn: parent
                text: modelData[0]
                color: parent.sel ? "white" : "black"
                font.family: Style.font
                font.pixelSize: Style.small
            }
            TapHandler { onTapped: r.picked(modelData[1]) }
        }
    }
}
