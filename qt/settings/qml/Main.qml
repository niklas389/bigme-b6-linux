// Settings (docs/system-app.md "Settings"): a page stack. Header: Back arrow (below the top page) and the title;
// the Back soft key does the same. Pages are files <Name>Page.qml, loaded with the stack entry's arg
// (win.top.arg). A page may offer header actions: a constant property var actions = [{ name, icon }] with the
// functions actionEnabled(name) and action(name), drawn as icon buttons right in the header. The pages talk to S (settings.h), Wifi (wifi.h), Bt (bluetooth.h) and Frontlight (B6Ui).
import QtQuick
import QtQuick.Window
import B6Ui

Window {
    id: win
    visible: true
    width: 1072
    height: 1384
    color: "white"
    title: "Settings"

    property string b6Role: "app"
    property string b6Name: "settings"
    property bool b6Visible: false
    property string b6RefreshNext: ""

    property var stack: [{ page: initialPage || "Top", title: qsTr("Settings"), arg: null }]
    readonly property var top: stack[stack.length - 1]
    property string note: ""                     // a message from S (errors), shown at the bottom
    signal shown()

    function push(page, title, arg) {
        note = ""
        stack = stack.concat([{ page: page, title: title, arg: arg === undefined ? null : arg }])
    }
    function pop() {
        note = ""
        if (stack.length > 1) stack = stack.slice(0, stack.length - 1)
    }
    onB6VisibleChanged: if (b6Visible) shown()
    Connections { target: S; function onMessage(text) { win.note = text } }

    Item {
        id: root
        anchors.fill: parent
        focus: true
        Keys.onPressed: (e) => {
            if (e.key === Qt.Key_Back && win.stack.length > 1) { win.pop(); e.accepted = true }
        }

        Item {
            id: header
            width: parent.width
            height: Style.header
            Item {
                id: back
                visible: win.stack.length > 1
                width: Style.header; height: Style.header
                Icon { anchors.centerIn: parent; text: Icons.back; size: 60 }
                MouseArea { anchors.fill: parent; onClicked: win.pop() }
            }
            Text {
                x: back.visible ? Style.header : Style.margin
                width: parent.width - x - (acts.width ? acts.width + 16 : Style.margin)
                anchors.verticalCenter: parent.verticalCenter
                elide: Text.ElideRight
                text: win.top.title
                font.family: Style.font; font.pixelSize: 44; font.bold: true
            }
            Item {
                // The list is constant per page (name, icon); enabled state and the action are asked from the page.
                // Fixed positions, no positioner: a rebuilt or not yet laid out row must never put two buttons on
                // one spot (a tap on one would reach the other).
                id: acts
                readonly property var list: page.item && page.item.actions ? page.item.actions : []
                anchors.right: parent.right; anchors.rightMargin: Style.margin - 28
                width: list.length * Style.header; height: Style.header
                Repeater {
                    model: acts.list
                    Item {
                        required property var modelData
                        required property int index
                        readonly property bool on: page.item ? page.item.actionEnabled(modelData.name) : false
                        objectName: "action-" + modelData.name
                        x: index * Style.header
                        width: Style.header; height: Style.header
                        opacity: on ? 1 : 0.4
                        Rectangle {
                            anchors.centerIn: parent; width: 88; height: 88; radius: 44
                            color: am.pressed && parent.on ? "black" : "white"
                        }
                        Icon {
                            anchors.centerIn: parent; text: modelData.icon; size: 56
                            color: am.pressed && parent.on ? "white" : "black"
                        }
                        MouseArea { id: am; anchors.fill: parent; onClicked: if (parent.on) page.item.action(modelData.name) }
                    }
                }
            }
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: Style.border; color: "black" }
        }

        Loader {
            id: page
            y: header.height
            width: parent.width
            height: parent.height - header.height - (noteBox.visible ? noteBox.height : 0)
            source: win.top.page + "Page.qml"
        }

        Rectangle {
            id: noteBox
            visible: win.note !== ""
            anchors.bottom: parent.bottom
            width: parent.width; height: noteText.implicitHeight + 48
            color: "white"
            Rectangle { width: parent.width; height: Style.border; color: "black" }
            Text {
                id: noteText
                x: Style.margin; y: 24; width: parent.width - 2 * Style.margin - 80
                wrapMode: Text.Wrap; text: win.note
                font.family: Style.font; font.pixelSize: Style.small
            }
            Icon {
                anchors.right: parent.right; anchors.rightMargin: Style.margin - 20; y: 12
                width: 80; height: 80; text: Icons.close; size: 48
                MouseArea { anchors.fill: parent; onClicked: win.note = "" }
            }
        }
    }
}
