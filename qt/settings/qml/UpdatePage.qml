// System updates: state, progress bar, the packages an upgrade installs; apt's output only on request ("Details")
// and after a failure. S.checkUpdates / S.installUpdates (settings.h).
import QtQuick
import B6Ui

Item {
    id: u
    property bool details: false
    readonly property string st: S.updateState
    readonly property bool failed: st === "check-failed" || st === "install-failed"
    Component.onCompleted: S.updateOpen()
    onFailedChanged: if (failed) details = true

    readonly property string title:
        st === "checking" ? qsTr("Checking for updates …")
        : st === "uptodate" ? qsTr("The system is up to date")
        : st === "available" ? (S.updateCount === 1 ? qsTr("1 update available")
                                                    : qsTr("%1 updates available").arg(S.updateCount))
        : st === "installing" ? qsTr("Installing updates …")
        : st === "done" ? qsTr("Updates installed")
        : st === "check-failed" ? qsTr("The check failed")
        : st === "install-failed" ? qsTr("The update failed")
        : st === "offline" ? qsTr("No network connection")
        : S.updateChecked ? qsTr("Last check: %1").arg(S.updateChecked)
        : qsTr("Not checked yet")
    readonly property string sub: {
        if (S.updateBusy) return qsTr("Keep the reader switched on.")
        if (failed) return S.updateError
        if (st === "offline") return qsTr("Connect to WiFi, then check again.")
        if (st === "unknown") return ""             // the title says it
        let parts = []
        if (st === "done" && S.restartAdvised) parts.push(qsTr("Restart the reader to finish."))
        if (st === "available" && S.updateSize) parts.push(qsTr("Download: %1").arg(S.updateSize))
        if (S.updateChecked) parts.push(qsTr("Last check: %1").arg(S.updateChecked))
        return parts.join(" · ")
    }

    Column {
        id: head
        width: parent.width
        Item { width: 1; height: 24 }
        Item {
            width: parent.width; height: 136
            Icon {
                x: Style.margin; anchors.verticalCenter: parent.verticalCenter
                width: 96; size: 88
                text: u.st === "uptodate" || u.st === "done" ? Icons.check : Icons.systemUpdate
            }
            Column {
                x: Style.margin + 128; anchors.verticalCenter: parent.verticalCenter
                width: parent.width - x - Style.margin
                spacing: 6
                Text {
                    objectName: "update-title"
                    width: parent.width; elide: Text.ElideRight
                    text: u.title; font.family: Style.font; font.pixelSize: 40; font.bold: true
                }
                Text {
                    visible: text !== ""
                    width: parent.width; wrapMode: Text.Wrap; maximumLineCount: 2; elide: Text.ElideRight
                    text: u.sub; font.family: Style.font; font.pixelSize: Style.small; color: Style.gray
                }
            }
        }
        Item {
            visible: S.updateBusy
            width: parent.width; height: 104
            Rectangle {
                id: bar
                x: Style.margin; y: 8
                width: parent.width - 2 * Style.margin; height: 32; radius: 16
                border.width: Style.border; border.color: "black"
                Rectangle {
                    visible: S.updateProgress > 0
                    x: 7; y: 7; height: parent.height - 14; radius: height / 2
                    width: Math.max(height, (parent.width - 14) * Math.min(1, S.updateProgress))
                    color: "black"
                }
            }
            Text {
                x: Style.margin; y: 52
                width: parent.width - 2 * Style.margin - 120; elide: Text.ElideRight
                text: S.updateStage; font.family: Style.font; font.pixelSize: Style.small
            }
            Text {
                anchors.right: parent.right; anchors.rightMargin: Style.margin; y: 52
                text: Math.round(S.updateProgress * 100) + " %"; font.family: Style.font; font.pixelSize: Style.small
            }
        }
        Item {
            width: parent.width; height: Style.pill + 32
            Row {
                x: Style.margin; y: 8
                spacing: 24
                Btn {
                    objectName: "check"
                    text: qsTr("Check for updates")
                    enabled: !S.updateBusy
                    onClicked: { u.details = false; S.checkUpdates() }
                }
                Btn {
                    objectName: "wifi"
                    visible: u.st === "offline"
                    text: qsTr("WiFi")
                    onClicked: win.push("Wifi", qsTr("WiFi"))
                }
                Btn {
                    objectName: "install"
                    visible: u.st === "available"
                    primary: true
                    text: qsTr("Install")
                    onClicked: { u.details = false; S.installUpdates() }
                }
            }
            Btn {
                objectName: "details"
                anchors.right: parent.right; anchors.rightMargin: Style.margin; y: 8
                visible: S.updateLog !== ""
                width: 220
                text: u.details ? qsTr("Packages") : qsTr("Details")
                onClicked: u.details = !u.details
            }
        }
        Rectangle { width: parent.width; height: Style.line; color: "black" }
    }

    PagedList {
        visible: !u.details
        anchors.top: head.bottom; anchors.bottom: foot.top
        width: parent.width
        rowHeight: 100
        model: u.st === "available" || u.st === "installing" || u.st === "done" ? S.updatePackages : []
        delegate: Component {
            Item {
                readonly property var p: parent.rowData
                Text {
                    x: Style.margin; y: 12
                    width: parent.width - 2 * Style.margin - 180; elide: Text.ElideRight
                    text: p.name; font.family: Style.font; font.pixelSize: Style.small + 2
                }
                Text {
                    x: Style.margin; y: 54
                    width: parent.width - 2 * Style.margin - 180; elide: Text.ElideMiddle
                    text: p.from ? p.from + " → " + p.to : qsTr("new: %1").arg(p.to)
                    font.family: Style.font; font.pixelSize: Style.small - 4; color: Style.gray
                }
                Text {
                    anchors.right: parent.right; anchors.rightMargin: Style.margin
                    anchors.verticalCenter: parent.verticalCenter
                    text: p.size; font.family: Style.font; font.pixelSize: Style.small; color: Style.gray
                }
                Rectangle {
                    anchors.bottom: parent.bottom; x: Style.margin
                    width: parent.width - 2 * Style.margin; height: Style.line; color: "black"
                }
            }
        }
    }
    Item {
        visible: u.details
        anchors.top: head.bottom; anchors.bottom: foot.top
        anchors.topMargin: 12; anchors.bottomMargin: 12
        width: parent.width
        clip: true
        Text {
            objectName: "update-log"
            anchors.bottom: parent.bottom
            x: Style.margin; width: parent.width - 2 * Style.margin
            wrapMode: Text.WrapAnywhere
            text: S.updateLog
            font.family: "monospace"; font.pixelSize: 20
        }
    }
    Note {
        id: foot
        anchors.bottom: parent.bottom; anchors.bottomMargin: 20
        small: true
        text: (u.failed || u.st === "offline") && S.updateChecked
              ? qsTr("Last successful check: %1").arg(S.updateChecked) : qsTr("Debian and Bigme B6 Linux packages")
    }
}
