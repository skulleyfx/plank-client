import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

import BrokerController 1.0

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
    BrokerBrand {
        id: brand
    }

    Rectangle {
        anchors.fill: parent
        color: brand.ground
    }

    // Gold primary button; outlined when secondary.
    component BrandButton: Button {
        id: brandButton
        BrokerBrand {
            id: buttonBrand
        }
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
            color: !brandButton.enabled ? buttonBrand.mutedText :
                   brandButton.primary ? buttonBrand.ground : buttonBrand.gold
        }
        background: Rectangle {
            radius: 2
            color: brandButton.primary ? (!brandButton.enabled ? buttonBrand.goldDisabled :
                                          brandButton.down ? buttonBrand.goldPressed : buttonBrand.gold) : "transparent"
            border.width: brandButton.primary ? 0 : 1
            border.color: brandButton.enabled ? buttonBrand.gold : buttonBrand.hairline
            opacity: brandButton.hovered && brandButton.enabled ? 0.9 : 1
        }
    }

    component BrandLabel: Label {
        BrokerBrand {
            id: labelBrand
        }
        color: labelBrand.offWhite
    }

    // Stream settings of one workstation (also opened from main.qml after a
    // workstation refused its settings).
    function openHostSettings(hostId) {
        var name = hostId
        var list = BrokerController.hosts
        for (var i = 0; i < list.length; ++i) {
            if (list[i].id === hostId) {
                name = list[i].name
                break
            }
        }
        hostSettingsDialog.hostId = hostId
        hostSettingsDialog.hostName = name
        hostSettingsDialog.open()
    }

    BrokerHostSettingsDialog {
        id: hostSettingsDialog
        onSaved: showStatus(qsTr("Settings saved for %1.").arg(hostName), false)
        onSaveFailed: function(message) { showStatus(message, true) }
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
            // Stay on this screen with the user name kept, ready for a retry.
            passwordField.forceActiveFocus()
        }

        function onErrorOccurred(message) {
            showStatus(message, true)
        }

        function onSignedInChanged() {
            if (BrokerController.signedIn) {
                passwordField.clear()
                showStatus("", false)
            }
        }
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
                    color: brand.gold
                }
            }

            // Sign in
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: signInColumn.implicitHeight + 2 * theme.spaceLarge
                visible: !BrokerController.signedIn && BrokerController.configured
                color: "transparent"
                border.width: 1
                border.color: brand.hairline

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
                        Component.onCompleted: {
                            text = BrokerController.lastUsername()
                            if (text !== "") {
                                passwordField.forceActiveFocus()
                            }
                        }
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
                border.color: brand.hairline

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
                        color: brand.offWhite
                        text: BrokerController.brokerPins
                        background: Rectangle {
                            color: "transparent"
                            border.width: 1
                            border.color: pinsField.activeFocus ? brand.gold : brand.hairline
                        }
                    }
                    BrandLabel {
                        visible: BrokerController.managed
                        text: qsTr("These settings are managed by your administrator.")
                        color: brand.mutedText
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

            BusyIndicator {
                Layout.alignment: Qt.AlignHCenter
                visible: !BrokerController.signedIn && BrokerController.busy
                running: visible
            }

            BrandLabel {
                Layout.fillWidth: true
                visible: !BrokerController.signedIn && brokerView.statusText !== ""
                text: brokerView.statusText
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
                color: brokerView.statusIsError ? brand.errorText : brand.mutedText
            }
        }
    }

    // Signed in: header + responsive grid of workstation tiles
    ColumnLayout {
        id: signedInView
        anchors.fill: parent
        anchors.margins: theme.spaceLarge
        spacing: theme.spaceMedium
        visible: BrokerController.signedIn

        RowLayout {
            Layout.fillWidth: true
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
                    color: brand.mutedText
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
            color: brand.hairline
        }

        BrandLabel {
            visible: BrokerController.hosts.length === 0 && !BrokerController.busy
            text: qsTr("No workstations are assigned to you.")
            color: brand.mutedText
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
            color: brokerView.statusIsError ? brand.errorText : brand.mutedText
        }

        GridView {
            id: hostGrid
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            focus: true
            keyNavigationEnabled: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}

            readonly property real targetCellWidth: 260
            readonly property int columns: Math.max(1, Math.floor(width / targetCellWidth))
            // Reflows with the window: the whole width is shared between the columns
            cellWidth: Math.floor(width / columns)
            // picture is square and fills the tile width; ~84 px below for text
            cellHeight: cellWidth + 84

            model: BrokerController.signedIn ? BrokerController.hosts : []

            function connectCurrent() {
                if (currentItem) {
                    currentItem.activate()
                }
            }
            Keys.onReturnPressed: connectCurrent()
            Keys.onEnterPressed: connectCurrent()
            Keys.onSpacePressed: connectCurrent()

            delegate: Item {
                id: tile
                width: hostGrid.cellWidth
                height: hostGrid.cellHeight

                readonly property bool canConnect: modelData.online && modelData.connectable && !BrokerController.busy
                readonly property bool isCurrent: GridView.isCurrentItem && hostGrid.activeFocus

                function activate() {
                    if (canConnect) {
                        BrokerController.connectHost(modelData.id)
                    }
                }

                Rectangle {
                    anchors.fill: parent
                    anchors.margins: theme.spaceSmall
                    color: tileMouse.containsMouse && tile.canConnect ? Qt.rgba(1, 1, 1, 0.05) : "transparent"
                    border.width: tile.isCurrent ? 2 : 1
                    border.color: tile.isCurrent ? brand.gold : brand.hairline
                    opacity: tile.canConnect ? 1 : 0.6

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: theme.spaceMedium
                        spacing: theme.spaceSmall

                        Image {
                            id: hostImage
                            Layout.fillWidth: true
                            Layout.preferredHeight: width
                            // falls back to the default picture when the cached file fails to load
                            property bool loadFailed: false
                            source: (modelData.image && !loadFailed) ? modelData.image : "qrc:/res/host-default.png"
                            onStatusChanged: if (status === Image.Error && source != "qrc:/res/host-default.png") loadFailed = true
                            sourceSize: Qt.size(512, 512)
                            fillMode: Image.PreserveAspectFit
                            asynchronous: true
                            cache: true
                        }
                        BrandLabel {
                            Layout.fillWidth: true
                            text: modelData.name
                            font.bold: true
                            elide: Label.ElideRight
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: theme.spaceSmall
                            // gold dot = online, grey = offline
                            Rectangle {
                                Layout.preferredWidth: 10
                                Layout.preferredHeight: 10
                                radius: 5
                                color: modelData.online ? brand.gold : brand.offlineDot
                            }
                            BrandLabel {
                                Layout.fillWidth: true
                                text: modelData.state + (modelData.online || modelData.reason === "" ? "" : " (" + modelData.reason + ")")
                                color: brand.mutedText
                                elide: Label.ElideRight
                            }
                        }
                    }

                    MouseArea {
                        id: tileMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                        cursorShape: tile.canConnect ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: function(mouse) {
                            hostGrid.currentIndex = index
                            hostGrid.forceActiveFocus()
                            if (mouse.button === Qt.RightButton) {
                                tileMenu.popup()
                            }
                            else {
                                tile.activate()
                            }
                        }
                    }

                    Menu {
                        id: tileMenu
                        MenuItem {
                            text: qsTr("Stream settings\u2026")
                            onTriggered: brokerView.openHostSettings(modelData.id)
                        }
                    }

                    // Settings (gear) button, top right of the tile
                    Button {
                        id: gearButton
                        anchors.top: parent.top
                        anchors.right: parent.right
                        anchors.margins: theme.spaceSmall
                        width: 32
                        height: 32
                        text: "\u2699"
                        font.pointSize: 14
                        flat: true
                        focusPolicy: Qt.NoFocus
                        ToolTip.visible: hovered
                        ToolTip.delay: 600
                        ToolTip.text: qsTr("Stream settings")
                        onClicked: brokerView.openHostSettings(modelData.id)
                    }
                }
            }
        }
    }
}
