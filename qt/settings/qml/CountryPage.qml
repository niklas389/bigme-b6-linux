// WiFi country (regulatory domain): automatic from the time zone, or one country.
import QtQuick
import B6Ui

Item {
    readonly property var list: [["auto", qsTr("Automatic (time zone)")]].concat(Wifi.countries())
    PagedList {
        anchors.fill: parent
        model: parent.list
        delegate: Component {
            NavRow {
                readonly property var c: parent.rowData
                objectName: "country-" + c[0]
                label: c[1]; value: c[0] === "auto" ? (Wifi.countryAuto ? "✓" : "") : (!Wifi.countryAuto && Wifi.country === c[0] ? "✓ " + c[0] : c[0])
                chevron: false
                onClicked: { Wifi.setCountry(c[0]); win.pop() }
            }
        }
    }
}
