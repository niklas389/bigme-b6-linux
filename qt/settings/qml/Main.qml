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

    // on the rescue system this app is the home screen (b6-rescue-ui.service)
    property string b6Role: S.rescue ? "launcher" : "app"
    property string b6Name: S.rescue ? "rescue" : "settings"
    property bool b6Visible: false
    property string b6RefreshNext: ""

    property var stack: [{ page: initialPage || (S.rescue ? "Rescue" : "Top"), title: S.rescue ? qsTr("Rescue system") : qsTr("Settings"), arg: null }]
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
            if (e.key === Qt.Key_PageDown) { view.turn(1); e.accepted = true }
            if (e.key === Qt.Key_PageUp) { view.turn(-1); e.accepted = true }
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

        // The page. A page that is a Column (or names its Column in "paged") and is higher than the window is shown in
        // parts, as the long lists (PagedList): "‹ n / m ›" at the bottom, swipe up / down, Page Up / Down. A part
        // starts with a whole entry, a heading stays with the entry below it. Pages with their own list fill the window.
        Item {
            id: view
            readonly property int full: parent.height - header.height - (noteBox.visible ? noteBox.height : 0)
            readonly property Item column: !page.item ? null : page.item.paged !== undefined ? page.item.paged
                                           : page.item instanceof Column ? page.item : null
            property var starts: [0]             // y of the first entry of every part
            property int part: 0
            readonly property int at: Math.min(part, starts.length - 1)
            y: header.height
            width: parent.width
            // up to the first entry of the next part: nothing cut in half at the bottom
            height: starts.length < 2 ? full : at < starts.length - 1 ? starts[at + 1] - starts[at] : full - bar.height
            clip: true
            function split() {
                let s = [0]
                const c = view.column
                if (c && c.implicitHeight > view.full) {
                    const room = view.full - bar.height
                    let head = -1                // the heading right above this entry
                    for (const k of c.children) {
                        if (!k.visible || k.height <= 0) continue
                        const from = head >= 0 ? head : k.y
                        if (k.y + k.height - s[s.length - 1] > room && from > s[s.length - 1]) s.push(from)
                        head = k instanceof Heading ? k.y : -1
                    }
                }
                if (JSON.stringify(s) !== JSON.stringify(view.starts)) view.starts = s
            }
            function turn(by) {
                const n = Math.max(0, Math.min(starts.length - 1, at + by))
                if (n !== at) { part = n; win.top.part = n }
            }
            onFullChanged: Qt.callLater(split)
            onColumnChanged: { part = win.top.part || 0; Qt.callLater(split) }
            Connections {
                target: view.column
                function onImplicitHeightChanged() { Qt.callLater(view.split) }
            }
            Loader {
                id: page
                y: -view.starts[view.at]
                width: parent.width
                height: view.full
                source: win.top.page + "Page.qml"
            }
            DragHandler {
                target: null
                enabled: view.starts.length > 1
                xAxis.enabled: false
                property real dy: 0
                onActiveTranslationChanged: if (active) dy = activeTranslation.y
                onActiveChanged: {
                    if (active) dy = 0
                    else if (Math.abs(dy) > 100) view.turn(dy < 0 ? 1 : -1)
                }
            }
        }
        Item {
            id: bar
            visible: view.starts.length > 1
            y: header.height + view.full - height
            width: parent.width; height: 112
            Rectangle { width: parent.width; height: Style.line; color: "black" }
            Icon {
                objectName: "part-prev"
                x: Style.margin; width: 112; height: 112
                text: Icons.chevronLeft; size: 64; opacity: view.at > 0 ? 1 : 0.3
                MouseArea { anchors.fill: parent; onClicked: view.turn(-1) }
            }
            Text {
                anchors.centerIn: parent
                text: (view.at + 1) + " / " + view.starts.length
                font.family: Style.font; font.pixelSize: Style.small
            }
            Icon {
                objectName: "part-next"
                anchors.right: parent.right; anchors.rightMargin: Style.margin
                width: 112; height: 112
                text: Icons.chevronRight; size: 64; opacity: view.at < view.starts.length - 1 ? 1 : 0.3
                MouseArea { anchors.fill: parent; onClicked: view.turn(1) }
            }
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
