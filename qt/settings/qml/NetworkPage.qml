// One network: state, password (new secured network), Connect, Forget.
import QtQuick
import B6Ui

Item {
    id: p
    Component.onCompleted: Wifi.active = true
    Component.onDestruction: { Wifi.active = false; pw.text = "" }
    readonly property int index: {
        for (let i = 0; i < Wifi.networks.length; i++) if (Wifi.networks[i].ssid === win.top.arg.ssid) return i
        return -1
    }
    readonly property var n: index >= 0 ? Wifi.networks[index] : null
    readonly property bool saved: n !== null && n.id >= 0
    readonly property bool needPw: n !== null && !saved && (n.secure === 1 || n.secure === 2)
    Connections { target: Wifi; function onConnected() { pw.text = ""; win.pop() } }

    Column {
        width: parent.width
        spacing: 24
        Item { width: 1; height: 8 }
        Note {
            text: p.n === null ? qsTr("Not in range")
                  : [p.saved ? qsTr("Saved") : "", p.n.secure === 0 ? qsTr("open") : p.n.secure === 3 ? qsTr("unsupported security") : qsTr("secured"),
                     p.n.quality >= 0 ? qsTr("signal %1 %").arg(p.n.quality) : qsTr("not in range")].filter(s => s).join(" · ")
        }
        Note { visible: p.needPw; text: qsTr("Password") }
        Item {
            visible: p.needPw
            width: parent.width; height: 96
            Rectangle {
                x: Style.margin; width: parent.width - 2 * Style.margin - 200; height: 96
                border.width: Style.border; border.color: "black"; radius: 12
                TextInput {
                    id: pw
                    objectName: "password"
                    anchors.fill: parent; anchors.margins: 20
                    verticalAlignment: TextInput.AlignVCenter
                    echoMode: show.on ? TextInput.Normal : TextInput.Password
                    font.family: Style.font; font.pixelSize: Style.text
                    maximumLength: 63
                    inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                    onAccepted: p.connect()
                }
            }
            Btn {
                id: show
                property bool on: false
                anchors.right: parent.right; anchors.rightMargin: Style.margin
                anchors.verticalCenter: parent.verticalCenter
                width: 180; text: on ? qsTr("Hide") : qsTr("Show")
                onClicked: on = !on
            }
        }
        Row {
            x: Style.margin
            spacing: 24
            Btn {
                objectName: "connect"
                text: Wifi.connecting ? qsTr("Connecting …") : qsTr("Connect"); primary: true
                enabled: p.n !== null && !Wifi.connecting && p.n.secure !== 3 && !p.n.current
                onClicked: p.connect()
            }
            Btn { objectName: "forget"; visible: p.saved; text: qsTr("Forget"); onClicked: { Wifi.forget(p.index); win.pop() } }
        }
        Note { text: Wifi.message }
    }
    function connect() {
        if (Wifi.connectTo(index, pw.text)) pw.focus = false
    }
    Keyboard {
        visible: p.needPw && pw.activeFocus
        anchors.bottom: parent.bottom
        width: parent.width
        target: pw
    }
}
