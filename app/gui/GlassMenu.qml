import QtQuick
import QtQuick.Controls
import QtQuick.Effects
import DeckVoidTheme 1.0

// The right-click menu of a Glass screen: a white panel with the soft warm shadow of
// a lifted card (GlassGlow). Fill it with GlassMenuItem. `cq` is the page's unit.
Menu {
    id: menu
    property real cq: 12
    // Where the focus goes back to when the menu closes
    property Item opener: null

    width: 19 * cq
    padding: 0.6 * cq
    onClosed: if (opener && opener.visible) opener.forceActiveFocus()

    // From a controller or the keyboard: under the opener's centre, first item focused
    function openFrom(item, byKeys) {
        opener = byKeys ? item : null
        if (!byKeys) {
            popup()
            return
        }
        popup(item, (item.width - width) / 2, item.height / 2)
        for (var i = 0; i < count; i++) {
            if (itemAt(i).visible) {
                currentIndex = i
                itemAt(i).forceActiveFocus(Qt.TabFocusReason)
                break
            }
        }
    }

    background: Item {
        RectangularShadow {
            anchors.fill: parent
            radius: 1.5 * menu.cq
            offset.y: 1.0 * menu.cq
            blur: 2.4 * menu.cq
            color: Qt.rgba(90 / 255, 60 / 255, 30 / 255, 0.22)
        }
        Rectangle {
            anchors.fill: parent
            radius: 1.5 * menu.cq
            color: "#FFFFFF"
            border.width: 1
            border.color: Theme.glassPillBorder
        }
    }
}
