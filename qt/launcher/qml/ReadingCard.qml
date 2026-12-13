import QtQuick

// "Continue reading": the last book of KOReader (b6home plugin: /var/lib/b6/lastbook + cover). Cover left when
// the card is tall enough, title, author, progress bar; a tap opens the book (or KOReader without one).
Rectangle {
    id: card
    border.color: "black"; border.width: 3; radius: 12
    readonly property var book: launcher.continueReading
    readonly property bool hasBook: book.path !== undefined
    readonly property bool showCover: hasBook && book.cover !== undefined && height >= 220
    readonly property int pct: hasBook && book.percent >= 0 ? Math.round(book.percent * 100) : -1
    readonly property bool hasAuthor: hasBook && (book.author || "") !== ""
    // the text column must end above the progress bar (landscape: the card is lower): two title lines only
    // when they fit, then the "Continue reading" header only when it fits
    FontMetrics { id: fmTitle; font.pixelSize: 40; font.bold: true }
    FontMetrics { id: fmSmall; font.pixelSize: 28 }
    readonly property real avail: height - 48 - (pct >= 0 ? 50 : 0)
    readonly property real authorH: hasAuthor ? fmSmall.height + 10 : 0
    readonly property bool showHeader: fmSmall.height + 10 + fmTitle.height + authorH <= avail
    readonly property int titleLines: showCover && (showHeader ? fmSmall.height + 10 : 0) + 2 * fmTitle.height
                                      + authorH <= avail ? 2 : 1

    Rectangle {
        id: coverBox
        visible: card.showCover
        x: 24; y: 24
        height: card.height - 48; width: Math.round(height * 240 / 340)
        border.color: "black"; border.width: cover.status === Image.Ready ? 0 : 2
        Image {
            id: cover
            anchors.fill: parent
            fillMode: Image.PreserveAspectFit
            sourceSize: Qt.size(width, height)
            source: card.showCover ? card.book.cover : ""
            cache: false
        }
    }
    Column {
        id: textCol
        anchors { left: coverBox.visible ? coverBox.right : parent.left; right: parent.right; top: parent.top; margins: 24 }
        spacing: 10
        Text { text: "Continue reading"; font.pixelSize: 28; color: "#444"; visible: card.showHeader }
        Text {
            width: parent.width
            text: card.hasBook ? card.book.title : "No book opened in KOReader yet"
            font.pixelSize: 40; font.bold: true; elide: Text.ElideRight
            wrapMode: Text.Wrap; maximumLineCount: card.titleLines
        }
        Text {
            width: parent.width
            visible: card.hasAuthor
            text: card.hasBook ? card.book.author || "" : ""
            font.pixelSize: 28; elide: Text.ElideRight
        }
    }
    Item {   // progress: bar and percent at the bottom of the text column
        id: progress
        visible: card.pct >= 0
        anchors { left: coverBox.visible ? coverBox.right : parent.left; right: parent.right; bottom: parent.bottom; margins: 24 }
        height: 40
        Rectangle {
            id: track
            anchors { left: parent.left; right: pctText.left; rightMargin: 20; verticalCenter: parent.verticalCenter }
            height: 14; radius: 7
            border.color: "black"; border.width: 2
            Rectangle { height: parent.height; radius: 7; color: "black"; width: Math.max(height, parent.width * card.pct / 100) }
        }
        Text {
            id: pctText
            anchors { right: parent.right; verticalCenter: parent.verticalCenter }
            text: card.pct + " %"; font.pixelSize: 28
        }
    }
    // self-check (tools/tests/test_qt_launcher.py, portrait and landscape)
    readonly property bool overlap: progress.visible && textCol.y + textCol.height > progress.y
    Timer {   // bindings settle in steps (construction, book data): only a lasting overlap counts
        interval: 300; running: card.overlap
        onTriggered: if (card.overlap) console.warn("reading card: text overlaps the progress bar, height",
                                                    card.height, "text", textCol.height, "lines", card.titleLines)
    }
    MouseArea {
        anchors.fill: parent
        onClicked: card.hasBook ? launcher.openLastBook() : launcher.launch("koreader")
    }
}
