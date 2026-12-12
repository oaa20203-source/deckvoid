import QtQuick 2.0
import QtQuick.Controls 2.2

import AppModel 1.0
import SdlGamepadKeyNavigation 1.0
import Session 1.0
import SystemProperties 1.0
import StreamingPreferences 1.0
import "ConsoleStyle.js" as Style

Item {
    id: segue
    property url artwork: ""
    property AppModel artworkModel
    property int appId
    property Session session
    property string appName
    property string stageText: ""
    property bool isResume : false
    property bool quitAfter : false
    property bool quitting: false
    Keys.onPressed: function(event) {
        if ((dockVrrPending || rejoining) && (event.key === Qt.Key_Escape || event.key === Qt.Key_Back)) {
            cancelWait()
            event.accepted = true
        } else {
            event.accepted = quitting
        }
    }
    property bool launchUiVisible: true
    property bool spinnerReady: false
    property bool dockVrrPending: false
    property string disconnectHint: ""
    property string launchWarningText: ""
    readonly property string warningText: quitting ? "" : launchWarningText

    function cancelWait() {
        if (dockVrrPending) {
            cancelDockPreflight()
            return
        }
        // A try that is running ends by itself within seconds; sessionFinished()
        // then leaves this screen instead of trying again
        autoResumeCancelled = true
        stageText = qsTr("Stopping...")
        if (autoResumeTimer.running) {
            autoResumeTimer.stop()
            autoResumeNextSession = null
            gc()
            SdlGamepadKeyNavigation.enable()
            stackView.pop()
        }
    }

    function cancelDockPreflight() {
        if (!dockVrrPending) return
        session.cancelDockVrrRecovery()
        dockVrrPending = false
        sessionFinished(0)
        sessionReadyForDeletion()
    }

    function finishLaunchPreflight(overlayOff) {
        if (!launchUiVisible || quitting || stackView.currentItem !== segue) return
        if (overlayOff) {
            const warning = qsTr("Steam Performance Overlay is off. VRR may not work because of Gamescope bugs. Set the overlay to level 1 or higher.")
            console.warn(warning)
            launchWarningText = launchWarningText ? launchWarningText + "\n\n" + warning : warning
        }
        startSessionTimer.interval = launchWarningText ? 3500 : 0
        startSessionTimer.start()
    }

    ConsoleBackdrop { anchors.fill: parent; artwork: segue.artwork }

    // The initial URL can be a placeholder while the library fetches the image.
    Connections {
        target: segue.artworkModel
        function onArtworkAvailable(appId, image) {
            if (appId === segue.appId) segue.artwork = image
        }
    }

    function stageStarting(stage)
    {
        // Update the spinner text
        stageText = qsTr("Starting %1...").arg(stage)
    }

    function stageFailed(stage, errorCode, failingPorts)
    {
        // Display the error dialog after Session::exec() returns
        streamSegueErrorDialog.text = qsTr("Starting %1 failed: Error %2").arg(stage).arg(errorCode)

        if (failingPorts) {
            streamSegueErrorDialog.text += "\n\n" + qsTr("Check your firewall and port forwarding rules for port(s): %1").arg(failingPorts)
        }
    }

    function connectionStarted()
    {
        startSessionTimer.stop()
        launchWarningText = ""

        // Hide the UI contents so the user doesn't
        // see them briefly when we pop off the StackView
        launchUiVisible = false

        // Hide the window now that streaming has begun
        window.visible = false
    }

    function displayLaunchNotice(text)
    {
        // Apollo host message that is not a failure (status 410), e.g. a request
        // to launch again to confirm closing the running app.
        streamSegueErrorDialog.title = qsTr("Message from host")
        streamSegueErrorDialog.imageSrc = "qrc:/res/baseline-warning-24px.svg"
        streamSegueErrorDialog.text = text
    }

    function displayLaunchError(text)
    {
        // Display the error dialog after Session::exec() returns
        streamSegueErrorDialog.text = text
        console.error(text)
    }

    function quitStarting()
    {
        // The session owns this quit and will emit sessionFinished once.
        quitting = true
        stageText = qsTr("Quitting %1...").arg(appName)
        launchUiVisible = true
        window.visible = true
    }

    // !ink auto-resume: a stream that dropped mid-game joins the same game
    // again by itself (up to 3 times in 2 minutes) instead of returning to
    // the app list. Decided here, done once the old session is torn down.
    // Tries that never reached the host (the network is still coming back, e.g.
    // between buildings) don't use up those 3: they repeat every 2 s until 2
    // minutes after the drop, or until Esc/Cancel.
    property bool autoResumePending: false
    property int autoResumeDelayMs: 0
    property int autoResumeCount: 0
    property double autoResumeWindowStart: 0
    property double autoResumeDroppedAt: 0
    property bool autoResumeCancelled: false
    readonly property bool rejoining: autoResumeDroppedAt > 0 && launchUiVisible && !quitting && !autoResumeCancelled

    function sessionFinished(portTestResult)
    {
        startSessionTimer.stop()
        launchWarningText = ""

        const now = Date.now()
        const rejoinFailed = autoResumeDroppedAt > 0 && session && session.failedBeforeStreaming()
        let rejoin = false
        if (!quitAfter && !quitting && !autoResumeCancelled && session) {
            if (rejoinFailed) {
                rejoin = session.autoResumeEnabled() && now - autoResumeDroppedAt < 120000
            } else if (session.shouldAutoResume()) {
                if (now - autoResumeWindowStart > 120000) {
                    autoResumeWindowStart = now
                    autoResumeCount = 0
                }
                rejoin = autoResumeCount < 3
                if (rejoin) {
                    autoResumeCount++
                    autoResumeDroppedAt = now
                }
            }
            if (rejoin) {
                autoResumePending = true
                autoResumeDelayMs = rejoinFailed ? 2000 : 0
                streamSegueErrorDialog.text = ""
                stageText = qsTr("Connection dropped, rejoining %1...").arg(appName)
                launchUiVisible = true
                window.visible = true
                return
            }
        }

        if (portTestResult !== 0 && portTestResult !== -1 && streamSegueErrorDialog.text) {
            streamSegueErrorDialog.text += "\n\n" + qsTr("This PC's Internet connection is blocking Moonlight. Streaming over the Internet may not work while connected to this network.")
        }

        // Re-enable GUI gamepad usage now
        SdlGamepadKeyNavigation.enable()

        // Pop the StreamSegue off the stack if this is a GUI-based app launch
        if (!quitAfter) {
            stackView.pop()
        }

        if (quitAfter && !streamSegueErrorDialog.text) {
            // If this was a CLI launch without errors, exit now
            Qt.quit()
        }
        else {
            // Show the Qt window again after streaming
            window.visible = true

            // Display any launch errors. We do this after
            // the Qt UI is visible again to prevent losing
            // focus on the dialog which would impact gamepad
            // users.
            if (streamSegueErrorDialog.text) {
                streamSegueErrorDialog.quitAfter = quitAfter
                streamSegueErrorDialog.open()
            }
        }
    }

    property Session autoResumeNextSession: null
    Timer {
        id: autoResumeTimer
        repeat: false
        onTriggered: {
            const next = Qt.createComponent("StreamSegue.qml").createObject(stackView, {
                "appName": appName,
                "artwork": artwork,
                "artworkModel": artworkModel,
                "appId": appId,
                "session": autoResumeNextSession,
                "isResume": true,
                "autoResumeCount": autoResumeCount,
                "autoResumeWindowStart": autoResumeWindowStart,
                "autoResumeDroppedAt": autoResumeDroppedAt
            })
            autoResumeNextSession = null
            stackView.replace(segue, next)
        }
    }

    function sessionReadyForDeletion()
    {
        if (autoResumePending) {
            autoResumePending = false
            if (autoResumeCancelled) {
                // Cancelled while the old session was still being torn down
                session = null
                gc()
                SdlGamepadKeyNavigation.enable()
                if (stackView.currentItem === segue) stackView.pop()
                return
            }
            // A controller can press Cancel between tries
            if (autoResumeDelayMs > 0) SdlGamepadKeyNavigation.enable()
            autoResumeNextSession = session.createResumeSession()
            session = null
            gc()
            autoResumeTimer.interval = Math.max(1, autoResumeDelayMs)
            autoResumeTimer.start()
            return
        }
        // Garbage collect the Session object since it's pretty heavyweight
        // and keeps other libraries (like SDL_TTF) around until it is deleted.
        session = null
        gc()
    }

    StackView.onDeactivating: {
        if (dockVrrPending && session) {
            session.cancelDockVrrRecovery()
            dockVrrPending = false
        }
        startSessionTimer.stop()
        // Leaving this screen any other way ends the rejoining too (already fired when a try replaces it)
        autoResumeTimer.stop()
        autoResumeCancelled = true
        launchWarningText = ""

        // Show the toolbar again when popped off the stack
        toolBar.visible = true

        // Re-enable GUI gamepad usage now
        SdlGamepadKeyNavigation.enable()
    }

    StackView.onActivated: {
        // Hide the toolbar before we start loading
        toolBar.visible = false

        // Hook up our signals
        session.stageStarting.connect(stageStarting)
        session.stageFailed.connect(stageFailed)
        session.connectionStarted.connect(connectionStarted)
        session.displayLaunchError.connect(displayLaunchError)
        session.displayLaunchNotice.connect(displayLaunchNotice)
        session.steamPerformanceOverlayChecked.connect(finishLaunchPreflight)
        session.quitStarting.connect(quitStarting)
        session.sessionFinished.connect(sessionFinished)
        session.readyForDeletion.connect(sessionReadyForDeletion)

        // Ensure the SystemProperties async thread is finished,
        // since it may currently be using the SDL video subsystem
        SystemProperties.waitForAsyncLoad()

        // Kick off the stream
        spinnerTimer.start()
        session.dockVrrChecked.connect(function(result) {
            if (!dockVrrPending || stackView.currentItem !== segue) return
            if (result === "skipped usb-access-denied") {
                launchWarningText = qsTr("Moonlight could not access the BenQ dock. Check the current user's USB device permissions.")
            } else if (result.indexOf("failed ") === 0 || result.indexOf("skipped ") === 0) {
                launchWarningText = qsTr("Moonlight could not restore dock VRR. Check the dock connection and Moonlight log for details.")
            }
            dockVrrPending = false
            stageText = ""
            streamLoader.active = true
        })
        dockVrrPending = session.recoverDockVrr(window)
        if (dockVrrPending) {
            stageText = qsTr("Checking dock VRR…")
        } else {
            streamLoader.active = true
        }
    }

    Timer {
        id: spinnerTimer

        // Display the spinner appearance a bit to allow us to reach
        // the code in Session.exec() that pumps the event loop.
        // If we display it immediately, it will briefly hang in the
        // middle of the animation on Windows, which looks very
        // obviously broken.
        interval: 100
        onTriggered: segue.spinnerReady = true
    }

    Timer {
        id: startSessionTimer
        onTriggered: {
            // Garbage collect QML stuff before we start streaming,
            // since we'll probably be streaming for a while and we
            // won't be able to GC during the stream.
            gc()

            // Run the streaming session to completion
            session.start()
        }
    }

    Loader {
        id: streamLoader
        active: false
        asynchronous: true

        onLoaded: {
            // Set the hint text. We do this here rather than
            // in the presentation itself to synchronize
            // with Session.exec() which requires no concurrent
            // gamepad usage.
            segue.disconnectHint = qsTr("Tip:") + " " + qsTr("Press %1 to disconnect your session").arg(SdlGamepadKeyNavigation.getConnectedGamepads() > 0 ?
                                                  qsTr("Start+Select+L1+R1") : qsTr("Ctrl+Alt+Shift+Q"))

            // Stop GUI gamepad usage now
            SdlGamepadKeyNavigation.disable()

            // Initialize the session and probe for host/client capabilities
            if (!session.initialize(window)) {
                sessionFinished(0);
                sessionReadyForDeletion();
                return;
            }

            const warnings = session.launchWarnings
            for (var i = 0; i < warnings.length; i++) {
                console.warn(warnings[i])
            }

            if (warnings.length > 0) {
                const clientWarningText = warnings.join("\n\n")
                segue.launchWarningText = segue.launchWarningText ?
                    segue.launchWarningText + "\n\n" + clientWarningText : clientWarningText
            }
            if (!StreamingPreferences.steamPerformanceOverlayWarning ||
                    !session.checkSteamPerformanceOverlay(window)) {
                finishLaunchPreflight(false)
            }
        }

        sourceComponent: Item {}
    }

    GameActionView {
        anchors.fill: parent
        visible: segue.launchUiVisible
        appName: segue.appName
        warningText: segue.warningText
        artwork: segue.artwork
        status: segue.stageText || (segue.isResume ? qsTr("Resuming…") : qsTr("Starting…"))
        compactStatus: segue.stageText || (segue.isResume ? qsTr("Resuming %1...").arg(segue.appName) :
                                                           qsTr("Starting %1...").arg(segue.appName))
        disconnectHint: segue.quitting ? "" : segue.disconnectHint
        showSpinner: segue.spinnerReady
    }

    Button {
        id: dockCancelButton
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: Style.px(36, window)
        visible: (segue.dockVrrPending || segue.rejoining) && segue.spinnerReady
        onVisibleChanged: if (visible) forceActiveFocus()
        text: qsTr("Cancel")
        onClicked: segue.cancelWait()
    }
}
