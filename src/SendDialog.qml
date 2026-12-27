import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Words.js" as Words

// The last look: the mail exactly as it will go, and the one key that sends
// it. It holds the draft as it was when it opened, so what is on the screen is
// what is sent; Kin refuses when the draft changed meanwhile, and shows it
// again. For a mail Kin isn't sure about, it asks what came of it instead.
Popup {
    id: dialog
    objectName: "send"
    property var draft: ({})
    property bool changed: false
    // Not at once, so a key still held down from before never sends.
    property bool armed: false
    readonly property bool unsure: draft.state === "unsure"
    readonly property string blocked: unsure ? "" : draft.state === "sending" ? qsTr("being sent") : draft.problem || backend.cantSend

    function look(draft, changed) {
        dialog.draft = draft;
        dialog.changed = changed;
        flick.contentY = 0;
        open();
    }
    function scroll(by) {
        flick.contentY = Math.max(0, Math.min(Math.max(0, flick.contentHeight - flick.height), flick.contentY + by));
    }

    anchors.centerIn: Overlay.overlay
    width: Math.min(720, win.width - 80)
    height: Math.min(620, win.height - 60)
    modal: true
    focus: true
    padding: 28
    onOpenedChanged: {
        win.dialogOpen = opened;
        armed = false;
    }
    background: Rectangle { color: theme.pane; border.color: theme.rule; radius: theme.radius }

    Timer { interval: 500; running: dialog.opened && !dialog.armed; onTriggered: dialog.armed = true }

    Shortcut {
        sequences: ["Ctrl+Return", "Ctrl+Enter"]
        autoRepeat: false
        enabled: dialog.opened && dialog.armed && !dialog.unsure && dialog.blocked === ""
        onActivated: { dialog.close(); backend.sendDraft(dialog.draft); }
    }
    Shortcut { sequence: "1"; enabled: dialog.opened && dialog.armed && dialog.unsure; onActivated: { dialog.close(); backend.settleDraft(dialog.draft, true); } }
    Shortcut { sequence: "2"; enabled: dialog.opened && dialog.armed && dialog.unsure; onActivated: { dialog.close(); backend.settleDraft(dialog.draft, false); } }
    Shortcut { sequence: "Down"; enabled: dialog.opened; onActivated: dialog.scroll(60) }
    Shortcut { sequence: "Up"; enabled: dialog.opened; onActivated: dialog.scroll(-60) }

    ColumnLayout {
        anchors.fill: parent
        spacing: 12
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        Label {
            horizontalAlignment: Text.AlignLeft
            Layout.fillWidth: true
            text: dialog.unsure ? qsTr("Was this e-mail sent?") : qsTr("Send this e-mail?")
            font.bold: true
            font.pixelSize: theme.textSize + 6
            color: theme.bright
        }
        Label {
            horizontalAlignment: Text.AlignLeft
            Layout.fillWidth: true
            Layout.topMargin: -6
            textFormat: Text.PlainText
            text: dialog.draft.id ? Words.writtenBy(dialog.draft, backend.today, translator.language) : ""
            color: theme.secondary
            font.pixelSize: theme.textSize + 2
        }
        Label {
            objectName: "sendNote"
            visible: text !== ""
            horizontalAlignment: Text.AlignLeft
            Layout.fillWidth: true
            text: dialog.unsure ? qsTr("Kin started sending it and doesn't know what came of it. Look for it in your Sent folder, then say.")
                  : dialog.changed ? qsTr("The draft changed after you read it, so nothing was sent. This is how it is now.") : ""
            color: theme.accentText
            font.pixelSize: theme.textSize + 2
            wrapMode: Text.Wrap
        }

        GridLayout {
            Layout.fillWidth: true
            Layout.fillHeight: false
            columns: 2
            columnSpacing: 18
            rowSpacing: 6
            Repeater {
                model: [[qsTr("From"), backend.mailFrom], [qsTr("To"), dialog.draft.id ? qsTr("%1, %2").arg(dialog.draft.person.name).arg(dialog.draft.to) : ""],
                        [qsTr("Subject"), dialog.draft.quoted ? dialog.draft.quoted.subject : ""]]
                       .reduce((cells, row) => row[1] === "" ? cells : cells.concat([[row[0], false], [row[1], true]]), [])
                delegate: Label {
                    required property var modelData
                    objectName: modelData[1] ? "sendField" : ""
                    horizontalAlignment: Text.AlignLeft
                    Layout.fillWidth: modelData[1]
                    Layout.alignment: Qt.AlignTop
                    textFormat: Text.PlainText
                    text: modelData[0]
                    color: modelData[1] ? theme.bright : theme.secondary
                    font.pixelSize: theme.textSize + 2
                    wrapMode: modelData[1] ? Text.WrapAtWordBoundaryOrAnywhere : Text.NoWrap
                }
            }
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: theme.rule }
        Flickable {
            id: flick
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentHeight: text.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: flick.contentHeight > flick.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            Label {
                id: text
                objectName: "sendText"
                width: flick.width - 14
                textFormat: Text.PlainText
                text: dialog.draft.quoted ? dialog.draft.quoted.text : ""
                color: theme.text
                font.pixelSize: theme.textSize + 2
                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            }
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: theme.rule }
        Label {
            objectName: "sendBlocked"
            horizontalAlignment: Text.AlignLeft
            Layout.fillWidth: true
            visible: !dialog.unsure
            textFormat: Text.PlainText
            text: dialog.blocked !== "" ? dialog.blocked.charAt(0).toUpperCase() + dialog.blocked.slice(1) : qsTr("A sent e-mail can't be taken back.")
            color: dialog.blocked !== "" ? theme.accentText : theme.secondary
            font.pixelSize: theme.textSize + 1
            wrapMode: Text.Wrap
        }
        RowLayout {
            spacing: 24
            KeyHint { visible: !dialog.unsure && dialog.blocked === ""; key: "Ctrl+↵"; word: qsTr("Send") }
            KeyHint { visible: dialog.unsure; key: "1"; word: qsTr("It was sent") }
            KeyHint { visible: dialog.unsure; key: "2"; word: qsTr("It wasn't sent") }
            KeyHint { key: "Esc"; word: qsTr("Cancel") }
        }
    }
}
