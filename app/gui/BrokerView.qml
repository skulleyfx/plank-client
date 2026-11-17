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
            width: Math.min(560, parent.width - 2 * theme.spaceLarge)
            spacing: theme.spaceMedium

            // Not configured, or settings being edited
            ColumnLayout {
                Layout.fillWidth: true
                spacing: theme.spaceSmall
                visible: !BrokerController.signedIn

                Label {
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
                Label {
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
                    color: theme.textPrimary
                    text: BrokerController.brokerPins
                    background: Rectangle {
                        color: theme.surfaceRaised
                        radius: theme.radiusSmall
                        border.width: 1
                        border.color: pinsField.activeFocus ? theme.accent : theme.border
                    }
                }
                Label {
                    visible: BrokerController.managed
                    text: qsTr("These settings are managed by your administrator.")
                    color: theme.textSecondary
                }
                Button {
                    visible: !BrokerController.managed
                    text: qsTr("Save settings")
                    onClicked: {
                        var error = BrokerController.saveSettings(addressField.text, pinsField.text)
                        showStatus(error !== "" ? error : qsTr("Settings saved."), error !== "")
                    }
                }
            }

            // Sign in
            ColumnLayout {
                Layout.fillWidth: true
                spacing: theme.spaceSmall
                visible: !BrokerController.signedIn && BrokerController.configured

                Label {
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
                Label {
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
                Button {
                    id: signInButton
                    text: qsTr("Sign in")
                    enabled: !BrokerController.busy
                    onClicked: {
                        showStatus("", false)
                        BrokerController.signIn(usernameField.text, passwordField.text)
                    }
                }
            }

            // Signed in: host list
            RowLayout {
                Layout.fillWidth: true
                visible: BrokerController.signedIn

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Signed in as %1").arg(BrokerController.username)
                    font.bold: true
                    elide: Label.ElideRight
                }
                Button {
                    text: qsTr("Refresh")
                    enabled: !BrokerController.busy
                    onClicked: BrokerController.refreshHosts()
                }
                Button {
                    text: qsTr("Sign out")
                    onClicked: BrokerController.signOut()
                }
            }

            Label {
                visible: BrokerController.signedIn && BrokerController.hosts.length === 0 && !BrokerController.busy
                text: qsTr("No workstations are assigned to you.")
                color: theme.textSecondary
            }

            Repeater {
                model: BrokerController.signedIn ? BrokerController.hosts : []

                delegate: RowLayout {
                    Layout.fillWidth: true
                    spacing: theme.spaceMedium

                    Rectangle {
                        width: 10
                        height: 10
                        radius: 5
                        color: modelData.online ? theme.success : theme.textDisabled
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0
                        Label {
                            text: modelData.name
                            font.bold: true
                            elide: Label.ElideRight
                            Layout.fillWidth: true
                        }
                        Label {
                            text: modelData.state + (modelData.online || modelData.reason === "" ? "" : " (" + modelData.reason + ")")
                            color: theme.textSecondary
                            elide: Label.ElideRight
                            Layout.fillWidth: true
                        }
                    }
                    Button {
                        text: BrokerController.leaseHostId === modelData.id ? qsTr("Reconnect") : qsTr("Connect")
                        enabled: modelData.online && modelData.connectable && !BrokerController.busy
                        onClicked: BrokerController.connectHost(modelData.id)
                    }
                }
            }

            BusyIndicator {
                visible: BrokerController.busy
                running: visible
            }

            Label {
                Layout.fillWidth: true
                visible: brokerView.statusText !== ""
                text: brokerView.statusText
                wrapMode: Text.Wrap
                color: brokerView.statusIsError ? theme.danger : theme.textSecondary
            }
        }
    }
}
