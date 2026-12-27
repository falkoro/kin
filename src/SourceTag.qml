import QtQuick
import QtQuick.Controls
import "Words.js" as Words

// Where a line came from, in words: "you told Claude, 4 Dec".
PlainLabel {
    property string via
    property string person
    text: Words.via(via, person, translator.language, backend.today)
    color: theme.secondary
    font.pixelSize: theme.textSize + 1
    elide: Text.ElideRight
}
