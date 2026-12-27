import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import "Words.js" as Words

// One person: what's next, what happened, your notes, and the facts beside them.
Item {
    id: page
    property bool active
    signal open(string id)
    signal gone()
    signal write(var person)
    signal stand(var person)
    function clear() {}
    function focusSearch() {}

    readonly property var p: backend.person
    readonly property var quoted: p.quoted || ({})
    readonly property var next: quoted.next || []
    readonly property var timeline: quoted.timeline || []
    readonly property var facts: quoted.facts || []
    readonly property var secret: p.private || []
    readonly property string first: (p.name || "").split(" ")[0]
    // Up and Down walk Next, then the timeline.
    property int sel: 0
    readonly property var selNext: sel < next.length ? next[sel] : null
    readonly property var selLine: sel >= next.length && sel - next.length < timeline.length ? timeline[sel - next.length] : null

    onPChanged: sel = Math.min(sel, Math.max(0, next.length + timeline.length - 1))

    function iconFor(via) {
        const kind = (via || "").split(" ")[0];
        return kind === "email" ? "mail" : kind === "typed" ? "keyboard" : kind === "said" ? "prompt" : "";
    }
    function move(by) {
        sel = Math.max(0, Math.min(next.length + timeline.length - 1, sel + by));
    }

    Shortcut { sequence: "Up"; enabled: page.active; onActivated: page.move(-1) }
    Shortcut { sequence: "Down"; enabled: page.active; onActivated: page.move(1) }
    Shortcut { sequence: "D"; enabled: page.active && page.selNext !== null && page.selNext.state === "open"; onActivated: backend.done(page.p.id, page.selNext.id) }
    Shortcut { sequence: "S"; enabled: page.active && page.selNext !== null && page.selNext.state === "open"; onActivated: backend.snooze(page.p.id, page.selNext.id) }
    Shortcut { sequence: "E"; enabled: page.active && page.p.file !== undefined; onActivated: backend.editFile(page.p.file) }
    Shortcut { sequence: "Shift+E"; enabled: page.active && page.p.id !== undefined; onActivated: backend.editPrivate(page.p.id) }
    Shortcut {
        sequence: "O"
        enabled: page.active && page.selLine !== null
        onActivated: backend.openSource({ ref: page.selLine.via.replace(/^\S+\s*/, "") })
    }
    Shortcut { sequence: "W"; enabled: page.active && page.p.id !== undefined; onActivated: page.write(page.p) }
    Shortcut { sequence: "G"; enabled: page.active && page.p.id !== undefined; onActivated: page.stand(page.p) }
    Shortcut { sequence: "M"; enabled: page.active && page.p.id !== undefined; onActivated: merging.open() }
    Shortcut { sequence: "Shift+Del"; enabled: page.active && page.p.id !== undefined; onActivated: forgetting.open() }

    Connections {
        target: backend
        function onForgotten() { page.gone(); }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0
        // Hidden by opacity, not visible: a layout skips rows created while it was hidden.
        opacity: page.p.id !== undefined ? 1 : 0

        // Who, and the four things you look up most.
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            spacing: 14
            Label {
                objectName: "personName"
                textFormat: Text.PlainText
                text: page.p.name || ""
                font.pixelSize: theme.textSize + 14
                font.bold: true
                color: theme.bright
            }
            Label {
                horizontalAlignment: Text.AlignLeft
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignBaseline
                textFormat: Text.PlainText
                text: {
                    const kind = Words.kind(page.p.kind || "", backend.kinds, translator.language);
                    const label = kind.charAt(0).toUpperCase() + kind.slice(1);
                    return page.p.org && page.p.org.name ? qsTr("%1 at %2").arg(label).arg(page.p.org.name) : label;
                }
                color: theme.secondary
                font.pixelSize: theme.textSize + 4
                elide: Text.ElideRight
            }
            KeyHint { key: "w"; word: qsTr("write e-mail") }
            KeyHint { key: "g"; word: qsTr("where they stand"); Layout.leftMargin: 10 }
            KeyHint { key: "e"; word: qsTr("edit the file"); Layout.leftMargin: 10 }
            KeyHint { key: "Esc"; word: qsTr("back"); Layout.leftMargin: 10 }
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 16
            Layout.leftMargin: 12
            spacing: 44
            Repeater {
                model: [
                    [qsTr("Met"), page.p.how_we_met || "–"],
                    [qsTr("Rhythm"), page.p.rhythm ? Words.rhythm(page.p.rhythm, translator.language) : qsTr("none")],
                    [qsTr("Last contact"), page.p.last_contact && page.p.last_contact.date
                        ? (page.p.last_contact.date === backend.today
                           ? qsTr("Today, %1").arg(page.p.last_contact.type)
                           : qsTr("%1, %2").arg(Words.shortDate(page.p.last_contact.date, translator.language)).arg(page.p.last_contact.type))
                        : qsTr("never")],
                    [qsTr("Outreach"), Words.outreach(page.p.outreach || "", translator.language)],
                    [qsTr("File"), backend.remote ? (page.p.file || "") : backend.where + "/" + (page.p.file || "")]
                ]
                delegate: ColumnLayout {
                    required property var modelData
                    spacing: 6
                    Layout.fillWidth: false
                    Layout.maximumWidth: 300
                    Label { text: modelData[0]; color: theme.secondary; font.pixelSize: theme.textSize + 1 }
                    Label {
                        Layout.maximumWidth: 300
                        text: modelData[1].charAt(0).toUpperCase() + modelData[1].slice(1)
                        color: theme.text
                        font.pixelSize: theme.textSize + 2
                        elide: Text.ElideRight
                    }
                }
            }
            Item { Layout.fillWidth: true }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.topMargin: 26
            spacing: 36

            Flickable {
                id: flick
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentHeight: main.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds

                ColumnLayout {
                    id: main
                    width: parent.width
                    spacing: 0

                    SectionHead {
                        Layout.topMargin: 8
                        title: qsTr("Next")
                        detail: page.next.length ? qsTr("%Ln open", "", page.next.filter(n => n.state === "open").length) : ""
                        hints: [["d", qsTr("done")], ["s", qsTr("snooze")]]
                    }
                    Label {
                        visible: page.next.length === 0
                        Layout.leftMargin: 12
                        text: qsTr("Nothing yet.")
                        color: theme.secondary
                        font.pixelSize: theme.textSize + 2
                    }
                    Repeater {
                        model: page.next
                        delegate: Rectangle {
                            required property var modelData
                            required property int index
                            objectName: "next" + index
                            Layout.fillWidth: true
                            implicitHeight: 46
                            color: page.sel === index ? theme.rule : "transparent"
                            radius: Math.min(4, theme.radius)
                            MouseArea { anchors.fill: parent; onClicked: page.sel = index }
                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 12
                                anchors.rightMargin: 12
                                spacing: 0
                                Rectangle {
                                    implicitWidth: 14
                                    implicitHeight: 14
                                    color: "transparent"
                                    border.color: modelData.late ? theme.accentText : theme.secondary
                                    border.width: 1.5
                                    radius: Math.min(2, theme.radius)
                                    Icon { anchors.centerIn: parent; name: "check"; color: theme.text; visible: modelData.state !== "open"; scale: 0.8 }
                                }
                                Label {
                                    Layout.preferredWidth: 100
                                    Layout.leftMargin: 16
                                    text: modelData.due ? Words.dayDate(modelData.due, translator.language) : ""
                                    color: modelData.late ? theme.accentText : theme.text
                                    font.pixelSize: theme.textSize + 2
                                }
                                Label {
                                    horizontalAlignment: Text.AlignLeft
                                    Layout.fillWidth: true
                                    text: modelData.text
                                    color: modelData.state === "open" ? theme.text : theme.secondary
                                    font.strikeout: modelData.state === "done"
                                    font.pixelSize: theme.textSize + 2
                                    elide: Text.ElideRight
                                }
                                SourceTag { via: modelData.via; person: page.p.name || ""; Layout.maximumWidth: 260; Layout.leftMargin: 12 }
                            }
                        }
                    }

                    SectionHead {
                        Layout.topMargin: 26
                        title: qsTr("Timeline")
                        detail: page.timeline.length ? qsTr("newest first") : ""
                        hints: [["o", qsTr("open the source")]]
                    }
                    Label {
                        visible: page.timeline.length === 0
                        Layout.leftMargin: 12
                        text: qsTr("Nothing yet.")
                        color: theme.secondary
                        font.pixelSize: theme.textSize + 2
                    }
                    Repeater {
                        model: page.timeline
                        delegate: Rectangle {
                            required property var modelData
                            required property int index
                            readonly property int row: page.next.length + index
                            objectName: "line" + index
                            Layout.fillWidth: true
                            implicitHeight: Math.max(46, text.implicitHeight + 24)
                            color: page.sel === row ? theme.rule : "transparent"
                            radius: Math.min(4, theme.radius)
                            MouseArea { anchors.fill: parent; onClicked: page.sel = parent.row }
                            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: theme.rule; visible: index < page.timeline.length - 1 }
                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 42
                                anchors.rightMargin: 12
                                anchors.topMargin: 12
                                anchors.bottomMargin: 12
                                spacing: 0
                                Label {
                                    Layout.preferredWidth: 100
                                    Layout.alignment: Qt.AlignTop
                                    text: Words.dayDate(modelData.date, translator.language)
                                    color: theme.secondary
                                    font.pixelSize: theme.textSize + 2
                                }
                                Label {
                                    horizontalAlignment: Text.AlignLeft
                                    id: text
                                    Layout.fillWidth: true
                                    Layout.alignment: Qt.AlignTop
                                    textFormat: Text.StyledText
                                    text: "<b>" + Words.type(modelData.type, page.p.name, translator.language) + "</b> " + modelData.text.replace(/&/g, "&amp;").replace(/</g, "&lt;")
                                    color: theme.text
                                    font.pixelSize: theme.textSize + 2
                                    wrapMode: Text.Wrap
                                }
                                Icon {
                                    Layout.alignment: Qt.AlignTop
                                    Layout.leftMargin: 16
                                    Layout.rightMargin: 6
                                    name: page.iconFor(modelData.via)
                                    visible: name !== ""
                                }
                                // Mail you sent isn't "from" them.
                                SourceTag { via: modelData.via; person: modelData.type === "mail out" ? "" : (page.p.name || ""); Layout.maximumWidth: 220; Layout.alignment: Qt.AlignTop }
                            }
                        }
                    }

                    SectionHead {
                        Layout.topMargin: 26
                        title: qsTr("Notes")
                        detail: qsTr("yours alone; agents never write here")
                    }
                    Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: theme.rule }
                    Label {
                        horizontalAlignment: Text.AlignLeft
                        Layout.fillWidth: true
                        Layout.leftMargin: 42
                        Layout.rightMargin: 12
                        Layout.topMargin: 14
                        Layout.bottomMargin: 14
                        text: (page.quoted.notes || "").trim() || qsTr("Nothing yet.")
                        color: (page.quoted.notes || "").trim() ? theme.text : theme.secondary
                        font.pixelSize: theme.textSize + 2
                        wrapMode: Text.Wrap
                    }
                }
            }

            // Facts and links.
            Rectangle {
                Layout.preferredWidth: Math.min(500, page.width * 0.37)
                Layout.fillHeight: true
                color: theme.pane
                radius: theme.radius

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 24
                    anchors.topMargin: 18
                    spacing: 0

                    Flickable {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        contentHeight: side.implicitHeight
                        clip: true
                        boundsBehavior: Flickable.StopAtBounds

                        ColumnLayout {
                            id: side
                            width: parent.width
                            spacing: 0

                            Label {
                                text: qsTr("Facts")
                                font.bold: true
                                font.pixelSize: theme.textSize + 3
                                color: theme.bright
                                Layout.bottomMargin: 10
                            }
                            Label {
                                visible: page.facts.length + page.secret.length === 0
                                text: qsTr("Nothing yet.")
                                color: theme.secondary
                                font.pixelSize: theme.textSize + 2
                            }
                            Repeater {
                                model: page.facts.concat(page.secret)
                                delegate: ColumnLayout {
                                    required property var modelData
                                    required property int index
                                    Layout.fillWidth: true
                                    spacing: 0
                                    Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: theme.rule; visible: index > 0 }
                                    RowLayout {
                                        Layout.fillWidth: true
                                        Layout.topMargin: 12
                                        Layout.bottomMargin: 12
                                        spacing: 0
                                        Label {
                                            Layout.preferredWidth: 96
                                            Layout.alignment: Qt.AlignTop
                                            text: modelData.key
                                            color: theme.secondary
                                            font.pixelSize: theme.textSize + 1
                                            elide: Text.ElideRight
                                        }
                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 5
                                            Label {
                                                horizontalAlignment: Text.AlignLeft
                                                objectName: modelData.locked ? "privateFact" : ""
                                                Layout.fillWidth: true
                                                text: modelData.value
                                                color: theme.text
                                                font.pixelSize: theme.textSize + 2
                                                wrapMode: Text.Wrap
                                            }
                                            RowLayout {
                                                visible: modelData.locked !== true && (modelData.via || "") !== ""
                                                spacing: 8
                                                Icon { name: page.iconFor(modelData.via); visible: name !== "" }
                                                SourceTag { via: modelData.via || ""; person: page.p.name || "" }
                                            }
                                            Label {
                                                horizontalAlignment: Text.AlignLeft
                                                visible: (modelData.earlier || []).length > 0
                                                Layout.fillWidth: true
                                                text: qsTr("Before: %1").arg((modelData.earlier || []).join(qsTr(", then ")))
                                                color: theme.secondary
                                                font.pixelSize: theme.textSize + 1
                                                wrapMode: Text.Wrap
                                            }
                                            RowLayout {
                                                visible: modelData.locked === true
                                                Layout.fillWidth: true
                                                spacing: 8
                                                Icon { name: "lock"; Layout.alignment: Qt.AlignTop }
                                                Label {
                                                    horizontalAlignment: Text.AlignLeft
                                                    Layout.fillWidth: true
                                                    text: qsTr("private, on this computer only; never sent to the server or an agent")
                                                    color: theme.secondary
                                                    font.pixelSize: theme.textSize + 1
                                                    wrapMode: Text.Wrap
                                                }
                                            }
                                        }
                                    }
                                }
                            }

                            Label {
                                Layout.topMargin: 26
                                Layout.bottomMargin: 6
                                text: qsTr("Links")
                                font.bold: true
                                font.pixelSize: theme.textSize + 3
                                color: theme.bright
                            }
                            Repeater {
                                model: {
                                    const rows = (page.p.emails || []).map(e => [qsTr("Email"), e, ""]);
                                    (page.p.phones || []).forEach(n => rows.push([qsTr("Phone"), n, ""]));
                                    if (page.p.org && page.p.org.name) {
                                        const count = backend.people.filter(q => q.org && q.org.id === page.p.org.id).length;
                                        rows.push([qsTr("Org"), page.p.org.name, qsTr("%Ln people", "", count)]);
                                    }
                                    page.facts.filter(f => /^https?:\/\//.test(f.value)).forEach(f => rows.push([f.key, f.value, ""]));
                                    return rows;
                                }
                                delegate: RowLayout {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 34
                                    spacing: 0
                                    Label {
                                        Layout.preferredWidth: 96
                                        text: modelData[0]
                                        color: theme.secondary
                                        font.pixelSize: theme.textSize + 1
                                        elide: Text.ElideRight
                                    }
                                    Label {
                                        text: modelData[1]
                                        color: theme.accentText
                                        font.pixelSize: theme.textSize + 2
                                        elide: Text.ElideRight
                                        Layout.maximumWidth: side.width - 110
                                    }
                                    Label {
                                        horizontalAlignment: Text.AlignLeft
                                        Layout.fillWidth: true
                                        Layout.leftMargin: 10
                                        text: modelData[2]
                                        color: theme.secondary
                                        font.pixelSize: theme.textSize + 1
                                        elide: Text.ElideRight
                                    }
                                }
                            }
                        }
                    }

                    Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: theme.rule }
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 14
                        spacing: 10
                        Icon { name: "lock"; Layout.alignment: Qt.AlignTop }
                        Label {
                            horizontalAlignment: Text.AlignLeft
                            Layout.fillWidth: true
                            text: qsTr("Agents can read everything here except locked facts. What an agent reads goes to its model provider.")
                            color: theme.secondary
                            font.pixelSize: theme.textSize + 1
                            wrapMode: Text.Wrap
                        }
                    }
                }
            }
        }
    }

    // m: pick the duplicate; it is folded into the one on this page.
    Popup {
        id: merging
        objectName: "merge"
        anchors.centerIn: Overlay.overlay
        width: Math.min(560, page.width - 80)
        modal: true
        focus: true
        padding: 24
        property int pick: 0
        readonly property var matches: backend.people.filter(q => q.id !== page.p.id && q.name.toLowerCase().indexOf(mergeName.text.trim().toLowerCase()) >= 0).slice(0, 6)
        onOpenedChanged: {
            win.dialogOpen = opened;
            if (opened) {
                mergeName.text = "";
                pick = 0;
                mergeName.forceActiveFocus();
            }
        }
        background: Rectangle { color: theme.pane; border.color: theme.rule; radius: theme.radius }

        ColumnLayout {
            width: parent.width
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            Label {
                horizontalAlignment: Text.AlignLeft
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: qsTr("Merge someone into %1").arg(page.p.name || "")
                font.bold: true
                font.pixelSize: theme.textSize + 4
                color: theme.bright
                wrapMode: Text.Wrap
            }
            Label {
                horizontalAlignment: Text.AlignLeft
                Layout.fillWidth: true
                text: qsTr("Their lines, facts and private facts move here, and their file goes. Undo puts them back.")
                color: theme.secondary
                font.pixelSize: theme.textSize + 1
                wrapMode: Text.Wrap
            }
            TextField {
                id: mergeName
                objectName: "mergeName"
                Layout.fillWidth: true
                placeholderText: qsTr("Who?")
                Material.roundedScale: theme.radius
                Keys.onUpPressed: merging.pick = Math.max(0, merging.pick - 1)
                Keys.onDownPressed: merging.pick = Math.min(merging.matches.length - 1, merging.pick + 1)
                onTextChanged: merging.pick = 0
                onAccepted: {
                    if (merging.matches.length === 0)
                        return;
                    backend.merge(page.p.id, merging.matches[merging.pick].id);
                    merging.close();
                }
            }
            Repeater {
                model: merging.matches
                delegate: Label {
                    required property var modelData
                    required property int index
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: modelData.org && modelData.org.name ? qsTr("%1, %2").arg(modelData.name).arg(modelData.org.name) : modelData.name
                    color: index === merging.pick ? theme.bright : theme.text
                    font.bold: index === merging.pick
                    font.pixelSize: theme.textSize + 2
                    elide: Text.ElideRight
                }
            }
            RowLayout {
                spacing: 24
                KeyHint { key: "↵"; word: qsTr("Merge") }
                KeyHint { key: "Esc"; word: qsTr("Cancel") }
            }
        }
    }

    // Shift+Del: forgetting needs the name typed out.
    Popup {
        id: forgetting
        objectName: "forget"
        anchors.centerIn: Overlay.overlay
        width: Math.min(600, page.width - 80)
        modal: true
        focus: true
        padding: 24
        onOpenedChanged: {
            win.dialogOpen = opened;
            if (opened) {
                forgetName.text = "";
                forgetName.forceActiveFocus();
            }
        }
        background: Rectangle { color: theme.pane; border.color: theme.rule; radius: theme.radius }

        ColumnLayout {
            width: parent.width
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            Label {
                horizontalAlignment: Text.AlignLeft
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: qsTr("Forget %1?").arg(page.p.name || "")
                font.bold: true
                font.pixelSize: theme.textSize + 4
                color: theme.bright
                wrapMode: Text.Wrap
            }
            Label {
                horizontalAlignment: Text.AlignLeft
                objectName: "forgetWarning"
                Layout.fillWidth: true
                text: {
                    const gone = qsTr("Their file, every line about them and their private facts are taken out of Kin, and this can't be undone.");
                    if (!backend.remote)
                        return gone;
                    const until = new Date(Words.parse(backend.today).getTime() + 30 * 86400000).toLocaleDateString(Qt.locale(), qsTr("ddd d MMM yyyy"));
                    return qsTr("%1 The server's nightly backups keep them until %2.").arg(gone).arg(until);
                }
                color: theme.text
                font.pixelSize: theme.textSize + 2
                wrapMode: Text.Wrap
            }
            TextField {
                id: forgetName
                objectName: "forgetName"
                Layout.fillWidth: true
                // A placeholder has no textFormat, and a "<" could make it HTML.
                placeholderText: qsTr("Type %1 to confirm").arg((page.p.name || "").replace(/</g, "‹"))
                Material.roundedScale: theme.radius
                onAccepted: {
                    if (text.trim() !== page.p.name)
                        return;
                    backend.forget(page.p.id);
                    forgetting.close();
                }
            }
            RowLayout {
                spacing: 24
                KeyHint { key: "↵"; word: qsTr("Forget"); opacity: forgetName.text.trim() === page.p.name ? 1 : 0.4 }
                KeyHint { key: "Esc"; word: qsTr("Cancel") }
            }
        }
    }
}
