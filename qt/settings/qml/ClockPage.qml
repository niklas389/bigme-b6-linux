// Set date and time by hand: − / + per field, Set (network time is switched off first).
import QtQuick
import B6Ui

Column {
    id: c
    readonly property var d0: new Date()
    property var v: [d0.getDate(), d0.getMonth() + 1, d0.getFullYear(), d0.getHours(), d0.getMinutes()]
    readonly property var names: [qsTr("Day"), qsTr("Month"), qsTr("Year"), qsTr("Hour"), qsTr("Minute")]
    readonly property var lo: [1, 1, 2024, 0, 0]
    readonly property var hi: [31, 12, 2099, 23, 59]
    function days(m, y) { return new Date(y, m, 0).getDate() }
    function step(k, d) {
        const n = v.slice()
        const h = k === 0 ? days(n[1], n[2]) : hi[k]
        n[k] += d
        if (n[k] > h) n[k] = lo[k]
        if (n[k] < lo[k]) n[k] = h
        n[0] = Math.min(n[0], days(n[1], n[2]))
        v = n
    }
    Item { width: 1; height: 24 }
    Repeater {
        model: 5
        Item {
            required property int index
            width: c.width; height: 120
            Text {
                x: Style.margin; anchors.verticalCenter: parent.verticalCenter
                text: c.names[index]; font.family: Style.font; font.pixelSize: Style.text
            }
            Row {
                anchors.right: parent.right; anchors.rightMargin: Style.margin
                anchors.verticalCenter: parent.verticalCenter
                spacing: 24
                Btn { width: 120; text: "−"; onClicked: c.step(index, -1) }
                Text {
                    width: 160; anchors.verticalCenter: parent.verticalCenter
                    horizontalAlignment: Text.AlignHCenter
                    text: index >= 3 ? String(c.v[index]).padStart(2, "0") : c.v[index]
                    font.family: Style.font; font.pixelSize: Style.text; font.bold: true
                }
                Btn { objectName: "plus-" + index; width: 120; text: "+"; onClicked: c.step(index, 1) }
            }
        }
    }
    Item { width: 1; height: 24 }
    Btn {
        objectName: "set"
        x: Style.margin; primary: true; text: qsTr("Set")
        onClicked: { S.setClock(c.v[2], c.v[1], c.v[0], c.v[3], c.v[4]); win.pop() }
    }
    Item { width: 1; height: 24 }
    Note { small: true; text: qsTr("Network time is switched off; switch it on again on the previous page.") }
}
