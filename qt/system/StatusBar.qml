// Status bar (einkd role statusbar, 1072 x 64 at the top): clock left, focused app's title centre, WiFi (or its
// fault warning: the chip does not start), Bluetooth (with dots: a device is connected), USB, battery and percent right, 2 px line below. Only changed items redraw (each redraw is a panel update).
import QtQuick
import QtQuick.Window
import B6Ui

Window {
    id: bar
    visible: true
    width: 1072
    height: 64
    color: "white"
    title: "statusbar"

    property string b6Role: "statusbar"
    property string b6Name: "statusbar"
    property string b6Refresh: "ui"
    property bool b6Visible: true
    property string b6FocusName: ""
    property int b6FocusRole: 0

    onB6VisibleChanged: if (b6Visible) Sys.refresh()    // after a full-screen app: current state at once

    Text {
        id: clock
        anchors.left: parent.left
        anchors.leftMargin: Style.margin - 12
        anchors.verticalCenter: parent.verticalCenter
        anchors.verticalCenterOffset: 2
        text: Sys.clock
        font.family: Style.font
        font.pixelSize: Style.barClock
        font.weight: Font.Bold
    }
    // the rescue system says so all the time, whatever is open
    Rectangle {
        visible: Sys.rescue
        anchors.centerIn: parent
        anchors.verticalCenterOffset: -1
        width: rescueText.implicitWidth + 56; height: 48; radius: 24
        color: "black"
        Text {
            id: rescueText
            anchors.centerIn: parent
            text: qsTr("Rescue system")
            color: "white"
            font.family: Style.font; font.pixelSize: Style.barTitle; font.bold: true
        }
    }
    Text {
        visible: !Sys.rescue
        anchors.centerIn: parent
        anchors.verticalCenterOffset: 2
        width: 520
        horizontalAlignment: Text.AlignHCenter
        elide: Text.ElideRight
        text: bar.b6FocusRole ? Sys.appTitle(bar.b6FocusName, bar.b6FocusRole) : ""
        font.family: Style.font
        font.pixelSize: Style.barTitle
    }
    Row {
        anchors.right: parent.right
        anchors.rightMargin: Style.margin - 12
        anchors.verticalCenter: parent.verticalCenter
        anchors.verticalCenterOffset: 1
        spacing: 14
        component Icon: Text {
            font.family: Style.iconFont
            font.pixelSize: Style.barIcon
            font.variableAxes: Style.iconAxes
            anchors.verticalCenter: parent.verticalCenter
        }
        Icon { objectName: "wififault"; text: Icons.wifiFault; visible: Sys.wifiFault }
        Icon { objectName: "wifi"; text: Icons.wifi; visible: Sys.wifi }
        Icon { objectName: "bluetooth"; text: Sys.btConnected ? Icons.bluetoothConnected : Icons.bluetooth; visible: Sys.bluetooth }
        Icon { objectName: "usb"; text: Icons.usb; visible: Sys.usb }
        Icon {
            // a flat glyph (half as high as wide): larger than the others to look the same size
            objectName: "battery"; text: Icons.battery(Sys.battery, Sys.charging); visible: text !== ""
            font.pixelSize: Style.barBattery
        }
        Text {
            anchors.verticalCenter: parent.verticalCenter
            anchors.verticalCenterOffset: 1
            text: Sys.battery >= 0 ? Sys.battery + "%" : ""
            font.family: Style.font
            font.pixelSize: Style.barText
        }
    }
    Rectangle {
        anchors.bottom: parent.bottom
        width: parent.width
        height: Style.line
        color: "black"
    }
}
