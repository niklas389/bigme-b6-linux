// Design tokens of the B6 Qt apps (shared module B6Ui: b6-system, Settings) (docs/ui-design.md, pixels at 300 dpi). E-ink: black/white for anything that
// changes, gray only for static parts; no animations.
pragma Singleton
import QtQuick

QtObject {
    readonly property int margin: 48
    readonly property int line: 2
    readonly property string font: "sans-serif"   // fontconfig: Amazon Ember if installed, else Noto Sans (debian/overlay/etc/fonts/conf.d/60-b6-ui.conf)
    // Material Symbols Rounded; each app loads the font file (QFontDatabase, /usr/share/fonts/material)
    readonly property string iconFont: "Material Symbols Rounded"
    readonly property color gray: "#555555"
    // status bar (einkd's bar surface, 64 px)
    readonly property int barClock: 34
    readonly property int barTitle: 30
    readonly property int barIcon: 44
    readonly property int barBattery: 54
    readonly property int barText: 30
    // overlay (quick menu, advanced refresh, power menu): black and white only (crisp with the fast waveforms)
    readonly property int text: 34
    readonly property int small: 28
    readonly property int toggle: 128         // round toggle: on = black + white filled icon, off = 3 px ring
    readonly property int toggleIcon: 60
    readonly property int border: 3
    readonly property int pill: 76            // choice pills: selected = black, white text
    readonly property int header: 112
    // Material Symbols axes: outline (FILL 0) by default, filled for "on" states
    readonly property var iconAxes: ({ "FILL": 0, "wght": 400, "GRAD": 0, "opsz": 40 })
    readonly property var iconAxesFilled: ({ "FILL": 1, "wght": 400, "GRAD": 0, "opsz": 40 })
}
