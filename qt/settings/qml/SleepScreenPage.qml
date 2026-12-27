// Sleep screen: how it is drawn (einkd CTL_SLEEP_MODE) and einkd's options for it (CTL_SLEEP_SCREEN): its own
// sleep screen for apps that draw none (the screen blurred and faded with a small picture) and how strong the
// blur is; whether the page from before the sleep is shown at once after a wake; a clock on the sleep screen
// (einkd keeps the choice, b6-suspend acts on it: one wake per minute during a system sleep).
import QtQuick
import B6Ui

Column {
    id: d
    property string sleepMode: S.sleepMode()
    property bool dim: S.sleepScreenOption("screen") === "dim"
    property string blur: S.sleepScreenOption("blur")
    property bool page: S.sleepScreenOption("wake") === "page"
    property string clock: S.sleepScreenOption("clock")
    property bool frost: S.sleepScreenOption("cover") === "frost"
    property bool dots: S.sleepScreenOption("digits") === "dots"
    function read() {
        d.dots = S.sleepScreenOption("digits") === "dots"
        d.frost = S.sleepScreenOption("cover") === "frost"
        d.clock = S.sleepScreenOption("clock")
        d.sleepMode = S.sleepMode()
        d.dim = S.sleepScreenOption("screen") === "dim"
        d.blur = S.sleepScreenOption("blur")
        d.page = S.sleepScreenOption("wake") === "page"
    }
    Connections { target: win; function onShown() { d.read() } }

    Heading { text: qsTr("Quality") }
    Pills {
        x: Style.margin
        pillWidth: (d.width - 2 * Style.margin - 36) / 4
        // einkd's names: gc16 = one full refresh in 16 greys; hd / regal = a flash, then a pass in the mode of
        // the Magazine / Comic preset; app = as the app sends it (the behaviour before 2026-12-18)
        model: [[qsTr("16 greys"), "gc16"], [qsTr("Magazine"), "hd"], [qsTr("Comic"), "regal"], [qsTr("As the app"), "app"]]
        current: d.sleepMode
        onPicked: (v) => { S.setSleepMode(v); d.read() }
    }
    Item { width: 1; height: 24 }
    Note {
        small: true
        text: qsTr("How the sleep screen is drawn. 16 greys: one full refresh with all grey levels. Magazine, Comic: a full refresh, then a pass in that mode. As the app: in the display mode of the app that shows it.")
    }
    Heading { text: qsTr("Apps without their own sleep screen") }
    SwitchRow {
        objectName: "switch-sleep-dim"
        label: qsTr("Blur and fade the screen")
        sub: qsTr("With a small picture of a sleeping reader. Off: the screen stays as it is.")
        checked: d.dim
        onToggled: (on) => { S.setSleepScreenOption("screen", on ? "dim" : "keep"); d.read() }
    }
    Item { width: 1; height: 20; visible: d.dim }
    Pills {
        x: Style.margin
        visible: d.dim
        pillWidth: (d.width - 2 * Style.margin - 36) / 4
        // einkd's blur strength 0..4: 0 = faded only, 2 = the default
        model: [[qsTr("No blur"), "0"], [qsTr("Light"), "1"], [qsTr("Medium"), "2"], [qsTr("Strong"), "4"]]
        current: d.blur === "3" ? "4" : d.blur
        onPicked: (v) => { S.setSleepScreenOption("blur", v); d.read() }
    }
    Heading { text: qsTr("Apps with their own sleep screen") }
    SwitchRow {
        objectName: "switch-cover-frost"
        label: qsTr("Blur and fade it too")
        sub: qsTr("For example a book cover: shown frosted, with the picture of the sleeping reader.")
        checked: d.frost
        onToggled: (on) => { S.setSleepScreenOption("cover", on ? "frost" : "keep"); d.read() }
    }
    Heading { text: qsTr("After waking") }
    SwitchRow {
        objectName: "switch-wake-page"
        label: qsTr("Show the last page at once")
        sub: qsTr("For apps with their own sleep screen: the page from before the sleep appears first, the app's own refresh follows.")
        checked: d.page
        onToggled: (on) => { S.setSleepScreenOption("wake", on ? "page" : "app"); d.read() }
    }
    Heading { text: qsTr("Clock on the sleep screen") }
    Pills {
        x: Style.margin
        pillWidth: (d.width - 2 * Style.margin - 24) / 3
        model: [[qsTr("Off"), "off"], [qsTr("While charging"), "charging"], [qsTr("Always"), "always"]]
        current: d.clock
        onPicked: (v) => { S.setSleepScreenOption("clock", v); d.read() }
    }
    Item { width: 1; height: 12; visible: d.clock !== "off" }
    SwitchRow {
        objectName: "switch-clock-dots"
        visible: d.clock !== "off"
        label: qsTr("Lower-power clock")
        sub: qsTr("The clock uses about a third less energy. The picture behind the digits is then shown in fine dots.")
        checked: d.dots
        onToggled: (on) => { S.setSleepScreenOption("digits", on ? "dots" : "fine"); d.read() }
    }
    Item { width: 1; height: 24 }
    Note {
        small: true
        text: d.clock === "always"
              ? qsTr("The reader wakes once a minute to update the clock. This uses considerably more battery during sleep.")
              : qsTr("The time, updated once a minute while the screen is off. While charging: only with USB power connected.")
    }
}
