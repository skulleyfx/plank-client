import QtQuick 2.0
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.2
import QtQuick.Window 2.2

import Session 1.0

Item {
    property Session session
    property string appName
    property string stageText : isResume ? qsTr("Resuming %1...").arg(appName) :
                                           qsTr("Starting %1...").arg(appName)
    property bool isResume : false
    property bool quitAfter : false
    // Set when a remote access workstation refused the stream settings.
    property string brokerRejectedHostId : ""

    function brokerSettingsRejected(hostId)
    {
        brokerRejectedHostId = hostId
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
        // Hide the UI contents so the user doesn't
        // see them briefly when we pop off the StackView
        stageSpinner.visible = false
        stageLabel.visible = false
        hintText.visible = false

        // Hide the window now that streaming has begun
        window.visible = false
    }

    function sessionCleanupWaitChanged(waiting, text)
    {
        if (waiting) {
            stageText = text
        }
        cancelWaitButton.visible = waiting
    }

    function activeSessionTakeoverRequested(text)
    {
        activeSessionTakeoverDialog.text = text
        activeSessionTakeoverDialog.open()
    }

    function activeSessionChoiceRequested(text, canTakeOver)
    {
        activeSessionChoiceDialog.text = text
        activeSessionChoiceDialog.canTakeOver = canTakeOver
        activeSessionChoiceDialog.open()
    }

    function displayLaunchError(text)
    {
        // Display the error dialog after Session::exec() returns
        streamSegueErrorDialog.text = text
        console.error(text)
    }

    function displayLaunchWarning(text)
    {
        // This toast appears for 3 seconds, just shorter than how long
        // Session will wait for it to be displayed. This gives it time
        // to transition to invisible before continuing.
        var toast = Qt.createQmlObject('import QtQuick.Controls 2.2; ToolTip {}', parent, '')
        toast.text = text
        toast.timeout = 3000
        toast.visible = true
        console.warn(text)
    }

    function sessionFinished()
    {
        activeSessionTakeoverDialog.close()
        activeSessionChoiceDialog.close()
        if (session.restartForDisplayChange) {
            stageText = session.restartAsViewer ? qsTr("Joining as a viewer...") :
                                                  qsTr("Switching displays...")
            stageSpinner.visible = true
            stageSpinner.running = true
            stageLabel.visible = true
            window.visible = true
            return
        }
        if (quitAfter) {
            if (streamSegueErrorDialog.text) {
                // Quit when the error dialog is acknowledged
                streamSegueErrorDialog.quitAfter = quitAfter
                streamSegueErrorDialog.open()
            }
            else {
                // Quit immediately
                Qt.quit()
            }
        } else {
            // Exit this view
            stackView.pop()

            // Show the Qt window again after streaming
            window.visible = true

            // Display any launch errors. We do this after
            // the Qt UI is visible again to prevent losing
            // focus on the dialog.
            if (streamSegueErrorDialog.text) {
                if (brokerRejectedHostId !== "") {
                    // Same message, with a button that opens the workstation's settings
                    window.showBrokerSettingsRejected(brokerRejectedHostId, streamSegueErrorDialog.text)
                    streamSegueErrorDialog.text = ""
                }
                else {
                    streamSegueErrorDialog.quitAfter = quitAfter
                    streamSegueErrorDialog.open()
                }
            }
            else {
                // Back to Remote access now, not via the polling fallback.
                window.returnToBrokerAfterStream()
            }
        }
    }

    function sessionReadyForDeletion()
    {
        if (session.restartForDisplayChange) {
            var replacement = session.createDisplayChangeRestartSession()
            session = replacement
            connectSessionSignals()
            gc()
            Qt.callLater(function() { session.exec(Window.window) })
            return
        }
        // Garbage collect the Session object since it's pretty heavyweight
        // and keeps other libraries (like SDL_TTF) around until it is deleted.
        session = null
        gc()
    }

    function connectSessionSignals()
    {
        session.stageStarting.connect(stageStarting)
        session.stageFailed.connect(stageFailed)
        session.connectionStarted.connect(connectionStarted)
        session.sessionCleanupWaitChanged.connect(sessionCleanupWaitChanged)
        session.activeSessionTakeoverRequested.connect(activeSessionTakeoverRequested)
        session.activeSessionChoiceRequested.connect(activeSessionChoiceRequested)
        session.displayLaunchError.connect(displayLaunchError)
        session.brokerSettingsRejected.connect(brokerSettingsRejected)
        session.displayLaunchWarning.connect(displayLaunchWarning)
        session.sessionFinished.connect(sessionFinished)
        session.readyForDeletion.connect(sessionReadyForDeletion)
    }

    StackView.onDeactivating: {
        // Show the toolbar again when popped off the stack
        toolBar.visible = true
    }

    StackView.onActivated: {
        // Hide the toolbar before we start loading
        toolBar.visible = false

        // Hook up our signals
        connectSessionSignals()

        // Kick off the stream
        spinnerTimer.start()
        streamLoader.active = true
    }

    NavigableMessageDialog {
        id: activeSessionTakeoverDialog
        title: qsTr("Active PLANK session")
        standardButtons: Dialog.Yes | Dialog.No
        acceptButtonText: qsTr("Take Over")
        rejectButtonText: qsTr("Cancel")

        onAccepted: session.respondToActiveSessionTakeover(true)
        onRejected: session.respondToActiveSessionTakeover(false)
    }

    // Shown instead of the dialog above when the workstation also lets this
    // client watch the live session (shared screen).
    NavigableDialog {
        id: activeSessionChoiceDialog
        property string text
        property bool canTakeOver: true
        property bool answered: false
        title: qsTr("Active PLANK session")
        modal: true
        closePolicy: Popup.CloseOnEscape

        function choose(choice)
        {
            answered = true
            close()
            session.respondToActiveSessionChoice(choice)
        }

        onAboutToShow: answered = false
        onOpened: watchButton.forceActiveFocus(Qt.TabFocus)
        onClosed: {
            // Escape, or the stream ending, cancels.
            if (!answered && session) {
                session.respondToActiveSessionChoice(-1)
            }
        }

        ColumnLayout {
            spacing: 16

            Label {
                text: activeSessionChoiceDialog.text
                font.pointSize: 11
                wrapMode: Text.Wrap
                Layout.fillWidth: true
                Layout.maximumWidth: 420
            }

            RowLayout {
                spacing: 8
                Layout.alignment: Qt.AlignRight

                Button {
                    flat: true
                    visible: activeSessionChoiceDialog.canTakeOver
                    text: qsTr("Take Over")
                    onClicked: activeSessionChoiceDialog.choose(1)
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                }

                Button {
                    id: watchButton
                    flat: true
                    text: qsTr("Watch (view only)")
                    onClicked: activeSessionChoiceDialog.choose(2)
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                }

                Button {
                    flat: true
                    text: qsTr("Cancel")
                    onClicked: activeSessionChoiceDialog.choose(-1)
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                }
            }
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
        onTriggered: stageSpinner.running = true
    }

    Loader {
        id: streamLoader
        active: false
        asynchronous: true

        onLoaded: {
            hintText.text = qsTr("Tip:") + " " + qsTr("Press %1 to disconnect your session").arg(qsTr("Ctrl+Alt+Shift+Q"))

            // Garbage collect QML stuff before we start streaming,
            // since we'll probably be streaming for a while and we
            // won't be able to GC during the stream.
            gc()

            // Run the streaming session to completion
            session.exec(Window.window)
        }

        sourceComponent: Item {}
    }

    Column {
        anchors.centerIn: parent
        spacing: 12

        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 5

            BusyIndicator {
                id: stageSpinner
                running: false
            }

            Label {
                id: stageLabel
                height: stageSpinner.height
                text: stageText
                font.pointSize: 20
                verticalAlignment: Text.AlignVCenter

                wrapMode: Text.Wrap
            }
        }

        Button {
            id: cancelWaitButton
            anchors.horizontalCenter: parent.horizontalCenter
            visible: false
            text: qsTr("Cancel")
            onClicked: session.cancelConnectionStart()
        }
    }

    Label {
        id: hintText
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 50
        anchors.horizontalCenter: parent.horizontalCenter
        font.pointSize: 18
        verticalAlignment: Text.AlignVCenter

        wrapMode: Text.Wrap
    }
}
