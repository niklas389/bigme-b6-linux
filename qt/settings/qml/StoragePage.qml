// Storage: what takes how much space on the reader (bar + list, counted by S.readStorage in a thread), and the SD card.
import QtQuick
import B6Ui

Column {
    id: st
    readonly property var d: S.storage
    readonly property var shades: ({ books: "black", koreader: "#606060", other: "#909090", system: "#c0c0c0" })
    Component.onCompleted: S.readStorage()
    Connections { target: win; function onShown() { S.readStorage() } }

    component Bar: Rectangle {
        x: Style.margin; width: st.width - 2 * Style.margin; height: 64
        color: "white"; border.width: Style.border; border.color: "black"
    }

    Heading { text: qsTr("Reader") }
    Note { text: st.d.text || "" }
    Item { width: 1; height: 20 }
    Bar {
        id: bar
        Row {
            x: Style.border; y: Style.border; height: parent.height - 2 * Style.border
            Repeater {
                model: st.d.parts || []
                Rectangle {
                    required property var modelData
                    height: parent.height
                    // the smallest part still shows as a line
                    width: modelData.bytes > 0 ? Math.max(3, Math.round(modelData.bytes / st.d.total * (bar.width - 2 * Style.border))) : 0
                    color: st.shades[modelData.key]
                }
            }
        }
    }
    Item { width: 1; height: 16 }
    Note { visible: !st.d.parts; text: qsTr("Counting …") }
    Repeater {
        model: st.d.parts || []
        Item {
            required property var modelData
            width: st.width; height: 76
            Rectangle {
                x: Style.margin; anchors.verticalCenter: parent.verticalCenter
                width: 36; height: 36; color: st.shades[modelData.key]; border.width: 2; border.color: "black"
            }
            Text {
                x: Style.margin + 60; anchors.verticalCenter: parent.verticalCenter
                text: modelData.name; font.family: Style.font; font.pixelSize: Style.small
            }
            Text {
                anchors.right: parent.right; anchors.rightMargin: Style.margin; anchors.verticalCenter: parent.verticalCenter
                text: modelData.text; font.family: Style.font; font.pixelSize: Style.small
            }
        }
    }
    Heading { text: qsTr("SD card") }
    Note { text: st.d.card ? st.d.card.text : qsTr("No card in the reader.") }
    Item { width: 1; height: 20 }
    Bar {
        id: cardBar
        visible: !!st.d.card
        Rectangle {
            x: Style.border; y: Style.border; height: parent.height - 2 * Style.border
            width: st.d.card ? Math.round(st.d.card.used / st.d.card.total * (cardBar.width - 2 * Style.border)) : 0
            color: "black"
        }
    }
}
