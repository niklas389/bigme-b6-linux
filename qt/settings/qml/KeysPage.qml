// Soft keys: one row per key with its action; a tap opens the choice.
import QtQuick
import B6Ui
import "Actions.js" as A

Column {
    id: k
    property var keys: S.keys()
    Connections { target: win; function onShown() { k.keys = S.keys() } }
    function title(v) {
        const all = A.system().concat(A.koreader())
        for (const a of all) if (a[1] === v) return a[0]
        if (v && v.startsWith("app:")) return v.substring(4)
        return v || "–"
    }
    Repeater {
        model: 5
        NavRow {
            required property int index
            objectName: "key-" + (index + 1)
            label: qsTr("Key %1").arg(index + 1)
            value: k.title(k.keys[index])
            onClicked: win.push("KeyChoice", qsTr("Key %1").arg(index + 1), { key: index + 1, current: k.keys[index] })
        }
    }
    Item { width: 1; height: 24 }
    Note { small: true; text: qsTr("Keys 1 to 5 from left to right below the screen.") }
}
