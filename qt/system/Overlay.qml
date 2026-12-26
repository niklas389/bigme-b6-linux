// Overlay (einkd role overlay, docs/system-app.md section 12): quick menu, advanced refresh settings of the
// focused app, power menu. einkd opens it on a tap on the status bar or a swipe down (quick menu) and on a 1.5 s
// power-key hold (PAGE power); a touch outside or Back closes it. Shown height per page (CTL_OVERLAY_HEIGHT).
// Fixed positions (surface coordinates; tools/tests/test_qt_system.py taps them):
//   quick menu  toggles centred at x 122 / 329 / 536 / 743 / 950 (y 96: WiFi, Bluetooth, Rotate, USB, Full
//               refresh; landscape 160 / 442 / 724 / 1006 / 1288); brightness y 310, warmth y 420 (icon x 48..148);
//               light presets y 528 (4 pills over 48..1024); refresh modes y 690 (5 pills over 48..1024);
//               bottom row y 822: Advanced refresh left, Settings right; 2 px edge at the bottom of each page
//   advanced    back arrow x 0..112 y 0..112; row i centred at y 160 + 80 i (landscape 150 + 70 i), pills from x 310
//   power       toggles at x 196 / 536 / 876 (y 214): Power off, Restart, Fastboot; Cancel y 498
//   notice      battery low (Q5): icon, title, text, OK pill centred at y 400 (x 386..686)
//   wifi fault  the WiFi chip does not start (b6-consys fault): icon, title, text, Restart pill centred at
//               x 366, Later at x 706 (y 400); Later leaves the warning in the status bar
import QtQuick
import QtQuick.Window
import B6Ui

Window {
    id: ov
    visible: true
    width: 1072
    height: 1100
    color: "white"
    title: "overlay"

    property string b6Role: "overlay"
    property string b6Name: "overlay"
    property string b6Refresh: "ui"
    property string b6RefreshNext: ""
    property bool b6Visible: false
    property string b6FocusName: ""
    property int b6FocusRole: 0
    property int b6Page: 0
    property int b6PageSerial: 0
    property int b6Rotation: 0                 // system rotation (einkd ORIENT): the surface is 1448 wide in landscape
    onB6RotationChanged: AutoRot.setCurrent(b6Rotation)
    readonly property bool landscape: width > 1200

    property int page: 0                       // 0 quick menu, 1 advanced refresh, 2 power, 3 notice, 4 wifi fault
    readonly property var heights: [890, landscape ? 970 : 1090, 570, 470, 470]   // landscape: at most 1008
    property bool faultPending: false          // WiFi fault notice not shown yet (einkd asleep, menu open: retried)
    property int noticeLevel: -1               // battery % of a notice not shown yet (einkd asleep: retried)
    readonly property string appTitle: b6FocusRole ? Sys.appTitle(b6FocusName, b6FocusRole) : ""
    property string powerPending: ""
    property bool powerBusy: false

    onPageChanged: Act.setOverlayHeight(heights[page])
    onLandscapeChanged: Act.setOverlayHeight(heights[page])
    Component.onCompleted: Act.setOverlayHeight(heights[0])
    onB6VisibleChanged: {
        if (b6Visible) {
            if (page === 3) noticeLevel = -1   // shown
            if (page === 4) faultPending = false
            Act.refresh()
            Frontlight.read()
            return
        }
        page = 0                               // closed: the quick menu next time
        powerPending = ""
        powerBusy = false
    }
    onB6FocusNameChanged: Act.refresh()
    onB6PageSerialChanged: if (b6Page === 1) { powerPending = ""; powerBusy = false; page = 2 }

    Connections {
        target: Sys
        function onBatteryNotice(level) { ov.noticeLevel = level; ov.showNotice() }
        function onBatteryEmpty() { Act.power("empty") }
        function onWifiFaultNotice() { ov.faultPending = true; ov.showFault() }
        function onClockChanged() {                              // retry after a sleep
            if (ov.noticeLevel >= 0) ov.showNotice()
            else if (ov.faultPending) ov.showFault()
        }
    }
    function showFault() {
        if (!Sys.wifiFault) { faultPending = false; return }    // over before it was shown
        if (b6Visible && page !== 4 && page !== 0) return        // a menu or the battery notice: later
        page = 4
        if (b6Visible) faultPending = false; else openDrawn()
    }
    property int noticeShown: -1
    function showNotice() {
        if (b6Visible && page !== 3 && page !== 0) return   // the user is busy in a menu: later
        noticeShown = noticeLevel
        page = 3
        if (b6Visible) noticeLevel = -1; else openDrawn()
    }
    // A closed overlay still holds the quick menu's picture: einkd would show that first (seen on the reader
    // 2026-12-25). So the overlay opens when the notice page has been drawn (next frame; 300 ms at the latest,
    // in case nothing had to be redrawn).
    property bool openPending: false
    function openDrawn() { openPending = true; openLate.restart() }
    function openNow() {
        if (!openPending) return
        openPending = false
        openLate.stop()
        if (!b6Visible && (page === 3 || page === 4)) Act.openOverlay()
    }
    onFrameSwapped: openNow()
    Timer { id: openLate; interval: 300; onTriggered: ov.openNow() }

    function pv(k) { return Act.policy[k] !== undefined ? String(Act.policy[k]) : "" }

    // ------------------------------------------------------------ quick menu
    Item {
        anchors.fill: parent
        visible: ov.page === 0

        Row {
            y: 32
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: ov.landscape ? 62 : -13        // labels are narrower than the 220 px items
            RoundToggle {
                label: qsTr("WiFi"); icon: Act.wifiOn ? Icons.wifi : Icons.wifiOff
                on: Act.wifiOn; busy: Act.wifiBusy
                onClicked: Act.toggleWifi()
            }
            RoundToggle {
                visible: !Sys.rescue
                label: qsTr("Bluetooth"); icon: Act.btOn ? Icons.bluetooth : Icons.bluetoothOff
                on: Act.btOn; busy: Act.btBusy
                onClicked: Act.toggleBt()
            }
            RoundToggle {                      // Q7 with a sensor: auto-rotate on/off (off keeps the current orientation)
                visible: AutoRot.available
                label: qsTr("Auto-rotate"); icon: AutoRot.enabled ? Icons.rotate : Icons.rotateLock
                on: AutoRot.enabled
                onClicked: AutoRot.enabled = !AutoRot.enabled
            }
            RoundToggle {                      // Q6 without a sensor: portrait -> landscape, keys left -> right -> portrait
                visible: !AutoRot.available
                label: qsTr("Rotate"); icon: Icons.rotate
                on: ov.b6Rotation !== 0
                onClicked: Act.rotate(ov.b6Rotation === 0 ? 1 : ov.b6Rotation === 1 ? 3 : 0)
            }
            RoundToggle {
                label: qsTr("USB"); icon: Act.usbOn ? Icons.usb : Icons.usbOff
                on: Act.usbOn
                onClicked: Act.toggleUsb()
            }
            RoundToggle {
                label: qsTr("Full refresh"); icon: Icons.refresh
                onClicked: Act.fullRefresh()
            }
        }

        LevelSlider {
            y: 260; x: Style.margin; width: parent.width - 2 * Style.margin
            icon: Icons.brightness; iconFilled: Frontlight.on
            value: Frontlight.on ? Frontlight.level : 0
            valueText: Frontlight.on ? Frontlight.level + "%" : qsTr("Off")
            onIconTapped: Frontlight.toggle()
            onReleased: (v) => Frontlight.setLevel(v)
        }
        LevelSlider {
            y: 370; x: Style.margin; width: parent.width - 2 * Style.margin
            icon: Icons.warmth
            value: Frontlight.warmth
            onIconTapped: Frontlight.setWarmth(Frontlight.warmth >= 50 ? 0 : 100)
            onReleased: (v) => Frontlight.setWarmth(v)
        }
        Pills {
            y: 490; x: Style.margin
            pillWidth: (ov.width - 2 * Style.margin - 3 * spacing) / 4
            model: [[qsTr("Day"), "day"], [qsTr("Evening"), "evening"], [qsTr("Night"), "night"],
                    [qsTr("Custom"), "custom"]]
            current: Frontlight.preset
            onPicked: (v) => Frontlight.setPreset(v)
        }

        Text {
            y: 600; x: Style.margin
            text: ov.appTitle ? qsTr("Refresh mode · %1").arg(ov.appTitle) : qsTr("Refresh mode")
            font.family: Style.font
            font.pixelSize: Style.small
        }
        Pills {
            y: 652; x: Style.margin
            pillWidth: (ov.width - 2 * Style.margin - 4 * spacing) / 5
            model: [[qsTr("Default"), "default"], [qsTr("Magazine"), "magazine"], [qsTr("Comic"), "comic"],
                    [qsTr("Video"), "video"], [qsTr("Custom"), "custom"]]
            current: ov.pv("preset")
            onPicked: (v) => Act.setPolicy("preset", v, false)
        }

        Rectangle { y: 760; width: parent.width; height: Style.line; color: "black" }
        Item {
            y: 762; x: 0; width: parent.width / 2; height: 120
            Row {
                anchors.verticalCenter: parent.verticalCenter
                x: Style.margin
                spacing: 16
                Icon { text: Icons.tune; size: 52 }
                Text { text: qsTr("Advanced refresh"); font.family: Style.font; font.pixelSize: Style.text
                       anchors.verticalCenter: parent.verticalCenter }
            }
            TapHandler { onTapped: ov.page = 1 }
        }
        Rectangle { y: 782; x: parent.width / 2; width: Style.line; height: 80; color: "black" }
        Item {
            y: 762; x: parent.width / 2; width: parent.width / 2; height: 120
            Row {
                anchors.verticalCenter: parent.verticalCenter
                anchors.right: parent.right
                anchors.rightMargin: Style.margin
                spacing: 16
                Icon { text: Icons.settings; size: 52 }
                Text { text: qsTr("Settings"); font.family: Style.font; font.pixelSize: Style.text
                       anchors.verticalCenter: parent.verticalCenter }
            }
            TapHandler { onTapped: Act.launch("Settings") }
        }
    }

    // ------------------------------------------------------------ advanced refresh (focused app's policy)
    Item {
        anchors.fill: parent
        visible: ov.page === 1

        Item {
            width: Style.header; height: Style.header
            Icon { anchors.centerIn: parent; text: Icons.back; size: 56 }
            TapHandler { onTapped: ov.page = 0 }
        }
        Text {
            x: Style.header; height: Style.header
            verticalAlignment: Text.AlignVCenter
            text: ov.appTitle ? qsTr("Advanced refresh · %1").arg(ov.appTitle) : qsTr("Advanced refresh")
            font.family: Style.font
            font.pixelSize: Style.text
            font.weight: Font.Bold
        }
        Rectangle { y: Style.header; width: parent.width; height: Style.line; color: "black" }

        Repeater {
            model: [
                [qsTr("Waveform"), "mode", [[qsTr("Fast"), "fast"], ["A2", "extreme"], ["HD", "hd"], [qsTr("Regal"), "regal"]]],
                [qsTr("Auto clean"), "auto_clean", [[qsTr("Off"), "0"], [qsTr("On"), "1"]]],
                [qsTr("Refresh every"), "clean_every", [[qsTr("Off"), "0"], ["3", "3"], ["6", "6"], ["12", "12"]]],
                [qsTr("Scroll in A2"), "scroll", [[qsTr("Off"), "0"], [qsTr("On"), "1"]]],
                [qsTr("Contrast"), "contrast", [[qsTr("Off"), "0"], ["30", "30"], ["60", "60"], ["90", "90"]]],
                [qsTr("Brightness"), "brightness", [[qsTr("Off"), "0"], ["20", "20"], ["40", "40"], ["60", "60"]]],
                [qsTr("Colour enhance"), "color_enhance", [[qsTr("Off"), "0"], ["70", "70"], ["80", "80"], ["90", "90"]]],
                [qsTr("Dark level"), "dark", [[qsTr("Off"), "0"], ["20", "20"], ["40", "40"], ["60", "60"]]],
                [qsTr("Bleach"), "bleach", [[qsTr("Off"), "0"], ["20", "20"], ["40", "40"], ["60", "60"]]],
                [qsTr("Text enhance"), "text_enhance", [[qsTr("Off"), "0"], ["20", "20"], ["40", "40"], ["60", "60"]]],
                [qsTr("Anti-flicker"), "anti_flicker", [[qsTr("Off"), "0"], [qsTr("On"), "1"]]],
                [qsTr("Dither"), "dither", [[qsTr("Auto"), "0"], ["1", "1"], ["2", "2"], ["3", "3"], ["4", "4"], ["7", "7"], ["8", "8"]]]
            ]
            Item {
                required property var modelData
                required property int index
                y: (ov.landscape ? 150 + 70 * index : 160 + 80 * index) - Style.pill / 2
                width: ov.width
                height: Style.pill
                Text {
                    x: Style.margin
                    anchors.verticalCenter: parent.verticalCenter
                    text: modelData[0]
                    font.family: Style.font
                    font.pixelSize: Style.small
                }
                Pills {
                    x: 310
                    spacing: 10
                    model: modelData[2]
                    pillWidth: (ov.width - Style.margin - 310 - (modelData[2].length - 1) * 10) / modelData[2].length
                    current: ov.pv(modelData[1])
                    onPicked: (v) => Act.setPolicy(modelData[1], v, true)
                }
            }
        }
    }

    // ------------------------------------------------------------ power menu
    Item {
        anchors.fill: parent
        visible: ov.page === 2

        Text {
            x: Style.margin; height: Style.header
            verticalAlignment: Text.AlignVCenter
            text: qsTr("Power")
            font.family: Style.font
            font.pixelSize: Style.text
            font.weight: Font.Bold
        }
        Item {
            x: parent.width - Style.header; width: Style.header; height: Style.header
            Icon { anchors.centerIn: parent; text: Icons.close; size: 56 }
            TapHandler { onTapped: Act.closeOverlay() }
        }
        Rectangle { y: Style.header; width: parent.width; height: Style.line; color: "black" }

        Row {
            y: 150
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 120
            RoundToggle {
                label: qsTr("Power off"); icon: Icons.powerOff
                onClicked: ov.powerAction("shutdown")
            }
            RoundToggle {
                label: qsTr("Restart"); icon: Icons.restart
                onClicked: ov.powerAction("reboot")
            }
            RoundToggle {
                label: qsTr("Fastboot"); icon: Icons.fastboot
                on: ov.powerPending === "fastboot"
                onClicked: ov.powerAction("fastboot")
            }
        }
        Text {
            y: 380; x: Style.margin; width: parent.width - 2 * Style.margin
            wrapMode: Text.WordWrap
            horizontalAlignment: Text.AlignHCenter
            text: ov.powerBusy ? qsTr("One moment …")
                : ov.powerPending === "fastboot"
                  ? qsTr("Tap Fastboot again: the reader restarts into the bootloader (fastboot, USB to the computer).")
                  : ""
            font.family: Style.font
            font.pixelSize: Style.small
        }
        Rectangle {
            y: 460; width: 300; height: Style.pill
            anchors.horizontalCenter: parent.horizontalCenter
            radius: height / 2
            border.width: Style.border
            border.color: "black"
            Text { anchors.centerIn: parent; text: qsTr("Cancel"); font.family: Style.font; font.pixelSize: Style.small }
            TapHandler { onTapped: Act.closeOverlay() }
        }
    }

    // ------------------------------------------------------------ notice (battery low)
    Item {
        anchors.fill: parent
        visible: ov.page === 3

        Icon {
            x: Style.margin; y: 40
            text: Icons.batteryAlert; size: 96
        }
        Text {
            x: Style.margin + 130; y: 40; width: parent.width - x - Style.margin
            text: qsTr("Battery low")
            font.family: Style.font
            font.pixelSize: Style.text
            font.weight: Font.Bold
        }
        Text {
            x: Style.margin + 130; y: 100; width: parent.width - x - Style.margin
            wrapMode: Text.WordWrap
            text: qsTr("%1 % left. Connect the charger; at %2 % the reader switches itself off.")
                  .arg(ov.noticeShown).arg(2)
            font.family: Style.font
            font.pixelSize: Style.small
        }
        Rectangle {
            y: 400 - height / 2; width: 300; height: Style.pill
            anchors.horizontalCenter: parent.horizontalCenter
            radius: height / 2
            color: "black"
            Text { anchors.centerIn: parent; text: qsTr("OK"); color: "white"; font.family: Style.font; font.pixelSize: Style.small }
            TapHandler { onTapped: Act.closeOverlay() }
        }
    }

    // ------------------------------------------------------------ WiFi fault (the chip does not start)
    Item {
        anchors.fill: parent
        visible: ov.page === 4

        Icon {
            x: Style.margin; y: 40
            text: Icons.wifiFault; size: 96
        }
        Text {
            x: Style.margin + 130; y: 40; width: parent.width - x - Style.margin
            text: qsTr("WiFi does not start")
            font.family: Style.font
            font.pixelSize: Style.text
            font.weight: Font.Bold
        }
        Text {
            x: Style.margin + 130; y: 100; width: parent.width - x - Style.margin
            wrapMode: Text.WordWrap
            text: ov.powerBusy ? qsTr("One moment …")
                : qsTr("The WiFi chip does not respond. Until a restart there is no WiFi, and the reader uses about three times as much battery while asleep.")
            font.family: Style.font
            font.pixelSize: Style.small
        }
        Rectangle {
            x: 366 - width / 2; y: 400 - height / 2; width: 300; height: Style.pill
            radius: height / 2
            color: "black"
            Text { anchors.centerIn: parent; text: qsTr("Restart"); color: "white"; font.family: Style.font; font.pixelSize: Style.small }
            TapHandler { onTapped: ov.powerAction("reboot") }
        }
        Rectangle {
            x: 706 - width / 2; y: 400 - height / 2; width: 300; height: Style.pill
            radius: height / 2
            color: "white"; border.color: "black"; border.width: Style.line
            Text { anchors.centerIn: parent; text: qsTr("Later"); font.family: Style.font; font.pixelSize: Style.small }
            TapHandler { onTapped: Act.closeOverlay() }
        }
    }

    Rectangle {                                // lower edge of the shown page, over the app below
        y: ov.heights[ov.page] - Style.line
        width: parent.width
        height: Style.line
        color: "black"
    }

    function powerAction(a) {
        if (powerBusy) return
        if (a === "fastboot" && powerPending !== a) { powerPending = a; return }
        powerPending = ""
        powerBusy = true
        Act.power(a)                           // b6-power's message screen takes the focus and closes this
    }
}
