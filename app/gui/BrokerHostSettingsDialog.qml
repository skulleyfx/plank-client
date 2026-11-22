import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

import ComputerManager 1.0
import StreamingPreferences 1.0

// Stream settings of one remote access workstation, kept per user and per
// workstation. A setting on "Auto" follows what the workstation advertises
// and what this PC can do; a manual value overrides Auto for that setting.
NavigableDialog {
    id: dialog

    property string hostId: ""
    property string hostName: ""
    property string settingsSource: "auto"
    property string autoSummary: ""
    property string lastResult: ""
    property string errorText: ""
    property var virtualModeChoices: ComputerManager.plankVirtualModeChoices()
    property string clientDisplays: "current"
    property var profileBitratesKbps: []

    signal saveFailed(string message)
    signal saved()

    title: qsTr("Stream settings: %1").arg(hostName)
    width: Math.min(640, parent.width - 40)
    height: Math.min(implicitHeight, parent.height - 20)
    dim: false
    modal: true
    closePolicy: Popup.CloseOnEscape
    standardButtons: Dialog.Ok | Dialog.Cancel

    function currentVideoProfile() {
        if (profileBox.currentIndex >= 0 && profileBox.currentIndex < profileBox.model.count) {
            return profileBox.model.get(profileBox.currentIndex).val
        }
        return StreamingPreferences.PLANK_PROFILE_H264_10BIT_444
    }

    function applyProfileBitrate() {
        var profile = currentVideoProfile()
        var saved = profileBitratesKbps[profile]
        bitrateSlider.value = saved === undefined ?
                    StreamingPreferences.plankDefaultBitrateKbps(profile) : saved
    }

    function rememberProfileBitrate() {
        var values = []
        for (var i = 0; i < profileBitratesKbps.length; ++i) {
            values.push(profileBitratesKbps[i])
        }
        values[currentVideoProfile()] = Math.round(bitrateSlider.value)
        profileBitratesKbps = values
    }

    function autoMask() {
        return (autoCapture.checked ? 1 : 0) | (autoProfile.checked ? 2 : 0) |
               (autoResolution.checked ? 4 : 0) | (autoBitrate.checked ? 8 : 0)
    }

    function virtualModeSupported(mode) {
        return StreamingPreferences.plankVirtualModeSupportedForProfile(mode, currentVideoProfile())
    }

    onOpened: {
        errorText = ""
        var s = ComputerManager.brokerHostSettings(hostId, hostName)
        settingsSource = s.source === undefined ? "auto" : s.source
        autoSummary = s.autoSummary === undefined ? "" : s.autoSummary
        lastResult = s.lastResult === undefined ? "" : s.lastResult
        clientDisplays = s.clientDisplays === undefined ? "current" : s.clientDisplays
        // Offer only the capture sources of the workstation's platform
        // (0 unknown: all of them).
        captureBox.hostPlatform = s.hostPlatform === undefined ? 0 : s.hostPlatform
        var mask = s.autoMask === undefined ? 15 : s.autoMask
        autoCapture.checked = (mask & 1) !== 0
        autoProfile.checked = (mask & 2) !== 0
        autoResolution.checked = (mask & 4) !== 0
        autoBitrate.checked = (mask & 8) !== 0
        captureBox.selectCaptureSource(s.captureSource === undefined ?
                                           StreamingPreferences.PLANK_CAPTURE_NVFBC_8BIT : s.captureSource)
        profileBox.selectVideoProfile(s.videoProfile === undefined ?
                                          StreamingPreferences.PLANK_PROFILE_H264_10BIT_444 : s.videoProfile)
        var loaded = []
        var rates = s.profileBitratesKbps === undefined ? [] : s.profileBitratesKbps
        for (var i = 0; i < rates.length; ++i) {
            loaded.push(rates[i])
        }
        profileBitratesKbps = loaded
        applyProfileBitrate()
        layoutBox.currentIndex = s.hostLayoutChoice === undefined ? 0 : s.hostLayoutChoice
        vmBox1.currentIndex = s.virtualMode1Choice === undefined ? 4 : s.virtualMode1Choice
        vmBox2.currentIndex = s.virtualMode2Choice === undefined ? 1 : s.virtualMode2Choice
        scalingBox.currentIndex = s.scalingChoice === undefined ? 1 : s.scalingChoice
        standardButton(Dialog.Ok).enabled = Qt.binding(function() {
            return profileBox.hasChoices
        })
    }

    onAccepted: {
        var ok = ComputerManager.saveBrokerHostSettings(
                    hostId, scalingBox.currentIndex, layoutBox.currentIndex,
                    vmBox1.currentIndex, vmBox2.currentIndex,
                    currentVideoProfile(), captureBox.captureSource,
                    profileBitratesKbps, autoMask(), clientDisplays)
        if (ok) {
            saved()
        }
        else {
            saveFailed(qsTr("These settings do not work together (check the resolution for the encoding profile). Nothing was saved."))
        }
    }

    Flickable {
        id: scroller
        width: parent.width
        implicitWidth: 560
        implicitHeight: Math.min(content.implicitHeight, Math.max(200, dialog.parent.height - 220))
        contentWidth: width
        contentHeight: content.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}

    ColumnLayout {
        id: content
        width: scroller.width - 14

        Label {
            Layout.fillWidth: true
            text: dialog.settingsSource === "saved" ?
                      qsTr("Your settings for this workstation.") :
                  dialog.settingsSource === "inherited" ?
                      qsTr("Taken from the saved bookmark for this workstation. Save to keep them for remote access.") :
                      qsTr("Everything is on Auto (recommended).")
            wrapMode: Text.Wrap
            opacity: 0.72
        }

        Label {
            Layout.fillWidth: true
            visible: dialog.autoSummary !== ""
            text: qsTr("Auto chooses: %1").arg(dialog.autoSummary)
            wrapMode: Text.Wrap
            font.bold: true
        }

        Label {
            Layout.fillWidth: true
            visible: dialog.lastResult !== ""
            text: qsTr("Last working result: %1").arg(dialog.lastResult)
            wrapMode: Text.Wrap
            opacity: 0.72
        }

        Label {
            Layout.fillWidth: true
            visible: dialog.errorText !== ""
            text: dialog.errorText
            wrapMode: Text.Wrap
            color: "#e57373"
        }

        Label {
            text: qsTr("Capture source")
            font.bold: true
        }
        PlankCheckBox {
            id: autoCapture
            text: qsTr("Auto (recommended)")
        }
        PlankCaptureSourceBox {
            id: captureBox
            Layout.fillWidth: true
            enabled: !autoCapture.checked
            probingEnabled: false
        }

        Label {
            text: qsTr("Encoding profile")
            font.bold: true
        }
        PlankCheckBox {
            id: autoProfile
            text: qsTr("Auto (recommended)")
        }
        // The encoding profiles the bookmark dialogs offer for each capture
        // source (PcView.qml), rebuilt when the capture source changes.
        PlankComboBox {
            id: profileBox
            Layout.fillWidth: true
            enabled: !autoProfile.checked
            textRole: "text"
            property int captureSource: captureBox.captureSource
            property bool hasChoices: profileChoices.count > 0
            property int wantedProfile: StreamingPreferences.PLANK_PROFILE_H264_10BIT_444
            model: ListModel { id: profileChoices }

            function rebuild() {
                profileChoices.clear()
                if (captureSource === StreamingPreferences.PLANK_CAPTURE_SCREENCAPTUREKIT) {
                    profileChoices.append({text: qsTr("HEVC 10-bit 4:2:0 — Apple VideoToolbox"), val: StreamingPreferences.PLANK_PROFILE_APPLE_HEVC_10BIT_420})
                    profileChoices.append({text: qsTr("HEVC 10-bit 4:4:4 — Apple VideoToolbox"), val: StreamingPreferences.PLANK_PROFILE_APPLE_HEVC_10BIT_444})
                }
                else if (captureSource === StreamingPreferences.PLANK_CAPTURE_NVFBC_8BIT) {
                    profileChoices.append({text: qsTr("H.264 8-bit 4:2:2"), val: StreamingPreferences.PLANK_PROFILE_H264_8BIT_422})
                    profileChoices.append({text: qsTr("H.264 8-bit 4:4:4 (identity GBR)"), val: StreamingPreferences.PLANK_PROFILE_H264_8BIT_444})
                    profileChoices.append({text: qsTr("H.264 10-bit 4:2:2"), val: StreamingPreferences.PLANK_PROFILE_H264_10BIT_422})
                    profileChoices.append({text: qsTr("H.264 10-bit 4:4:4 (identity GBR)"), val: StreamingPreferences.PLANK_PROFILE_H264_10BIT_444})
                    profileChoices.append({text: qsTr("H.264 8-bit 4:4:4 (identity GBR) — NVENC"), val: StreamingPreferences.PLANK_PROFILE_NVENC_H264_8BIT_444})
                    profileChoices.append({text: qsTr("H.265 8-bit 4:4:4 (identity GBR) — NVENC"), val: StreamingPreferences.PLANK_PROFILE_NVENC_HEVC_8BIT_444})
                    profileChoices.append({text: qsTr("H.265 10-bit 4:4:4 (identity GBR) — NVENC"), val: StreamingPreferences.PLANK_PROFILE_NVENC_HEVC_10BIT_444})
                }
                else {
                    profileChoices.append({text: qsTr("H.264 10-bit 4:4:4 (identity GBR) — x264"), val: StreamingPreferences.PLANK_PROFILE_H264_10BIT_444})
                    profileChoices.append({text: qsTr("H.265 10-bit 4:4:4 (identity GBR) — NVENC"), val: StreamingPreferences.PLANK_PROFILE_NVENC_HEVC_10BIT_444})
                }
                var selection = 0
                for (var i = 0; i < profileChoices.count; ++i) {
                    if (profileChoices.get(i).val === wantedProfile) selection = i
                }
                currentIndex = selection
            }
            function selectVideoProfile(profile) {
                wantedProfile = profile
                rebuild()
            }
            onCaptureSourceChanged: {
                rebuild()
                Qt.callLater(dialog.applyProfileBitrate)
            }
            onActivated: {
                wantedProfile = dialog.currentVideoProfile()
                dialog.applyProfileBitrate()
            }
            Component.onCompleted: rebuild()
        }

        Label {
            text: qsTr("Startup encoder target: %1 Mbps").arg((bitrateSlider.value / 1000.0).toFixed(1))
            font.bold: true
        }
        PlankCheckBox {
            id: autoBitrate
            text: qsTr("Auto (recommended)")
        }
        Slider {
            id: bitrateSlider
            Layout.fillWidth: true
            enabled: !autoBitrate.checked
            from: StreamingPreferences.plankBitrateMinimumKbps()
            to: StreamingPreferences.plankBitrateMaximumKbps()
            stepSize: StreamingPreferences.plankBitrateStepKbps()
            snapMode: Slider.SnapAlways
            onMoved: dialog.rememberProfileBitrate()
        }

        Label {
            text: qsTr("Host display layout")
            font.bold: true
        }
        PlankComboBox {
            id: layoutBox
            Layout.fillWidth: true
            model: [
                qsTr("Match client displays"),
                qsTr("Physical displays"),
                qsTr("One virtual display"),
                qsTr("Two virtual displays (horizontal)")
            ]
        }

        Label {
            text: qsTr("Virtual display 1 resolution")
            font.bold: true
        }
        PlankCheckBox {
            id: autoResolution
            text: qsTr("Auto (recommended, fits this PC's screen)")
        }
        PlankComboBox {
            id: vmBox1
            Layout.fillWidth: true
            enabled: !autoResolution.checked && layoutBox.currentIndex >= 2
            model: dialog.virtualModeChoices
            delegate: ItemDelegate {
                width: vmBox1.width
                text: modelData
                enabled: dialog.virtualModeSupported(modelData)
                highlighted: vmBox1.highlightedIndex === index
            }
        }

        Label {
            text: qsTr("Virtual display 2 resolution")
            font.bold: true
            opacity: layoutBox.currentIndex === 3 ? 1.0 : 0.5
        }
        PlankComboBox {
            id: vmBox2
            Layout.fillWidth: true
            enabled: layoutBox.currentIndex === 3
            model: dialog.virtualModeChoices
            delegate: ItemDelegate {
                width: vmBox2.width
                text: modelData
                enabled: dialog.virtualModeSupported(modelData)
                highlighted: vmBox2.highlightedIndex === index
            }
        }

        Label {
            text: qsTr("Scaling")
            font.bold: true
        }
        PlankComboBox {
            id: scalingBox
            Layout.fillWidth: true
            model: [qsTr("Native (1:1 pixels)"), qsTr("Scaled-Span")]
        }

        Button {
            text: qsTr("Optimise for this PC")
            Layout.topMargin: 8
            ToolTip.visible: hovered
            ToolTip.delay: 600
            ToolTip.text: qsTr("Forgets the remembered result. The next connect picks the best working combination again and remembers it.")
            onClicked: {
                ComputerManager.resetAutoResult("broker", dialog.hostId)
                dialog.lastResult = ""
            }
        }

        Button {
            text: qsTr("Reset to Auto")
            Layout.topMargin: 8
            onClicked: {
                ComputerManager.resetBrokerHostSettings(dialog.hostId)
                dialog.reject()
            }
        }
    }
    }
}
