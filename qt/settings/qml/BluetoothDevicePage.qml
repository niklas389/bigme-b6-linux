// One Bluetooth device: state, pair (with a code when the device wants one), connect, disconnect, remove, facts.
import QtQuick
import B6Ui

Item {
    id: p
    readonly property Item paged: col         // Main.qml: shown in parts when it does not fit
    Component.onCompleted: Bt.enter()
    Component.onDestruction: Bt.leave()
    readonly property string path: win.top.arg && win.top.arg.path ? win.top.arg.path : ""   // null while popped
    readonly property var d: {
        for (let i = 0; i < Bt.devices.length; i++) if (Bt.devices[i].path === path) return Bt.devices[i]
        return null
    }
    property string layout: S.keyboardLayout()
    readonly property bool working: Bt.working !== "" && Bt.working === path
    Connections { target: Bt; function onRemoved(path) { if (path === p.path) win.pop() } }

    Column {
        id: col
        width: parent.width
        spacing: 24
        Item { width: 1; height: 8 }
        Note {
            text: p.d === null ? qsTr("Not found any more. Go back and search again.")
                  : p.working ? (Bt.pairing ? qsTr("Pairing …") : qsTr("Connecting …"))
                  : p.d.connected ? qsTr("Connected") : p.d.paired ? qsTr("Paired, not connected") : qsTr("Not paired")
        }
        Note {
            visible: p.working && Bt.code !== ""
            text: Bt.codeKind === "confirm" ? qsTr("Does the device show the same code?")
                                            : qsTr("Type this code on the device, then press Enter:")
        }
        Text {
            objectName: "code"
            visible: p.working && Bt.code !== ""
            x: Style.margin; text: Bt.code
            font.family: Style.font; font.pixelSize: 88; font.bold: true; font.letterSpacing: 12
        }
        Row {
            x: Style.margin
            spacing: 24
            Btn {
                objectName: "bt-yes"
                visible: p.working && Bt.codeKind === "confirm"
                text: qsTr("Yes"); primary: true; onClicked: Bt.confirm(true)
            }
            Btn {
                objectName: "bt-no"
                visible: p.working && Bt.codeKind === "confirm"
                text: qsTr("No"); onClicked: Bt.confirm(false)
            }
            Btn {
                objectName: "bt-cancel"
                visible: p.working && Bt.pairing && Bt.codeKind !== "confirm"
                text: qsTr("Cancel"); onClicked: Bt.cancel()
            }
            Btn {
                objectName: "bt-pair"
                visible: p.d !== null && !p.d.paired && !p.working
                enabled: Bt.ready && Bt.working === ""
                text: qsTr("Pair"); primary: true; onClicked: Bt.pair(p.path)
            }
            Btn {
                objectName: "bt-connect"
                visible: p.d !== null && p.d.paired && !p.working
                enabled: Bt.ready && Bt.working === ""
                text: p.d !== null && p.d.connected ? qsTr("Disconnect") : qsTr("Connect"); primary: true
                onClicked: p.d.connected ? Bt.disconnectFrom(p.path) : Bt.connectTo(p.path)
            }
            Btn {
                objectName: "bt-remove"
                visible: p.d !== null && p.d.paired && !p.working
                text: qsTr("Remove"); onClicked: Bt.remove(p.path)
            }
        }
        Note { visible: text !== ""; text: Bt.message }
        Item {
            visible: p.d !== null && p.d.paired && p.d.type === "input-keyboard" && p.layout !== ""
            width: parent.width; height: Style.pill
            Text {
                x: Style.margin; anchors.verticalCenter: parent.verticalCenter
                text: qsTr("Key layout"); font.family: Style.font; font.pixelSize: Style.small
            }
            Pills {
                anchors.right: parent.right; anchors.rightMargin: Style.margin
                pillWidth: 310
                model: [[qsTr("US (QWERTY)"), "us"], [qsTr("German (QWERTZ)"), "de"]]
                current: p.layout
                onPicked: (v) => { S.setKeyboardLayout(v); p.layout = S.keyboardLayout() }
            }
        }
        Column {
            width: parent.width
            visible: p.d !== null
            Rectangle { width: parent.width; height: Style.line; color: "black" }
            Item { width: 1; height: 12 }
            InfoRow { height: 64; label: qsTr("Type"); value: p.d ? p.typeText(p.d.type) : "" }
            InfoRow { height: 64; visible: p.d !== null && p.d.battery >= 0; label: qsTr("Battery"); value: p.d ? p.d.battery + " %" : "" }
            InfoRow { height: 64; label: qsTr("Address"); value: p.d ? p.d.address : "" }
        }
    }
    function typeText(t) {
        if (t === "input-keyboard") return qsTr("Keyboard")
        if (t === "input-mouse" || t === "input-tablet") return qsTr("Mouse or pen")
        if (t === "input-gaming") return qsTr("Game controller")
        if (t.startsWith("audio")) return qsTr("Audio")
        if (t === "phone") return qsTr("Phone")
        if (t === "computer") return qsTr("Computer")
        return qsTr("Other")
    }
}
