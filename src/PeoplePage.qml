import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import "Words.js" as Words

// Everyone, by name; or whoever the search finds, in what you talked about too.
Item {
    id: page
    property bool active
    signal open(string id)
    property int kindIndex: 0
    property int sel: 0
    readonly property bool searching: search.activeFocus

    // All, the folder's kinds, and Other when someone has none of them.
    readonly property var tabs: {
        const known = backend.kinds.map(k => k.key);
        const t = [{ key: "*", label: qsTr("All"), count: backend.people.length }];
        backend.kinds.forEach(k => t.push({ key: k.key, label: Words.kinds(k.key, backend.kinds, translator.language), count: k.count }));
        const other = backend.people.filter(p => known.indexOf(p.kind) < 0).length;
        if (other > 0)
            t.push({ key: "", label: qsTr("Other"), count: other });
        return t;
    }
    readonly property string kindKey: tabs[Math.min(kindIndex, tabs.length - 1)].key
    readonly property var quietIds: backend.quiet.map(q => q.person.id)
    readonly property string text: search.text.trim()
    readonly property var rows: {
        const byId = {};
        backend.people.forEach(p => byId[p.id] = p);
        const known = backend.kinds.map(k => k.key);
        const fits = p => kindKey === "*" || p.kind === kindKey || (kindKey === "" && known.indexOf(p.kind) < 0);
        if (text === "")
            return backend.people.filter(fits).map(p => ({ person: p, line: "" }));
        return backend.found.filter(f => byId[f.person] && fits(byId[f.person])).map(f => ({ person: byId[f.person], line: f.line }));
    }
    // A last row adds the text as a new person when nobody has that name.
    readonly property bool canAdd: text !== "" && !backend.people.some(p => p.name.toLowerCase() === text.toLowerCase())
    readonly property int count: rows.length + (canAdd ? 1 : 0)

    onTextChanged: { backend.query = search.text; sel = 0; }
    onKindIndexChanged: sel = 0

    function clear() {
        search.text = "";
        kindIndex = 0;
    }
    function focusSearch() { search.forceActiveFocus(); }
    function move(by) {
        sel = Math.max(0, Math.min(count - 1, sel + by));
        list.positionViewAtIndex(sel, ListView.Contain);
    }
    function nextKind() { kindIndex = (kindIndex + 1) % tabs.length; }
    function enter() {
        if (sel < rows.length) {
            page.open(rows[sel].person.id);
        } else if (canAdd) {
            backend.addPerson(text);
            search.text = "";
        }
    }

    Shortcut { sequence: "Up"; enabled: page.active && !win.typing; onActivated: page.move(-1) }
    Shortcut { sequence: "Down"; enabled: page.active && !win.typing; onActivated: page.move(1) }
    Shortcut { sequence: "Return"; enabled: page.active && !win.typing; onActivated: page.enter() }
    Shortcut { sequence: "Tab"; enabled: page.active && !win.typing; onActivated: page.nextKind() }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // The search line.
        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: 60
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            spacing: 14
            Icon { name: "search"; color: theme.text; implicitWidth: 18; implicitHeight: 18 }
            TextInput {
                id: search
                objectName: "search"
                Layout.fillWidth: true
                color: theme.bright
                selectionColor: theme.colors.selection || theme.accent
                selectedTextColor: theme.bright
                font.pixelSize: theme.textSize + 8
                clip: true
                maximumLength: 200
                Keys.onUpPressed: page.move(-1)
                Keys.onDownPressed: page.move(1)
                Keys.onTabPressed: page.nextKind()
                Keys.onReturnPressed: page.enter()
                Keys.onEnterPressed: page.enter()
                Label {
                    visible: search.text === ""
                    text: qsTr("Find someone by name, org or something you talked about")
                    color: theme.secondary
                    font.pixelSize: theme.textSize + 8
                    width: search.width
                    elide: Text.ElideRight
                }
            }
            KeyHint { key: "Esc"; word: qsTr("clear") }
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: search.activeFocus ? theme.accent : theme.rule }

        // Kinds.
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 16
            Layout.rightMargin: 12
            spacing: 6
            Repeater {
                model: page.tabs
                delegate: Rectangle {
                    id: tab
                    required property var modelData
                    required property int index
                    readonly property bool current: page.kindIndex === index
                    objectName: "kind" + index
                    implicitWidth: kindRow.implicitWidth + 24
                    implicitHeight: 34
                    color: current ? theme.rule : "transparent"
                    radius: Math.min(4, theme.radius)
                    Row {
                        id: kindRow
                        anchors.centerIn: parent
                        spacing: 8
                        Label {
                            text: modelData.label
                            color: tab.current ? theme.bright : theme.text
                            font.bold: tab.current
                            font.pixelSize: theme.textSize + 2
                        }
                        Label {
                            text: Number(modelData.count).toLocaleString(Qt.locale(), "f", 0)
                            color: theme.secondary
                            font.pixelSize: theme.textSize + 1
                            anchors.baseline: parent.children[0].baseline
                        }
                    }
                    MouseArea { anchors.fill: parent; onClicked: page.kindIndex = index }
                }
            }
            Item { Layout.fillWidth: true }
            KeyHint { key: "Tab"; word: qsTr("next kind") }
            KeyHint { key: "↑↓"; word: qsTr("move"); Layout.leftMargin: 14 }
            KeyHint { key: "↵"; word: qsTr("open"); Layout.leftMargin: 14 }
        }

        // Column heads.
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 22
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            spacing: 0
            Repeater {
                model: [[qsTr("Name"), 210], [qsTr("Kind"), 150], [qsTr("Org"), 176], [qsTr("Last contact"), 154], [qsTr("Rhythm"), 166], [qsTr("Next follow-up"), -1]]
                delegate: Label {
                    required property var modelData
                    Layout.preferredWidth: modelData[1]
                    Layout.fillWidth: modelData[1] < 0
                    text: modelData[0]
                    color: theme.secondary
                    font.pixelSize: theme.textSize + 1
                    elide: Text.ElideRight
                }
            }
        }
        Rectangle { Layout.fillWidth: true; Layout.topMargin: 10; implicitHeight: 1; color: theme.rule }

        Label {
            objectName: "peopleEmpty"
            visible: page.count === 0
            Layout.topMargin: 18
            Layout.leftMargin: 12
            text: page.text === "" ? qsTr("Nobody here yet.") : qsTr("Nobody found.")
            color: theme.secondary
            font.pixelSize: theme.textSize + 2
        }

        ListView {
            id: list
            objectName: "peopleList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.topMargin: 4
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: page.count
            delegate: Rectangle {
                id: row
                required property int index
                readonly property var entry: index < page.rows.length ? page.rows[index] : null
                readonly property var p: entry ? entry.person : null
                readonly property var due: p && p.next ? p.next : null
                // Cells align explicitly so right to left mirrors them all, whatever
                // direction a name is written in.
                readonly property bool rtl: LayoutMirroring.enabled
                width: list.width
                height: 40
                color: page.sel === index ? theme.rule : "transparent"
                radius: Math.min(4, theme.radius)
                objectName: p ? "person_" + p.id : "addPerson"
                MouseArea {
                    anchors.fill: parent
                    onClicked: page.sel = row.index
                    onDoubleClicked: { page.sel = row.index; page.enter(); }
                }

                // Add "<text>" as a new person.
                Label {
                    visible: row.p === null
                    anchors.verticalCenter: parent.verticalCenter
                    x: 12
                    width: parent.width - 24
                    text: qsTr("Add “%1” as a new person").arg(page.text)
                    color: theme.accentText
                    font.pixelSize: theme.textSize + 2
                    elide: Text.ElideRight
                }

                RowLayout {
                    visible: row.p !== null
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    spacing: 0
                    Label {
                        Layout.preferredWidth: 210
                        textFormat: Text.PlainText
                        text: row.p ? row.p.name : ""
                        font.bold: true
                        color: theme.bright
                        font.pixelSize: theme.textSize + 2
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignLeft
                        leftPadding: row.rtl ? 12 : 0
                        rightPadding: row.rtl ? 0 : 12
                    }
                    Label {
                        Layout.preferredWidth: 150
                        text: row.p ? Words.kind(row.p.kind, backend.kinds, translator.language) : ""
                        color: theme.text
                        font.pixelSize: theme.textSize + 2
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignLeft
                        leftPadding: row.rtl ? 12 : 0
                        rightPadding: row.rtl ? 0 : 12
                    }
                    Label {
                        Layout.preferredWidth: 176
                        textFormat: Text.PlainText
                        text: row.p && row.p.org ? row.p.org.name : ""
                        color: theme.text
                        font.pixelSize: theme.textSize + 2
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignLeft
                        leftPadding: row.rtl ? 12 : 0
                        rightPadding: row.rtl ? 0 : 12
                    }
                    Item {
                        Layout.preferredWidth: 154
                        Layout.fillHeight: true
                        readonly property bool quiet: row.p !== null && page.quietIds.indexOf(row.p.id) >= 0
                        Rectangle {
                            visible: parent.quiet
                            anchors.right: parent.left
                            anchors.rightMargin: 9
                            anchors.verticalCenter: parent.verticalCenter
                            width: 7
                            height: 7
                            radius: 3.5
                            color: "transparent"
                            border.color: theme.marker
                            border.width: 1.5
                        }
                        Label {
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.rightMargin: 12
                            horizontalAlignment: Text.AlignLeft
                            text: row.p ? Words.ago(row.p.last_contact ? row.p.last_contact.date : "", backend.today, translator.language) : ""
                            color: parent.quiet ? theme.bright : theme.text
                            font.pixelSize: theme.textSize + 2
                            elide: Text.ElideRight
                        }
                    }
                    Label {
                        Layout.preferredWidth: 166
                        text: row.p ? Words.rhythm(row.p.rhythm, translator.language) : ""
                        color: theme.text
                        font.pixelSize: theme.textSize + 2
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignLeft
                        leftPadding: row.rtl ? 12 : 0
                        rightPadding: row.rtl ? 0 : 12
                    }
                    // A search hit's line, or the next follow-up.
                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Rectangle {
                            visible: row.due !== null && row.due.late && !(row.entry && row.entry.line)
                            anchors.right: parent.left
                            anchors.rightMargin: 9
                            anchors.verticalCenter: parent.verticalCenter
                            width: 7
                            height: 7
                            color: theme.marker
                        }
                        Row {
                            anchors.verticalCenter: parent.verticalCenter
                            width: parent.width
                            spacing: 10
                            Label {
                                id: dueWords
                                visible: row.due !== null && !(row.entry && row.entry.line)
                                text: !row.due ? "" : row.due.late
                                      ? Words.late(Words.days(row.due.due, backend.today), translator.language)
                                      : row.due.due === backend.today ? qsTr("Today") : Words.dayDate(row.due.due, translator.language)
                                color: theme.bright
                                font.pixelSize: theme.textSize + 2
                            }
                            Label {
                                width: parent.width - (dueWords.visible ? dueWords.width + 10 : 0)
                                horizontalAlignment: Text.AlignLeft
                                text: row.entry && row.entry.line ? row.entry.line : row.due ? row.due.text : ""
                                color: row.entry && row.entry.line ? theme.secondary : theme.text
                                font.pixelSize: theme.textSize + 2
                                elide: Text.ElideRight
                            }
                        }
                    }
                }
            }
        }
    }
}
