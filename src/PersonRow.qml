import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A row on Today: a marker, how late or how long, the name, the line, where it came from.
// Each cell aligns explicitly, so right to left mirrors them all alike, whatever
// direction a name or line is written in.
Rectangle {
    id: row
    property bool selected
    property string marker      // "square" late, "ring" past the rhythm
    property string when
    property real whenWidth: 116
    property string name
    property string line
    property string tag
    signal clicked()
    signal opened()

    Layout.fillWidth: true
    implicitHeight: 46
    color: selected ? theme.rule : "transparent"
    radius: Math.min(4, theme.radius)

    MouseArea {
        anchors.fill: parent
        onClicked: row.clicked()
        onDoubleClicked: row.opened()
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 14
        anchors.rightMargin: 12
        spacing: 0

        Item {
            Layout.preferredWidth: 18
            Layout.fillHeight: true
            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: 7
                height: 7
                radius: row.marker === "ring" ? 3.5 : 0
                color: row.marker === "square" ? theme.marker : "transparent"
                border.color: theme.marker
                border.width: row.marker === "ring" ? 1.5 : 0
                visible: row.marker !== ""
            }
        }
        Label {
            Layout.preferredWidth: row.whenWidth
            text: row.when
            horizontalAlignment: Text.AlignLeft
            color: theme.text
            font.pixelSize: theme.textSize + 2
            elide: Text.ElideRight
        }
        Label {
            Layout.preferredWidth: 176
            textFormat: Text.PlainText
            text: row.name
            horizontalAlignment: Text.AlignLeft
            color: theme.bright
            font.bold: true
            font.pixelSize: theme.textSize + 2
            elide: Text.ElideRight
        }
        Label {
            Layout.fillWidth: true
            text: row.line
            horizontalAlignment: Text.AlignLeft
            color: theme.text
            font.pixelSize: theme.textSize + 2
            elide: Text.ElideRight
        }
        Label {
            Layout.maximumWidth: 240
            Layout.leftMargin: 16
            text: row.tag
            horizontalAlignment: Text.AlignLeft
            color: theme.secondary
            font.pixelSize: theme.textSize + 1
            elide: Text.ElideRight
        }
    }
}
