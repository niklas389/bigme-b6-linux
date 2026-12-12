// Plain text block in a page (state, explanations, messages).
import QtQuick
import B6Ui

Text {
    property bool small: false
    x: Style.margin
    width: (parent ? parent.width : 1072) - 2 * Style.margin
    wrapMode: Text.Wrap
    font.family: Style.font
    font.pixelSize: small ? Style.small - 2 : Style.small
    color: small ? Style.gray : "black"
}
