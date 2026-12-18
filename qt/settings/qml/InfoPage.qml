// Info: device facts (every 5 s).
import QtQuick
import B6Ui

Column {
    id: i
    property var rows: S.info()
    Timer { interval: 5000; running: true; repeat: true; onTriggered: i.rows = S.info() }
    Item { width: 1; height: 16 }
    Repeater {
        model: i.rows
        InfoRow {
            required property var modelData
            label: modelData[0]; value: modelData[1]
        }
    }
}
