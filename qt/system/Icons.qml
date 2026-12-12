// Material Symbols Rounded code points used by the system app (checked against the font's .codepoints file by
// tools/tests/test_qt_system.py).
pragma Singleton
import QtQuick

QtObject {
    readonly property string wifi: "\ue63e"
    readonly property string usb: "\ue1e0"
    readonly property string wifiOff: "\ue648"
    readonly property string usbOff: "\ue4fa"
    readonly property string rotate: "\uf2d5"
    readonly property string refresh: "\ue5d5"
    readonly property string brightness: "\ue518"
    readonly property string warmth: "\ue1c6"
    readonly property string tune: "\ue429"
    readonly property string settings: "\ue8b8"
    readonly property string chevronRight: "\ue5cc"
    readonly property string back: "\ue5c4"
    readonly property string close: "\ue5cd"
    readonly property string powerOff: "\uf8c7"
    readonly property string restart: "\uf053"
    readonly property string fastboot: "\uf2e2"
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
