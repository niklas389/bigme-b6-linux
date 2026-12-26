// Material Symbols Rounded code points used by the system app (checked against the font's .codepoints file by
// tools/tests/test_qt_system.py).
pragma Singleton
import QtQuick

QtObject {
    readonly property string wifi: "\ue63e"
    readonly property string usb: "\ue1e0"
    readonly property string wifiOff: "\ue648"
    readonly property string wifiFault: "\uf064"          // signal_wifi_bad: the WiFi chip does not start
    readonly property string bluetooth: "\ue1a7"
    readonly property string bluetoothConnected: "\ue1a8"
    readonly property string bluetoothOff: "\ue1a9"   // bluetooth_disabled
    readonly property string usbOff: "\ue4fa"
    readonly property string rotate: "\uf2d5"
    readonly property string rotateLock: "\ue1c0"     // screen_lock_rotation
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

    // Settings
    readonly property string keyboard: "\ue312"
    readonly property string schedule: "\uefd6"
    readonly property string language: "\uea07"
    readonly property string info: "\ue88e"
    readonly property string chevronLeft: "\ue5cb"
    readonly property string lock: "\ue899"
    readonly property string lockOpen: "\ue898"
    readonly property string check: "\ue668"
    readonly property string systemUpdate: "\uf2cd"
    readonly property string storage: "\ue1db"
    readonly property string reset: "\ue8ba"             // settings_backup_restore
    readonly property string globe: "\ue80b"
    readonly property string displaySettings: "\ueb97"
    readonly property string add: "\ue145"
    readonly property string remove: "\ue15b"
    readonly property string more: "\ue5d4"          // more_vert
    readonly property string headphones: "\uf01f"
    readonly property string mouse: "\ue323"
    readonly property string gamepad: "\ue30f"
    readonly property string smartphone: "\ue7ba"
    readonly property string computer: "\ue31e"
    // signal_wifi_0_bar, network_wifi_1/2/3_bar, signal_wifi_4_bar
    readonly property var wifiBars: ["\uf0b0", "\uebe4", "\uebd6", "\uebe1", "\uf065"]

    function bluetoothDevice(type) {                 // BlueZ's icon name
        if (type === "input-keyboard") return keyboard
        if (type === "input-mouse" || type === "input-tablet") return mouse
        if (type === "input-gaming") return gamepad
        if (type.startsWith("audio")) return headphones
        if (type === "phone") return smartphone
        if (type === "computer") return computer
        return bluetooth
    }
    function battery(cap, charging) {
        if (charging) return batteryBolt
        if (cap < 0) return ""
        if (cap < 5) return batteryAlert
        if (cap >= 95) return batteryFull
        return batteryBars[Math.min(5, Math.floor(cap * 6 / 95))]
    }
}
