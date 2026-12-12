// The actions for one soft key in groups System, Apps, KOReader (pills); a choice is stored and the page goes back.
import QtQuick
import B6Ui
import "Actions.js" as A

Column {
    id: c
    readonly property var arg: win.top.arg
    readonly property var groups: [[qsTr("System"), A.system()],
                                   [qsTr("Apps"), S.apps().map(n => [n, "app:" + n])],
                                   [qsTr("KOReader"), A.koreader()]]
    readonly property int pw: (width - 2 * Style.margin - 24) / 3
    Repeater {
        model: c.groups
        Column {
            required property var modelData
            width: c.width
            Heading { text: modelData[0] }
            Flow {
                x: Style.margin; width: c.width - 2 * Style.margin
                spacing: 12
                Repeater {
                    model: modelData[1]
                    Rectangle {
                        required property var modelData
                        readonly property bool sel: modelData[1] === c.arg.current
                        objectName: "action-" + modelData[1]
                        width: c.pw; height: Style.pill; radius: height / 2
                        color: sel ? "black" : "white"
                        border.width: Style.border; border.color: "black"
                        Text {
                            anchors.centerIn: parent; width: parent.width - 24
                            horizontalAlignment: Text.AlignHCenter; elide: Text.ElideRight
                            text: modelData[0]; color: parent.sel ? "white" : "black"
                            font.family: Style.font; font.pixelSize: Style.small
                        }
                        MouseArea { anchors.fill: parent; onClicked: { S.setKey(c.arg.key, modelData[1]); win.pop() } }
                    }
                }
            }
        }
    }
}
