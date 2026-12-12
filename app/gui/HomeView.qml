import QtQuick 2.15
import QtQuick.Controls 2.15
import QtCore

import ComputerModel 1.0
import AppModel 1.0
import ComputerManager 1.0
import StreamingPreferences 1.0
import DeckVoidTheme 1.0
import "GlassNav.js" as GlassNav

// Home (design/mockups/home-glass.html): built around one PC. The left column holds
// the name and the settings changed most; the right has the PC as a glass tile and
// its apps below, most recently used first. Everything turns grey while the PC is off.
Item {
    id: home
    objectName: qsTr("Home")

    // The mockup is 100 units wide at 16:10; the whole page scales with the window
    readonly property real cq: Math.min(width, height * 1.6) / 100

    property ComputerModel computerModel: createModel()
    property var pc: null           // the PC shown: a paired one if there is one
    property var appModel: null
    property var desktopApp: null   // started by the button on the PC tile
    property var tiles: []          // the other apps, most recently used first
    property bool devReady: false   // developer aid: show the PC as ready
    property bool wakeFailed: false // the last wake got no answer in 90 s
    Connections {
        target: home.computerModel
        function onWakeTimedOut(name) { if (home.hasPc && home.pc.name === name) home.wakeFailed = true }
    }

    readonly property bool hasPc: pc !== null
    readonly property bool pcOnline: hasPc && (pc.online || devReady)
    readonly property bool pcReady: pcOnline && (pc.paired || devReady)
    readonly property bool pcOff: hasPc && !pcOnline

    readonly property string statusText: {
        if (!hasPc) return qsTr("No PC yet")
        if (devReady) return qsTr("Ready")
        if (pc.statusUnknown) return qsTr("Checking…")
        if (!pc.online && pc.wakeSeconds >= 0) return qsTr("Waking… %1 s").arg(pc.wakeSeconds)
        if (!pc.online) return wakeFailed ? qsTr("Asleep: no answer to the wake") : qsTr("Asleep")
        if (!pc.paired) return qsTr("Not paired")
        if (pc.runningApp !== "") return qsTr("Running %1").arg(pc.runningApp)
        return qsTr("Ready")
    }
    readonly property string buttonText: {
        if (!hasPc) return qsTr("Add a PC")
        if (devReady) return qsTr("Stream desktop")
        if (pc.statusUnknown) return ""
        if (!pc.online && pc.wakeSeconds >= 0) return qsTr("Waking…")
        if (!pc.online) return pc.wakeable ? qsTr("Wake") : ""
        if (!pc.paired) return qsTr("Pair")
        return desktopApp ? qsTr("Stream desktop") : ""
    }

    function createModel() {
        var model = Qt.createQmlObject('import ComputerModel 1.0; ComputerModel {}', parent, '')
        model.initialize(ComputerManager)
        return model
    }

    // Most recent launches, per PC: {"<pc uuid>": {"<app id>": <time in ms>}}
    Settings {
        id: store
        category: "home"
        property string recents: "{}"
    }
    function recentsFor(uuid) {
        try { return JSON.parse(store.recents)[uuid] || {} } catch (e) { return {} }
    }
    function remember(appId) {
        var all = {}
        try { all = JSON.parse(store.recents) } catch (e) {}
        var uuid = computerModel.uuidAt(pc.idx)
        if (!all[uuid]) all[uuid] = {}
        all[uuid][appId] = Date.now()
        store.recents = JSON.stringify(all)
        refreshTiles()
    }
    function ago(ms) {
        var minutes = Math.floor((Date.now() - ms) / 60000)
        if (minutes < 1) return qsTr("just now")
        if (minutes < 60) return qsTr("%1 min ago").arg(minutes)
        if (minutes < 60 * 24) return qsTr("%1 h ago").arg(Math.floor(minutes / 60))
        return qsTr("%1 d ago").arg(Math.floor(minutes / (60 * 24)))
    }

    // The PC list, as objects that follow the model
    Instantiator {
        id: pcs
        model: home.computerModel
        delegate: QtObject {
            property int idx: index
            property string name: model.name
            property bool online: model.online
            property bool paired: model.paired
            property bool wakeable: model.wakeable
            property int wakeSeconds: model.wakeSeconds
            property bool statusUnknown: model.statusUnknown
            property string runningApp: model.runningApp
            onPairedChanged: home.pick()
        }
        onObjectAdded: home.pick()
        onObjectRemoved: home.pick()
    }
    function pick() {
        var best = null
        for (var i = 0; i < pcs.count; i++) {
            var o = pcs.objectAt(i)
            if (o && (!best || (o.paired && !best.paired))) best = o
        }
        var changed = best !== pc
        pc = best
        if (changed) rebuildApps()
    }

    function rebuildApps() {
        if (appModel) {
            appModel.destroy()
            appModel = null
        }
        // The app list is remembered from the last time the PC was on, so it shows (in grey) while the PC is off
        if (pc) {
            var model = Qt.createQmlObject('import AppModel 1.0; AppModel {}', home, '')
            model.initialize(ComputerManager, pc.idx, false)
            appModel = model
        }
        refreshTiles()
    }

    Instantiator {
        id: apps
        model: home.appModel
        delegate: QtObject {
            property int idx: index
            property string name: model.name
            property int appid: model.appid
            property bool running: model.running
            property bool special: model.sleepAction || model.notice
        }
        onObjectAdded: home.refreshTiles()
        onObjectRemoved: home.refreshTiles()
    }
    function refreshTiles() {
        var recent = pc ? recentsFor(computerModel.uuidAt(pc.idx)) : {}
        var list = []
        var desktop = null
        for (var i = 0; i < apps.count; i++) {
            var a = apps.objectAt(i)
            if (!a || a.special) continue
            if (!desktop && /^desktop$/i.test(a.name)) { desktop = a; continue }
            list.push({ "app": a, "when": recent[a.appid] || 0 })
        }
        list.sort(function(x, y) { return y.when - x.when || x.app.idx - y.app.idx })
        desktopApp = desktop
        tiles = list
    }

    function launch(app) {
        if (!pcReady || !appModel || !app) return
        var verb = appModel.launchVerbForApp(app.idx)
        if (verb === 2) {
            // Another app is running on the PC: ask before quitting it
            quitAppDialog.ask(appModel.getRunningAppName(), app.appid)
            return
        }
        startStream(app, verb === 1, false)
    }
    // `replacing`: takes the place of the screen on top (QuitSegue) instead of covering it
    function startStream(app, isResume, replacing) {
        var session = appModel ? appModel.createSessionForApp(app.idx, -2) : null
        if (!session) return false
        remember(app.appid)
        var segue = Qt.createComponent("StreamSegue.qml").createObject(stackView, {
            "appName": app.name, "session": session, "isResume": isResume
        })
        if (replacing) stackView.replace(segue)
        else stackView.push(segue)
        return true
    }

    function startPairing() {
        var pin = computerModel.generatePinString()
        computerModel.pairComputer(pc.idx, pin)
        openPair(pc.name, pin)
    }
    function openPair(name, pin) {
        stackView.push(Qt.createComponent("PairView.qml").createObject(stackView, {
            "computerModel": computerModel, "pcName": name, "pin": pin
        }))
    }
    // Developer aid (DECKVOID_START_VIEW=pair)
    function openPairPreview() { openPair(hasPc ? pc.name : "Gaming PC", "4719") }

    function primary() {
        if (!hasPc) window.showAddPc()
        else if (devReady || pc.statusUnknown) return
        else if (!pc.online) { if (pc.wakeable && pc.wakeSeconds < 0) { wakeFailed = false; computerModel.wakeComputer(pc.idx) } }
        else if (!pc.paired) startPairing()
        else launch(desktopApp)
    }

    Binding { target: window; property: "pcOff"; value: home.pcOff }

    Keys.onReturnPressed: primary()
    Keys.onEnterPressed: primary()

    // The D-pad moves between the controls (GlassNav); the first press lands on the
    // PC's button, or the first app when the button is hidden
    property Item glassLast: null
    Keys.onPressed: function(event) {
        GlassNav.handle(home, event, window.activeFocusItem,
                        heroButton.visible ? heroHit : (appRow.count > 0 ? appRow.itemAtIndex(0) : allSettingsHit))
    }

    // Right click on a tile. End session quits what the PC is running; leaving a stream
    // without it keeps the app open on the PC, to be resumed.
    function openTileMenu(item, app, byKeys) {
        tileMenu.app = app
        tileMenu.openFrom(item, byKeys)
    }
    function endSession() {
        if (!pcReady || !appModel) return
        var name = appModel.getRunningAppName()
        if (!name) return
        // Nothing to lose on the desktop
        quitAppDialog.ask(name, 0, /^desktop$/i.test(name))
    }
    GlassMenu {
        id: tileMenu
        property var app: null   // null on the PC's tile
        property bool preview: false
        cq: home.cq
        GlassMenuItem {
            text: tileMenu.app && tileMenu.app.running || tileMenu.preview ? qsTr("Resume session") : qsTr("Start session")
            visible: tileMenu.app !== null
            onTriggered: home.launch(tileMenu.app)
        }
        GlassMenuItem {
            text: qsTr("End session")
            visible: tileMenu.preview || (tileMenu.app ? tileMenu.app.running : home.pcReady && home.hasPc && home.pc.runningApp !== "")
            onTriggered: home.endSession()
        }
    }
    // Developer aid (DECKVOID_START_VIEW=menu)
    function openMenuPreview() {
        tileMenu.preview = true
        if (appRow.count > 0) openTileMenu(appRow.itemAtIndex(0), tiles[0].app, true)
        else openTileMenu(hero, null, true)
    }

    NavigableMessageDialog {
        id: quitAppDialog
        property string appName: ""
        // By id: the lists can be rebuilt while the question is on screen
        property int nextAppId: 0   // started afterwards; 0 for none
        property string pcUuid: ""
        function ask(name, next, sure) {
            appName = name
            nextAppId = next
            pcUuid = computerModel.uuidAt(home.pc.idx)
            if (sure) accepted()
            else open()
        }
        function samePc() { return home.pc && home.appModel && computerModel.uuidAt(home.pc.idx) === pcUuid }
        text: qsTr("Are you sure you want to quit %1? Any unsaved progress will be lost.").arg(appName)
        standardButtons: Dialog.Yes | Dialog.No
        onAccepted: {
            if (!samePc()) return
            var params = { "appName": appName, "quitRunningAppFn": function() { home.appModel.quitRunningApp() } }
            if (nextAppId) {
                var next = nextAppId
                params.startNextApp = function() {
                    for (var i = 0; samePc() && i < apps.count; i++) {
                        var app = apps.objectAt(i)
                        if (app && app.appid === next) return home.startStream(app, false, true)
                    }
                    return false
                }
            }
            stackView.push(Qt.createComponent("QuitSegue.qml").createObject(stackView, params))
        }
    }

    // ---- Left column -------------------------------------------------------
    component QuickRow: Item {
        property alias label: rowLabel.text
        property alias value: rowValue.text
        property bool rule: true
        default property alias content: rowSlot.data
        width: parent.width
        height: 3.3 * home.cq
        Text {
            id: rowLabel
            anchors.verticalCenter: parent.verticalCenter
            color: Theme.glassMuted
            font.family: Theme.sansFont
            font.pixelSize: 1.6 * home.cq
        }
        Text {
            id: rowValue
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            color: Theme.glassText
            font.family: Theme.sansFont
            font.pixelSize: 1.6 * home.cq
        }
        Item { id: rowSlot; anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter; width: childrenRect.width; height: childrenRect.height }
        Rectangle { visible: parent.rule; anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.glassLine }
    }

    Item {
        id: side
        x: 1.8 * cq
        y: 4.4 * cq
        width: 21.1 * cq
        height: parent.height - y - 1.8 * cq

        Rectangle {
            id: namePill
            width: parent.width
            height: nameText.implicitHeight + 2 * cq
            radius: 1.5 * cq
            color: Theme.glassText
            Text {
                id: nameText
                x: 1.5 * cq
                anchors.verticalCenter: parent.verticalCenter
                text: "!ink"
                color: "#FFFFFF"
                font.family: Theme.sansFont
                font.pixelSize: 1.9 * cq
            }
        }

        Column {
            anchors.top: namePill.bottom
            anchors.topMargin: 1.2 * cq
            x: 1.5 * cq
            width: parent.width - 3 * cq

            QuickRow { label: qsTr("Frame rate"); value: qsTr("%1 fps").arg(StreamingPreferences.fps) }
            QuickRow { label: qsTr("Bitrate"); value: qsTr("%1 Mbps").arg(Math.round(StreamingPreferences.bitrateKbps / 100) / 10); rule: false; height: 2.9 * home.cq }
            Rectangle {
                width: parent.width
                height: 0.5 * cq
                radius: height / 2
                color: Theme.glassLine
                clip: true
                Rectangle {
                    width: parent.width * Math.min(1, StreamingPreferences.bitrateKbps / 150000)
                    height: parent.height
                    radius: height / 2
                    gradient: Gradient {
                        orientation: Gradient.Horizontal
                        GradientStop { position: 0; color: Theme.glassOrange }
                        GradientStop { position: 1; color: Theme.glassSage }
                    }
                    // The same bar in grey while the PC is off
                    Rectangle {
                        anchors.fill: parent
                        radius: parent.radius
                        opacity: home.pcOff ? 1 : 0
                        Behavior on opacity { NumberAnimation { duration: 500 } }
                        gradient: Gradient {
                            orientation: Gradient.Horizontal
                            GradientStop { position: 0; color: "#878787" }
                            GradientStop { position: 1; color: "#C3C3C3" }
                        }
                    }
                }
            }
            Item { width: 1; height: 0.9 * cq }
            Rectangle { width: parent.width; height: 1; color: Theme.glassLine }
            QuickRow {
                id: adaptiveRow
                label: qsTr("Adaptive bitrate")
                Rectangle {
                    width: 3.2 * home.cq
                    height: 1.8 * home.cq
                    radius: height / 2
                    color: StreamingPreferences.adaptiveBitrate ? Theme.glassText : Theme.glassTrack
                    Rectangle {
                        width: 1.3 * home.cq
                        height: width
                        radius: width / 2
                        y: 0.25 * home.cq
                        x: StreamingPreferences.adaptiveBitrate ? parent.width - width - 0.25 * home.cq : 0.25 * home.cq
                        color: "#FFFFFF"
                        Behavior on x { NumberAnimation { duration: 120 } }
                    }
                    // The whole row presses it, and lifts as one when the D-pad is on it
                    GlassHit {
                        parent: adaptiveRow
                        surface: true
                        padX: 1.2 * home.cq
                        cornerRadius: 1 * home.cq
                        onActivated: {
                            StreamingPreferences.adaptiveBitrate = !StreamingPreferences.adaptiveBitrate
                            StreamingPreferences.save()
                        }
                    }
                }
            }
            Item { width: 1; height: 1.4 * cq }
            Text {
                text: qsTr("All settings") + "  →"
                color: Theme.glassText
                font.family: Theme.sansFont
                font.pixelSize: 1.6 * cq
                GlassHit { id: allSettingsHit; anchors.margins: -0.6 * home.cq; surface: true; padX: 1 * home.cq; padY: 0.5 * home.cq; cornerRadius: 0.9 * home.cq; onActivated: window.showSettings() }
            }
            Item { width: 1; height: 0.8 * cq; visible: home.hasPc }
            Text {
                id: sendLogsLink
                property string result: ""
                visible: home.hasPc
                width: parent.width
                wrapMode: Text.Wrap
                text: result !== "" ? result : qsTr("Send logs to %1").arg(home.hasPc ? home.pc.name : "")
                color: Theme.glassFaint
                font.family: Theme.sansFont
                font.pixelSize: 1.4 * cq
                GlassHit {
                    anchors.margins: -0.6 * home.cq; surface: true; padX: 1 * home.cq; padY: 0.5 * home.cq; cornerRadius: 0.9 * home.cq
                    onActivated: { sendLogsLink.result = qsTr("Sending logs…"); home.computerModel.sendLogsToHost(home.pc.idx) }
                }
                Connections {
                    target: home.computerModel
                    function onLogsSent(ok, message) { sendLogsLink.result = message; sendLogsResetTimer.restart() }
                }
                Timer { id: sendLogsResetTimer; interval: 8000; onTriggered: sendLogsLink.result = "" }
            }
        }

        Text {
            x: 1.5 * cq
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 0.6 * cq
            text: "+  " + qsTr("Add a PC")
            color: Theme.glassFaint
            font.family: Theme.sansFont
            font.pixelSize: 1.9 * cq
            GlassHit { anchors.margins: -0.6 * home.cq; surface: true; padX: 1 * home.cq; padY: 0.5 * home.cq; cornerRadius: 0.9 * home.cq; onActivated: window.showAddPc() }
        }
    }

    // ---- The PC and its apps -----------------------------------------------
    Item {
        id: main
        x: 24.3 * cq
        y: 4.4 * cq
        width: parent.width - x - 1.8 * cq
        height: parent.height - y - 1.8 * cq
        readonly property real gap: 1.4 * home.cq
        readonly property real heroHeight: (height - gap) * 1.6 / 2.6
        readonly property real tileWidth: (width - 2 * gap) / 3

        FlutedGlass {
            id: hero
            width: parent.width
            height: main.heroHeight
            radius: 2.2 * home.cq
            fluteWidth: 1.6 * home.cq
            variant: 0
            off: home.pcOff

            // The whole tile answers a right click while something runs on the PC
            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.RightButton
                enabled: home.pcReady && home.pc.runningApp !== ""
                onClicked: home.openTileMenu(hero, null, false)
            }

            Column {
                x: 2.2 * home.cq
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 1.9 * home.cq
                width: parent.width - 4.4 * home.cq
                Text {
                    text: home.statusText
                    color: Theme.glassText
                    font.family: Theme.sansFont
                    font.pixelSize: 1.6 * home.cq
                }
                Text {
                    width: parent.width
                    text: home.hasPc ? home.pc.name : qsTr("Add your PC")
                    color: Theme.glassText
                    elide: Text.ElideRight
                    font.family: Theme.sansFont
                    font.weight: Font.Medium
                    font.pixelSize: 4.9 * home.cq
                    font.letterSpacing: -0.035 * 4.9 * home.cq
                }
                Item { width: 1; height: 1.2 * home.cq; visible: heroButton.visible }
                Rectangle {
                    id: heroButton
                    visible: home.buttonText !== ""
                    width: heroButtonText.implicitWidth + 4.4 * home.cq
                    height: heroButtonText.implicitHeight + 1.6 * home.cq
                    radius: height / 2
                    color: Qt.rgba(1, 1, 1, heroHit.containsMouse || heroHit.activeFocus ? 1 : 0.85)
                    Text {
                        id: heroButtonText
                        anchors.centerIn: parent
                        text: home.buttonText
                        color: Theme.glassText
                        font.family: Theme.sansFont
                        font.pixelSize: 1.8 * home.cq
                    }
                    GlassHit {
                        id: heroHit; hoverEnabled: true
                        onActivated: home.primary()
                        hasMenu: home.pcReady && home.pc.runningApp !== ""
                        onMenuRequested: function(byKeys) { home.openTileMenu(heroButton, null, byKeys) }
                    }
                }
            }
        }

        // Apps, most recently used on the far left with the glass
        ListView {
            id: appRow
            // The row reaches past the tiles so the focused one's lift and shadow aren't
            // clipped: a little at the sides (the left column is close), more above and below
            readonly property real reachX: 1.3 * home.cq
            readonly property real reachY: 3 * home.cq
            x: -reachX
            y: main.heroHeight + main.gap - reachY
            width: parent.width + 2 * reachX
            height: parent.height - main.heroHeight - main.gap + 2 * reachY
            leftMargin: reachX
            rightMargin: reachX
            // GlassNav moves between the tiles; the list's own arrow handling would take the keys
            keyNavigationEnabled: false
            orientation: ListView.Horizontal
            spacing: main.gap
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: home.tiles

            delegate: Item {
              width: main.tileWidth
              height: appRow.height
              Item {
                id: tile
                readonly property var app: modelData.app
                readonly property bool lead: index === 0
                y: appRow.reachY
                width: parent.width
                height: parent.height - 2 * appRow.reachY

                Rectangle {
                    anchors.fill: parent
                    radius: 2.2 * home.cq
                    color: Theme.glassPanel
                    visible: !tile.lead
                }
                Loader {
                    anchors.fill: parent
                    active: tile.lead
                    sourceComponent: FlutedGlass {
                        radius: 2.2 * home.cq
                        fluteWidth: 1.6 * home.cq
                        variant: 1
                        seed: 2.4
                        off: home.pcOff
                    }
                }
                Column {
                    x: 2.2 * home.cq
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 1.9 * home.cq
                    width: parent.width - 3.2 * home.cq
                    Text {
                        text: tile.app.running ? qsTr("Running")
                            : (tile.lead && modelData.when > 0 ? qsTr("Last played · %1").arg(home.ago(modelData.when)) : qsTr("App"))
                        color: tile.lead ? Theme.glassText : Theme.glassMuted
                        font.family: Theme.sansFont
                        font.pixelSize: 1.6 * home.cq
                    }
                    Text {
                        width: parent.width
                        text: tile.app.name
                        color: Theme.glassText
                        elide: Text.ElideRight
                        font.family: Theme.sansFont
                        font.weight: Font.Medium
                        font.pixelSize: 2.5 * home.cq
                        font.letterSpacing: -0.02 * 2.5 * home.cq
                    }
                }
                GlassHit {
                    card: true; cornerRadius: 2.2 * home.cq
                    onActivated: home.launch(tile.app)
                    hasMenu: home.pcReady
                    onMenuRequested: function(byKeys) { home.openTileMenu(tile, tile.app, byKeys) }
                }
              }
            }
        }
    }
}
