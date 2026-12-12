import QtQuick 2.15

// The pressable part of a Glass control. The mouse, touch, and a controller's A
// (Return or Space, from SdlGamepadKeyNavigation) all press it; the D-pad reaches it
// through GlassNav. Use onActivated where a MouseArea would use onClicked.
// While it has the focus, the control it sits in lifts with the mango glow (GlassGlow).
MouseArea {
    id: hit
    // A stop for the D-pad; false when something around it takes the focus instead
    property bool glassNav: true
    // The look of the focus: see GlassGlow
    property bool card: false
    property bool surface: false
    property real padX: 0
    property real padY: 0
    // The control's corner radius; -1 follows the control's own, or makes a pill
    property real cornerRadius: -1
    signal activated()
    // Set hasMenu to get menuRequested from a right click, a long press, the Menu key
    // or a controller's X / Menu button
    property bool hasMenu: false
    signal menuRequested(bool byKeys)

    anchors.fill: parent
    cursorShape: Qt.PointingHandCursor
    activeFocusOnTab: glassNav
    acceptedButtons: hasMenu ? Qt.LeftButton | Qt.RightButton : Qt.LeftButton
    onClicked: function(mouse) {
        if (mouse.button === Qt.RightButton) hit.menuRequested(false)
        else hit.activated()
    }
    onPressAndHold: function(mouse) {
        if (hit.hasMenu && mouse.button === Qt.LeftButton) hit.menuRequested(false)
        else mouse.accepted = false
    }
    Keys.onPressed: function(event) {
        // Controller X arrives as F13, Start as Menu
        if (hit.hasMenu && (event.key === Qt.Key_Menu || event.key === Qt.Key_F13)) {
            hit.menuRequested(true)
            event.accepted = true
        }
    }
    Keys.onReturnPressed: hit.activated()
    Keys.onEnterPressed: hit.activated()
    Keys.onSpacePressed: hit.activated()

    // Drawn behind, and lifting, the control this sits in
    // Reparented imperatively: a `parent: hit.parent` binding loops, because moving
    // the glow out of the hit changes the hit's children while the binding runs.
    Component.onCompleted: glowItem.parent = hit.parent
    onParentChanged: if (glowItem) glowItem.parent = hit.parent

    GlassGlow {
        id: glowItem
        shown: hit.activeFocus
        card: hit.card
        surface: hit.surface
        padX: hit.padX
        padY: hit.padY
        cornerRadius: hit.cornerRadius >= 0 ? hit.cornerRadius
                    : (hit.parent && hit.parent.radius !== undefined && hit.parent.radius < hit.parent.height / 2
                       ? hit.parent.radius : -1)
    }
}
