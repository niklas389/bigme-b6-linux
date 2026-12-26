import QtQuick
import B6Ui

Column {
    Component.onCompleted: { Wifi.update(); Bt.update(); S.readTime() }
    Connections { target: win; function onShown() { Wifi.update(); Bt.update(); S.readTime() } }

    NavRow {
        objectName: "top-wifi"
        icon: Icons.wifi; label: qsTr("WiFi")
        value: Wifi.on ? (Wifi.networks.length && Wifi.networks[0].current ? Wifi.networks[0].name : qsTr("On")) : qsTr("Off")
        onClicked: win.push("Wifi", qsTr("WiFi"))
    }
    NavRow {
        objectName: "top-bluetooth"
        icon: Icons.bluetooth; label: qsTr("Bluetooth"); value: Bt.on ? qsTr("On") : qsTr("Off")
        onClicked: win.push("Bluetooth", qsTr("Bluetooth"))
    }
    NavRow { objectName: "top-display"; icon: Icons.brightness; label: qsTr("Display and light"); onClicked: win.push("Display", qsTr("Display and light")) }
    NavRow { objectName: "top-power"; icon: Icons.powerOff; label: qsTr("Sleep and power"); onClicked: win.push("Power", qsTr("Sleep and power")) }
    NavRow { objectName: "top-keys"; icon: Icons.keyboard; label: qsTr("Soft keys"); onClicked: win.push("Keys", qsTr("Soft keys")) }
    NavRow {
        objectName: "top-time"
        icon: Icons.schedule; label: qsTr("Date and time"); value: S.time.zone || ""
        onClicked: win.push("Time", qsTr("Date and time"))
    }
    NavRow {
        objectName: "top-language"
        icon: Icons.language; label: qsTr("Language"); value: S.language() === "de" ? "Deutsch" : "English"
        onClicked: win.push("Language", qsTr("Language"))
    }
    NavRow {
        objectName: "top-update"
        icon: Icons.systemUpdate; label: qsTr("System updates")
        value: S.updateState === "available" ? qsTr("%n available", "", S.updateCount)
               : S.updateState === "uptodate" ? qsTr("Up to date") : S.updateBusy ? qsTr("Working …") : ""
        onClicked: win.push("Update", qsTr("System updates"))
    }
    NavRow { objectName: "top-storage"; icon: Icons.storage; label: qsTr("Storage"); onClicked: win.push("Storage", qsTr("Storage")) }
    NavRow { objectName: "top-info"; icon: Icons.info; label: qsTr("Info"); onClicked: win.push("Info", qsTr("Info")) }
    NavRow { objectName: "top-factory"; icon: Icons.reset; label: qsTr("Factory reset"); onClicked: win.push("Factory", qsTr("Factory reset")) }
}
