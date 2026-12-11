import QtQuick
import QtQuick.Effects
import QtQuick.Window

// How a focused control looks when the D-pad (or the keyboard) moves through a Glass
// screen. From the controller mode in design/ui-redesign/DESIGN.md and its tokens.json
// ("elevation"): the focused thing lifts, sits on a soft warm shadow and wears a thin
// mango halo. There is no outline.
//
//   card  (app tiles)              scale 1.06, up 6 px, shadow 0 18 40 rgba(90,60,30,.22), halo 4 px mango at 20 %
//   small (buttons, rows, links)   up 3 px,             shadow 0 12 26 rgba(90,60,30,.18), halo 4 px mango at 24 %
//
// Put it inside the thing that takes the focus, or set `parent` to the thing that should
// lift. It draws behind its parent. A transparent thing (a settings row, a text link)
// sets `surface` to rise onto a white card, as the rows do in mockups/controller-settings.png.
// The mouse never gives a control the focus, so none of this shows until a key or a
// controller is used.
Item {
    id: glow
    property bool shown: parent ? parent.activeFocus : false
    property bool card: false
    property bool surface: false
    // How far the surface and halo reach past the parent on each side
    property real padX: 0
    property real padY: 0
    // The parent's corner radius; -1 makes a pill
    property real cornerRadius: -1

    // The tokens are pixels at the Deck's 1280x800; scale them with the window
    readonly property real u: Window.width > 0 ? Math.max(0.75, Math.min(Window.width, Window.height * 1.6) / 1280) : 1
    readonly property real r: cornerRadius >= 0 ? cornerRadius + Math.min(padX, padY) : Math.min(width, height) / 2
    readonly property color mango: "#F7B267"

    z: -1
    anchors.fill: parent
    anchors.leftMargin: -padX
    anchors.rightMargin: -padX
    anchors.topMargin: -padY
    anchors.bottomMargin: -padY

    opacity: shown ? 1 : 0
    visible: opacity > 0
    Behavior on opacity { NumberAnimation { duration: 140; easing.type: Easing.OutCubic } }

    // The lift, applied to the parent so its content moves with the shadow
    property real liftY: shown ? -(card ? 6 : 3) * u : 0
    property real liftScale: shown && card ? 1.06 : 1
    Behavior on liftY { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
    Behavior on liftScale { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
    Translate { id: lift; y: glow.liftY }
    Component.onCompleted: if (parent) parent.transform = lift
    onParentChanged: if (parent) parent.transform = lift
    Binding { target: glow.parent; property: "scale"; value: glow.liftScale; when: glow.card && glow.parent !== null }

    RectangularShadow {
        anchors.fill: parent
        radius: glow.r
        offset.y: (glow.card ? 18 : 12) * glow.u
        blur: (glow.card ? 40 : 26) * glow.u
        color: Qt.rgba(90 / 255, 60 / 255, 30 / 255, glow.card ? 0.22 : 0.18)
    }
    // The halo: CSS "0 0 0 4px", a band just outside the shape
    Rectangle {
        anchors.fill: parent
        anchors.margins: -4 * glow.u
        radius: glow.r + 4 * glow.u
        color: "transparent"
        border.width: 4 * glow.u
        border.color: Qt.rgba(247 / 255, 178 / 255, 103 / 255, glow.card ? 0.20 : 0.24)
    }
    Rectangle {
        visible: glow.surface
        anchors.fill: parent
        radius: glow.r
        color: "#FFFFFF"
    }
}
