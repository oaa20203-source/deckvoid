import QtQuick 2.15
import DeckVoidTheme 1.0

// An on/off switch: dark when on (design/mockups/settings.html)
Rectangle {
    id: toggle
    property bool on: false
    property real cq: 12
    signal toggled()

    // A controller's A (Return or Space) flips it; the D-pad reaches it through GlassNav
    property bool glassNav: true
    activeFocusOnTab: glassNav
    Keys.onReturnPressed: toggle.toggled()
    Keys.onEnterPressed: toggle.toggled()
    Keys.onSpacePressed: toggle.toggled()
    GlassGlow { padX: 0.25 * cq; padY: 0.25 * cq }

    width: 3.2 * cq
    height: 1.8 * cq
    radius: height / 2
    color: on ? Theme.glassText : Theme.glassTrack

    Rectangle {
        width: 1.3 * toggle.cq
        height: width
        radius: width / 2
        y: 0.25 * toggle.cq
        x: toggle.on ? parent.width - width - 0.25 * toggle.cq : 0.25 * toggle.cq
        color: "#FFFFFF"
        Behavior on x { NumberAnimation { duration: 120 } }
    }
    MouseArea {
        anchors.fill: parent
        anchors.margins: -0.6 * toggle.cq
        cursorShape: Qt.PointingHandCursor
        onClicked: toggle.toggled()
    }
}
