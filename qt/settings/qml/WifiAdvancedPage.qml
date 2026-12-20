// WiFi, advanced settings: country (regulatory domain) and power save.
import QtQuick
import B6Ui

Item {
    Component.onCompleted: { Wifi.readCountry(); Wifi.readPowerSave() }

    Column {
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
            sub: qsTr("Experimental")
            checked: Wifi.powerSave
            onToggled: (on) => Wifi.setPowerSave(on)
        }
        Item { width: 1; height: 12 }
        Note {
            small: true
            text: qsTr("The radio sleeps between the access point's beacons. With this firmware incoming data stalls for seconds in about half of the WiFi sessions; switching WiFi off and on starts a new one. Switching power save on restarts WiFi.")
        }
    }
}
