// Date and time: now, time zone, network time (systemd-timesyncd), set by hand, 12/24 h.
import QtQuick
import B6Ui

Column {
    id: t
    readonly property var tm: S.time
    property date now: new Date()
    Component.onCompleted: S.readTime()
    Connections { target: win; function onShown() { S.readTime(); t.now = new Date() } }
    Timer { interval: 30000; running: true; repeat: true; onTriggered: { t.now = new Date(); S.readTime() } }

    Item { width: 1; height: 16 }
    Note {
        font.pixelSize: Style.text
        text: t.now.toLocaleDateString(Qt.locale(), "dddd, d MMMM yyyy") + ", " +
              Qt.formatTime(t.now, t.tm.format === 12 ? "h:mm AP" : "HH:mm")
    }
    Item { width: 1; height: 16 }
    NavRow {
        objectName: "zone"
        label: qsTr("Time zone"); value: t.tm.zone || "?"
        onClicked: win.push("Zone", qsTr("Time zone"), { region: "" })
    }
    SwitchRow {
        objectName: "ntp"
        label: qsTr("Network time")
        sub: !t.tm.ntp ? qsTr("Off: the clock is set by hand")
             : (t.tm.synced ? qsTr("Synchronized") : qsTr("Not synchronized yet")) +
               (t.tm.lastSync ? " · " + qsTr("last %1 ago").arg(t.tm.lastSync) : "")
        checked: t.tm.ntp === true
        onToggled: (on) => S.setNtp(on)
    }
    NavRow {
        objectName: "sync"
        label: qsTr("Sync now"); chevron: false; enabled: t.tm.ntp === true
        onClicked: S.syncNow()
    }
    NavRow {
        objectName: "setclock"
        label: qsTr("Set date and time"); value: t.tm.ntp ? qsTr("turns network time off") : ""
        onClicked: win.push("Clock", qsTr("Set date and time"))
    }
    Heading { text: qsTr("Clock format") }
    Pills {
        x: Style.margin
        model: [[qsTr("24 hours"), "24"], [qsTr("12 hours"), "12"]]
        pillWidth: 260
        current: String(t.tm.format)
        onPicked: (v) => S.setClockFormat(parseInt(v))
    }
}
