import QtQuick

// Small on-screen keyboard (shared module B6Ui: launcher text fields, Settings WiFi password): types into
// `target` (the focused TextInput). QWERTZ with umlauts for a German locale, else QWERTY. Shift for one letter,
// "?123" for digits and signs, "=\\<" for the rest of printable ASCII (WiFi passphrases), Enter = the field's
// accepted(), "Hide" drops the focus. Black on white, no animation,
// pressed key inverted (e-ink). Replaces Qt Virtual Keyboard, which needs Qt Multimedia (~130 MB of codecs).
Rectangle {
    id: kb
    property Item target: null
    property bool shift: false
    property int symbols: 0                    // 0 letters, 1 digits and signs, 2 more signs
    readonly property bool german: Qt.locale().name.startsWith("de")
    readonly property var letters: german
        ? ["qwertzuiopü", "asdfghjklöä", "yxcvbnmß"]
        : ["qwertyuiop", "asdfghjkl", "zxcvbnm"]
    readonly property var signs: ["1234567890", "-/:;()&@\"", ".,?!'#%+*"]
    readonly property var signs2: ["[]{}<>=_\\|", "~^`$€£§°", "«»„“”…"]
    readonly property var rows: symbols === 2 ? signs2 : symbols === 1 ? signs : letters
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
            Key { width: kb.keyW * 2 + kb.gap; label: kb.symbols ? "abc" : "?123"; onTapped: { kb.symbols = kb.symbols ? 0 : 1; kb.shift = false } }
            Key { width: kb.keyW * 1.5; label: kb.symbols === 1 ? "=\\<" : kb.symbols === 2 ? "?123" : "⇧"; dark: kb.shift
                  onTapped: if (kb.symbols) kb.symbols = 3 - kb.symbols; else kb.shift = !kb.shift }
            Key { width: kb.keyW * 3.5 + kb.gap * 2; label: "space"; onTapped: kb.type(" ") }
            Key { width: kb.keyW * 1.5; label: "⌫"; onTapped: kb.backspace() }
            Key { width: kb.keyW * 1.5; label: "Enter"; onTapped: if (kb.target) kb.target.accepted() }
            Key { width: kb.keyW; label: "Hide"; onTapped: if (kb.target) kb.target.focus = false }
        }
    }
}
