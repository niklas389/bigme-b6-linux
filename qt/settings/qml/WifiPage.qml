// WiFi: on/off, state, Scan, networks (paged), country.
import QtQuick
import B6Ui

Item {
    Component.onCompleted: { Wifi.active = true; Wifi.readCountry() }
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
        Note { text: Wifi.state + (Wifi.message && !Wifi.connecting ? "\n" + Wifi.message : "") }
        Item { width: 1; height: 16 }
        Item {
            width: parent.width; height: Style.pill + 24
            Btn {
                x: Style.margin
                objectName: "scan"
                text: Wifi.scanning ? qsTr("Scanning …") : qsTr("Scan")
                enabled: Wifi.up && !Wifi.scanning
                onClicked: Wifi.scan()
            }
            Btn {
                anchors.right: parent.right; anchors.rightMargin: Style.margin
                objectName: "country"
                text: qsTr("Country: %1").arg(Wifi.country || "?") + (Wifi.countryAuto ? " " + qsTr("(auto)") : "")
                onClicked: win.push("Country", qsTr("WiFi country"))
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
