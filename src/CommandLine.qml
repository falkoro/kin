import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The one place to tell Kin something. The short form is recorded at once;
// anything else goes to the agent as a job.
Rectangle {
    id: line
    property string about
    readonly property alias text: input.text
    readonly property var preview: input.text.trim() === "" ? ({ shortForm: false }) : backend.preview(input.text)
    signal leave()

    function focusLine() { input.forceActiveFocus(); }
    function put(text) {
        input.text = text;
        input.forceActiveFocus();
    }

    implicitHeight: 52
    color: theme.pane
    radius: theme.radius

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 20
        anchors.rightMargin: 14
        spacing: 16

        Icon { name: "chevron"; color: theme.accentText }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            TextInput {
                id: input
                objectName: "line"
                anchors.fill: parent
                verticalAlignment: TextInput.AlignVCenter
                color: theme.bright
                selectionColor: theme.rule
                selectedTextColor: theme.bright
                font.pixelSize: theme.textSize + 4
                maximumLength: 2000
                clip: true
                Keys.onReturnPressed: line.submit()
                Keys.onEnterPressed: line.submit()
            }
            PlainLabel {
                anchors.fill: parent
                verticalAlignment: Text.AlignVCenter
                visible: input.text === ""
                text: line.about !== "" ? qsTr("Tell Kin what happened with %1…").arg(line.about.split(" ")[0]) : qsTr("Tell Kin what happened…")
                color: theme.secondary
                font.pixelSize: theme.textSize + 4
                elide: Text.ElideRight
            }
        }

        PlainLabel {
            objectName: "preview"
            text: line.preview.shortForm ? qsTr("Recorded at once")
                  : backend.agentReady ? qsTr("Goes to %1").arg(backend.agentName)
                  : qsTr("No agent: only the short form works")
            color: theme.secondary
            font.pixelSize: theme.textSize + 2
        }

        Rectangle {
            implicitWidth: cap.implicitWidth + 18
            implicitHeight: cap.implicitHeight + 10
            color: "transparent"
            border.color: theme.secondary
            radius: Math.min(4, theme.radius)
            PlainLabel {
                id: cap
                anchors.centerIn: parent
                text: input.activeFocus ? "↵" : "Space"
                color: theme.text
                font.pixelSize: theme.textSize + 1
            }
        }
    }

    function submit() {
        if (input.text.trim() === "")
            return;
        backend.submit(input.text);
        input.text = "";
        line.leave();
    }
}
