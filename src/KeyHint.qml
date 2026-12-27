import QtQuick
import QtQuick.Controls

// A key and what it does: "d done". The key is never translated.
Row {
    property string key
    property string word
    spacing: 5

    PlainLabel {
        text: parent.key
        color: theme.accentText
        font.bold: true
        font.pixelSize: theme.textSize + 1
    }
    PlainLabel {
        text: parent.word
        color: theme.secondary
        font.pixelSize: theme.textSize + 1
    }
}
