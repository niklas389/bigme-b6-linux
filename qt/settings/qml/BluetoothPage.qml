// Bluetooth: on/off, paired devices, then the devices found by a search (paged). Header action: search.
import QtQuick
import B6Ui

Item {
    readonly property var actions: [{ name: "search", icon: Icons.refresh }]
    function actionEnabled(name) { return Bt.ready && !Bt.searching && Bt.working === "" }
    function action(name) { Bt.search() }
    Component.onCompleted: Bt.enter()
    Component.onDestruction: Bt.leave()
    Connections { target: win; function onShown() { Bt.update() } }

    Column {
        id: head
        width: parent.width
        SwitchRow {
            objectName: "bt-switch"
            label: qsTr("Bluetooth"); checked: Bt.busy ? !Bt.on : Bt.on; busy: Bt.busy
            onToggled: (on) => Bt.setOn(on)
        }
        Item { width: 1; height: 16 }
        Note {
            text: Bt.message !== "" ? Bt.message
                  : !Bt.on && !Bt.busy ? qsTr("Bluetooth is off.")
                  : !Bt.ready ? qsTr("One moment …")
                  : qsTr("To add a device, switch it to pairing mode and tap it in the list.")
        }
        Item {
            width: parent.width; height: 88
            Text {
                x: Style.margin; anchors.bottom: parent.bottom; anchors.bottomMargin: 12
                text: qsTr("Devices")
                font.family: Style.font; font.pixelSize: Style.small; font.bold: true
            }
            Text {
                visible: Bt.searching
                anchors.right: parent.right; anchors.rightMargin: Style.margin
                anchors.bottom: parent.bottom; anchors.bottomMargin: 12
                text: qsTr("Searching …")
                font.family: Style.font; font.pixelSize: Style.small; color: Style.gray
            }
        }
        Rectangle { width: parent.width; height: Style.line; color: "black" }
    }
    PagedList {
        anchors.top: head.bottom; anchors.bottom: parent.bottom
        width: parent.width
        model: Bt.devices
        delegate: Component {
            NavRow {
                readonly property var d: parent.rowData
                objectName: "bt-" + d.name
                icon: Icons.bluetoothDevice(d.type)
                label: d.name
                value: d.connected ? (d.battery >= 0 ? qsTr("connected · %1 %").arg(d.battery) : qsTr("connected"))
                       : d.paired ? qsTr("paired") : ""
                onClicked: win.push("BluetoothDevice", d.name, { path: d.path })
            }
        }
    }
}
