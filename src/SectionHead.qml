import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// "Owed  9, oldest first" with its keys on the far side.
RowLayout {
    property string title
    property string detail
    property var hints: []
    Layout.fillWidth: true
    Layout.preferredHeight: 44
    Layout.leftMargin: 12
    Layout.rightMargin: 12
    spacing: 12

    PlainLabel {
        text: parent.title
        font.bold: true
        font.pixelSize: theme.textSize + 3
        color: theme.bright
    }
    PlainLabel {
        Layout.fillWidth: true
        text: parent.detail
        horizontalAlignment: Text.AlignLeft
        color: theme.secondary
        font.pixelSize: theme.textSize + 2
        elide: Text.ElideRight
    }
    Repeater {
        model: parent.hints
        delegate: KeyHint {
            required property var modelData
            key: modelData[0]
            word: modelData[1]
            Layout.leftMargin: 8
        }
    }
}
