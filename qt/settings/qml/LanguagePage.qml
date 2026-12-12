// Language of the system apps (status bar, quick menu, launcher, Settings): /etc/default/locale via localed.
import QtQuick
import B6Ui

Column {
    id: l
    property string cur: S.language()
    property bool busy: false
    Repeater {
        model: [["English", "en"], ["Deutsch", "de"]]
        NavRow {
            required property var modelData
            objectName: "lang-" + modelData[1]
            label: modelData[0]; chevron: false
            value: l.cur === modelData[1] ? "✓" : ""
            onClicked: if (l.cur !== modelData[1]) { l.busy = true; S.setLanguage(modelData[1]) }
        }
    }
    Item { width: 1; height: 24 }
    Note {
        small: !l.busy
        text: l.busy ? qsTr("Switching … the system apps restart.")
                     : qsTr("Status bar, quick menu, launcher and Settings restart in the new language. KOReader has its own language setting.")
    }
}
