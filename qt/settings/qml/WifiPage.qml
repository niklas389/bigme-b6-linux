// WiFi: on/off, state, networks (paged). Header actions: scan (refresh icon), advanced settings (three dots).
import QtQuick
import B6Ui

Item {
    readonly property var actions: [{ name: "scan", icon: Icons.refresh }, { name: "more", icon: Icons.more }]
    function actionEnabled(name) { return name === "scan" ? Wifi.up && !Wifi.scanning : true }
    function action(name) {
        if (name === "scan") Wifi.scan()
        else win.push("WifiAdvanced", qsTr("Advanced settings"))
    }
    Component.onCompleted: Wifi.active = true
    Component.onDestruction: Wifi.active = false
    Connections { target: win; function onShown() { Wifi.update() } }

    Column {
        id: head
        width: parent.width
        SwitchRow {
            objectName: "wifi-switch"
            label: qsTr("WiFi"); checked: Wifi.busy ? !Wifi.on : Wifi.on; busy: Wifi.busy
            onToggled: (on) => Wifi.setOn(on)
        }
        Item { width: 1; height: 16 }
        Row {
            objectName: "wifi-fault"
            visible: Wifi.fault
            x: Style.margin; spacing: 20
            Text {
                text: Icons.wifiFault
                font.family: Style.iconFont; font.pixelSize: 56; font.variableAxes: Style.iconAxes
            }
            Note {
                x: 0; width: head.width - 2 * Style.margin - 76
                text: qsTr("The WiFi chip does not respond. Restart the reader (hold the power key): until then there is no WiFi, and the reader uses about three times as much battery while asleep.")
            }
        }
        Item { width: 1; height: Wifi.fault ? 16 : 0 }
        Note { text: Wifi.state + (Wifi.message && !Wifi.connecting ? "\n" + Wifi.message : "") }
        Item {
            width: parent.width; height: 88
            Text {
                x: Style.margin; anchors.bottom: parent.bottom; anchors.bottomMargin: 12
                text: qsTr("Networks")
                font.family: Style.font; font.pixelSize: Style.small; font.bold: true
            }
            Text {
                visible: Wifi.scanning
                anchors.right: parent.right; anchors.rightMargin: Style.margin
                anchors.bottom: parent.bottom; anchors.bottomMargin: 12
                text: qsTr("Scanning …")
                font.family: Style.font; font.pixelSize: Style.small; color: Style.gray
            }
        }
        Rectangle { width: parent.width; height: Style.line; color: "black" }
    }
    PagedList {
        anchors.top: head.bottom; anchors.bottom: parent.bottom
        width: parent.width
        model: Wifi.networks
        delegate: Component {
            NavRow {
                readonly property var n: parent.rowData
                objectName: "net-" + n.name
                icon: Icons.wifiBars[n.quality < 0 ? 0 : n.quality >= 80 ? 4 : n.quality >= 60 ? 3 : n.quality >= 40 ? 2 : n.quality >= 20 ? 1 : 0]
                label: n.name
                value: n.current ? qsTr("connected") : n.secure === 3 ? qsTr("unsupported") : n.id >= 0 ? qsTr("saved")
                       : n.secure === 0 ? qsTr("open") : ""
                onClicked: win.push("Network", n.name, { ssid: n.ssid })
            }
        }
    }
}
