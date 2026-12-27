import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Words.js" as Words

// The last look: the mail as its receiver gets it, with your signature, and
// the one key that sends it. p switches to its plain version. It holds the
// draft and the signature as they were when it opened, so what is on the
// screen is what is sent; Kin refuses when either changed meanwhile, and shows it
// again. For a mail Kin isn't sure about, it asks what came of it instead.
Popup {
    id: dialog
    objectName: "send"
    property var draft: ({})
    property var signature: ({})
    property bool plain: false
    property bool changed: false
    // Not at once, so a key still held down from before never sends.
    property bool armed: false
    readonly property bool unsure: draft.state === "unsure"
    readonly property string blocked: unsure ? "" : draft.state === "sending" ? qsTr("being sent") : draft.problem || looks.problem || backend.cantSend
    readonly property var looks: draft.quoted ? backend.mailLooks(draft.quoted.text, signature) : ({ html: "", text: "", links: [], problem: "" })

    function look(draft, changed) {
        dialog.draft = draft;
        dialog.signature = backend.signature;
        dialog.plain = false;
        dialog.changed = changed;
        flick.contentY = 0;
        open();
    }
    // Both at once, so a "%2" in the text stays what it is.
    function filled(words, first, second) {
        return words.split(/(%[12])/).map(p => p === "%1" ? first : p === "%2" ? second : p).join("");
    }
    function scroll(by) {
        flick.contentY = Math.max(0, Math.min(Math.max(0, flick.contentHeight - flick.height), flick.contentY + by));
    }

    anchors.centerIn: Overlay.overlay
    width: Math.min(720, win.width - 80)
    height: Math.min(760, win.height - 60)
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
        onActivated: { dialog.close(); backend.sendDraft(dialog.draft, dialog.signature); }
    }
    Shortcut { sequence: "1"; enabled: dialog.opened && dialog.armed && dialog.unsure; onActivated: { dialog.close(); backend.settleDraft(dialog.draft, true); } }
    Shortcut { sequence: "2"; enabled: dialog.opened && dialog.armed && dialog.unsure; onActivated: { dialog.close(); backend.settleDraft(dialog.draft, false); } }
    Shortcut { sequence: "P"; enabled: dialog.opened; onActivated: { dialog.plain = !dialog.plain; flick.contentY = 0; } }
    Shortcut { sequence: "O"; enabled: dialog.opened && dialog.looks.problem === ""; onActivated: backend.openMail(dialog.draft.quoted.text, dialog.signature) }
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
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: false
            Layout.topMargin: -6
            spacing: 2
            Repeater {
                model: [dialog.draft.id ? Words.writtenBy(dialog.draft, backend.today, translator.language) : "", Words.signedBy(dialog.signature, backend.today, translator.language)]
                delegate: Label {
                    required property string modelData
                    required property int index
                    objectName: index ? "sendSigned" : ""
                    visible: modelData !== ""
                    horizontalAlignment: Text.AlignLeft
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: modelData
                    color: theme.secondary
                    font.pixelSize: theme.textSize + 2
                    wrapMode: Text.Wrap
                }
            }
        }
        Label {
            objectName: "sendNote"
            visible: text !== ""
            horizontalAlignment: Text.AlignLeft
            Layout.fillWidth: true
            text: dialog.unsure ? qsTr("Kin started sending it and doesn't know what came of it. Look for it in your Sent folder, then say.")
                  : dialog.changed ? qsTr("The draft or your signature changed after you read it, so nothing was sent. This is how it is now.") : ""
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
            contentHeight: dialog.plain ? text.implicitHeight : paper.implicitHeight + (targets.visible ? targets.implicitHeight + 12 : 0)
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: flick.contentHeight > flick.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            MailPaper {
                id: paper
                objectName: "sendPaper"
                visible: !dialog.plain
                width: flick.width - 14
                html: dialog.looks.html
            }
            // Where each link goes whose words don't say so, and the words that
            // stand in for a picture: what the mail itself doesn't show.
            Label {
                id: targets
                objectName: "sendLinks"
                visible: !dialog.plain && text !== ""
                anchors.top: paper.bottom
                anchors.topMargin: 12
                horizontalAlignment: Text.AlignLeft
                width: flick.width - 14
                textFormat: Text.PlainText
                text: (dialog.looks.links || []).map(l => l.text ? dialog.filled(qsTr("“%1” links to %2"), l.text, Words.ltr(l.target)) : qsTr("The picture links to %1").arg(Words.ltr(l.target)))
                      .concat((dialog.looks.alts || []).map(a => dialog.filled(qsTr("Without pictures, “%1” reads: “%2”"), a.image, a.text))).join("\n")
                color: theme.text
                font.pixelSize: theme.textSize + 1
                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            }
            Label {
                id: text
                objectName: "sendText"
                visible: dialog.plain
                width: flick.width - 14
                textFormat: Text.PlainText
                text: dialog.looks.text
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
            KeyHint { key: "p"; word: dialog.plain ? qsTr("As it looks") : qsTr("As plain text") }
            KeyHint { visible: dialog.looks.problem === ""; key: "o"; word: qsTr("Open in the browser") }
            KeyHint { key: "Esc"; word: qsTr("Cancel") }
        }
    }
}
