// Section heading in a page.
import QtQuick
import B6Ui

Item {
    property string text
    width: parent ? parent.width : 0
    height: 88
    Text {
        x: Style.margin; anchors.bottom: parent.bottom; anchors.bottomMargin: 12
        text: parent.text
        font.family: Style.font; font.pixelSize: Style.small; font.bold: true
    }
}
