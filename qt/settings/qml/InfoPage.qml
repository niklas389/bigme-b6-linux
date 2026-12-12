// Info and updates: device facts (every 5 s), Debian updates through apt.
import QtQuick
import B6Ui

Column {
    id: i
    property var rows: S.info()
    Timer { interval: 5000; running: true; repeat: true; onTriggered: i.rows = S.info() }
    Repeater {
        model: i.rows
        Item {
            required property var modelData
            width: i.width; height: 72
            Text {
                x: Style.margin; anchors.verticalCenter: parent.verticalCenter
                width: 300; elide: Text.ElideRight
                text: modelData[0]; font.family: Style.font; font.pixelSize: Style.small; color: Style.gray
            }
            Text {
                x: Style.margin + 320; anchors.verticalCenter: parent.verticalCenter
                width: parent.width - x - Style.margin; elide: Text.ElideRight
                text: modelData[1]; font.family: Style.font; font.pixelSize: Style.small
            }
        }
    }
    Heading { text: qsTr("System updates") }
    Row {
        x: Style.margin
        spacing: 24
        Btn {
            objectName: "check"
            text: S.updateBusy ? qsTr("Working …") : qsTr("Check for updates")
            enabled: !S.updateBusy
            onClicked: S.checkUpdates()
        }
        Btn {
            objectName: "install"
            visible: S.updateCount > 0
            primary: true
            text: qsTr("Install %n update(s)", "", S.updateCount)
            enabled: !S.updateBusy
            onClicked: S.installUpdates()
        }
    }
    Item { width: 1; height: 16 }
    Note { small: true; text: S.updateText; maximumLineCount: 12; elide: Text.ElideRight }
    Note { small: true; text: qsTr("Debian packages only; our own programs are not packaged yet.") }
}
