// Material Symbols Rounded code points used by the system app (checked against the font's .codepoints file by
// tools/tests/test_qt_system.py).
pragma Singleton
import QtQuick

QtObject {
    readonly property string wifi: "\ue63e"
    readonly property string usb: "\ue1e0"
    readonly property string batteryFull: "\uf24f"
    readonly property string batteryBolt: "\uf250"
    readonly property string batteryAlert: "\uf251"
    // battery_android_frame_1 .. _6 (1 bar .. 6 bars)
    readonly property var batteryBars: ["\uf257", "\uf256", "\uf255", "\uf254", "\uf253", "\uf252"]

    function battery(cap, charging) {
        if (charging) return batteryBolt
        if (cap < 0) return ""
        if (cap < 5) return batteryAlert
        if (cap >= 95) return batteryFull
        return batteryBars[Math.min(5, Math.floor(cap * 6 / 95))]
    }
}
