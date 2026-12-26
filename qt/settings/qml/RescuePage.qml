// Home screen of the rescue system (docs/debian.md "Rescue system"): why the reader is here and the ways out.
import QtQuick
import B6Ui

Column {
    id: r
    Component.onCompleted: { S.rescueCheck(); Wifi.update() }
    Connections { target: win; function onShown() { S.rescueCheck(); Wifi.update() } }

    // the page is up before the helper and WiFi are: asked again until they are there (a redraw only for a change)
    Timer {
        property int n: 0
        interval: 2000; repeat: true
        running: n < 60 && (S.rescueState === "" || !(Wifi.networks.length && Wifi.networks[0].current))
        onTriggered: { n++; if (S.rescueState === "") S.rescueCheck(); Wifi.update() }
    }

    Item { width: 1; height: 28 }
    Note {
        objectName: "rescue-why"
        text: S.rescueWhy === "failed" ? qsTr("The normal system did not start twice in a row, so the reader started this small rescue system.")
              : S.rescueWhy === "requested" ? qsTr("This is the small rescue system of the reader. It was started on request.")
              : S.rescueWhy === "broken" ? qsTr("The normal system is damaged and cannot start. A factory reset installs it again.")
              : qsTr("This is the small rescue system of the reader.")
    }
    Item { width: 1; height: 12 }
    Note {
        small: true
        text: S.rescueState === "broken" ? qsTr("The factory reset erases your books and settings. To save them first, connect the reader to a computer and ask for help.")
              : S.rescueState === "" ? qsTr("Checking the normal system …")
              : qsTr("Your books and settings are still there. They are not shown here.")
    }
    Item { width: 1; height: 40 }
    Rectangle { x: Style.margin; width: parent.width - 2 * Style.margin; height: Style.line; color: "black" }
    NavRow {
        objectName: "rescue-start"
        icon: Icons.restart; label: qsTr("Start normal system"); chevron: false
        value: S.rescueState === "starting" ? qsTr("Restarting …") : S.rescueState === "broken" ? qsTr("Not possible") : ""
        enabled: S.rescueState === "ok"
        onClicked: S.rescueStart()
    }
    NavRow {
        objectName: "rescue-wifi"
        icon: Icons.wifi; label: qsTr("WiFi")
        value: Wifi.on ? (Wifi.networks.length && Wifi.networks[0].current ? Wifi.networks[0].name : qsTr("On")) : qsTr("Off")
        onClicked: win.push("Wifi", qsTr("WiFi"))
    }
    NavRow {
        objectName: "rescue-factory"
        icon: Icons.reset; label: qsTr("Factory reset")
        onClicked: win.push("Factory", qsTr("Factory reset"))
    }
    NavRow {
        objectName: "rescue-off"
        icon: Icons.powerOff; label: qsTr("Switch off"); chevron: false
        onClicked: S.switchOff()
    }
}
