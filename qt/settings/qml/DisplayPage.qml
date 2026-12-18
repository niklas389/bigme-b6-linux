// Display and light: frontlight (as the quick menu), display mode for apps without their own, how the sleep
// screen is drawn (einkd CTL_SLEEP_MODE).
import QtQuick
import B6Ui

Column {
    id: d
    property string profile: S.profile()
    property string sleepMode: S.sleepMode()
    Component.onCompleted: Frontlight.read()
    Connections {
        target: win
        function onShown() { Frontlight.read(); d.profile = S.profile(); d.sleepMode = S.sleepMode() }
    }

    Heading { text: qsTr("Frontlight") }
    LevelSlider {
        x: Style.margin; width: parent.width - 2 * Style.margin
        icon: Icons.brightness; iconFilled: Frontlight.on
        value: Frontlight.on ? Frontlight.level : 0
        valueText: Frontlight.on ? Frontlight.level + "%" : qsTr("Off")
        onIconTapped: Frontlight.toggle()
        onReleased: (v) => Frontlight.setLevel(v)
    }
    LevelSlider {
        x: Style.margin; width: parent.width - 2 * Style.margin
        icon: Icons.warmth
        value: Frontlight.warmth
        onIconTapped: Frontlight.setWarmth(Frontlight.warmth >= 50 ? 0 : 100)
        onReleased: (v) => Frontlight.setWarmth(v)
    }
    Item { width: 1; height: 16 }
    Pills {
        x: Style.margin
        pillWidth: (d.width - 2 * Style.margin - 36) / 4
        model: [[qsTr("Day"), "day"], [qsTr("Evening"), "evening"], [qsTr("Night"), "night"], [qsTr("Custom"), "custom"]]
        current: Frontlight.preset
        onPicked: (v) => Frontlight.setPreset(v)
    }
    Heading { text: qsTr("Display mode for apps without their own") }
    Pills {
        x: Style.margin
        pillWidth: (d.width - 2 * Style.margin - 36) / 4
        model: [[qsTr("Default"), "default"], [qsTr("Magazine"), "magazine"], [qsTr("Comic"), "comic"], [qsTr("Video"), "video"]]
        current: d.profile
        onPicked: (v) => { S.setProfile(v); d.profile = S.profile() }
    }
    Item { width: 1; height: 24 }
    Note {
        small: true
        text: qsTr("Each app can have its own mode and values: quick menu → Advanced refresh while the app is open.")
    }
    Heading { text: qsTr("Sleep screen") }
    Pills {
        x: Style.margin
        pillWidth: (d.width - 2 * Style.margin - 36) / 4
        // einkd's names: gc16 = one full refresh in 16 greys; hd / regal = a flash, then a pass in the mode of
        // the Magazine / Comic preset; app = as the app sends it (the behaviour before 2026-12-18)
        model: [[qsTr("16 greys"), "gc16"], [qsTr("Magazine"), "hd"], [qsTr("Comic"), "regal"], [qsTr("As the app"), "app"]]
        current: d.sleepMode
        onPicked: (v) => { S.setSleepMode(v); d.sleepMode = S.sleepMode() }
    }
    Item { width: 1; height: 24 }
    Note {
        small: true
        text: qsTr("How the sleep screen is drawn. 16 greys: one full refresh with all grey levels. Magazine, Comic: a full refresh, then a pass in that mode. As the app: in the display mode of the app that shows it.")
    }
}
