import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Words.js" as Words

// Who you owe what, who's going quiet, and what agents wrote since you looked.
Item {
    id: page
    property bool active
    signal open(string id)
    signal putBack(string text)

    // Owed shows five, then a line for the rest; moving onto it shows them all.
    property bool expanded: false
    readonly property var owed: expanded || backend.owed.length <= 6 ? backend.owed : backend.owed.slice(0, 5)
    readonly property int more: backend.owed.length - owed.length
    readonly property int leftCount: owed.length + (more > 0 ? 1 : 0) + backend.quiet.length
    // The "how late, how long" column fits its longest entry in either list, so the
    // names line up across both and no language loses the number to an ellipsis.
    readonly property real whenWidth: {
        let w = 0;
        for (const o of page.owed)
            w = Math.max(w, whenFont.advanceWidth(Words.late(o.late_days, translator.language)));
        for (const q of backend.quiet)
            w = Math.max(w, whenFont.advanceWidth(Words.since(q.days_since, translator.language)));
        return Math.max(116, Math.min(220, Math.ceil(w) + 14));
    }
    PlainLabel { id: whenProbe; visible: false; font.pixelSize: theme.textSize + 2 }
    FontMetrics { id: whenFont; font: whenProbe.font }
    property int sel: 0
    property bool inReview: false
    property int rsel: 0

    // The kind of each person, for Going quiet.
    readonly property var kinds: {
        const m = {};
        for (const p of backend.people)
            m[p.id] = p.kind;
        return m;
    }
    // To review's rows you can move through: a waiting sentence, a job, or a line
    // written, in the groups shown.
    readonly property var targets: {
        const t = [];
        backend.review.forEach((g, gi) => {
            if (gi >= reviewList.shown)
                return;
            if (g.kind === "changes")
                g.items.forEach((it, ii) => t.push({ g: gi, i: ii }));
            else
                t.push({ g: gi, i: -1 });
        });
        return t;
    }
    readonly property var target: targets.length ? targets[Math.min(rsel, targets.length - 1)] : null
    // The card an import shows; Enter moves on to the next.
    property int step: 0
    // What the number keys choose for: a waiting sentence, or an import's card.
    function asWaiting(g) {
        if (g.kind === "waiting")
            return g;
        const cards = g.kind === "import" ? g.cards.filter(c => c.waiting) : [];
        if (!cards.length)
            return null;
        const c = cards[Math.min(step, cards.length - 1)];
        return { pending: c.pending, candidates: c.candidates };
    }
    readonly property var waitingGroup: {
        const selected = target ? asWaiting(backend.review[target.g]) : null;
        if (selected)
            return selected;
        for (const g of backend.review) {
            const w = asWaiting(g);
            if (w)
                return w;
        }
        return null;
    }
    readonly property var importGroup: backend.review.find(g => g.kind === "import") || null
    readonly property int freshCards: importGroup ? importGroup.cards.filter(c => c.waiting && c.candidates.length === 0).length : 0
    readonly property int waitingCount: backend.review.reduce((n, g) => n + (g.kind === "waiting" ? 1 : g.kind === "import" ? g.cards.length : 0), 0)
    readonly property int changeCount: backend.review.reduce((n, g) => n + (g.kind === "changes" ? g.items.filter(i => i.kind !== "refused").length : 0), 0)

    readonly property var selOwed: !inReview && sel < owed.length ? owed[sel] : null
    readonly property var selQuiet: {
        const q = sel - owed.length - (more > 0 ? 1 : 0);
        return !inReview && q >= 0 && q < backend.quiet.length ? backend.quiet[q] : null;
    }

    function move(by) {
        if (inReview) {
            rsel = Math.max(0, Math.min(targets.length - 1, rsel + by));
            return;
        }
        sel = Math.max(0, Math.min(leftCount - 1, sel + by));
        if (sel === owed.length && more > 0)
            expanded = true;
    }

    Shortcut { sequence: "Up"; enabled: page.active; onActivated: page.move(-1) }
    Shortcut { sequence: "Down"; enabled: page.active; onActivated: page.move(1) }
    Shortcut { sequence: "Left"; enabled: page.active; onActivated: page.inReview = win.rightToLeft }
    Shortcut { sequence: "Right"; enabled: page.active; onActivated: page.inReview = !win.rightToLeft }
    Shortcut {
        sequence: "Return"
        enabled: page.active
        onActivated: {
            if (page.inReview && page.target && backend.review[page.target.g].kind === "job")
                page.putBack(backend.review[page.target.g].sentence);
            else if (page.inReview && page.target && backend.review[page.target.g].kind === "import")
                page.step = (page.step + 1) % Math.max(1, page.importGroup.cards.length);
            else if (page.selOwed)
                page.open(page.selOwed.person.id);
            else if (page.selQuiet)
                page.open(page.selQuiet.person.id);
        }
    }
    Shortcut { sequence: "D"; enabled: page.active && page.selOwed !== null; onActivated: backend.done(page.selOwed.person.id, page.selOwed.id) }
    Shortcut { sequence: "S"; enabled: page.active && page.selOwed !== null; onActivated: backend.snooze(page.selOwed.person.id, page.selOwed.id) }
    Shortcut { sequence: "N"; enabled: page.active && page.selQuiet !== null; onActivated: backend.notNow(page.selQuiet.person.id) }
    Shortcut { sequence: "R"; enabled: page.active && page.selQuiet !== null; onActivated: backend.dropRhythm(page.selQuiet.person.id) }
    Shortcut { sequence: "X"; enabled: page.active && backend.clearDeck; onActivated: deck.open() }
    Shortcut { sequence: "A"; enabled: page.active; onActivated: backend.markAllSeen() }
    Shortcut { sequence: "1"; enabled: page.active && page.waitingGroup !== null; onActivated: backend.choose(page.waitingGroup.pending, 0) }
    Shortcut {
        sequence: "2"
        enabled: page.active && page.waitingGroup !== null && page.waitingGroup.candidates.length >= 1
        onActivated: backend.choose(page.waitingGroup.pending, 1)
    }
    Shortcut {
        sequence: "3"
        enabled: page.active && page.waitingGroup !== null && page.waitingGroup.candidates.length >= 2
        onActivated: backend.choose(page.waitingGroup.pending, 2)
    }
    Shortcut { sequence: "Del"; enabled: page.active && page.waitingGroup !== null; onActivated: backend.dropPending(page.waitingGroup.pending) }
    Shortcut { sequence: "Shift+A"; enabled: page.active && page.freshCards > 0; onActivated: backend.addAllNew() }
    Shortcut {
        sequence: "U"
        enabled: page.active && page.target !== null && page.target.i >= 0
        onActivated: {
            const it = backend.review[page.target.g].items[page.target.i];
            backend.undo(it.change, it.edit);
        }
    }
    Shortcut {
        sequence: "Shift+U"
        enabled: page.active && page.target !== null && page.target.i >= 0
        onActivated: backend.undoAll(backend.review[page.target.g].changes)
    }
    Shortcut {
        sequence: "O"
        enabled: page.active && page.target !== null
        onActivated: backend.openSource(backend.review[page.target.g].source || {})
    }

    RowLayout {
        anchors.fill: parent
        spacing: 36

        // Owed and Going quiet.
        Flickable {
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentHeight: leftColumn.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds

            ColumnLayout {
                id: leftColumn
                width: parent.width
                spacing: 0

                // First run: nothing in Kin yet.
                ColumnLayout {
                    objectName: "firstRun"
                    visible: backend.firstRun
                    Layout.fillWidth: true
                    Layout.topMargin: 24
                    Layout.leftMargin: 12
                    spacing: 12
                    PlainLabel {
                        horizontalAlignment: Text.AlignLeft
                        Layout.fillWidth: true
                        text: qsTr("Tell Kin about someone, like: Sanne: coffee. Or ask your agent.")
                        color: theme.bright
                        font.pixelSize: theme.textSize + 6
                        wrapMode: Text.Wrap
                    }
                    PlainLabel {
                        horizontalAlignment: Text.AlignLeft
                        Layout.fillWidth: true
                        text: qsTr("Kin keeps everything in plain files in %1. A sentence the short form doesn't cover goes to %2, which reads what it needs from your records; that goes to its model provider.").arg(Words.ltr(backend.where)).arg(backend.agentName)
                        color: theme.secondary
                        font.pixelSize: theme.textSize + 2
                        wrapMode: Text.Wrap
                    }
                }

                SectionHead {
                    visible: !backend.firstRun
                    Layout.topMargin: 8
                    title: qsTr("Owed")
                    detail: backend.owed.length ? qsTr("%Ln, oldest first", "", backend.owed.length) : ""
                    hints: [["d", qsTr("done")], ["s", qsTr("snooze")], ["↵", qsTr("open")]]
                }
                PlainLabel {
                    objectName: "owedEmpty"
                    visible: !backend.firstRun && backend.owed.length === 0
                    Layout.leftMargin: 12
                    Layout.topMargin: 6
                    text: qsTr("Nothing owed today.")
                    color: theme.secondary
                    font.pixelSize: theme.textSize + 2
                }
                Repeater {
                    model: page.owed
                    delegate: PersonRow {
                        required property var modelData
                        required property int index
                        objectName: "owed" + index
                        selected: !page.inReview && page.sel === index
                        marker: modelData.late_days > 0 ? "square" : ""
                        when: Words.late(modelData.late_days, translator.language)
                        whenWidth: page.whenWidth
                        name: modelData.person.name
                        line: modelData.text
                        tag: Words.via(modelData.via, modelData.person.name, translator.language, backend.today)
                        onClicked: { page.inReview = false; page.sel = index; }
                        onOpened: page.open(modelData.person.id)
                    }
                }
                RowLayout {
                    visible: page.more > 0
                    Layout.fillWidth: true
                    Layout.preferredHeight: 44
                    Layout.leftMargin: 30
                    Layout.rightMargin: 12
                    PlainLabel {
                        horizontalAlignment: Text.AlignLeft
                        Layout.fillWidth: true
                        text: {
                            const rest = backend.owed.slice(5);
                            const names = [...new Set(rest.map(o => o.person.name))].slice(0, 2);
                            const today = rest.every(o => o.late_days === 0);
                            const among = names.length > 1 ? qsTr("%1 and %2").arg(names[0]).arg(names[1]) : names[0] || "";
                            return today ? qsTr("%Ln more due today, among them %1", "", rest.length).arg(among)
                                         : qsTr("%Ln more, among them %1", "", rest.length).arg(among);
                        }
                        color: theme.secondary
                        font.pixelSize: theme.textSize + 1
                        elide: Text.ElideRight
                    }
                    KeyHint { visible: backend.clearDeck; key: "x"; word: qsTr("clear the deck") }
                }
                RowLayout {
                    visible: page.more === 0 && backend.clearDeck
                    Layout.fillWidth: true
                    Layout.preferredHeight: 44
                    Layout.rightMargin: 12
                    Item { Layout.fillWidth: true }
                    KeyHint { key: "x"; word: qsTr("clear the deck") }
                }

                SectionHead {
                    visible: !backend.firstRun
                    Layout.topMargin: 30
                    title: qsTr("Going quiet")
                    detail: backend.quiet.length ? qsTr("%Ln past their rhythm, furthest past first", "", backend.quiet.length) : ""
                    hints: [["n", qsTr("not now")], ["r", qsTr("drop rhythm")], ["↵", qsTr("open")]]
                }
                PlainLabel {
                    objectName: "quietEmpty"
                    visible: !backend.firstRun && backend.quiet.length === 0
                    Layout.leftMargin: 12
                    Layout.topMargin: 6
                    text: qsTr("Nobody is past their rhythm.")
                    color: theme.secondary
                    font.pixelSize: theme.textSize + 2
                }
                Repeater {
                    model: backend.quiet
                    delegate: PersonRow {
                        required property var modelData
                        required property int index
                        readonly property int row: page.owed.length + (page.more > 0 ? 1 : 0) + index
                        objectName: "quiet" + index
                        selected: !page.inReview && page.sel === row
                        marker: "ring"
                        when: Words.since(modelData.days_since, translator.language)
                        whenWidth: page.whenWidth
                        name: modelData.person.name
                        line: {
                            const last = qsTr("Last: %1, %2").arg(modelData.last.text.replace(/\.$/, "")).arg(Words.shortDate(modelData.last.date));
                            return modelData.newer_mail ? qsTr("%1 · mail, %2").arg(last).arg(Words.shortDate(modelData.newer_mail.date)) : last;
                        }
                        tag: qsTr("%1, %2").arg(Words.kind(page.kinds[modelData.person.id] || "", backend.kinds, translator.language)).arg(Words.rhythm(modelData.rhythm))
                        onClicked: { page.inReview = false; page.sel = row; }
                        onOpened: page.open(modelData.person.id)
                    }
                }
            }
        }

        // To review.
        Rectangle {
            Layout.preferredWidth: Math.min(500, page.width * 0.37)
            Layout.fillHeight: true
            color: theme.pane
            radius: theme.radius

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 24
                anchors.topMargin: 8
                spacing: 12

                RowLayout {
                    Layout.preferredHeight: 44
                    spacing: 12
                    PlainLabel {
                        text: qsTr("To review")
                        font.bold: true
                        font.pixelSize: theme.textSize + 3
                        color: theme.bright
                    }
                    PlainLabel {
                        visible: backend.seenAt !== ""
                        text: qsTr("since you looked, %1").arg(Words.when(backend.seenAt, backend.today, translator.language))
                        color: theme.secondary
                        font.pixelSize: theme.textSize + 2
                    }
                }

                // Only whole groups: the first that doesn't fit, and all after
                // it, give way to a line saying how many more Changes has.
                Item {
                    id: reviewList
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true

                    readonly property int shown: {
                        const n = groupRepeater.count;
                        if (groups.implicitHeight <= height)
                            return n;
                        const room = height - moreLine.implicitHeight - groups.spacing;
                        let k = 0;
                        while (k < n) {
                            const g = groupRepeater.itemAt(k);
                            if (!g || g.y + g.height > room)
                                break;
                            k++;
                        }
                        return Math.max(1, k);
                    }
                    readonly property int hidden: groupRepeater.count - shown

                    ColumnLayout {
                        id: groups
                        width: parent.width
                        spacing: 28

                        PlainLabel {
                            objectName: "reviewEmpty"
                            visible: backend.review.length === 0
                            text: qsTr("Nothing new since you looked.")
                            color: theme.secondary
                            font.pixelSize: theme.textSize + 2
                        }
                        Repeater {
                            id: groupRepeater
                            model: backend.review
                            // Hidden by opacity, so each still has its place to measure.
                            delegate: ChangeGroup {
                                required property var modelData
                                required property int index
                                Layout.fillWidth: true
                                opacity: index < reviewList.shown ? 1 : 0
                                enabled: index < reviewList.shown
                                group: modelData
                                step: page.step
                                selected: page.inReview && page.target && page.target.g === index ? page.target.i : -2
                                onPick: row => {
                                    page.inReview = true;
                                    page.rsel = page.targets.findIndex(t => t.g === index && t.i === row);
                                }
                            }
                        }
                    }
                    PlainLabel {
                        id: moreLine
                        objectName: "reviewMore"
                        visible: reviewList.hidden > 0
                        y: {
                            const last = groupRepeater.itemAt(reviewList.shown - 1);
                            return last ? last.y + last.height + groups.spacing : 0;
                        }
                        text: qsTr("%Ln more in Changes", "", reviewList.hidden)
                        color: theme.secondary
                        font.pixelSize: theme.textSize + 1
                    }
                }

                Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: theme.rule }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 20
                    PlainLabel {
                        horizontalAlignment: Text.AlignLeft
                        Layout.fillWidth: true
                        text: {
                            const parts = [];
                            if (page.waitingCount)
                                parts.push(qsTr("%Ln waiting", "", page.waitingCount));
                            parts.push(qsTr("%Ln changes", "", page.changeCount));
                            return parts.join(qsTr(", "));
                        }
                        color: theme.secondary
                        font.pixelSize: theme.textSize + 1
                        elide: Text.ElideRight
                    }
                    KeyHint { key: "u"; word: qsTr("undo") }
                    KeyHint { key: "a"; word: qsTr("mark all seen") }
                }
            }
        }
    }

    // Clear the deck: move the late items a week on, or drop them.
    Popup {
        id: deck
        objectName: "deck"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        onOpenedChanged: win.dialogOpen = opened
        background: Rectangle { color: theme.pane; border.color: theme.rule; radius: theme.radius }
        readonly property int late: backend.owed.filter(o => o.late_days > 0).length

        Shortcut { sequence: "1"; enabled: deck.opened; onActivated: { backend.clearTheDeck(false); deck.close(); } }
        Shortcut { sequence: "2"; enabled: deck.opened; onActivated: { backend.clearTheDeck(true); deck.close(); } }

        ColumnLayout {
            spacing: 14
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            PlainLabel {
                text: qsTr("Clear the deck")
                font.bold: true
                font.pixelSize: theme.textSize + 4
                color: theme.bright
            }
            KeyHint {
                key: "1"
                word: qsTr("Move the %Ln late items to %1", "", deck.late).arg(Words.dayDate(Words.isoDay(new Date(Words.parse(backend.today).getTime() + 7 * 86400000))))
            }
            KeyHint { key: "2"; word: qsTr("Drop them") }
            KeyHint { key: "Esc"; word: qsTr("Keep them as they are") }
        }
    }
}
