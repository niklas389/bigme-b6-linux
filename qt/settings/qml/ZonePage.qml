// Time zone: regions, then the cities of one region (paged).
import QtQuick
import B6Ui

PagedList {
    readonly property string region: win.top.arg.region
    model: region === "" ? S.zoneRegions() : S.zoneCities(region)
    delegate: Component {
        NavRow {
            readonly property string zn: parent.rowData
            readonly property string full: win.top.arg.region === "" ? zn : win.top.arg.region + "/" + zn
            objectName: "zone-" + zn
            label: zn.replace(/_/g, " ").replace(/\//g, " / ")
            chevron: win.top.arg.region === "" && zn !== "UTC"
            value: S.time.zone === full || (S.time.zone || "").startsWith(full + "/") ? "✓" : ""
            onClicked: {
                if (win.top.arg.region === "" && zn !== "UTC") { win.push("Zone", zn.replace(/_/g, " "), { region: zn }); return }
                S.setZone(full)
                win.stack = win.stack.slice(0, win.stack.length - (win.top.arg.region === "" ? 1 : 2))
            }
        }
    }
}
