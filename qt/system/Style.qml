// Design tokens of the B6 Qt apps (docs/ui-design.md, pixels at 300 dpi). E-ink: black/white for anything that
// changes, gray only for static parts; no animations.
pragma Singleton
import QtQuick

QtObject {
    readonly property int margin: 48
    readonly property int line: 2
    readonly property string font: "Noto Sans"
    readonly property color gray: "#555555"
    // status bar (einkd's bar surface, 64 px)
    readonly property int barClock: 34
    readonly property int barTitle: 30
    readonly property int barIcon: 44
    readonly property int barText: 30
    // Material Symbols axes: outline (FILL 0) by default, filled for "on" states
    readonly property var iconAxes: ({ "FILL": 0, "wght": 400, "GRAD": 0, "opsz": 40 })
    readonly property var iconAxesFilled: ({ "FILL": 1, "wght": 400, "GRAD": 0, "opsz": 40 })
}
