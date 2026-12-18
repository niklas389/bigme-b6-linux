// One fact: label (gray, left column), value. Info page, network details.
import QtQuick
import B6Ui

Item {
    id: r
    property string label
    property string value
    property int labelWidth: 300
    width: parent ? parent.width : 0
    height: 72
    Text {
        x: Style.margin; anchors.verticalCenter: parent.verticalCenter
        width: r.labelWidth; elide: Text.ElideRight
        text: r.label; font.family: Style.font; font.pixelSize: Style.small; color: Style.gray
    }
    Text {
        x: Style.margin + r.labelWidth + 20; anchors.verticalCenter: parent.verticalCenter
        width: parent.width - x - Style.margin; elide: Text.ElideRight
        text: r.value; font.family: Style.font; font.pixelSize: Style.small
    }
}
