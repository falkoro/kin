import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Every shortcut, in three columns over a dark scrim.
Popup {
    id: overlay
    objectName: "keys"
    anchors.centerIn: Overlay.overlay
    width: Math.min(1150, (Overlay.overlay ? Overlay.overlay.width : 1200) - 80)
    modal: true
    focus: true
    padding: 24
    background: Rectangle { color: theme.background; border.color: theme.rule; radius: theme.radius }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }

    // A modal popup takes the window's shortcuts, so ? closes it from here.
    Shortcut { sequence: "?"; enabled: overlay.opened; onActivated: overlay.close() }

    readonly property var columns: [
        { title: qsTr("Everywhere"), keys: [
            ["Space", qsTr("Tell Kin what happened")], ["Esc", qsTr("Leave the line, or go back")],
            ["/", qsTr("Search people")], ["t  p  c", qsTr("Today, People, Changes")],
            ["Ctrl+Z", qsTr("Undo your last action")], ["Ctrl+Shift+Z", qsTr("Redo")],
            ["b", qsTr("Outreach")],
            ["i", qsTr("Import contacts from a .vcf file")],
            ["?", qsTr("Show or hide the shortcuts")], ["Q", qsTr("Quit")]] },
        { title: qsTr("Owed, Going quiet, People"), keys: [
            ["↑  ↓", qsTr("Move")], ["←  →", qsTr("Between Today's columns")], ["↵", qsTr("Open their page")],
            ["d", qsTr("Done")], ["s", qsTr("Snooze to tomorrow; again for a week")],
            ["n", qsTr("Not now; ask again next month")], ["r", qsTr("Drop the rhythm for this person")],
            ["x", qsTr("Clear the deck of late items")], ["Tab", qsTr("Next kind of person")]] },
        { title: qsTr("To review, Changes, a person"), keys: [
            ["1  2  3", qsTr("Choose who a sentence meant")], ["Del", qsTr("Drop a waiting sentence")],
            ["↵  Shift+A", qsTr("Next imported card; add everyone new")],
            ["u", qsTr("Undo the selected change")], ["Shift+U", qsTr("Undo all from that sentence or email")],
            ["o", qsTr("Open where it came from")], ["e", qsTr("Edit their file")],
            ["Shift+E", qsTr("Edit the private facts")], ["m", qsTr("Merge with another person")],
            ["Shift+Del", qsTr("Forget this person")], ["a", qsTr("Mark all as seen")]] }
    ]
    readonly property var outreach: [
        ["w", capital(qsTr("write e-mail"))], ["g", capital(qsTr("where they stand"))],
        ["Shift+S", capital(qsTr("read and send"))], ["↵  Del", qsTr("Change or drop a draft")]]
    function capital(text) { return text.charAt(0).toUpperCase() + text.slice(1); }

    component Key: RowLayout {
        property var pair
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        spacing: 12
        PlainLabel {
            Layout.preferredWidth: 104
            text: parent.pair[0]
            color: theme.accentText
            font.bold: true
            font.pixelSize: theme.textSize + 2
        }
        PlainLabel {
            Layout.fillWidth: true
            text: parent.pair[1]
            color: theme.text
            font.pixelSize: theme.textSize + 2
            wrapMode: Text.Wrap
        }
    }

    ColumnLayout {
        width: parent.width
        spacing: 20
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        RowLayout {
            Layout.fillWidth: true
            spacing: 32
            Repeater {
                model: overlay.columns
                delegate: ColumnLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    Layout.alignment: Qt.AlignTop
                    spacing: 9
                    PlainLabel {
                        text: modelData.title
                        font.bold: true
                        font.pixelSize: theme.textSize + 2
                        color: theme.bright
                        Layout.bottomMargin: 4
                    }
                    Repeater {
                        model: modelData.keys
                        delegate: Key {
                            required property var modelData
                            pair: modelData
                        }
                    }
                }
            }
        }
        PlainLabel {
            text: qsTr("Outreach")
            font.bold: true
            font.pixelSize: theme.textSize + 2
            color: theme.bright
        }
        GridLayout {
            Layout.fillWidth: true
            Layout.topMargin: -7
            columns: 3
            columnSpacing: 32
            rowSpacing: 9
            Repeater {
                model: overlay.outreach
                delegate: Key {
                    required property var modelData
                    pair: modelData
                }
            }
        }
        PlainLabel {
            Layout.fillWidth: true
            text: qsTr("Single keys rest while the line has the keyboard. Space gives it the keyboard, Esc takes it back.")
            color: theme.secondary
            font.pixelSize: theme.textSize + 1
            wrapMode: Text.Wrap
        }
    }
}
