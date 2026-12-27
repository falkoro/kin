import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Words.js" as Words

// g: where someone stands in outreach, one number key each.
Popup {
    id: dialog
    objectName: "stand"
    property var person: ({})
    readonly property var statuses: ["to contact", "contacted", "replied", "not interested", "none"]

    function ask(person) {
        dialog.person = person;
        open();
    }

    anchors.centerIn: Overlay.overlay
    modal: true
    focus: true
    padding: 24
    onOpenedChanged: win.dialogOpen = opened
    background: Rectangle { color: theme.pane; border.color: theme.rule; radius: theme.radius }

    ColumnLayout {
        spacing: 14
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true
        Label {
            textFormat: Text.PlainText
            text: qsTr("Where does %1 stand?").arg(dialog.person.name || "")
            font.bold: true
            font.pixelSize: theme.textSize + 4
            color: theme.bright
        }
        Repeater {
            model: dialog.statuses
            delegate: KeyHint {
                id: choice
                required property string modelData
                required property int index
                key: String(index + 1)
                word: Words.outreach(modelData === "none" ? "" : modelData, translator.language)
                Shortcut {
                    sequence: choice.key
                    enabled: dialog.opened
                    onActivated: { backend.setOutreach(dialog.person.id, choice.modelData); dialog.close(); }
                }
            }
        }
        KeyHint { key: "Esc"; word: qsTr("Cancel") }
    }
}
