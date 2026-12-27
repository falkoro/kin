import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Words.js" as Words

// Who is where in outreach, with their next follow-up, and the outbox: the
// drafts waiting for you, who wrote each, and the one way to send them.
Item {
    id: page
    property bool active
    signal open(string id)
    signal write(var person, var draft)
    signal send(var draft)
    signal stand(var person)

    readonly property var lists: backend.outreach.filter(o => o.people.length > 0)
    readonly property var rows: lists.reduce((all, o) => all.concat(o.people), [])
    readonly property var drafts: backend.drafts
    property bool picked: false
    readonly property bool inBox: drafts.length > 0 && (picked || rows.length === 0)
    property int sel: 0
    property int dsel: 0
    readonly property var person: !inBox && rows.length ? rows[Math.min(sel, rows.length - 1)] : null
    readonly property var draft: inBox ? drafts[Math.min(dsel, drafts.length - 1)] : null
    // Whoever the selection is about: w and g work from either side.
    readonly property var about: person ? person : draft ? { id: draft.person.id, name: draft.person.name, emails: draft.addresses } : null

    function move(by) {
        if (inBox)
            dsel = Math.max(0, Math.min(drafts.length - 1, Math.min(dsel, drafts.length - 1) + by));
        else
            sel = Math.max(0, Math.min(rows.length - 1, Math.min(sel, rows.length - 1) + by));
    }
    function firstRow(list) {
        let n = 0;
        for (let i = 0; i < list; ++i)
            n += lists[i].people.length;
        return n;
    }

    Shortcut { sequence: "Up"; enabled: page.active; onActivated: page.move(-1) }
    Shortcut { sequence: "Down"; enabled: page.active; onActivated: page.move(1) }
    Shortcut { sequence: "Left"; enabled: page.active; onActivated: page.picked = win.rightToLeft }
    Shortcut { sequence: "Right"; enabled: page.active; onActivated: page.picked = !win.rightToLeft }
    Shortcut {
        sequence: "Return"
        enabled: page.active && page.about !== null
        onActivated: page.draft ? page.write(page.about, page.draft) : page.open(page.person.id)
    }
    Shortcut { sequence: "W"; enabled: page.active && page.about !== null; onActivated: page.write(page.about, null) }
    Shortcut { sequence: "G"; enabled: page.active && page.about !== null; onActivated: page.stand(page.about) }
    Shortcut { sequence: "Shift+S"; enabled: page.active && page.draft !== null; onActivated: page.send(page.draft) }
    Shortcut { sequence: "Del"; enabled: page.active && page.draft !== null; onActivated: backend.dropDraft(page.draft.id) }

    RowLayout {
        anchors.fill: parent
        spacing: 36

        // Who is where.
        Flickable {
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentHeight: left.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds

            ColumnLayout {
                id: left
                width: parent.width
                spacing: 0

                Label {
                    objectName: "outreachEmpty"
                    visible: page.rows.length === 0
                    horizontalAlignment: Text.AlignLeft
                    Layout.fillWidth: true
                    Layout.margins: 12
                    Layout.topMargin: 20
                    text: qsTr("Nobody is in outreach yet. Press g on someone's page to add them.")
                    color: theme.secondary
                    font.pixelSize: theme.textSize + 2
                    wrapMode: Text.Wrap
                }
                Repeater {
                    model: page.lists
                    delegate: ColumnLayout {
                        id: list
                        required property var modelData
                        required property int index
                        readonly property int from: page.firstRow(index)
                        Layout.fillWidth: true
                        Layout.topMargin: index ? 26 : 8
                        spacing: 0

                        SectionHead {
                            title: Words.outreach(list.modelData.status, translator.language)
                            detail: Number(list.modelData.people.length).toLocaleString(Qt.locale(), "f", 0)
                            hints: list.index ? [] : [["g", qsTr("where they stand")], ["w", qsTr("write e-mail")], ["↵", qsTr("open")]]
                        }
                        Repeater {
                            model: list.modelData.people
                            delegate: PersonRow {
                                required property var modelData
                                required property int index
                                readonly property var next: modelData.next || null
                                objectName: "outreach" + (list.from + index)
                                selected: !page.inBox && page.sel === list.from + index
                                marker: next && next.late ? "square" : ""
                                when: !next ? "" : next.late ? Words.late(Words.days(next.due, backend.today), translator.language)
                                                             : Words.due(next.due, backend.today, translator.language)
                                whenWidth: 128
                                name: modelData.name
                                line: next ? next.text : ""
                                readonly property string last: modelData.last_contact ? Words.shortDate(modelData.last_contact.date, translator.language) : ""
                                // In a small window the follow-up needs the room.
                                tag: last === "" || page.width < 1100 ? last : qsTr("Last: %1, %2").arg(modelData.last_contact.type).arg(last)
                                onClicked: { page.picked = false; page.sel = list.from + index; }
                                onOpened: page.open(modelData.id)
                            }
                        }
                    }
                }
            }
        }

        // The outbox.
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
                    Label {
                        text: qsTr("Outbox")
                        font.bold: true
                        font.pixelSize: theme.textSize + 3
                        color: theme.bright
                    }
                    Label {
                        visible: page.drafts.length > 0
                        text: Number(page.drafts.length).toLocaleString(Qt.locale(), "f", 0)
                        color: theme.secondary
                        font.pixelSize: theme.textSize + 2
                    }
                }

                Flickable {
                    id: boxFlick
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    contentHeight: box.implicitHeight
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds

                    ColumnLayout {
                        id: box
                        width: parent.width
                        spacing: 6

                        Label {
                            objectName: "outboxEmpty"
                            visible: page.drafts.length === 0
                            horizontalAlignment: Text.AlignLeft
                            Layout.fillWidth: true
                            text: qsTr("No e-mail is waiting. What you or an agent writes waits here until you send it.")
                            color: theme.secondary
                            font.pixelSize: theme.textSize + 2
                            wrapMode: Text.Wrap
                        }
                        Repeater {
                            model: page.drafts
                            delegate: Rectangle {
                                id: card
                                required property var modelData
                                required property int index
                                readonly property bool current: page.inBox && page.dsel === index
                                objectName: "draft" + index
                                Layout.fillWidth: true
                                implicitHeight: inside.implicitHeight + 24
                                color: current ? theme.rule : "transparent"
                                radius: Math.min(4, theme.radius)
                                onCurrentChanged: if (current) boxFlick.contentY = Math.max(0, Math.min(y, boxFlick.contentHeight - boxFlick.height))
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: { page.picked = true; page.dsel = card.index; }
                                    onDoubleClicked: page.write(page.about, page.draft)
                                }
                                ColumnLayout {
                                    id: inside
                                    x: 12
                                    y: 12
                                    width: parent.width - 24
                                    spacing: 5
                                    Label {
                                        horizontalAlignment: Text.AlignLeft
                                        Layout.fillWidth: true
                                        textFormat: Text.PlainText
                                        text: card.modelData.quoted.subject
                                        color: theme.bright
                                        font.bold: true
                                        font.pixelSize: theme.textSize + 2
                                        elide: Text.ElideRight
                                    }
                                    Label {
                                        horizontalAlignment: Text.AlignLeft
                                        Layout.fillWidth: true
                                        textFormat: Text.PlainText
                                        text: qsTr("%1, %2").arg(card.modelData.person.name).arg(card.modelData.to)
                                        color: theme.text
                                        font.pixelSize: theme.textSize + 2
                                        elide: Text.ElideRight
                                    }
                                    Label {
                                        objectName: "draftBy" + card.index
                                        horizontalAlignment: Text.AlignLeft
                                        Layout.fillWidth: true
                                        textFormat: Text.PlainText
                                        text: Words.writtenBy(card.modelData, backend.today, translator.language)
                                        color: theme.secondary
                                        font.pixelSize: theme.textSize + 1
                                        wrapMode: Text.Wrap
                                    }
                                    Row {
                                        visible: card.modelData.state !== "draft" || card.modelData.problem !== ""
                                        width: parent.width
                                        spacing: 8
                                        Rectangle { width: 7; height: 7; color: theme.marker; y: 5 }
                                        Label {
                                            width: parent.width - 15
                                            horizontalAlignment: Text.AlignLeft
                                            textFormat: Text.PlainText
                                            text: card.modelData.state === "sending" ? qsTr("being sent")
                                                  : card.modelData.state === "unsure" ? qsTr("not sure it was sent")
                                                  : card.modelData.problem
                                            color: theme.text
                                            font.pixelSize: theme.textSize + 1
                                            wrapMode: Text.Wrap
                                        }
                                    }
                                    Label {
                                        visible: card.current
                                        horizontalAlignment: Text.AlignLeft
                                        Layout.fillWidth: true
                                        Layout.topMargin: 6
                                        textFormat: Text.PlainText
                                        text: card.modelData.quoted.text
                                        color: theme.text
                                        font.pixelSize: theme.textSize + 2
                                        wrapMode: Text.Wrap
                                        maximumLineCount: 9
                                        elide: Text.ElideRight
                                    }
                                }
                            }
                        }
                    }
                }

                Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: theme.rule }
                Flow {
                    Layout.fillWidth: true
                    spacing: 16
                    KeyHint { key: "↵"; word: qsTr("change") }
                    KeyHint { key: "Shift+S"; word: qsTr("read and send") }
                    KeyHint { key: "Del"; word: qsTr("drop") }
                }
            }
        }
    }
}
