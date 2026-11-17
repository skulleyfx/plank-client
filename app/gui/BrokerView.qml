import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

import BrokerController 1.0
import ComputerManager 1.0

Item {
    id: brokerView
    objectName: qsTr("Remote access")

    property string statusText: ""
    property bool statusIsError: false

    PlankTheme {
        id: theme
    }

    // Brand colours for the remote access screens only (the rest of the app
    // keeps the PLANK theme).
    readonly property color gold: "#C9A96E"
    readonly property color ground: "#0E0C12"
    readonly property color offWhite: "#EFEDE8"
    readonly property color mutedText: "#9A968F"
    readonly property color hairline: Qt.rgba(90 / 255, 156 / 255, 230 / 255, 0.45)
    readonly property color offlineDot: "#6B6872"
    readonly property color errorText: "#E58A7A"

    Rectangle {
        anchors.fill: parent
        color: brokerView.ground
    }

    // Gold primary button; outlined when secondary.
    component BrandButton: Button {
        id: brandButton
        property bool primary: true
        implicitHeight: 38
        leftPadding: 22
        rightPadding: 22
        contentItem: Text {
            text: brandButton.text
            font.pointSize: 11
            font.weight: Font.DemiBold
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            color: !brandButton.enabled ? brokerView.mutedText :
                   brandButton.primary ? brokerView.ground : brokerView.gold
        }
        background: Rectangle {
            radius: 2
            color: brandButton.primary ? (!brandButton.enabled ? "#3A362F" :
                                          brandButton.down ? "#B0925A" : brokerView.gold) : "transparent"
            border.width: brandButton.primary ? 0 : 1
            border.color: brandButton.enabled ? brokerView.gold : brokerView.hairline
            opacity: brandButton.hovered && brandButton.enabled ? 0.9 : 1
        }
    }

    component BrandLabel: Label {
        color: brokerView.offWhite
    }

    function showStatus(text, isError) {
        statusText = text
        statusIsError = isError
    }

    Connections {
        target: BrokerController

        function onSignInFailed(message) {
            passwordField.clear()
            showStatus(message, true)
        }

        function onErrorOccurred(message) {
            showStatus(message, true)
        }

        function onNoticeRaised(message) {
            showStatus(message, true)
        }

        function onSessionEnded() {
            ComputerManager.removeBrokerHosts()
        }

        function onSignedInChanged() {
            if (BrokerController.signedIn) {
                passwordField.clear()
                showStatus("", false)
            }
        }

        function onLeaseGranted(endpoint, port, hostName) {
            // Bookmark the leased endpoint; the normal PLANK sign-in (Windows
            // password + Duo) happens from the PC list, as for a LAN host.
            ComputerManager.addBrokerHost(endpoint, port, hostName)
            window.goBack()
            connectedDialog.text = qsTr("%1 is reachable. Select it in the PC list to sign in to the workstation.").arg(hostName)
            connectedDialog.open()
        }
    }

    ErrorMessageDialog {
        id: connectedDialog
    }

    Flickable {
        anchors.fill: parent
        contentWidth: width
        contentHeight: column.height + 2 * theme.spaceLarge
        clip: true

        ColumnLayout {
            id: column
            x: Math.max(theme.spaceLarge, (parent.width - width) / 2)
            y: theme.spaceLarge
            width: Math.min(520, parent.width - 2 * theme.spaceLarge)
            spacing: theme.spaceMedium

            // Sign-in header: stacked logo and title
            ColumnLayout {
                Layout.fillWidth: true
                spacing: theme.spaceSmall
                visible: !BrokerController.signedIn

                Image {
                    Layout.alignment: Qt.AlignHCenter
                    visible: false
                    sourceSize.width: 256
                    sourceSize.height: 256
                    Layout.preferredWidth: 180
                    Layout.preferredHeight: 180
                    fillMode: Image.PreserveAspectFit
                    smooth: true
                }
                BrandLabel {
                    Layout.alignment: Qt.AlignHCenter
                    text: qsTr("PLANK Remote access")
                    font.pointSize: 20
                    font.weight: Font.Light
                    font.letterSpacing: 2
                }
                Rectangle {
                    Layout.alignment: Qt.AlignHCenter
                    Layout.preferredWidth: 48
                    Layout.preferredHeight: 1
                    color: brokerView.gold
                }
            }

            // Sign in
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: signInColumn.implicitHeight + 2 * theme.spaceLarge
                visible: !BrokerController.signedIn && BrokerController.configured
                color: "transparent"
                border.width: 1
                border.color: brokerView.hairline

                ColumnLayout {
                    id: signInColumn
                    anchors.fill: parent
                    anchors.margins: theme.spaceLarge
                    spacing: theme.spaceSmall

                    BrandLabel {
                        text: qsTr("Username")
                        font.bold: true
                    }
                    PlankTextField {
                        id: usernameField
                        Layout.fillWidth: true
                        inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
                        onTextEdited: {
                            var lower = text.toLowerCase()
                            if (lower !== text) {
                                var pos = cursorPosition
                                text = lower
                                cursorPosition = pos
                            }
                        }
                        Keys.onReturnPressed: passwordField.forceActiveFocus()
                        Keys.onEnterPressed: passwordField.forceActiveFocus()
                    }
                    BrandLabel {
                        text: qsTr("Password")
                        font.bold: true
                    }
                    PlankTextField {
                        id: passwordField
                        Layout.fillWidth: true
                        echoMode: TextInput.Password
                        inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
                        Keys.onReturnPressed: signInButton.clicked()
                        Keys.onEnterPressed: signInButton.clicked()
                    }
                    BrandButton {
                        id: signInButton
                        Layout.topMargin: theme.spaceSmall
                        Layout.alignment: Qt.AlignRight
                        text: qsTr("Sign in")
                        enabled: !BrokerController.busy
                        onClicked: {
                            showStatus("", false)
                            BrokerController.signIn(usernameField.text, passwordField.text)
                        }
                    }
                }
            }

            // Broker settings (shown while not signed in; open by default
            // until the broker is configured)
            BrandButton {
                Layout.alignment: Qt.AlignHCenter
                primary: false
                visible: !BrokerController.signedIn && BrokerController.configured
                text: settingsFrame.visible ? qsTr("Hide broker settings") : qsTr("Broker settings")
                onClicked: settingsFrame.userOpen = !settingsFrame.userOpen
            }

            Rectangle {
                id: settingsFrame
                property bool userOpen: false
                Layout.fillWidth: true
                Layout.preferredHeight: settingsColumn.implicitHeight + 2 * theme.spaceLarge
                visible: !BrokerController.signedIn && (userOpen || !BrokerController.configured)
                color: "transparent"
                border.width: 1
                border.color: brokerView.hairline

                ColumnLayout {
                    id: settingsColumn
                    anchors.fill: parent
                    anchors.margins: theme.spaceLarge
                    spacing: theme.spaceSmall

                    BrandLabel {
                        text: qsTr("Broker address")
                        font.bold: true
                    }
                    PlankTextField {
                        id: addressField
                        Layout.fillWidth: true
                        enabled: !BrokerController.managed
                        placeholderText: qsTr("broker.example.org:29000")
                        text: BrokerController.brokerAddress
                    }
                    BrandLabel {
                        text: qsTr("Broker key (SHA-256 of the broker's public key, one per line)")
                        font.bold: true
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                    }
                    TextArea {
                        id: pinsField
                        Layout.fillWidth: true
                        Layout.preferredHeight: 70
                        enabled: !BrokerController.managed
                        wrapMode: TextEdit.WrapAnywhere
                        color: brokerView.offWhite
                        text: BrokerController.brokerPins
                        background: Rectangle {
                            color: "transparent"
                            border.width: 1
                            border.color: pinsField.activeFocus ? brokerView.gold : brokerView.hairline
                        }
                    }
                    BrandLabel {
                        visible: BrokerController.managed
                        text: qsTr("These settings are managed by your administrator.")
                        color: brokerView.mutedText
                    }
                    BrandButton {
                        visible: !BrokerController.managed
                        Layout.alignment: Qt.AlignRight
                        text: qsTr("Save settings")
                        onClicked: {
                            var error = BrokerController.saveSettings(addressField.text, pinsField.text)
                            showStatus(error !== "" ? error : qsTr("Settings saved."), error !== "")
                        }
                    }
                }
            }

            // Signed in: header with the SFX mark
            RowLayout {
                Layout.fillWidth: true
                visible: BrokerController.signedIn
                spacing: theme.spaceMedium

                Image {
                    visible: false
                    sourceSize.width: 64
                    sourceSize.height: 64
                    Layout.preferredWidth: 36
                    Layout.preferredHeight: 36
                    smooth: true
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 0
                    BrandLabel {
                        text: qsTr("PLANK Remote access")
                        font.pointSize: 14
                        font.weight: Font.Light
                        font.letterSpacing: 1
                    }
                    BrandLabel {
                        text: qsTr("Signed in as %1").arg(BrokerController.username)
                        color: brokerView.mutedText
                        elide: Label.ElideRight
                        Layout.fillWidth: true
                    }
                }
                BrandButton {
                    primary: false
                    text: qsTr("Refresh")
                    enabled: !BrokerController.busy
                    onClicked: BrokerController.refreshHosts()
                }
                BrandButton {
                    primary: false
                    text: qsTr("Sign out")
                    onClicked: BrokerController.signOut()
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                visible: BrokerController.signedIn
                color: brokerView.hairline
            }

            BrandLabel {
                visible: BrokerController.signedIn && BrokerController.hosts.length === 0 && !BrokerController.busy
                text: qsTr("No workstations are assigned to you.")
                color: brokerView.mutedText
            }

            Repeater {
                model: BrokerController.signedIn ? BrokerController.hosts : []

                delegate: Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 64
                    color: "transparent"
                    border.width: 1
                    border.color: brokerView.hairline

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: theme.spaceMedium
                        anchors.rightMargin: theme.spaceMedium
                        spacing: theme.spaceMedium

                        // gold dot = online, grey = offline
                        Rectangle {
                            width: 10
                            height: 10
                            radius: 5
                            color: modelData.online ? brokerView.gold : brokerView.offlineDot
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 0
                            BrandLabel {
                                text: modelData.name
                                font.bold: true
                                elide: Label.ElideRight
                                Layout.fillWidth: true
                            }
                            BrandLabel {
                                text: modelData.state + (modelData.online || modelData.reason === "" ? "" : " (" + modelData.reason + ")")
                                color: brokerView.mutedText
                                elide: Label.ElideRight
                                Layout.fillWidth: true
                            }
                        }
                        BrandButton {
                            text: BrokerController.leaseHostId === modelData.id ? qsTr("Reconnect") : qsTr("Connect")
                            enabled: modelData.online && modelData.connectable && !BrokerController.busy
                            onClicked: BrokerController.connectHost(modelData.id)
                        }
                    }
                }
            }

            BusyIndicator {
                Layout.alignment: Qt.AlignHCenter
                visible: BrokerController.busy
                running: visible
            }

            BrandLabel {
                Layout.fillWidth: true
                visible: brokerView.statusText !== ""
                text: brokerView.statusText
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
                color: brokerView.statusIsError ? brokerView.errorText : brokerView.mutedText
            }
        }
    }
}
