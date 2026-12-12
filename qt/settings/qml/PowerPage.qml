// Sleep and power: battery, use per hour, last charge, 24 h graph, auto sleep, USB and cover options.
import QtQuick
import B6Ui

Column {
    id: pg
    readonly property var p: S.power
    property var pts: S.series()
    Component.onCompleted: S.readPower()
    Timer { interval: 60000; running: true; repeat: true; onTriggered: { S.readPower(); pg.pts = S.series() } }
    Connections { target: win; function onShown() { S.readPower(); pg.pts = S.series() } }

    Item { width: 1; height: 16 }
    Note {
        font.pixelSize: Style.text
        text: qsTr("Battery: %1 %").arg(pg.p.battery) + (pg.p.status ? " (" + pg.p.status + ")" : "")
    }
    Note {
        text: (pg.p.awake >= 0 ? qsTr("Awake: %1 % per hour").arg(Number(pg.p.awake).toFixed(1)) : qsTr("Awake: not enough data yet")) + "\n" +
              (pg.p.asleep >= 0 ? qsTr("Asleep: %1 % per hour").arg(Number(pg.p.asleep).toFixed(1)) : qsTr("Asleep: not enough data yet")) + "\n" +
              (pg.p.charging ? qsTr("On the charger") : pg.p.lastCharge ? qsTr("Last charged %1 ago").arg(pg.p.lastCharge)
                                                                       : qsTr("Last charge: not in the history yet"))
    }
    Item { width: 1; height: 16 }
    Canvas {                                       // last 24 h, battery % (10 min steps); drawn once per minute
        id: graph
        x: Style.margin; width: parent.width - 2 * Style.margin; height: 220
        property var pts: pg.pts
        onPtsChanged: requestPaint()
        onPaint: {
            const c = getContext("2d")
            c.reset()
            c.fillStyle = "white"; c.fillRect(0, 0, width, height)
            c.strokeStyle = "black"; c.lineWidth = 2
            c.strokeRect(1, 1, width - 2, height - 2)
            c.fillStyle = "black"; c.font = "24px sans-serif"
            c.fillText("100", 8, 26); c.fillText("0", 8, height - 10)
            c.fillText(qsTr("24 h"), 60, height - 10); c.fillText(qsTr("now"), width - 60, height - 10)
            c.lineWidth = 4; c.beginPath()
            let started = false
            for (let i = 0; i < pts.length; i++) {
                if (pts[i] < 0) { started = false; continue }
                const x = 4 + (width - 8) * i / (pts.length - 1), y = height - 4 - (height - 8) * pts[i] / 100
                if (started) c.lineTo(x, y); else { c.moveTo(x, y); started = true }
            }
            c.stroke()
        }
    }
    Heading { text: qsTr("Sleep after") }
    Pills {
        x: Style.margin
        spacing: 8
        pillWidth: (pg.width - 2 * Style.margin - 48) / 7
        model: [[qsTr("Off"), "0"], ["2", "2"], ["5", "5"], ["10", "10"], ["15", "15"], ["30", "30"], ["60", "60"]]
        current: String(pg.p.sleep)
        onPicked: (v) => S.setAutoSleep(parseInt(v))
    }
    Note { small: true; text: qsTr("Minutes without touch or key.") }
    Item { width: 1; height: 8 }
    SwitchRow {
        objectName: "switch-USB_STAY_AWAKE"
        label: qsTr("Stay awake while USB is connected to a computer")
        checked: pg.p.USB_STAY_AWAKE === true
        onToggled: (on) => S.setPowerFlag("USB_STAY_AWAKE", on)
    }
    SwitchRow {
        objectName: "switch-USB_WAKE"
        label: qsTr("Wake when USB is plugged in")
        checked: pg.p.USB_WAKE === true
        onToggled: (on) => S.setPowerFlag("USB_WAKE", on)
    }
    SwitchRow {
        objectName: "switch-COVER_WAKE"
        label: qsTr("Wake when the cover is opened")
        checked: pg.p.COVER_WAKE === true
        onToggled: (on) => S.setPowerFlag("COVER_WAKE", on)
    }
}
