import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Words.js" as Words

// Everything written, grouped by the sentence or email that started it, with
// the selected line's before and after beside it.
Item {
    id: page
    property bool active
    signal open(string id)
    function clear() {}
    function focusSearch() {}

    property int sel: 0
    // Rows you can move through: a waiting group, or a line written.
    readonly property var targets: {
        const t = [];
        backend.changes.forEach((g, gi) => {
            if (g.kind === "waiting")
                t.push({ g: gi, i: -1 });
            else
                g.items.forEach((it, ii) => t.push({ g: gi, i: ii }));
        });
        return t;
    }
    readonly property var target: targets.length ? targets[Math.min(sel, targets.length - 1)] : null
    readonly property var group: target ? backend.changes[target.g] : null
    readonly property var item: group && target.i >= 0 && group.items ? group.items[target.i] || null : null
    // The first group you had already seen when you last looked.
    readonly property int seenIndex: {
        if (!backend.seenAt)
            return -1;
        const seen = Date.parse(backend.seenAt);
        const i = backend.changes.findIndex(g => Date.parse(g.at) <= seen);
        return i > 0 ? i : -1;
    }

    function move(by) {
        sel = Math.max(0, Math.min(targets.length - 1, sel + by));
    }
    function section(kind) {
        switch (kind) {
        case "entry": return qsTr("Timeline");
        case "followup": return qsTr("Next");
        case "fact": return qsTr("Facts");
        default: return "";
        }
    }
    // The part of the stored call that made this line.
    function callPart(item) {
        const c = item.call || {};
        if (!item.op || c.who === undefined)
            return "";
        const show = list => JSON.stringify(list).replace(/"(\w+)":/g, "$1: ").replace(/,(?=\w+: )/g, ", ");
        let part = "";
        if (item.kind === "fact") {
            const f = (c.facts || []).filter(f => f.key === item.key);
            part = f.length ? "facts: " + show(f) : "";
        } else if (item.kind === "followup") {
            const f = (c.followups || []).filter(f => f.text === item.text);
            part = f.length ? "followups: " + show(f) : "";
        } else if (item.kind === "entry" && c.entry) {
            part = "entry: " + show(c.entry);
        } else if (item.kind === "refused") {
            part = ["facts", "followups", "entry"].filter(k => c[k]).map(k => k + ": " + show(c[k])).join(",\n  ");
        }
        return item.op + "(who: " + JSON.stringify(c.who) + (part ? ", …\n  " + part + ",\n  …)" : ", …)");
    }

    Shortcut { sequence: "Up"; enabled: page.active; onActivated: page.move(-1) }
    Shortcut { sequence: "Down"; enabled: page.active; onActivated: page.move(1) }
    Shortcut { sequence: "Return"; enabled: page.active && page.item !== null && (page.item.person || "") !== ""; onActivated: page.open(page.item.person) }
    Shortcut { sequence: "U"; enabled: page.active && page.item !== null && page.item.kind !== "refused" && !page.item.undone; onActivated: backend.undo(page.item.change, page.item.edit) }
    Shortcut { sequence: "Shift+U"; enabled: page.active && page.group !== null && page.group.kind === "changes"; onActivated: backend.undoAll(page.group.changes) }
    Shortcut { sequence: "O"; enabled: page.active && page.group !== null; onActivated: backend.openSource(page.group.source || {}) }
    Shortcut { sequence: "E"; enabled: page.active && page.item !== null && (page.item.file || "") !== ""; onActivated: backend.editFile(page.item.file) }
    Shortcut { sequence: "1"; enabled: page.active && page.group !== null && page.group.kind === "waiting"; onActivated: backend.choose(page.group.pending, 0) }
    Shortcut {
        sequence: "2"
        enabled: page.active && page.group !== null && page.group.kind === "waiting" && page.group.candidates.length >= 1
        onActivated: backend.choose(page.group.pending, 1)
    }
    Shortcut {
        sequence: "3"
        enabled: page.active && page.group !== null && page.group.kind === "waiting" && page.group.candidates.length >= 2
        onActivated: backend.choose(page.group.pending, 2)
    }
    Shortcut { sequence: "Del"; enabled: page.active && page.group !== null && page.group.kind === "waiting"; onActivated: backend.dropPending(page.group.pending) }

    RowLayout {
        anchors.fill: parent
        spacing: 36

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            SectionHead {
                Layout.topMargin: 8
                title: qsTr("Journal")
                detail: qsTr("by the sentence or email that started them")
                hints: [["u", qsTr("undo")], ["o", qsTr("open the source")]]
            }

            Flickable {
                id: flick
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentHeight: groups.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds

                ColumnLayout {
                    id: groups
                    width: parent.width
                    spacing: 0

                    Label {
                        objectName: "changesEmpty"
                        visible: backend.changes.length === 0
                        Layout.leftMargin: 12
                        Layout.topMargin: 6
                        text: qsTr("Nothing written yet.")
                        color: theme.secondary
                        font.pixelSize: theme.textSize + 2
                    }
                    Repeater {
                        model: backend.changes
                        delegate: ColumnLayout {
                            required property var modelData
                            required property int index
                            Layout.fillWidth: true
                            spacing: 0

                            // You looked up to here.
                            RowLayout {
                                objectName: "seenLine"
                                visible: index === page.seenIndex
                                Layout.fillWidth: true
                                Layout.topMargin: 4
                                Layout.bottomMargin: 20
                                Layout.leftMargin: 12
                                Layout.rightMargin: 12
                                spacing: 14
                                Label {
                                    text: qsTr("You looked up to here, %1").arg(Words.when(backend.seenAt, backend.today, translator.language))
                                    color: theme.secondary
                                    font.pixelSize: theme.textSize + 1
                                }
                                Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: theme.rule }
                            }
                            ChangeGroup {
                                objectName: "group" + index
                                Layout.fillWidth: true
                                Layout.bottomMargin: 24
                                wide: true
                                group: modelData
                                selected: page.target && page.target.g === index ? page.target.i : -2
                                onPick: row => page.sel = page.targets.findIndex(t => t.g === index && t.i === row)
                            }
                        }
                    }
                }
            }
        }

        // The selected line: where, before and after, and the call that made it.
        Rectangle {
            Layout.preferredWidth: Math.min(500, page.width * 0.37)
            Layout.fillHeight: true
            color: theme.pane
            radius: theme.radius

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 24
                spacing: 0
                visible: page.group !== null

                Label {
                    horizontalAlignment: Text.AlignLeft
                    Layout.fillWidth: true
                    textFormat: Text.StyledText
                    text: {
                        if (!page.group)
                            return "";
                        const by = qsTr("by %1, %2").arg(Words.agent(page.group.actor, translator.language)).arg(Words.when(page.group.at, backend.today, translator.language));
                        const what = page.item ? [Words.label(page.item), page.item.name].filter(Boolean).join(" · ")
                                               : qsTr("Waiting: which %1?").arg(page.group.who || "");
                        return "<b>" + what.replace(/&/g, "&amp;").replace(/</g, "&lt;") + "</b>&nbsp;&nbsp;<font color=\"" + theme.secondary + "\">" + by + "</font>";
                    }
                    color: theme.bright
                    font.pixelSize: theme.textSize + 3
                    wrapMode: Text.Wrap
                }
                Label {
                    horizontalAlignment: Text.AlignLeft
                    Layout.fillWidth: true
                    Layout.topMargin: 12
                    visible: text !== ""
                    text: {
                        if (!page.item || !page.item.file)
                            return "";
                        const path = backend.remote ? page.item.file : backend.where + "/" + page.item.file;
                        const under = page.section(page.item.kind);
                        return under ? qsTr("In %1, under %2").arg(Words.ltr(path)).arg(under) : qsTr("In %1").arg(Words.ltr(path));
                    }
                    color: theme.secondary
                    font.pixelSize: theme.textSize + 1
                    wrapMode: Text.WrapAnywhere
                }

                Repeater {
                    model: page.item && page.item.kind !== "refused" ? [[qsTr("Before"), page.item.before || ""], [qsTr("After"), page.item.after || ""]] : []
                    delegate: ColumnLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.topMargin: 22
                        spacing: 8
                        Label { text: modelData[0]; color: theme.secondary; font.pixelSize: theme.textSize + 1 }
                        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: theme.rule }
                        Label {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            text: modelData[1] !== "" ? modelData[1] : qsTr("(nothing: the line is new)")
                            color: modelData[1] !== "" ? theme.text : theme.secondary
                            font.family: "monospace"
                            font.pixelSize: theme.textSize + 1
                            maximumLineCount: 11   // a draft can be long; its file has all of it
                            elide: Text.ElideRight
                            wrapMode: Text.WrapAnywhere
                        }
                    }
                }

                Label {
                    horizontalAlignment: Text.AlignLeft
                    Layout.fillWidth: true
                    Layout.topMargin: 26
                    visible: call.text !== ""
                    text: qsTr("The agent's call, the part that made this change")
                    color: theme.secondary
                    font.pixelSize: theme.textSize + 1
                    wrapMode: Text.Wrap
                }
                Label {
                    id: call
                    objectName: "call"
                    Layout.fillWidth: true
                    Layout.topMargin: 8
                    visible: text !== ""
                    textFormat: Text.PlainText
                    text: page.item ? page.callPart(page.item) : ""
                    color: theme.text
                    font.family: "monospace"
                    font.pixelSize: theme.textSize + 1
                    wrapMode: Text.WrapAnywhere
                    maximumLineCount: 8
                    elide: Text.ElideRight
                }
                Label {
                    horizontalAlignment: Text.AlignLeft
                    Layout.fillWidth: true
                    Layout.topMargin: 26
                    text: page.item && page.item.kind === "refused"
                          ? qsTr("Kin refused this one, so nothing was written. The reason is in the row.")
                          : page.item ? qsTr("Undo writes the old line back. If you edited the line since, Kin shows both versions and asks which to keep.")
                                      : qsTr("Nothing is written until you choose. 1, 2 or 3 picks; Del drops it.")
                    color: theme.text
                    font.pixelSize: theme.textSize + 2
                    wrapMode: Text.Wrap
                }

                Item { Layout.fillHeight: true }
                Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: theme.rule; visible: page.item !== null }
                ColumnLayout {
                    visible: page.item !== null && page.item.kind !== "refused"
                    Layout.topMargin: 14
                    spacing: 12
                    KeyHint { key: "u"; word: qsTr("Undo this change") }
                    KeyHint { key: "Shift+U"; word: qsTr("Undo all from this sentence") }
                    KeyHint {
                        visible: page.item !== null && (page.item.file || "") !== ""
                        key: "e"
                        word: qsTr("Open %1").arg(page.item ? (page.item.file || "").split("/").pop() : "")
                    }
                }
            }
        }
    }
}
