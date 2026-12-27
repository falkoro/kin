import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import "Words.js" as Words

ApplicationWindow {
    id: win
    width: 1280
    height: 800
    minimumWidth: 960
    minimumHeight: 600
    visible: true
    title: "Kin"
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.text

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    // Single keys rest while a text field has the keyboard.
    readonly property bool typing: activeFocusItem instanceof TextInput
    readonly property bool keys: !typing && !overlay.opened && !dialogOpen
    property bool dialogOpen: false
    property int page: 0          // 0 Today, 1 People, 2 Changes, 3 a person, 4 Outreach
    property int pageBefore: 0

    onActiveChanged: backend.active = active

    function openPerson(id) {
        if (page !== 3)
            pageBefore = page;
        backend.openPerson(id);
        page = 3;
        // From the search, the page's keys work at once.
        content.forceActiveFocus();
    }

    Connections {
        target: backend
        function onAdded(id) { win.openPerson(id); }
        // The draft changed after it was read: show it as it is now.
        function onDraftChanged(id) {
            const now = backend.drafts.find(d => d.id === id);
            if (now && !win.dialogOpen)
                sending.look(now, true);
        }
    }
    function show(index) {
        if (page === 3)
            backend.closePerson();
        page = index;
        content.forceActiveFocus();
    }
    function goBack() {
        if (page === 1 && people.searching && people.text !== "") {
            people.clear();
        } else if (typing) {
            content.forceActiveFocus();
        } else if (page === 3) {
            show(pageBefore);
        } else if (page === 1) {
            people.clear();
        }
    }

    Shortcut { sequence: "Space"; enabled: win.keys; onActivated: line.focusLine() }
    Shortcut { sequence: "Esc"; enabled: !overlay.opened && !win.dialogOpen; onActivated: win.goBack() }
    Shortcut { sequence: "?"; enabled: !win.typing && !win.dialogOpen; onActivated: overlay.opened ? overlay.close() : overlay.open() }
    Shortcut { sequence: "Q"; enabled: win.keys; onActivated: Qt.quit() }
    Shortcut { sequence: "T"; enabled: win.keys; onActivated: win.show(0) }
    Shortcut { sequence: "P"; enabled: win.keys; onActivated: win.show(1) }
    Shortcut { sequence: "C"; enabled: win.keys; onActivated: win.show(2) }
    Shortcut { sequence: "B"; enabled: win.keys; onActivated: win.show(4) }
    Shortcut { sequence: "/"; enabled: win.keys; onActivated: { win.show(1); people.focusSearch(); } }
    // An import lands in Today's To review, so that is where it opens.
    Shortcut { sequence: "I"; enabled: win.keys; onActivated: { win.show(0); backend.importContacts(); } }
    Shortcut { sequence: "Ctrl+Z"; enabled: win.keys && backend.canUndo; onActivated: backend.undoLast() }
    Shortcut { sequence: "Ctrl+Shift+Z"; enabled: win.keys && backend.canRedo; onActivated: backend.redo() }

    Timer {
        interval: 8000
        running: backend.notice !== ""
        onTriggered: backend.dismissNotice()
    }

    // Right-to-left languages mirror the window; the Translator sets the
    // application's layout direction.
    Item {
        id: content
        anchors.fill: parent
        focus: true
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 28
            anchors.topMargin: 20
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                spacing: 28

                Repeater {
                    model: [[qsTr("Today"), 0], [qsTr("People"), 1], [qsTr("Outreach"), 4], [qsTr("Changes"), 2]]
                    delegate: PlainLabel {
                        required property var modelData
                        readonly property int index: modelData[1]
                        readonly property bool current: win.page === index || (win.page === 3 && win.pageBefore === index)
                        objectName: "tab" + index
                        text: modelData[0]
                        font.pixelSize: theme.textSize + 8
                        font.bold: current
                        color: current ? theme.bright : theme.secondary
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: win.show(parent.index)
                        }
                    }
                }
                Item { Layout.fillWidth: true }
                PlainLabel {
                    text: Words.longDate(backend.today, translator.language)
                    color: theme.secondary
                    font.pixelSize: theme.textSize + 2
                }
            }

            CommandLine {
                id: line
                Layout.fillWidth: true
                Layout.topMargin: 20
                about: win.page === 3 ? (backend.person.name || "") : ""
                onLeave: content.forceActiveFocus()
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.topMargin: 14

                StackLayout {
                    anchors.fill: parent
                    currentIndex: win.page
                    visible: backend.online && backend.problem === ""

                    TodayPage {
                        active: win.page === 0 && win.keys
                        onOpen: id => win.openPerson(id)
                        onPutBack: text => line.put(text)
                    }
                    PeoplePage {
                        id: people
                        active: win.page === 1 && !win.dialogOpen && !overlay.opened
                        onOpen: id => win.openPerson(id)
                    }
                    ChangesPage {
                        active: win.page === 2 && win.keys
                        onOpen: id => win.openPerson(id)
                    }
                    PersonPage {
                        active: win.page === 3 && win.keys
                        onOpen: id => win.openPerson(id)
                        onGone: win.show(win.pageBefore)
                        onWrite: person => composer.write(person, null)
                        onStand: person => standing.ask(person)
                    }
                    OutreachPage {
                        active: win.page === 4 && win.keys
                        onOpen: id => win.openPerson(id)
                        onWrite: (person, draft) => composer.write(person, draft)
                        onSend: draft => sending.look(draft, false)
                        onStand: person => standing.ask(person)
                    }
                }

                // Offline, or refused: nothing stale is shown, only why.
                ColumnLayout {
                    objectName: "offline"
                    anchors.centerIn: parent
                    width: Math.min(parent.width, 620)
                    visible: !backend.online || backend.problem !== ""
                    spacing: 12

                    PlainLabel {
                        Layout.fillWidth: true
                        text: backend.online ? backend.problem.charAt(0).toUpperCase() + backend.problem.slice(1) : qsTr("Can't reach Kin at %1.").arg(Words.ltr(backend.where))
                        color: theme.bright
                        font.pixelSize: theme.textSize + 8
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignHCenter
                    }
                    PlainLabel {
                        Layout.fillWidth: true
                        text: qsTr("Kin tries again every few seconds while this window is open. Nothing is shown until it answers, so nothing you see is out of date.")
                        color: theme.secondary
                        font.pixelSize: theme.textSize + 2
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignHCenter
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 14

                PlainLabel {
                    objectName: "status"
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                    font.pixelSize: theme.textSize + 2
                    color: backend.notice !== "" ? theme.accentText : theme.text
                    text: {
                        if (backend.notice !== "")
                            return backend.notice;
                        if (!backend.online || backend.problem !== "")
                            return qsTr("Offline");
                        if (win.page === 2)
                            return qsTr("%Ln changes", "", backend.changeCount);
                        const where = backend.remote ? qsTr("%Ln people on %1", "", backend.peopleCount)
                                                     : qsTr("%Ln people in %1", "", backend.peopleCount);
                        return win.page === 1 ? qsTr("%1, sorted by name").arg(where.arg(Words.ltr(backend.where))) : where.arg(Words.ltr(backend.where));
                    }
                }
                KeyHint { key: "?"; word: qsTr("shortcuts") }
            }
        }
    }

    KeysOverlay { id: overlay }
    Composer { id: composer }
    SendDialog { id: sending }
    StandDialog { id: standing }

    // Undo found the line edited since: both versions, and the choice.
    Popup {
        id: conflict
        objectName: "conflict"
        property var versions: ({})
        anchors.centerIn: Overlay.overlay
        width: Math.min(640, win.width - 80)
        modal: true
        focus: true
        padding: 28
        onOpenedChanged: win.dialogOpen = opened
        background: Rectangle { color: theme.pane; border.color: theme.rule; radius: theme.radius }

        Connections {
            target: backend
            function onConflict(versions) {
                conflict.versions = versions;
                conflict.open();
            }
        }
        Shortcut { sequence: "1"; enabled: conflict.opened; onActivated: conflict.close() }
        Shortcut { sequence: "2"; enabled: conflict.opened; onActivated: { backend.resolveConflict(true); conflict.close(); } }

        ColumnLayout {
            width: parent.width
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            PlainLabel {
                Layout.fillWidth: true
                text: qsTr("That line was edited since Kin wrote it.")
                font.pixelSize: theme.textSize + 4
                font.bold: true
                color: theme.bright
                wrapMode: Text.Wrap
            }
            Repeater {
                model: conflict.versions.candidates || []
                delegate: ColumnLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 6
                    PlainLabel { text: qsTr("Yours, in %1").arg(modelData.file); color: theme.secondary; font.pixelSize: theme.textSize + 1 }
                    PlainLabel {
                        Layout.fillWidth: true
                        text: modelData.now
                        font.family: "monospace"
                        font.pixelSize: theme.textSize + 1
                        color: theme.text
                        wrapMode: Text.WrapAnywhere
                    }
                    PlainLabel { text: qsTr("The old line"); color: theme.secondary; font.pixelSize: theme.textSize + 1 }
                    PlainLabel {
                        Layout.fillWidth: true
                        text: modelData.undo === "" ? qsTr("(none: the line is taken out)") : modelData.undo
                        font.family: "monospace"
                        font.pixelSize: theme.textSize + 1
                        color: theme.text
                        wrapMode: Text.WrapAnywhere
                    }
                }
            }
            RowLayout {
                spacing: 24
                KeyHint { key: "1"; word: qsTr("Keep yours") }
                KeyHint { key: "2"; word: qsTr("Put back the old line") }
                KeyHint { key: "Esc"; word: qsTr("Cancel") }
            }
        }
    }
}
