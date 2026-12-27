import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// w writes an e-mail to someone, Enter on a draft changes it. Saving only puts
// it in the outbox; sending is SendDialog's.
Popup {
    id: composer
    objectName: "composer"
    property var person: ({})
    property var draft: null
    property string problem
    // What was typed stays until it is saved, so Esc loses nothing.
    property string kept
    readonly property var addresses: person.emails || []
    readonly property var signature: opened ? backend.mailLooks("", backend.signature) : ({ html: "", signed: false })

    function write(person, draft) {
        composer.person = person;
        composer.draft = draft;
        composer.problem = "";
        // A draft that changed since, by an agent or elsewhere, is shown as it is now.
        const key = draft ? draft.id + draft.version : person.id;
        const again = kept === key;
        kept = key;
        address.model = addresses;
        if (!again) {
            subject.text = draft ? draft.quoted.subject : "";
            body.text = draft ? draft.quoted.text : "";
            address.currentIndex = Math.max(0, draft ? addresses.indexOf(draft.to) : 0);
        }
        open();
        (subject.text === "" ? subject : body).forceActiveFocus();
    }
    function save() {
        if (addresses.length)
            backend.saveDraft(person.id, draft ? draft.id : "", addresses[Math.max(0, address.currentIndex)], subject.text, body.text);
    }

    anchors.centerIn: Overlay.overlay
    width: Math.min(720, win.width - 80)
    height: Math.min(own.visible ? 720 : 560, win.height - 60)
    modal: true
    focus: true
    padding: 24
    onOpenedChanged: win.dialogOpen = opened
    background: Rectangle { color: theme.pane; border.color: theme.rule; radius: theme.radius }

    Connections {
        target: backend
        function onDrafted(problem) {
            composer.problem = problem;
            if (problem === "") {
                composer.kept = "";
                composer.close();
            }
        }
    }
    Shortcut { sequences: ["Ctrl+Return", "Ctrl+Enter"]; autoRepeat: false; enabled: composer.opened; onActivated: composer.save() }

    ColumnLayout {
        anchors.fill: parent
        spacing: 12
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        PlainLabel {
            horizontalAlignment: Text.AlignLeft
            Layout.fillWidth: true
            text: qsTr("E-mail to %1").arg(composer.person.name || "")
            font.bold: true
            font.pixelSize: theme.textSize + 4
            color: theme.bright
            elide: Text.ElideRight
        }
        PlainLabel {
            visible: composer.addresses.length < 2
            horizontalAlignment: Text.AlignLeft
            Layout.fillWidth: true
            text: composer.addresses.length ? composer.addresses[0] : qsTr("There is no e-mail address for them in Kin yet.")
            color: theme.secondary
            font.pixelSize: theme.textSize + 2
        }
        ComboBox {
            id: address
            objectName: "draftTo"
            visible: composer.addresses.length > 1
            Layout.fillWidth: true
            // Qt's own rows guess at HTML too, and one with a picture in it brings the window down.
            delegate: MenuItem {
                id: choice
                required property string modelData
                required property int index
                width: ListView.view.width
                highlighted: address.highlightedIndex === index
                Material.foreground: address.currentIndex === index ? address.Material.accent : address.Material.foreground
                contentItem: PlainLabel { text: choice.modelData; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight }
            }
        }
        TextField {
            id: subject
            objectName: "draftSubject"
            Layout.fillWidth: true
            placeholderText: qsTr("Subject")
            maximumLength: 200
            Material.roundedScale: theme.radius
            KeyNavigation.tab: body
            onAccepted: body.forceActiveFocus()
        }
        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            TextArea {
                id: body
                objectName: "draftText"
                placeholderText: qsTr("The e-mail, in plain text")
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.Wrap
                color: theme.bright
                font.pixelSize: theme.textSize + 2
                Material.roundedScale: theme.radius
                KeyNavigation.priority: KeyNavigation.BeforeItem
                KeyNavigation.tab: subject
                KeyNavigation.backtab: subject
            }
        }
        ColumnLayout {
            id: own
            visible: composer.signature.signed
            Layout.fillWidth: true
            spacing: 6
            PlainLabel {
                horizontalAlignment: Text.AlignLeft
                Layout.fillWidth: true
                text: qsTr("Your signature comes under it by itself:")
                color: theme.secondary
                font.pixelSize: theme.textSize + 1
                wrapMode: Text.Wrap
            }
            Flickable {
                Layout.fillWidth: true
                implicitHeight: Math.min(190, paper.implicitHeight)
                contentHeight: paper.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}
                MailPaper { id: paper; objectName: "draftSignature"; width: parent.width; html: composer.signature.html }
            }
        }
        PlainLabel {
            objectName: "draftProblem"
            visible: composer.problem !== ""
            horizontalAlignment: Text.AlignLeft
            Layout.fillWidth: true
            text: composer.problem
            color: theme.accentText
            font.pixelSize: theme.textSize + 2
            wrapMode: Text.Wrap
        }
        RowLayout {
            spacing: 24
            KeyHint { key: "Ctrl+↵"; word: qsTr("Save in the outbox"); opacity: composer.addresses.length ? 1 : 0.4 }
            KeyHint { key: "Esc"; word: qsTr("Cancel") }
        }
    }
}
