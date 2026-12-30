// WiFi, advanced settings: country (regulatory domain) and power save; the USB network (development).
import QtQuick
import B6Ui

Item {
    readonly property Item paged: col         // Main.qml: shown in parts when it does not fit
    Component.onCompleted: { Wifi.readCountry(); Wifi.readPowerSave(); Wifi.readUsbNet() }

    Column {
        id: col
        width: parent.width
        NavRow {
            objectName: "country"
            label: qsTr("Country")
            value: (Wifi.country || "?") + (Wifi.countryAuto ? " " + qsTr("(auto)") : "")
            onClicked: win.push("Country", qsTr("WiFi country"))
        }
        Item { width: 1; height: 12 }
        Note { small: true; text: qsTr("Sets the channels and the transmit power that are allowed where you are.") }
        Item { width: 1; height: 28 }
        SwitchRow {
            objectName: "power-save"
            label: qsTr("Power save")
            checked: Wifi.powerSave
            onToggled: (on) => Wifi.setPowerSave(on)
        }
        Item { width: 1; height: 12 }
        Note {
            small: true
            text: qsTr("The radio sleeps between the access point's beacons and wakes up for waiting data. Incoming data can be delayed by up to a beacon interval (about 0.1 s). Switching power save on restarts WiFi when the running session was started without it.")
        }
        Item { width: 1; height: 28 }
        SwitchRow {
            objectName: "usb-net"
            label: qsTr("Network over USB")
            checked: Wifi.usbNet
            onToggled: (on) => Wifi.setUsbNet(on)
        }
        Item { width: 1; height: 12 }
        Note {
            small: true
            text: qsTr("For development: a network connection to a computer that runs the project's tool. Not needed for charging or for copying books.")
        }
    }
}
