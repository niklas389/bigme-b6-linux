// One Material Symbols glyph (Icons.qml code points); filled for "on" states.
import QtQuick

Text {
    property bool filled: false
    property int size: 48
    font.family: Sys.iconFamily
    font.pixelSize: size
    font.variableAxes: filled ? Style.iconAxesFilled : Style.iconAxes
    horizontalAlignment: Text.AlignHCenter
    verticalAlignment: Text.AlignVCenter
}
