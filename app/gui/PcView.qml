import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

import ComputerModel 1.0

import ComputerManager 1.0
import StreamingPreferences 1.0
import SystemProperties 1.0

CenteredGridView {
    property ComputerModel computerModel : createModel()

    id: pcGrid

    PlankTheme {
        id: theme
    }

    focus: true
    activeFocusOnTab: true
    topMargin: 24
    bottomMargin: 24
    // A workstation is the primary object on this page, so let its row use
    // the complete content width instead of stopping at an arbitrary cap.
    cellWidth: availableWidth
    cellHeight: 88
    Component.onCompleted: {
        // Don't show any highlighted item until interacting with them.
        // We do this here instead of onActivated to avoid losing the user's
        // selection when backing out of a different page of the app.
        currentIndex = -1
    }

    // Note: Any initialization done here that is critical for streaming must
    // also be done in CliStartStreamSegue.qml, since this code does not run
    // for command-line initiated streams.
    StackView.onActivated: {
        // Setup signals on CM
        ComputerManager.computerAddCompleted.connect(addComplete)

    }

    StackView.onDeactivating: {
        ComputerManager.computerAddCompleted.disconnect(addComplete)
    }

    function authenticationProgress(message)
    {
        signingInDialog.message = message
    }

    function authenticationComplete(error, rejection)
    {
        // The list can be reset while the host works (a Duo wait takes a
        // minute): find the workstation again by identity, not by row.
        var pcIndex = computerModel.indexOfComputerKey(loginDialog.pcKey)
        signingInDialog.close()
        loginDialog.close()
        if (error !== undefined) {
            // Only a plain PAM wrong-password denial asks again, for the same
            // workstation (same lease) with the username kept, until Cancel.
            // TLS/pin failures, a retired remote connection and everything
            // after the password check use the normal error dialog.
            if (rejection === 1 && pcIndex >= 0) {
                loginDialog.errorText = qsTr("Wrong username or password. Try again.")
                loginDialog.retryUsername = loginDialog.typedUsername
                loginDialog.open()
                return
            }
            errorDialog.text = rejection === 2 ? qsTr("Sign-in was refused: %1").arg(error) : error
            errorDialog.open()
        } else if (pcIndex < 0) {
            errorDialog.text = qsTr("The workstation is no longer available.")
            errorDialog.open()
        } else {
            launchPlankDesktop(pcIndex)
        }
    }

    function launchPlankDesktop(pcIndex)
    {
        var session = computerModel.createSessionForPlankDesktop(pcIndex)
        if (session === null) {
            errorDialog.text = qsTr("The workstation did not provide its Desktop session.")
            errorDialog.open()
            return
        }

        var component = Qt.createComponent("StreamSegue.qml")
        var segue = component.createObject(stackView, {
                                               "appName": qsTr("Desktop"),
                                               "session": session,
                                               "isResume": false
                                           })
        stackView.push(segue)
    }

    // Remote access: connect to the workstation the broker just granted a
    // lease for, exactly as if its tile had been clicked. The transient
    // bookmark is not in the grid, so it is addressed by the model's
    // brokerTargetIndex(); it may need a moment to answer its first poll.
    property int brokerWaitTicks: 0
    property string brokerWaitName: ""

    function connectBrokerHost(name)
    {
        brokerWaitName = name
        brokerWaitTicks = 0
        brokerConnectDialog.message = qsTr("Connecting to %1...").arg(name)
        brokerConnectDialog.open()
        brokerConnectTimer.restart()
    }

    function brokerConnectFailed(message)
    {
        brokerConnectTimer.stop()
        brokerConnectDialog.close()
        errorDialog.text = message
        errorDialog.open()
    }

    Timer {
        id: brokerConnectTimer
        interval: 250
        repeat: true
        onTriggered: {
            var pcIndex = computerModel.brokerTargetIndex()
            if (pcIndex < 0) {
                // Signed out or the lease ended while waiting: nothing to report.
                brokerConnectTimer.stop()
                brokerConnectDialog.close()
                return
            }
            var state = computerModel.connectState(pcIndex)
            if (state >= 2) {
                brokerConnectTimer.stop()
                brokerConnectDialog.close()
                if (state === 3) {
                    launchPlankDesktop(pcIndex)
                }
                else {
                    loginDialog.pcIndex = pcIndex
                    loginDialog.pcKey = computerModel.computerKey(pcIndex)
                    loginDialog.errorText = ""
                    loginDialog.retryUsername = ""
                    loginDialog.open()
                }
            }
            else if (++brokerWaitTicks >= 60) {
                brokerConnectFailed(qsTr("%1 did not answer. Check that the workstation is on and try again.").arg(brokerWaitName))
            }
        }
    }

    function addComplete(success)
    {
        if (!success) {
            errorDialog.text = qsTr("Unable to connect to the specified PC.")

            errorDialog.open()
        }
    }

    function createModel()
    {
        var model = Qt.createQmlObject('import ComputerModel 1.0; ComputerModel {}', parent, '')
        model.initialize(ComputerManager)
        model.authenticationCompleted.connect(authenticationComplete)
        model.authenticationProgress.connect(authenticationProgress)
        model.relayWakeCompleted.connect(function(error) {
            if (error !== undefined) {
                errorDialog.text = error
                errorDialog.open()
            }
        })
        // A list reset can retire the workstation the sign-in dialog is for
        // (lease ended, bookmark removed): close it instead of leaving it stale.
        model.modelReset.connect(function() {
            if (loginDialog.visible && model.indexOfComputerKey(loginDialog.pcKey) < 0) {
                loginDialog.close()
            }
        })
        model.ndiSwitchCompleted.connect(function(error) {
            if (error !== undefined) {
                errorDialog.text = error
                errorDialog.open()
            }
        })
        return model
    }

    Row {
        anchors.centerIn: parent
        spacing: theme.spaceMedium
        visible: pcGrid.count === 0

        BusyIndicator {
            id: searchSpinner
            visible: StreamingPreferences.enableMdns
        }

        Label {
            height: searchSpinner.height
            elide: Label.ElideRight
            text: StreamingPreferences.enableMdns ? qsTr("Searching for compatible hosts on your local network...")
                                                  : qsTr("Automatic PC discovery is disabled. Add your PC manually.")
            color: theme.textSecondary
            font.pointSize: 15
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.Wrap
        }
    }

    model: computerModel

    delegate: NavigableItemDelegate {
        id: pcEntry
        width: pcGrid.cellWidth
        height: 76
        grid: pcGrid
        Accessible.name: model.name
        hoverEnabled: true

        background: Rectangle {
            radius: theme.radiusMedium
            color: pcEntry.down ? theme.surfacePressed :
                   (pcEntry.hovered || pcEntry.highlighted ? theme.surfaceHover : theme.surface)
            border.width: pcEntry.highlighted ? 1 : 0
            border.color: theme.accent

            Behavior on color {
                ColorAnimation { duration: 90 }
            }
        }

        property alias pcContextMenu : pcContextMenuLoader.item

        Image {
            id: stateIcon
            anchors.left: parent.left
            anchors.leftMargin: 18
            anchors.verticalCenter: parent.verticalCenter
            visible: !model.statusUnknown
            source: !model.online ? "qrc:/res/warning_FILL1_wght300_GRAD200_opsz24.svg" :
                                    (!model.authorized ? "qrc:/res/baseline-lock-24px.svg" :
                                                     "qrc:/res/baseline-check_circle_outline-24px.svg")
            sourceSize {
                width: 28
                height: 28
            }
        }

        BusyIndicator {
            id: statusUnknownSpinner
            anchors.horizontalCenter: stateIcon.horizontalCenter
            anchors.verticalCenter: parent.verticalCenter
            width: 28
            height: 28
            visible: model.statusUnknown
        }

        Column {
            id: workstationIdentity
            anchors.left: stateIcon.right
            anchors.leftMargin: 14
            anchors.right: workstationStatus.left
            anchors.rightMargin: 24
            anchors.verticalCenter: parent.verticalCenter
            spacing: 3

            Label {
                id: pcNameText
                width: parent.width
                text: model.name
                color: theme.textPrimary
                font.pointSize: 16
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }

            Label {
                width: parent.width
                text: model.address ? model.address : qsTr("Address unavailable")
                color: theme.textSecondary
                font.pointSize: 10
                elide: Text.ElideRight
            }

            Label {
                width: parent.width
                visible: model.signedInUser !== ""
                text: qsTr("Signed in: %1").arg(model.signedInUser)
                color: theme.textSecondary
                font.pointSize: 9
                elide: Text.ElideRight
            }
        }

        Column {
            id: workstationStatus
            width: 190
            anchors.right: parent.right
            anchors.rightMargin: 18
            anchors.verticalCenter: parent.verticalCenter
            spacing: 3

            Label {
                width: parent.width
                text: model.statusUnknown ? qsTr("Checking") :
                      (model.inUse ? qsTr("In use") :
                       (model.online ? qsTr("Online") : qsTr("Offline")))
                color: model.statusUnknown ? theme.textSecondary :
                       (model.inUse ? theme.warning :
                        (model.online ? theme.success : theme.textDisabled))
                font.pointSize: 11
                font.weight: Font.DemiBold
                horizontalAlignment: Text.AlignRight
            }

            Label {
                width: parent.width
                text: model.plankHostVersion ?
                          (model.clientUpdateAvailable ?
                               qsTr("Host %1 · update this client").arg(model.plankHostVersion) :
                               qsTr("Host %1").arg(model.plankHostVersion)) : " "
                color: model.clientUpdateAvailable ? theme.warning : theme.textSecondary
                font.pointSize: 9
                horizontalAlignment: Text.AlignRight
                elide: Text.ElideLeft
            }
        }

        Loader {
            id: pcContextMenuLoader
            asynchronous: true
            sourceComponent: NavigableMenu {
                id: pcContextMenu
                onAboutToShow: computerModel.refreshNdi(index)
                MenuItem {
                    text: qsTr("PC Status: %1").arg(model.online ? qsTr("Online") : qsTr("Offline"))
                    font.bold: true
                    enabled: false
                }
                NavigableMenuItem {
                    parentMenu: pcContextMenu
                    text: qsTr("Wake PC")
                    visible: computerModel.relayWakeEnabled && model.manualBookmark &&
                             !model.statusUnknown && !model.online
                    onTriggered: computerModel.requestRelayWake(index)
                }
                NavigableMenuItem {
                    // Only for a host that has NDI Tools and allows switching
                    // (ndi_output = available), and only while signed in to it.
                    parentMenu: pcContextMenu
                    text: model.ndiState === "on" ? qsTr("Turn NDI off") : qsTr("Turn NDI on")
                    visible: model.online && model.authorized &&
                             (model.ndiState === "on" || model.ndiState === "off")
                    onTriggered: computerModel.switchNdi(index, model.ndiState !== "on")
                }
                NavigableMenuItem {
                    parentMenu: pcContextMenu
                    text: qsTr("Edit bookmark…")
                    visible: model.manualBookmark
                    onTriggered: {
                        editBookmarkDialog.pcIndex = index
                        editBookmarkDialog.pcKey = computerModel.computerKey(index)
                        editBookmarkDialog.originalAddress = model.address
                        editBookmarkDialog.originalNickname = model.name
                        editBookmarkDialog.scalingIndex =
                                computerModel.plankScalingChoice(index)
                        editBookmarkDialog.hostLayoutIndex =
                                computerModel.plankHostLayoutChoice(index)
                        editBookmarkDialog.virtualMode1Index =
                                computerModel.plankVirtualMode1Choice(index)
                        editBookmarkDialog.virtualMode2Index =
                                computerModel.plankVirtualMode2Choice(index)
                        editBookmarkDialog.originalProfile = computerModel.plankVideoProfile(index)
                        editBookmarkDialog.originalCaptureSource =
                                computerModel.plankCaptureSource(index)
                        editBookmarkDialog.originalProfileBitratesKbps =
                                computerModel.plankProfileBitratesKbps(index)
                        editBookmarkDialog.originalAutoMask = computerModel.plankAutoMask(index)
                        editBookmarkDialog.autoSummaryText = computerModel.plankAutoSummary(index)
                        editBookmarkDialog.pcUuid = computerModel.computerUuid(index)
                        editBookmarkDialog.lastResultText =
                                ComputerManager.autoResultSummary("pc", editBookmarkDialog.pcUuid)
                        editBookmarkDialog.open()
                    }
                }
                NavigableMenuItem {
                    parentMenu: pcContextMenu
                    text: qsTr("Rename PC")
                    onTriggered: {
                        renamePcDialog.pcIndex = index
                        renamePcDialog.pcKey = computerModel.computerKey(index)
                        renamePcDialog.originalName = model.name
                        renamePcDialog.open()
                    }
                    visible: !model.manualBookmark
                }
                NavigableMenuItem {
                    parentMenu: pcContextMenu
                    text: qsTr("Delete PC")
                    onTriggered: {
                        deletePcDialog.pcIndex = index
                        deletePcDialog.pcKey = computerModel.computerKey(index)
                        deletePcDialog.pcName = model.name
                        deletePcDialog.open()
                    }
                }
            }
        }

        onClicked: {
            if (model.online) {
                if (model.authorized) {
                    launchPlankDesktop(index)
                }
                else {
                    loginDialog.pcIndex = index
                    loginDialog.pcKey = computerModel.computerKey(index)
                    loginDialog.errorText = ""
                    loginDialog.retryUsername = ""
                    loginDialog.open()
                }
            } else if (!model.online) {
                // Using open() here because it may be activated by keyboard
                pcContextMenu.open()
            }
        }

        onPressAndHold: {
            // popup() ensures the menu appears under the mouse cursor
            if (pcContextMenu.popup) {
                pcContextMenu.popup()
            }
            else {
                // Qt 5.9 doesn't have popup()
                pcContextMenu.open()
            }
        }

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.RightButton;
            onClicked: {
                parent.pressAndHold()
            }
        }

        Keys.onMenuPressed: {
            // We must use open() here so the menu is positioned on
            // the ItemDelegate and not where the mouse cursor is
            pcContextMenu.open()
        }

        Keys.onDeletePressed: {
            deletePcDialog.pcIndex = index
            deletePcDialog.pcKey = computerModel.computerKey(index)
            deletePcDialog.pcName = model.name
            deletePcDialog.open()
        }
    }

    ErrorMessageDialog {
        id: errorDialog
    }

    NavigableDialog {
        id: loginDialog
        property int pcIndex: -1
        property string pcKey: ""
        // Set by authenticationComplete() when asking again after a failure.
        property string errorText: ""
        property string retryUsername: ""
        property string typedUsername: ""

        title: qsTr("Sign in to workstation")
        modal: true
        closePolicy: Popup.CloseOnEscape
        standardButtons: Dialog.Ok | Dialog.Cancel

        onAboutToShow: {
            usernameField.text = retryUsername !== "" ? retryUsername : computerModel.lastUsername(pcIndex)
            passwordField.clear()
        }
        onOpened: {
            if (usernameField.text) {
                passwordField.forceActiveFocus()
            } else {
                usernameField.forceActiveFocus()
            }
        }
        onClosed: {
            usernameField.clear()
            passwordField.clear()
        }
        onRejected: {
            errorText = ""
            retryUsername = ""
        }
        onAccepted: {
            errorText = ""
            retryUsername = ""
            if (usernameField.text && passwordField.text) {
                typedUsername = usernameField.text
                var target = computerModel.indexOfComputerKey(pcKey)
                if (target < 0) {
                    errorDialog.text = qsTr("The workstation is no longer available.")
                    errorDialog.open()
                    return
                }
                signingInDialog.message = qsTr("Checking your credentials...")
                signingInDialog.open()
                computerModel.authenticateComputer(target, usernameField.text,
                                                   passwordField.text)
            }
        }

        ColumnLayout {
            spacing: 8

            Label {
                text: qsTr("Use your workstation operating-system account.")
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            Label {
                visible: loginDialog.errorText !== ""
                text: loginDialog.errorText
                color: theme.danger
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            Label {
                text: qsTr("Username")
                color: theme.textSecondary
                Layout.fillWidth: true
            }
            PlankTextField {
                id: usernameField
                Layout.fillWidth: true
                focus: true
            }
            Label {
                text: qsTr("Password")
                color: theme.textSecondary
                Layout.fillWidth: true
                Layout.topMargin: 4
            }
            PlankTextField {
                id: passwordField
                echoMode: TextInput.Password
                Layout.fillWidth: true
                Keys.onReturnPressed: loginDialog.accept()
                Keys.onEnterPressed: loginDialog.accept()
            }
        }
    }

    NavigableDialog {
        id: brokerConnectDialog
        property string message: ""
        title: qsTr("Connecting")
        modal: true
        closePolicy: Popup.NoAutoClose
        standardButtons: Dialog.Cancel

        onRejected: brokerConnectTimer.stop()

        ColumnLayout {
            spacing: 12

            BusyIndicator {
                running: brokerConnectDialog.visible
                Layout.alignment: Qt.AlignHCenter
            }
            Label {
                text: brokerConnectDialog.message
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
                Layout.fillWidth: true
                Layout.preferredWidth: 360
            }
        }
    }

    NavigableDialog {
        id: signingInDialog
        property string message: ""
        title: qsTr("Signing in")
        modal: true
        closePolicy: Popup.NoAutoClose

        ColumnLayout {
            spacing: 12

            BusyIndicator {
                running: signingInDialog.visible
                Layout.alignment: Qt.AlignHCenter
            }
            Label {
                text: signingInDialog.message
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
                Layout.fillWidth: true
                Layout.preferredWidth: 360
            }
        }
    }

    NavigableDialog {
        id: editBookmarkDialog
        property int pcIndex: -1
        property string pcKey: ""
        property string originalAddress: ""
        property string originalNickname: ""
        property int scalingIndex: 1
        property int hostLayoutIndex: 0
        property int hostDisplayPolicy: -1
        property int virtualMode1Index: 9
        property int virtualMode2Index: 1
        property var virtualModeChoices: ComputerManager.plankVirtualModeChoices()
        property int originalProfile: StreamingPreferences.PLANK_PROFILE_H264_10BIT_444
        property int originalCaptureSource: StreamingPreferences.PLANK_CAPTURE_NVFBC_8BIT
        property var supportedEncodingModes: []
        property int originalAutoMask: 0
        property string autoSummaryText: ""
        property string pcUuid: ""
        property string lastResultText: ""
        property var originalProfileBitratesKbps: []
        property var profileBitratesKbps: []
        title: qsTr("Edit workstation bookmark")
        width: Math.min(640, parent.width - 40)
        height: Math.min(implicitHeight, parent.height - 20)
        dim: false
        modal: true
        closePolicy: Popup.CloseOnEscape
        standardButtons: Dialog.Ok | Dialog.Cancel

        function currentVideoProfile() {
            if (editEncodingProfile.currentIndex >= 0 &&
                    editEncodingProfile.currentIndex < editEncodingProfile.model.count) {
                return editEncodingProfile.model.get(
                            editEncodingProfile.currentIndex).val
            }
            return StreamingPreferences.PLANK_PROFILE_H264_10BIT_444
        }

        function applyProfileBitrate() {
            var profile = currentVideoProfile()
            var saved = profileBitratesKbps[profile]
            editBitrateSlider.value = saved === undefined ?
                        StreamingPreferences.plankDefaultBitrateKbps(profile) : saved
        }

        function rememberProfileBitrate() {
            var values = []
            for (var i = 0; i < profileBitratesKbps.length; ++i) {
                values.push(profileBitratesKbps[i])
            }
            values[currentVideoProfile()] = Math.round(editBitrateSlider.value)
            profileBitratesKbps = values
        }

        function virtualModeSupported(mode) {
            return StreamingPreferences.plankVirtualModeSupportedForProfile(
                        mode, currentVideoProfile())
        }

        function autoMaskValue() {
            return (editAutoCapture.checked ? 1 : 0) | (editAutoProfile.checked ? 2 : 0) |
                   (editAutoResolution.checked ? 4 : 0) | (editAutoBitrate.checked ? 8 : 0)
        }

        function ensureVirtualModesCompatible() {
            if (editCaptureSource.captureSource === 2) return
            var fallback = -1
            for (var i = 0; i < virtualModeChoices.length; ++i) {
                if (virtualModeChoices[i] === "4096\u00d72160") {
                    fallback = i
                    break
                }
            }
            if (fallback < 0) {
                return
            }
            if (!virtualModeSupported(virtualModeChoices[editVirtualMode1.currentIndex])) {
                editVirtualMode1.currentIndex = fallback
            }
            if (!virtualModeSupported(virtualModeChoices[editVirtualMode2.currentIndex])) {
                editVirtualMode2.currentIndex = fallback
            }
        }

        onOpened: {
            editAddressText.text = originalAddress
            editNicknameText.text = originalNickname
            editScalingChoice.currentIndex = scalingIndex
            editAutoCapture.checked = (originalAutoMask & 1) !== 0
            editAutoProfile.checked = (originalAutoMask & 2) !== 0
            editAutoResolution.checked = (originalAutoMask & 4) !== 0
            editAutoBitrate.checked = (originalAutoMask & 8) !== 0
            hostDisplayPolicy = computerModel.plankHostDisplayPolicy(pcIndex)
            supportedEncodingModes = computerModel.plankEncodingModes(pcIndex)
            editCaptureSource.hostCaptureSources = computerModel.plankCaptureSources(pcIndex)
            editCaptureSource.selectCaptureSource(originalCaptureSource)
            editHostLayout.currentIndex = hostLayoutIndex
            editVirtualMode1.currentIndex = virtualMode1Index
            editVirtualMode2.currentIndex = virtualMode2Index
            editEncodingProfile.selectVideoProfile(originalProfile)
            var loadedBitrates = []
            for (var bitrateIndex = 0;
                 bitrateIndex < originalProfileBitratesKbps.length;
                 ++bitrateIndex) {
                loadedBitrates.push(originalProfileBitratesKbps[bitrateIndex])
            }
            profileBitratesKbps = loadedBitrates
            applyProfileBitrate()
            ensureVirtualModesCompatible()
            editAddressText.forceActiveFocus()
            standardButton(Dialog.Ok).enabled = Qt.binding(function() {
                return editAddressText.text.trim() !== "" &&
                       editNicknameText.text.trim() !== "" &&
                       editScalingChoice.currentIndex >= 0 &&
                       editEncodingProfile.hasChoices
            })
        }
        onClosed: {
            editAddressText.clear()
            editNicknameText.clear()
            hostDisplayPolicy = -1
            supportedEncodingModes = []
            originalProfileBitratesKbps = []
            profileBitratesKbps = []
        }
        onAccepted: {
            if (!computerModel.editComputerBookmark(computerModel.indexOfComputerKey(pcKey),
                                                    editAddressText.text.trim(),
                                                    editNicknameText.text.trim(),
                                                    editScalingChoice.currentIndex,
                                                    editHostLayout.currentIndex,
                                                    editVirtualMode1.currentIndex,
                                                    editVirtualMode2.currentIndex,
                                                    editEncodingProfile.model.get(
                                                        editEncodingProfile.currentIndex).val,
                                                    editCaptureSource.captureSource,
                                                    profileBitratesKbps)) {
                errorDialog.text = qsTr("Unable to update the workstation bookmark. Check the address and ensure another bookmark is not already using it.")
                errorDialog.open()
            }
            else {
                computerModel.setPlankAutoMask(computerModel.indexOfComputerKey(pcKey),
                                               autoMaskValue())
            }
        }

        ColumnLayout {
            width: parent.width

            Label {
                text: qsTr("Address or hostname")
                font.bold: true
            }
            PlankTextField {
                id: editAddressText
                Layout.fillWidth: true
            }

            Label {
                text: qsTr("Nickname")
                font.bold: true
            }
            PlankTextField {
                id: editNicknameText
                Layout.fillWidth: true
            }

            Label {
                Layout.fillWidth: true
                visible: editBookmarkDialog.autoSummaryText !== ""
                text: qsTr("Auto chooses: %1").arg(editBookmarkDialog.autoSummaryText)
                wrapMode: Text.Wrap
                font.bold: true
            }

            Label {
                Layout.fillWidth: true
                visible: editBookmarkDialog.lastResultText !== ""
                text: qsTr("Last working result: %1").arg(editBookmarkDialog.lastResultText)
                wrapMode: Text.Wrap
                opacity: 0.72
            }

            Label {
                text: qsTr("Capture source")
                font.bold: true
            }
            PlankCheckBox {
                id: editAutoCapture
                text: qsTr("Auto (recommended)")
            }
            PlankCaptureSourceBox {
                id: editCaptureSource
                Layout.fillWidth: true
                enabled: !editAutoCapture.checked
                hostAddress: editAddressText.text
                probingEnabled: editBookmarkDialog.visible
                onCaptureSourceChanged: {
                    editHostLayout.currentIndex = 0
                    var preferredProfile = (captureSource === StreamingPreferences.PLANK_CAPTURE_NVFBC_8BIT ||
                                            captureSource === StreamingPreferences.PLANK_CAPTURE_DDUP ||
                                            captureSource === StreamingPreferences.PLANK_CAPTURE_WGC) ?
                                StreamingPreferences.PLANK_PROFILE_NVENC_HEVC_8BIT_420 :
                                captureSource === StreamingPreferences.PLANK_CAPTURE_SCREENCAPTUREKIT ?
                                    StreamingPreferences.PLANK_PROFILE_APPLE_HEVC_10BIT_420 :
                                    StreamingPreferences.PLANK_PROFILE_H264_10BIT_444
                    editEncodingProfile.selectVideoProfile(preferredProfile)
                    Qt.callLater(editBookmarkDialog.applyProfileBitrate)
                }
            }

            Label {
                text: qsTr("Encoding profile")
                font.bold: true
            }
            PlankCheckBox {
                id: editAutoProfile
                text: qsTr("Auto (recommended)")
            }
            PlankEncodingProfileBox {
                id: editEncodingProfile
                Layout.fillWidth: true
                enabled: !editAutoProfile.checked
                captureSource: editCaptureSource.captureSource
                supportedModes: editCaptureSource.hostEncodingModes.length > 0 ?
                                    editCaptureSource.hostEncodingModes :
                                    editBookmarkDialog.supportedEncodingModes
                onActivated: {
                    editBookmarkDialog.applyProfileBitrate()
                    editBookmarkDialog.ensureVirtualModesCompatible()
                }
            }

            Label {
                Layout.fillWidth: true
                visible: !editEncodingProfile.hasChoices
                text: qsTr("This workstation did not advertise an encoding profile for the selected capture source.")
                wrapMode: Text.Wrap
                color: theme.danger
            }

            Label {
                text: qsTr("Startup encoder target: %1 Mbps").arg(
                          (editBitrateSlider.value / 1000.0).toFixed(1))
                font.bold: true
            }

            PlankCheckBox {
                id: editAutoBitrate
                text: qsTr("Auto (recommended)")
            }

            Slider {
                id: editBitrateSlider
                Layout.fillWidth: true
                enabled: !editAutoBitrate.checked
                from: StreamingPreferences.plankBitrateMinimumKbps()
                to: StreamingPreferences.plankBitrateMaximumKbps()
                stepSize: StreamingPreferences.plankBitrateStepKbps()
                snapMode: Slider.SnapAlways
                onMoved: editBookmarkDialog.rememberProfileBitrate()
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Saved independently for each encoding profile. Toolbar adjustments apply only to the active session.")
                wrapMode: Text.Wrap
                opacity: 0.72
            }

            Label {
                text: qsTr("Host display layout")
                font.bold: true
            }
            PlankComboBox {
                id: editHostLayout
                Layout.fillWidth: true
                model: editCaptureSource.captureSource === 2 ? [qsTr("Match client display(s)"), qsTr("One Mac virtual display")] : [
                    qsTr("Match client displays"),
                    qsTr("Physical displays"),
                    qsTr("One virtual display"),
                    qsTr("Two virtual displays (horizontal)")
                ]
            }

            Label {
                Layout.fillWidth: true
                visible: editCaptureSource.captureSource !== 2 && editBookmarkDialog.hostDisplayPolicy === 0
                text: qsTr("This headless workstation does not provide physical displays.")
                wrapMode: Text.Wrap
                opacity: 0.72
            }

            Label {
                text: editCaptureSource.captureSource === 2 ? qsTr("Mac desktop resolution") : qsTr("Virtual display 1 resolution")
                font.bold: true
                opacity: (editCaptureSource.captureSource === 2 ? editHostLayout.currentIndex === 1 : editHostLayout.currentIndex >= 2) ? 1.0 : 0.5
            }
            PlankCheckBox {
                id: editAutoResolution
                visible: editCaptureSource.captureSource !== 2
                text: qsTr("Auto (recommended, fits this PC's screen)")
            }
            PlankComboBox {
                id: editVirtualMode1
                Layout.fillWidth: true
                enabled: !(editAutoResolution.checked && editCaptureSource.captureSource !== 2) &&
                         (editCaptureSource.captureSource === 2 ? editHostLayout.currentIndex === 1 : editHostLayout.currentIndex >= 2)
                model: editBookmarkDialog.virtualModeChoices
                delegate: ItemDelegate {
                    width: editVirtualMode1.width
                    text: modelData
                    enabled: editBookmarkDialog.virtualModeSupported(modelData)
                    highlighted: editVirtualMode1.highlightedIndex === index
                }
            }

            Label {
                visible: editCaptureSource.captureSource !== 2
                text: qsTr("Virtual display 2 resolution")
                font.bold: true
                opacity: editHostLayout.currentIndex === 3 ? 1.0 : 0.5
            }
            PlankComboBox {
                id: editVirtualMode2
                visible: editCaptureSource.captureSource !== 2
                Layout.fillWidth: true
                enabled: editHostLayout.currentIndex === 3
                model: editBookmarkDialog.virtualModeChoices
                delegate: ItemDelegate {
                    width: editVirtualMode2.width
                    text: modelData
                    enabled: editBookmarkDialog.virtualModeSupported(modelData)
                    highlighted: editVirtualMode2.highlightedIndex === index
                }
            }

            Label {
                text: qsTr("Scaling")
                font.bold: true
            }
            PlankComboBox {
                id: editScalingChoice
                Layout.fillWidth: true
                model: [qsTr("Native (1:1 pixels)"), qsTr("Scaled-Span")]
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Native preserves one host pixel per streamed pixel. Scaled-Span fits the complete host desktop into the client resolution.")
                wrapMode: Text.Wrap
                opacity: 0.72
            }

            Button {
                text: qsTr("Optimise for this PC")
                Layout.topMargin: 8
                ToolTip.visible: hovered
                ToolTip.delay: 600
                ToolTip.text: qsTr("Forgets the remembered result. The next connect picks the best working combination again and remembers it.")
                onClicked: {
                    ComputerManager.resetAutoResult("pc", editBookmarkDialog.pcUuid)
                    editBookmarkDialog.lastResultText = ""
                }
            }

            Button {
                text: qsTr("Reset to Auto")
                Layout.topMargin: 8
                onClicked: {
                    editAutoCapture.checked = true
                    editAutoProfile.checked = true
                    editAutoResolution.checked = true
                    editAutoBitrate.checked = true
                }
            }
        }
    }

    NavigableMessageDialog {
        id: deletePcDialog
        // don't allow edits to the rest of the window while open
        property int pcIndex : -1
        property string pcKey : ""
        property string pcName : ""
        text: qsTr("Are you sure you want to remove '%1'?").arg(pcName)
        standardButtons: Dialog.Yes | Dialog.No

        onAccepted: {
            computerModel.deleteComputer(computerModel.indexOfComputerKey(pcKey))
        }
    }

    NavigableDialog {
        id: renamePcDialog
        property string label: qsTr("Enter the new name for this PC:")
        property string originalName
        property int pcIndex : -1;
        property string pcKey : ""

        standardButtons: Dialog.Ok | Dialog.Cancel

        onOpened: {
            // Force keyboard focus on the textbox so keyboard navigation works
            editText.forceActiveFocus()
        }

        onClosed: {
            editText.clear()
        }

        onAccepted: {
            if (editText.text) {
                var renameTarget = computerModel.indexOfComputerKey(pcKey)
                if (renameTarget >= 0) {
                    computerModel.renameComputer(renameTarget, editText.text)
                }
            }
        }

        ColumnLayout {
            Label {
                text: renamePcDialog.label
                font.bold: true
            }

            PlankTextField {
                id: editText
                placeholderText: renamePcDialog.originalName
                Layout.fillWidth: true
                focus: true

                Keys.onReturnPressed: {
                    renamePcDialog.accept()
                }

                Keys.onEnterPressed: {
                    renamePcDialog.accept()
                }
            }
        }
    }

    ScrollBar.vertical: ScrollBar {}
}
