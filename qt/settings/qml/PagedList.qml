// A list in pages (no scrolling on e-ink): as many rows as fit, "‹ n / m ›" at the bottom. model: a JS array;
// delegate: a Component; its item reads parent.rowData (the entry) and parent.rowIndex (index in the whole model).
import QtQuick
import B6Ui

Item {
    id: pl
    property var model: []
    property Component delegate
    property int rowHeight: 112
    property int page: 0
    readonly property int fitAll: Math.max(1, Math.floor(height / rowHeight))
    readonly property int perPage: model.length <= fitAll ? fitAll : Math.max(1, Math.floor((height - 112) / rowHeight))
    readonly property int pageCount: Math.max(1, Math.ceil(model.length / perPage))
    onModelChanged: if (page >= pageCount) page = pageCount - 1

    Column {
        width: parent.width
        Repeater {
            model: pl.model.slice(pl.page * pl.perPage, (pl.page + 1) * pl.perPage)
            Loader {
                required property var modelData
                required property int index
                width: pl.width
                height: pl.rowHeight
                sourceComponent: pl.delegate
                property var rowData: modelData
                property int rowIndex: pl.page * pl.perPage + index
            }
        }
    }
    Item {
        visible: pl.pageCount > 1
        anchors.bottom: parent.bottom
        width: parent.width; height: 112
        Rectangle { width: parent.width; height: Style.line; color: "black" }
        Icon {
            x: Style.margin; width: 112; height: 112
            text: Icons.chevronLeft; size: 64; opacity: pl.page > 0 ? 1 : 0.3
            MouseArea { anchors.fill: parent; onClicked: if (pl.page > 0) pl.page-- }
        }
        Text {
            anchors.centerIn: parent
            text: (pl.page + 1) + " / " + pl.pageCount
            font.family: Style.font; font.pixelSize: Style.small
        }
        Icon {
            anchors.right: parent.right; anchors.rightMargin: Style.margin
            width: 112; height: 112
            objectName: "next-page"
            text: Icons.chevronRight; size: 64; opacity: pl.page < pl.pageCount - 1 ? 1 : 0.3
            MouseArea { anchors.fill: parent; onClicked: if (pl.page < pl.pageCount - 1) pl.page++ }
        }
    }
}
