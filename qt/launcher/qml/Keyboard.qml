import QtQuick

// Small on-screen keyboard for the launcher's text fields (weather place, new category): types into `target`
// (the focused TextInput). QWERTZ with umlauts for a German locale, else QWERTY. Shift for one letter, "?123"
// for digits and signs, Enter = the field's accepted(), "Hide" drops the focus. Black on white, no animation,
// pressed key inverted (e-ink). Replaces Qt Virtual Keyboard, which needs Qt Multimedia (~130 MB of codecs).
Rectangle {
    id: kb
    property Item target: null
    property bool shift: false
    property bool symbols: false
    readonly property bool german: Qt.locale().name.startsWith("de")
    readonly property var letters: german
        ? ["qwertzuiopü", "asdfghjklöä", "yxcvbnmß"]
        : ["qwertyuiop", "asdfghjkl", "zxcvbnm"]
    readonly property var signs: ["1234567890", "-/:;()&@\"", ".,?!'#%+"]
    readonly property var rows: symbols ? signs : letters
    readonly property int keyH: 96
    readonly property int gap: 8
    readonly property real keyW: (width - 2 * gap - 10 * gap) / 11

    color: "white"
    height: 4 * keyH + 5 * gap
    Rectangle { width: parent.width; height: 2; color: "black" }

    function type(s) {
        if (!target) return
        target.insert(target.cursorPosition, s)
        shift = false
    }
    function backspace() {
        if (!target) return
        if (target.selectedText.length) { target.remove(target.selectionStart, target.selectionEnd); return }
        if (target.cursorPosition > 0) target.remove(target.cursorPosition - 1, target.cursorPosition)
    }

    component Key: Rectangle {
        property string label
        property bool dark: false
        signal tapped()
        width: kb.keyW; height: kb.keyH; radius: 12
        color: ma.pressed || dark ? "black" : "white"
        border.color: "black"; border.width: 2
        Text {
            anchors.centerIn: parent
            text: parent.label
            font.pixelSize: parent.label.length > 1 ? 28 : 38
            color: ma.pressed || parent.dark ? "white" : "black"
        }
        MouseArea { id: ma; anchors.fill: parent; onClicked: parent.tapped() }
    }

    Column {
        x: kb.gap; y: kb.gap + 2
        spacing: kb.gap
        Repeater {
            model: kb.rows
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: kb.gap
                Repeater {
                    model: modelData.split("")
                    Key {
                        label: kb.shift ? modelData.toUpperCase() : modelData
                        onTapped: kb.type(label)
                    }
                }
            }
        }
        Row {
            spacing: kb.gap
            Key { width: kb.keyW * 2 + kb.gap; label: kb.symbols ? "abc" : "?123"; onTapped: { kb.symbols = !kb.symbols; kb.shift = false } }
            Key { width: kb.keyW * 1.5; label: "⇧"; dark: kb.shift; visible: !kb.symbols; onTapped: kb.shift = !kb.shift }
            Key { width: kb.keyW * (kb.symbols ? 5 : 3.5) + kb.gap * (kb.symbols ? 4 : 2); label: "space"; onTapped: kb.type(" ") }
            Key { width: kb.keyW * 1.5; label: "⌫"; onTapped: kb.backspace() }
            Key { width: kb.keyW * 1.5; label: "Enter"; onTapped: if (kb.target) kb.target.accepted() }
            Key { width: kb.keyW; label: "Hide"; onTapped: if (kb.target) kb.target.focus = false }
        }
    }
}
