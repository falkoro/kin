import QtQuick
import QtQuick.Controls

// Kin's own HTML for a mail or a signature (Backend.mailLooks), on white, as
// most people will read it, whatever the window's theme.
Rectangle {
    property alias html: label.text
    color: "#ffffff"
    radius: Math.min(4, theme.radius)
    implicitHeight: label.implicitHeight + 32

    Label {
        id: label
        objectName: "mailHtml"
        x: 16
        y: 16
        width: parent.width - 32
        horizontalAlignment: Text.AlignLeft
        LayoutMirroring.enabled: false
        textFormat: Text.RichText
        color: "#1c1c1c"
        wrapMode: Text.WrapAtWordBoundaryOrAnywhere
    }
}
