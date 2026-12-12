import QtQuick

// App tile: icon (own PNG, else the app's Material symbol) above the title, black on white, large target.
// dimmed: hidden app shown while "Show or hide apps" is on.
Rectangle {
    id: tile
    property string label
    property var entry: ({})          // app entry: id, hasIcon, iconRev
    property bool inverted: false
    property bool dimmed: false
    property int fontSize: 34
    property int borderWidth: 3
    signal clicked()
    signal pressAndHold()

    readonly property bool showIcon: entry && entry.hasIcon === true && height >= 110
    readonly property bool showSymbol: !showIcon && entry && entry.symbol !== undefined && entry.symbol !== "" && height >= 110
    color: inverted ? "black" : "white"
    border.color: dimmed ? "#999999" : "black"
    border.width: borderWidth
    radius: 12

    Image {
        id: icon
        visible: tile.showIcon && status === Image.Ready
        anchors { horizontalCenter: parent.horizontalCenter; top: parent.top; topMargin: 12 }
        readonly property int side: Math.max(0, Math.min(tile.width - 24, tile.height - label.font.pixelSize * 1.4 - 36))
        width: side; height: side
        sourceSize: Qt.size(side, side)
        fillMode: Image.PreserveAspectFit
        smooth: true
        opacity: tile.dimmed ? 0.4 : 1
        source: tile.showIcon && side > 0
                ? "image://icons/" + tile.entry.id + (ma.pressed || tile.inverted ? "/pressed" : "/normal") + "?" + tile.entry.iconRev
                : ""
    }
    Text {                                     // Material Symbols glyph (the app file's symbol=, hex code point)
        id: symbol
        visible: tile.showSymbol
        anchors { horizontalCenter: parent.horizontalCenter; top: parent.top; topMargin: 12 }
        readonly property int side: Math.max(0, Math.min(tile.width - 24, tile.height - label.font.pixelSize * 1.4 - 36))
        width: side; height: side
        horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
        text: tile.showSymbol ? String.fromCodePoint(parseInt(tile.entry.symbol, 16)) : ""
        font.family: iconFamily
        font.pixelSize: Math.round(side * 0.8)
        font.variableAxes: { "FILL": ma.pressed || tile.inverted ? 1 : 0, "wght": 400, "GRAD": 0, "opsz": 48 }
        color: tile.inverted ? "white" : (tile.dimmed ? "#888888" : "black")
    }
    Text {
        id: label
        anchors {
            left: parent.left; right: parent.right; margins: 12
            top: icon.visible ? icon.bottom : symbol.visible ? symbol.bottom : parent.top
            bottom: parent.bottom
            topMargin: icon.visible || symbol.visible ? 4 : 12; bottomMargin: icon.visible || symbol.visible ? 8 : 12
        }
        text: tile.label
        color: tile.inverted ? "white" : (tile.dimmed ? "#888888" : "black")
        font.pixelSize: icon.visible || symbol.visible ? Math.round(tile.fontSize * 0.75) : tile.fontSize
        font.bold: true
        font.strikeout: tile.dimmed
        wrapMode: Text.Wrap
        elide: Text.ElideRight
        maximumLineCount: icon.visible || symbol.visible ? 1 : 2
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: icon.visible || symbol.visible ? Text.AlignTop : Text.AlignVCenter
    }
    MouseArea {
        id: ma
        anchors.fill: parent
        pressAndHoldInterval: 700
        onClicked: tile.clicked()
        onPressAndHold: tile.pressAndHold()
    }
}
