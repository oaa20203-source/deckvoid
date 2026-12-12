import QtQuick
import QtQuick.Controls
import DeckVoidTheme 1.0

// One line of a GlassMenu
MenuItem {
    id: item
    readonly property real cq: menu ? menu.cq : 12

    enabled: visible
    height: visible ? implicitHeight : 0
    implicitHeight: 3.7 * cq
    leftPadding: 1.2 * cq
    rightPadding: 1.2 * cq
    topPadding: 0
    bottomPadding: 0

    contentItem: Text {
        text: item.text
        color: Theme.glassText
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
        font.family: Theme.sansFont
        font.pixelSize: 1.6 * item.cq
    }
    background: Rectangle {
        radius: 1 * item.cq
        color: item.highlighted || item.hovered || item.activeFocus ? Theme.glassLine : "transparent"
    }

    Keys.onReturnPressed: { triggered(); menu.close() }
    Keys.onEnterPressed: { triggered(); menu.close() }
}
