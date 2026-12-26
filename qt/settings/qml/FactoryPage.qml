// Factory reset (b6-factory-reset): what is erased, then two steps: "Reset the reader …", and a second question whose
// button is somewhere else (a double tap never confirms). Leaving the page takes the question back.
import QtQuick
import B6Ui

Column {
    id: f
    property bool ask: false
    readonly property bool working: S.factoryState === "working"
    Component.onCompleted: S.factoryCheck()

    Item { width: 1; height: 28 }
    Note { text: qsTr("Puts the reader back to the state after a clean installation. It takes a few minutes; the reader restarts by itself.") }
    Heading { text: qsTr("Erased") }
    Note { text: qsTr("All books and other files on the reader, reading progress, KOReader with its settings and add-ons, WiFi networks, paired Bluetooth devices and all settings.") }
    Heading { text: qsTr("Kept") }
    Note { text: qsTr("Files on an SD card, and the calibration data of this reader.") }
    Heading { text: qsTr("System afterwards") }
    Note {
        text: S.factoryState === "ready" || f.working
              ? qsTr("The system image stored on the reader (%1). Newer versions come again through System updates.").arg(S.factoryText)
              : S.factoryState === "no" ? S.factoryText : qsTr("Checking …")
    }
    Item { width: 1; height: 44 }
    Btn {
        objectName: "factory-ask"
        x: Style.margin
        visible: !f.ask && !f.working
        text: qsTr("Reset the reader …"); enabled: S.factoryState === "ready"
        onClicked: f.ask = true
    }
    Column {
        visible: f.ask && !f.working
        width: parent.width
        spacing: 32
        Rectangle { x: Style.margin; width: parent.width - 2 * Style.margin; height: Style.border; color: "black" }
        Text {
            x: Style.margin; width: parent.width - 2 * Style.margin; wrapMode: Text.Wrap
            text: qsTr("Really erase everything? This cannot be undone.")
            font.family: Style.font; font.pixelSize: Style.small + 6; font.bold: true
        }
        Item {
            width: parent.width; height: Style.pill
            Btn { objectName: "factory-cancel"; x: Style.margin; text: qsTr("Cancel"); onClicked: f.ask = false }
            Btn {
                objectName: "factory-erase"
                anchors.right: parent.right; anchors.rightMargin: Style.margin
                primary: true; text: qsTr("Erase everything"); enabled: S.factoryState === "ready"
                onClicked: S.factoryReset()
            }
        }
    }
    Note {
        visible: f.working
        text: qsTr("Preparing the reset. The reader restarts in a moment; please do not switch it off.")
    }
}
