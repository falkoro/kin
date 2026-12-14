import QtQuick
import QtQuick.Shapes

// Kin's few line icons, drawn at 16 px in the theme's colour: keyboard (typed
// in Kin), prompt (said to an agent), mail, card (imported), chevron, lock,
// check, search.
Item {
    id: icon
    property string name: "prompt"
    property color color: theme.secondary
    implicitWidth: 16
    implicitHeight: 16

    readonly property var paths: ({
        keyboard: "M1.5 4.5h13v8h-13z M4 7h1 M7 7h1 M10 7h1 M4 10h8",
        prompt: "M1.5 3.5h13v10h-13z M4.5 6.5l2.5 2-2.5 2 M8.5 10.5h3",
        mail: "M1.5 3.5h13v9h-13z M1.5 3.5l6.5 5 6.5-5",
        card: "M1.5 3.5h13v9h-13z M6 6a1.5 1.5 0 1 0 0.01 0 M3.5 10.5c0.5-1.5 4.5-1.5 5 0 M10 6.5h2.5 M10 9h2.5",
        chevron: "M6 3.5l4.5 4.5-4.5 4.5",
        lock: "M3.5 7.5h9v6h-9z M5.5 7.5v-2a2.5 2.5 0 0 1 5 0v2",
        check: "M3 8.5l3 3 7-7",
        search: "M7 2.5a4.5 4.5 0 1 0 0 9a4.5 4.5 0 1 0 0-9z M10.5 10.5l3.5 3.5"
    })

    Shape {
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer
        transform: Scale { xScale: icon.width / 16; yScale: icon.height / 16 }
        ShapePath {
            strokeColor: icon.color
            strokeWidth: 1.2
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg { path: icon.paths[icon.name] || "" }
        }
    }
}
