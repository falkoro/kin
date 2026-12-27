import QtQuick
import QtQuick.Controls

// A label that shows its text as it is. Without a textFormat, Qt guesses: a
// fact or a name with HTML in it would be drawn as HTML and fetch its
// pictures. Every label is one of these, but for the few whose HTML is Kin's
// own; those are a Label with its textFormat said, and escape what they show.
Label {
    textFormat: Text.PlainText
}
