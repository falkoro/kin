import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Words.js" as Words

// One sentence, email or job and what came of it, on Today and on Changes:
// where it came from, the quote, then a row per line written, each with Undo.
ColumnLayout {
    id: block
    property var group: ({})
    property int selected: -2        // the selected row; -1 the whole group, -2 none
    property bool undoAll: true
    property bool wide: false        // Changes: a column for whose record it is, the line's own words
    property int step: 0             // an import: the card shown
    signal pick(int row)
    signal openPerson(string id)

    readonly property var items: group.items || []
    readonly property bool waiting: group.kind === "waiting"
    readonly property bool imported: group.kind === "import"
    readonly property var cards: (group.cards || []).filter(c => c.waiting)
    readonly property var card: cards.length ? cards[Math.min(step, cards.length - 1)] : null
    readonly property int fresh: cards.filter(c => c.candidates.length === 0).length
    readonly property bool job: group.kind === "job"
    readonly property var jobInfo: group.job || ({})

    spacing: 10

    function escaped(text) {
        return String(text).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;");
    }

    // What a row says: "Coffee with Sanne Bakker", "Send quote, by Sun 10 Jan".
    function words(item) {
        switch (item.kind) {
        case "entry": {
            const name = escaped(item.name);
            switch (item.type) {
            case "mail in": return qsTr("Email from %1").arg(name);
            case "mail out": return qsTr("Email to %1").arg(name);
            case "call": return qsTr("Call with %1").arg(name);
            case "coffee": return qsTr("Coffee with %1").arg(name);
            case "meeting": return qsTr("Meeting with %1").arg(name);
            default: return qsTr("%1 with %2").arg(escaped(Words.type(item.type, "")).replace(/\.$/, "")).arg(name);
            }
        }
        case "followup": {
            const due = Words.due(item.due, backend.today);
            return item.due === backend.today ? qsTr("%1, today").arg(escaped(item.text))
                                              : qsTr("%1, by %2").arg(escaped(item.text)).arg(due);
        }
        case "fact":
            return item.was ? qsTr("%1: %2 <font color=\"%4\">(was %3)</font>").arg(escaped(item.key)).arg(escaped(item.value))
                                .arg(escaped(item.was)).arg(theme.secondary)
                            : qsTr("%1: %2").arg(escaped(item.key)).arg(escaped(item.value));
        case "outreach":
            return escaped(Words.outreach(item.text));
        case "refused":
            return escaped(item.name) + " <font color=\"" + theme.secondary + "\">" + escaped(item.text) + "</font>";
        default:
            return escaped(item.text);
        }
    }

    // On Changes the name has a column, so a row says only what was written.
    function wideWords(item) {
        switch (item.kind) {
        case "entry": {
            const type = Words.type(item.type, item.name).replace(/\.$/, "");
            return item.text ? qsTr("%1: %2").arg(escaped(type)).arg(escaped(item.text)) : escaped(type);
        }
        case "refused":
            return escaped(item.text);
        default:
            return words(item);
        }
    }

    // Where it came from.
    RowLayout {
        Layout.fillWidth: true
        Layout.leftMargin: block.wide ? 12 : 0
        Layout.rightMargin: block.wide ? 12 : 0
        spacing: 10
        Icon { name: Words.icon(block.group); color: theme.secondary }
        Label {
            horizontalAlignment: Text.AlignLeft
            textFormat: Text.PlainText
            Layout.fillWidth: true
            text: Words.source(block.group, backend.today, translator.language)
            color: theme.secondary
            font.pixelSize: theme.textSize + 1
            elide: Text.ElideRight
        }
        Row {
            visible: block.waiting || block.card !== null
            spacing: 8
            Rectangle { width: 7; height: 7; color: theme.marker; anchors.verticalCenter: parent.verticalCenter }
            Label { text: qsTr("waiting for you"); color: theme.text; font.pixelSize: theme.textSize + 1 }
        }
    }

    // The sentence, or the mail's subject.
    Label {
        horizontalAlignment: Text.AlignLeft
        textFormat: Text.PlainText
        Layout.fillWidth: true
        Layout.leftMargin: block.wide ? 12 : 0
        Layout.rightMargin: block.wide ? 12 : 0
        visible: text !== ""
        text: {
            const s = block.group.source || {};
            if (block.imported)
                return qsTr("%Ln people from %1", "", block.cards.length).arg(block.group.file);
            if (block.group.sentence)
                return qsTr("“%1”").arg(block.group.sentence);
            if (s.title)
                return qsTr("“%1”").arg(s.title);
            return "";
        }
        color: theme.bright
        font.pixelSize: theme.textSize + 3
        wrapMode: Text.Wrap
        lineHeight: 1.15
    }

    // An import: one card at a time, with who in Kin it may be.
    Label {
        horizontalAlignment: Text.AlignLeft
        textFormat: Text.PlainText
        Layout.fillWidth: true
        visible: block.card !== null && !block.wide
        text: block.card ? qsTr("Card %1 of %2: %3").arg(Math.min(block.step, block.cards.length - 1) + 1).arg(block.cards.length)
                               .arg([block.card.name].concat(block.card.emails, block.card.phones).join(" · ")) : ""
        color: theme.text
        font.pixelSize: theme.textSize + 2
        elide: Text.ElideRight
    }

    // Waiting: which person was meant. Nothing is written until you choose.
    Label {
        horizontalAlignment: Text.AlignLeft
        textFormat: Text.PlainText
        Layout.fillWidth: true
        visible: block.waiting && !block.wide
        text: qsTr("Which %1? Nothing is written until you choose.").arg(block.group.who || "")
        color: theme.text
        font.pixelSize: theme.textSize + 2
        wrapMode: Text.Wrap
    }
    Repeater {
        model: block.wide ? [] : block.waiting ? (block.group.candidates || []).concat([{ id: "", name: qsTr("New person"), why: "" }])
               : block.card ? block.card.candidates.concat([{ id: "", name: qsTr("New person"), why: "" }]) : []
        delegate: ColumnLayout {
            required property var modelData
            required property int index
            Layout.fillWidth: true
            spacing: 0
            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: theme.rule }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4
                Layout.bottomMargin: 4
                spacing: 14
                Label {
                    text: index + 1
                    color: theme.accentText
                    font.bold: true
                    font.pixelSize: theme.textSize + 2
                    Layout.preferredWidth: 14
                }
                Label {
                    textFormat: Text.PlainText
                    text: modelData.name
                    color: theme.bright
                    font.pixelSize: theme.textSize + 3
                }
                Label {
                    horizontalAlignment: Text.AlignLeft
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    text: modelData.id === "" ? qsTr("adds a person called %1").arg(block.card ? block.card.name : block.group.who || "")
                          : block.card ? qsTr("adds what the card has to %1").arg(modelData.name)
                          : modelData.org ? qsTr("%1 at %2").arg(Words.kind(modelData.kind, backend.kinds)).arg(modelData.org)
                          : Words.kind(modelData.kind, backend.kinds)
                    color: theme.secondary
                    font.pixelSize: theme.textSize + 1
                    elide: Text.ElideRight
                }
            }
        }
    }

    // The keys for the rest of an import.
    Label {
        horizontalAlignment: Text.AlignLeft
        Layout.fillWidth: true
        visible: block.card !== null && !block.wide
        text: block.fresh > 0 ? qsTr("Enter: next card · Shift+A: add the %Ln who match no one", "", block.fresh) : qsTr("Enter: next card")
        color: theme.secondary
        font.pixelSize: theme.textSize + 1
        wrapMode: Text.Wrap
    }

    // On Changes, an import is one row: how many cards, how many still wait.
    Rectangle {
        visible: block.imported && block.wide
        Layout.fillWidth: true
        implicitHeight: importRow.implicitHeight + 16
        color: "transparent"
        Rectangle { anchors.top: parent.top; width: parent.width; height: 1; color: theme.rule }
        RowLayout {
            id: importRow
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.leftMargin: 12
            anchors.rightMargin: 12
            spacing: 12
            Label { Layout.preferredWidth: 100; text: qsTr("Import"); color: theme.secondary; font.pixelSize: theme.textSize + 1 }
            Label {
                horizontalAlignment: Text.AlignLeft
                textFormat: Text.PlainText
                Layout.fillWidth: true
                text: qsTr("%Ln cards", "", (block.group.cards || []).length)
                color: theme.bright
                font.pixelSize: theme.textSize + 2
                elide: Text.ElideRight
            }
            Label {
                text: block.cards.length ? qsTr("%Ln waiting on Today", "", block.cards.length) : qsTr("all chosen")
                color: theme.secondary
                font.pixelSize: theme.textSize + 1
            }
        }
    }

    // On Changes, waiting is one row: the candidates by number, nothing written yet.
    Rectangle {
        visible: block.waiting && block.wide
        Layout.fillWidth: true
        implicitHeight: pendingRow.implicitHeight + 16
        color: block.selected === -1 ? theme.rule : "transparent"
        radius: Math.min(4, theme.radius)
        Rectangle { anchors.top: parent.top; width: parent.width; height: 1; color: theme.rule }
        MouseArea { anchors.fill: parent; onClicked: block.pick(-1) }
        RowLayout {
            id: pendingRow
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.leftMargin: 12
            anchors.rightMargin: 12
            spacing: 12
            Label { Layout.preferredWidth: 100; text: qsTr("Pending"); color: theme.secondary; font.pixelSize: theme.textSize + 1 }
            Label { textFormat: Text.PlainText; Layout.preferredWidth: 150; text: qsTr("%1 →").arg(block.group.who || ""); color: theme.bright; font.pixelSize: theme.textSize + 2; elide: Text.ElideRight }
            Repeater {
                model: block.waiting && block.wide ? (block.group.candidates || []).map(c => c.name).concat([qsTr("New person")]) : []
                delegate: KeyHint {
                    required property var modelData
                    required property int index
                    key: String(index + 1)
                    word: modelData
                    Layout.rightMargin: 10
                }
            }
            Item { Layout.fillWidth: true }
            Label { text: qsTr("nothing written yet"); color: theme.secondary; font.pixelSize: theme.textSize + 1 }
        }
    }

    // A job the agent is on, or what came of it.
    Label {
        horizontalAlignment: Text.AlignLeft
        Layout.fillWidth: true
        visible: block.job
        wrapMode: Text.Wrap
        font.pixelSize: theme.textSize + 2
        color: block.jobInfo.status === "done" ? theme.text : theme.secondary
        text: {
            const j = block.jobInfo;
            if (!block.job)
                return "";
            if (j.status === "queued")
                return qsTr("Waiting for %1…").arg(backend.agentName);
            if (j.status === "running")
                return qsTr("%1 is working on it…").arg(backend.agentName);
            switch (j.outcome) {
            case "not_logged_in": return qsTr("Claude Code isn't logged in. Run claude in a terminal to log in.");
            case "rate_limited": return qsTr("Claude is rate limited. Try again later.");
            case "timeout": return qsTr("Claude took too long and was stopped. Nothing it hadn't finished was written.");
            case "asked": return j.reply || "";
            default: return j.reply ? j.reply : qsTr("Something went wrong; nothing was written.");
            }
        }
    }
    RowLayout {
        visible: block.job && block.jobInfo.status === "done"
        spacing: 20
        KeyHint { key: "↵"; word: qsTr("put it back in the line") }
    }

    // A row per line written.
    Repeater {
        model: block.items
        delegate: Rectangle {
            required property var modelData
            required property int index
            Layout.fillWidth: true
            implicitHeight: row.implicitHeight + (block.wide ? 16 : 8)
            color: block.selected === index ? theme.rule : "transparent"
            radius: Math.min(4, theme.radius)

            Rectangle { anchors.top: parent.top; width: parent.width; height: 1; color: theme.rule; visible: block.selected !== index }
            MouseArea { anchors.fill: parent; onClicked: block.pick(index) }

            RowLayout {
                id: row
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: block.wide ? 12 : 0
                anchors.rightMargin: block.wide ? 12 : 0
                spacing: 12
                Label {
                    horizontalAlignment: Text.AlignLeft
                    Layout.preferredWidth: 100
                    text: Words.label(modelData)
                    color: theme.secondary
                    font.pixelSize: theme.textSize + 1
                    wrapMode: Text.Wrap
                }
                Label {
                    visible: block.wide
                    Layout.preferredWidth: 150
                    textFormat: Text.PlainText
                    text: modelData.name || ""
                    color: modelData.kind === "refused" ? theme.secondary : theme.bright
                    font.pixelSize: theme.textSize + 2
                    elide: Text.ElideRight
                }
                Label {
                    horizontalAlignment: Text.AlignLeft
                    Layout.fillWidth: true
                    text: block.wide ? block.wideWords(modelData) : block.words(modelData)
                    textFormat: Text.StyledText
                    color: modelData.kind === "refused" || modelData.undone ? theme.secondary : theme.bright
                    font.pixelSize: theme.textSize + 2
                    font.strikeout: modelData.undone
                    wrapMode: Text.Wrap
                }
                Label {
                    visible: modelData.kind !== "refused"
                    text: modelData.undone ? qsTr("Undone") : qsTr("Undo")
                    color: theme.secondary
                    font.pixelSize: theme.textSize + 1
                    MouseArea {
                        anchors.fill: parent
                        enabled: !modelData.undone
                        cursorShape: Qt.PointingHandCursor
                        onClicked: backend.undo(modelData.change, modelData.edit)
                    }
                }
            }
        }
    }

    RowLayout {
        visible: block.undoAll && (block.group.changes || []).length > 0 && block.items.length > 1
        Layout.fillWidth: true
        Layout.leftMargin: block.wide ? 12 : 0
        spacing: 12
        Label {
            text: qsTr("Undo all from this sentence")
            color: theme.secondary
            font.pixelSize: theme.textSize + 1
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: backend.undoAll(block.group.changes)
            }
        }
        Label { text: "Shift+U"; color: theme.accentText; font.bold: true; font.pixelSize: theme.textSize + 1 }
    }
}
