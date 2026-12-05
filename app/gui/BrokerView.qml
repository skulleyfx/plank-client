import QtQuick 2.15
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

import BrokerController 1.0

Item {
    id: brokerView
    objectName: qsTr("Remote access")

    property string statusText: ""
    property bool statusIsError: false

    // Tile size (target cell width in px), kept per broker user by
    // BrokerController. Folder being shown ("" = all workstations).
    readonly property int minTileSize: 120
    readonly property int maxTileSize: 420
    readonly property int defaultTileSize: 200
    readonly property int tileSizeStep: 20
    property int tileSize: defaultTileSize
    property string currentFolderId: ""
    // What the grid shows: the top-level tiles, or the members of the open folder
    // Keeps online / in-use status, pictures and versions current while this
    // screen is showing; also refreshes straight away on coming back to it.
    Timer {
        interval: 30000
        repeat: true
        triggeredOnStart: true
        // Only while PLANK is the active app. The broker treats these as
        // background requests: they keep neither the sign-in nor a lease alive.
        running: brokerView.visible && BrokerController.signedIn &&
                 brokerView.StackView.status === StackView.Active &&
                 Qt.application.state === Qt.ApplicationActive
        // (not mid-drag: a new list rebuilds the tiles under the pointer)
        onTriggered: if (!brokerView.dragActive) BrokerController.refreshHostsQuietly()
    }

    property var viewItems: []

    // Tile being dragged (the ghost follows the mouse in this item's space)
    property bool dragActive: false
    property var dragItem: null
    property int dragSourceIndex: -1
    property int dropIndex: -1
    // "" (nowhere), "move" (reorder), "folder-new", "folder-add", "out" (back button)
    property string dropMode: ""
    property real ghostX: 0
    property real ghostY: 0
    property bool refreshPending: false

    PlankTheme {
        id: theme
    }

    // Remote access brand (remote access screens only; the rest of the app
    // keeps the PLANK theme): accent, ground and text colours, a title and
    // optional logos, all from BrokerBrand (neutral unless configured).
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
        // Branding text comes from client.conf: never interpret it as rich text.
        textFormat: Text.PlainText
        BrokerBrand {
            id: labelBrand
        }
        color: labelBrand.offWhite
    }

    // A workstation's picture; falls back to the default picture when the
    // cached file fails to load.
    component HostPicture: Image {
        property var host: null
        property bool loadFailed: false
        source: (host && host.image && !loadFailed) ? host.image : "qrc:/res/host-default.png"
        onStatusChanged: if (status === Image.Error && source != "qrc:/res/host-default.png") loadFailed = true
        sourceSize: Qt.size(512, 512)
        fillMode: Image.PreserveAspectFit
        asynchronous: true
        cache: true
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

    function applyTileSize(size) {
        var clamped = Math.max(minTileSize, Math.min(maxTileSize, Math.round(size / tileSizeStep) * tileSizeStep))
        if (clamped !== tileSize) {
            tileSize = clamped
            BrokerController.setTileSize(clamped)
        }
    }

    function stepTileSize(direction) {
        applyTileSize(tileSize + direction * tileSizeStep)
    }

    function loadTileSize() {
        tileSize = Math.max(minTileSize, Math.min(maxTileSize, BrokerController.tileSize()))
    }

    function findFolder(folderId) {
        var list = BrokerController.layoutItems
        for (var i = 0; i < list.length; ++i) {
            if (list[i].kind === "folder" && list[i].id === folderId) {
                return list[i]
            }
        }
        return null
    }

    function buildView() {
        var list = BrokerController.layoutItems
        if (currentFolderId === "") {
            return list
        }
        var folder = findFolder(currentFolderId)
        if (!folder) {
            return list
        }
        var members = []
        for (var i = 0; i < folder.members.length; ++i) {
            members.push({ kind: "host", id: folder.members[i].id, name: folder.members[i].name, host: folder.members[i] })
        }
        return members
    }

    // Rebuilds the grid model, keeping the current tile selected. Held back
    // while a tile is being dragged so the drag is not torn down.
    function refreshView(keepCurrent) {
        if (dragActive) {
            refreshPending = true
            return
        }
        refreshPending = false
        var keepId = (keepCurrent && hostGrid.currentItem) ? hostGrid.currentItem.itemId : ""
        viewItems = buildView()
        if (keepId !== "") {
            Qt.callLater(function() {
                for (var i = 0; i < viewItems.length; ++i) {
                    if (viewItems[i].id === keepId) {
                        hostGrid.currentIndex = i
                        return
                    }
                }
            })
        }
    }

    function openFolder(folderId) {
        currentFolderId = folderId
        refreshView(false)
        Qt.callLater(function() { hostGrid.currentIndex = 0 })
    }

    function goBack() {
        if (currentFolderId !== "") {
            currentFolderId = ""
            refreshView(false)
        }
    }

    function selectItem(itemId) {
        Qt.callLater(function() {
            for (var i = 0; i < viewItems.length; ++i) {
                if (viewItems[i].id === itemId) {
                    hostGrid.currentIndex = i
                    return
                }
            }
        })
    }

    // User names connected to a workstation, without "@domain" or "DOMAIN\".
    function userNames(host) {
        var out = []
        var list = (host && host.connectedUsers) ? host.connectedUsers : []
        for (var i = 0; i < list.length; ++i) {
            var name = String(list[i])
            var at = name.indexOf("@")
            if (at > 0) {
                name = name.substring(0, at)
            }
            var slash = name.lastIndexOf("\\")
            if (slash >= 0) {
                name = name.substring(slash + 1)
            }
            if (name !== "" && out.indexOf(name) < 0) {
                out.push(name)
            }
        }
        return out
    }

    // The short "In use" line of a tile; empty when nobody is known to be on it.
    function inUseText(host) {
        var names = userNames(host)
        if (names.length > 2) {
            return qsTr("In use: %1 +%2").arg(names.slice(0, 2).join(", ")).arg(names.length - 2)
        }
        if (names.length > 0) {
            return qsTr("In use: %1").arg(names.join(", "))
        }
        return (host && host.busy === true) ? qsTr("In use") : ""
    }

    function inUseTooltip(host) {
        var names = userNames(host)
        return names.length > 0 ? qsTr("In use: %1").arg(names.join(", ")) : ""
    }

    function askFolderName(folderId) {
        var folder = findFolder(folderId)
        renameDialog.folderId = folderId
        renameField.text = folder ? folder.name : ""
        renameDialog.open()
    }

    // --- Dragging tiles. The ghost lives in this item so it can leave the
    // grid; drop targets are found by hit-testing, not DropArea.
    function beginDrag(item, sourceIndex) {
        dragItem = item
        dragSourceIndex = sourceIndex
        dropIndex = -1
        dropMode = ""
        dragActive = true
        // So Escape reaches the grid's key handler while dragging
        hostGrid.forceActiveFocus()
    }

    // Drop semantics: index is the tile the item is inserted BEFORE (the gold
    // marker sits on that tile's left edge); viewItems.length means "at the end".
    function hitTest(x, y) {
        if (!dragActive || dragItem === null) {
            return { index: -1, mode: "" }
        }
        if (currentFolderId !== "" && backButton.visible) {
            var bp = backButton.mapFromItem(brokerView, x, y)
            if (bp.x >= 0 && bp.y >= 0 && bp.x <= backButton.width && bp.y <= backButton.height) {
                return { index: -1, mode: dragItem.kind === "host" ? "out" : "" }
            }
        }
        var gp = hostGrid.mapFromItem(brokerView, x, y)
        if (gp.x < 0 || gp.y < 0 || gp.x > hostGrid.width || gp.y > hostGrid.height || viewItems.length === 0) {
            return { index: -1, mode: "" }
        }
        var cx = gp.x + hostGrid.contentX
        var cy = gp.y + hostGrid.contentY
        var idx = hostGrid.indexAt(cx, cy)
        if (idx < 0) {
            // empty space after the last tile: move to the end
            return { index: viewItems.length, mode: dragSourceIndex === viewItems.length - 1 ? "" : "move" }
        }
        if (idx === dragSourceIndex) {
            return { index: idx, mode: "" }
        }
        var rx = (cx - Math.floor(cx / hostGrid.cellWidth) * hostGrid.cellWidth) / hostGrid.cellWidth
        var ry = (cy - Math.floor(cy / hostGrid.cellHeight) * hostGrid.cellHeight) / hostGrid.cellHeight
        var centre = rx > 0.25 && rx < 0.75 && ry > 0.15 && ry < 0.75
        var target = viewItems[idx]
        if (centre && currentFolderId === "" && dragItem.kind === "host") {
            return { index: idx, mode: target.kind === "folder" ? "folder-add" : "folder-new" }
        }
        return { index: idx, mode: "move" }
    }

    function updateDrag(x, y) {
        if (!dragActive || dragItem === null) {
            return
        }
        ghostX = x
        ghostY = y
        var hit = hitTest(x, y)
        dropIndex = hit.index
        dropMode = hit.mode
    }

    function cancelDrag() {
        dragActive = false
        dropIndex = -1
        dropMode = ""
        dragItem = null
        if (refreshPending) {
            // Not inside the dragged delegate's own handler or destruction
            Qt.callLater(refreshView, true)
        }
    }

    function endDrag() {
        if (!dragActive) {
            return
        }
        var mode = dropMode
        var item = dragItem
        var target = (dropIndex >= 0 && dropIndex < viewItems.length) ? viewItems[dropIndex] : null
        var index = dropIndex
        var container = currentFolderId
        cancelDrag()
        // Applied after this event so the delegates are not rebuilt inside
        // their own mouse handler.
        Qt.callLater(function() {
            if (mode === "out") {
                BrokerController.moveOutOfFolder(item.id)
            }
            else if (mode === "folder-new" && target) {
                var folderId = BrokerController.createFolder(item.id, target.id)
                if (folderId !== "") {
                    selectItem(folderId)
                    askFolderName(folderId)
                }
            }
            else if (mode === "folder-add" && target) {
                BrokerController.addToFolder(item.id, target.id)
            }
            else if (mode === "move") {
                BrokerController.moveItem(container, item.id, item.kind === "folder", index)
                selectItem(item.id)
            }
        })
    }

    Connections {
        target: BrokerController
        function onLayoutChanged() {
            // A dissolved or removed folder takes the view back to the top
            if (brokerView.currentFolderId !== "" && !brokerView.findFolder(brokerView.currentFolderId)) {
                brokerView.currentFolderId = ""
                brokerView.refreshView(false)
            }
            else {
                brokerView.refreshView(true)
            }
        }
    }

    Component.onCompleted: {
        if (BrokerController.signedIn) {
            loadTileSize()
        }
        refreshView(false)
    }

    NavigableDialog {
        id: renameDialog
        property string folderId: ""
        title: qsTr("Folder name")
        width: Math.min(420, parent.width - 40)
        modal: true
        dim: false
        closePolicy: Popup.CloseOnEscape
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: Qt.callLater(function() {
            renameField.forceActiveFocus()
            renameField.selectAll()
        })
        onAccepted: BrokerController.renameFolder(folderId, renameField.text)
        onClosed: hostGrid.forceActiveFocus()

        PlankTextField {
            id: renameField
            width: parent.width
            maximumLength: 64
            Keys.onReturnPressed: renameDialog.accept()
            Keys.onEnterPressed: renameDialog.accept()
        }
    }

    // Follows the mouse while a tile is dragged
    Rectangle {
        id: dragGhost
        visible: brokerView.dragActive && brokerView.dragItem !== null
        z: 100
        width: 110
        height: 130
        x: brokerView.ghostX - width / 2
        y: brokerView.ghostY - height / 2
        color: brand.groundTranslucent
        border.width: 2
        border.color: brand.gold
        opacity: 0.9

        HostPicture {
            id: ghostPicture
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.margins: 6
            height: width
            host: !brokerView.dragItem ? null :
                  brokerView.dragItem.kind === "host" ? brokerView.dragItem.host :
                  (brokerView.dragItem.members.length > 0 ? brokerView.dragItem.members[0] : null)
        }
        BrandLabel {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.margins: 6
            text: brokerView.dragItem ? brokerView.dragItem.name : ""
            elide: Label.ElideRight
            horizontalAlignment: Text.AlignHCenter
        }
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

        function onStatusNote(message) {
            showStatus(message, false)
        }

        function onSignedInChanged() {
            if (BrokerController.signedIn) {
                passwordField.clear()
                showStatus("", false)
                brokerView.loadTileSize()
            }
            else {
                brokerView.currentFolderId = ""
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
                    visible: brand.hasLogo
                    source: brand.logo
                    sourceSize.width: 256
                    sourceSize.height: 256
                    Layout.preferredWidth: 180
                    Layout.preferredHeight: 180
                    fillMode: Image.PreserveAspectFit
                    smooth: true
                }
                BrandLabel {
                    Layout.alignment: Qt.AlignHCenter
                    text: brand.title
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
                visible: brand.hasLogoSmall
                source: brand.logoSmall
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
                    text: brand.title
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
            // Tile size (also Shift/Ctrl + Plus/Minus, Ctrl+0, Ctrl+wheel)
            RowLayout {
                spacing: 0
                Button {
                    text: "\u2212"
                    flat: true
                    focusPolicy: Qt.NoFocus
                    Layout.preferredWidth: 32
                    enabled: brokerView.tileSize > brokerView.minTileSize
                    ToolTip.visible: hovered
                    ToolTip.delay: 600
                    ToolTip.text: qsTr("Smaller tiles (Shift+Minus)")
                    onClicked: brokerView.stepTileSize(-1)
                }
                Slider {
                    Layout.preferredWidth: 110
                    from: brokerView.minTileSize
                    to: brokerView.maxTileSize
                    stepSize: brokerView.tileSizeStep
                    snapMode: Slider.SnapAlways
                    value: brokerView.tileSize
                    focusPolicy: Qt.NoFocus
                    onMoved: brokerView.applyTileSize(value)
                }
                Button {
                    text: "+"
                    flat: true
                    focusPolicy: Qt.NoFocus
                    Layout.preferredWidth: 32
                    enabled: brokerView.tileSize < brokerView.maxTileSize
                    ToolTip.visible: hovered
                    ToolTip.delay: 600
                    ToolTip.text: qsTr("Larger tiles (Shift+Plus)")
                    onClicked: brokerView.stepTileSize(1)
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

        // Inside a folder: back button (also a drop target to take a tile out)
        RowLayout {
            Layout.fillWidth: true
            visible: brokerView.currentFolderId !== ""
            spacing: theme.spaceMedium

            BrandButton {
                id: backButton
                primary: false
                focusPolicy: Qt.NoFocus
                text: qsTr("\u2039 All workstations")
                onClicked: {
                    brokerView.goBack()
                    hostGrid.forceActiveFocus()
                }
                background: Rectangle {
                    radius: 2
                    color: brokerView.dropMode === "out" ? Qt.rgba(brand.gold.r, brand.gold.g, brand.gold.b, 0.3) : "transparent"
                    border.width: 1
                    border.color: brand.gold
                }
            }
            BrandLabel {
                Layout.fillWidth: true
                text: brokerView.findFolder(brokerView.currentFolderId) ? brokerView.findFolder(brokerView.currentFolderId).name : ""
                font.bold: true
                elide: Label.ElideRight
            }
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

            readonly property real targetCellWidth: brokerView.tileSize
            readonly property int columns: Math.max(1, Math.floor(width / targetCellWidth))
            // Reflows with the window: the whole width is shared between the columns
            cellWidth: Math.floor(width / columns)
            // The specs line wraps on narrow tiles: reserve the lines the
            // longest label needs at this width so every tile stays the same
            // height (labels are about 45 characters, ~300 px on one line).
            readonly property int specsLines: cellWidth < 200 ? 3 : (cellWidth < 300 ? 2 : 1)
            // picture is square and fills the tile width; below it the name,
            // the specs (1-3 lines of 18 px), the "in use" line, the status and
            // the version line (18 px)
            cellHeight: cellWidth + 124 + specsLines * 18

            model: BrokerController.signedIn ? brokerView.viewItems : []

            function connectCurrent() {
                if (currentItem) {
                    currentItem.activate()
                }
            }
            Keys.onReturnPressed: connectCurrent()
            Keys.onEnterPressed: connectCurrent()
            Keys.onSpacePressed: connectCurrent()

            // Tile size: Shift or Ctrl with Plus/Equal (+) and Minus/Underscore (-),
            // main keyboard or keypad; Ctrl+0 resets. Backspace/Escape leave a
            // folder (Escape also cancels a drag); F2 renames the current folder.
            Keys.onPressed: function(event) {
                var ctrl = (event.modifiers & Qt.ControlModifier) !== 0
                var shift = (event.modifiers & Qt.ShiftModifier) !== 0
                if (ctrl || shift) {
                    if (event.key === Qt.Key_Plus || event.key === Qt.Key_Equal) {
                        brokerView.stepTileSize(1)
                        event.accepted = true
                    }
                    else if (event.key === Qt.Key_Minus || event.key === Qt.Key_Underscore) {
                        brokerView.stepTileSize(-1)
                        event.accepted = true
                    }
                    else if (ctrl && event.key === Qt.Key_0) {
                        brokerView.applyTileSize(brokerView.defaultTileSize)
                        event.accepted = true
                    }
                    return
                }
                if (event.key === Qt.Key_Escape && brokerView.dragActive) {
                    brokerView.cancelDrag()
                    event.accepted = true
                }
                else if ((event.key === Qt.Key_Backspace || event.key === Qt.Key_Escape) && brokerView.currentFolderId !== "") {
                    brokerView.goBack()
                    event.accepted = true
                }
                else if (event.key === Qt.Key_F2 && currentItem && currentItem.isFolder) {
                    brokerView.askFolderName(currentItem.itemId)
                    event.accepted = true
                }
            }

            // Ctrl + mouse wheel zooms; a plain wheel still scrolls
            // (parent is the grid itself, not its contentItem, so it also
            // works over empty space below the tiles)
            WheelHandler {
                parent: hostGrid
                property real accumulated: 0
                acceptedModifiers: Qt.ControlModifier
                onWheel: function(event) {
                    accumulated += event.angleDelta.y
                    while (accumulated >= 120) {
                        accumulated -= 120
                        brokerView.stepTileSize(1)
                    }
                    while (accumulated <= -120) {
                        accumulated += 120
                        brokerView.stepTileSize(-1)
                    }
                }
            }

            delegate: Item {
                id: tile
                width: hostGrid.cellWidth
                height: hostGrid.cellHeight

                readonly property bool isFolder: modelData.kind === "folder"
                readonly property string itemId: modelData.id
                readonly property var hostData: isFolder ? null : modelData.host
                readonly property var members: isFolder ? modelData.members : []
                readonly property bool canConnect: isFolder || (hostData.online && hostData.connectable && !BrokerController.busy)
                readonly property bool isCurrent: GridView.isCurrentItem && hostGrid.activeFocus
                readonly property string inUseLine: isFolder
                    ? (modelData.inUseCount > 0 ? qsTr("%1 in use").arg(modelData.inUseCount) : "")
                    : brokerView.inUseText(hostData)
                readonly property string specsLine: (!isFolder && hostData && hostData.specs) ? String(hostData.specs) : ""
                readonly property string tipText: {
                    if (isFolder) {
                        return ""
                    }
                    // The specs are on the tile itself (wrapped); no pop-up for them.
                    var parts = []
                    var use = brokerView.inUseTooltip(hostData)
                    if (use !== "") {
                        parts.push(use)
                    }
                    return parts.join("\n")
                }
                readonly property bool isSource: brokerView.dragActive && brokerView.dragSourceIndex === index
                readonly property bool isDropTarget: brokerView.dragActive && brokerView.dropIndex === index &&
                                                     (brokerView.dropMode === "folder-new" || brokerView.dropMode === "folder-add")
                readonly property bool isDropBefore: brokerView.dragActive && brokerView.dropIndex === index &&
                                                     brokerView.dropMode === "move"

                function activate() {
                    if (isFolder) {
                        brokerView.openFolder(modelData.id)
                    }
                    else if (canConnect) {
                        BrokerController.connectHost(modelData.id)
                    }
                }

                Component.onDestruction: {
                    if (tileMouse.dragging) {
                        brokerView.cancelDrag()
                    }
                }

                Rectangle {
                    anchors.fill: parent
                    anchors.margins: theme.spaceSmall
                    color: tile.isDropTarget ? Qt.rgba(brand.gold.r, brand.gold.g, brand.gold.b, 0.25) :
                           tileMouse.containsMouse && tile.canConnect ? Qt.rgba(1, 1, 1, 0.05) : "transparent"
                    border.width: (tile.isCurrent || tile.isDropTarget) ? 2 : 1
                    border.color: (tile.isCurrent || tile.isDropTarget) ? brand.gold : brand.hairline
                    opacity: tile.isSource ? 0.35 : (tile.canConnect ? 1 : 0.6)

                    // Insertion marker for a reorder drop
                    Rectangle {
                        visible: tile.isDropBefore
                        anchors.left: parent.left
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        width: 4
                        color: brand.gold
                    }

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: theme.spaceMedium
                        spacing: theme.spaceSmall

                        // Workstation picture, or a 2x2 mosaic of a folder's members
                        Item {
                            Layout.fillWidth: true
                            Layout.preferredHeight: width

                            HostPicture {
                                anchors.fill: parent
                                visible: !tile.isFolder
                                host: tile.hostData
                            }
                            Rectangle {
                                anchors.fill: parent
                                visible: tile.isFolder
                                color: Qt.rgba(1, 1, 1, 0.04)
                                border.width: 1
                                border.color: brand.hairline

                                Grid {
                                    anchors.fill: parent
                                    anchors.margins: 4
                                    columns: 2
                                    spacing: 4
                                    Repeater {
                                        model: Math.min(4, tile.members.length)
                                        HostPicture {
                                            width: (parent.width - 4) / 2
                                            height: width
                                            host: tile.members[index]
                                        }
                                    }
                                }
                            }
                        }
                        BrandLabel {
                            Layout.fillWidth: true
                            text: modelData.name
                            font.bold: true
                            elide: Label.ElideRight
                        }
                        // Hardware label (workstations only); the line is reserved
                        // even when empty so tile heights stay the same
                        BrandLabel {
                            Layout.fillWidth: true
                            Layout.preferredHeight: hostGrid.specsLines * 18
                            visible: !tile.isFolder
                            text: tile.specsLine !== "" ? tile.specsLine : "\u00A0"
                            color: brand.mutedText
                            verticalAlignment: Text.AlignTop
                            wrapMode: Text.WordWrap
                            elide: Label.ElideRight
                            maximumLineCount: hostGrid.specsLines
                        }
                        // Who is on the workstation; fixed height so tiles stay aligned
                        BrandLabel {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 18
                            text: tile.inUseLine
                            color: brand.inUse
                            font.pointSize: 9
                            elide: Label.ElideRight
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: theme.spaceSmall
                            // gold dot = online, grey = offline (workstations only)
                            Rectangle {
                                visible: !tile.isFolder
                                Layout.preferredWidth: 10
                                Layout.preferredHeight: 10
                                radius: 5
                                color: (tile.hostData && tile.hostData.online) ? brand.gold : brand.offlineDot
                            }
                            BrandLabel {
                                Layout.fillWidth: true
                                text: tile.isFolder ? qsTr("%1 workstations").arg(modelData.memberCount)
                                    : tile.hostData.state + (tile.hostData.online || tile.hostData.reason === "" ? "" : " (" + tile.hostData.reason + ")")
                                color: brand.mutedText
                                elide: Label.ElideRight
                            }
                        }
                        // Installed PLANK version (from the broker), its own line under
                        // the status; fixed height so tiles stay aligned
                        BrandLabel {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 18
                            text: (!tile.isFolder && tile.hostData && tile.hostData.online &&
                                   tile.hostData.plankVersion) ? String(tile.hostData.plankVersion) : "\u00A0"
                            color: brand.mutedText
                            font.pointSize: 9
                            elide: Label.ElideRight
                        }
                    }

                    MouseArea {
                        id: tileMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                        cursorShape: tile.canConnect ? Qt.PointingHandCursor : Qt.ArrowCursor

                        // A press that travels this far becomes a drag and no
                        // longer counts as a click.
                        // (the grid must not steal the press and scroll instead)
                        preventStealing: true
                        property bool dragging: false
                        property bool moved: false
                        property bool dragCancelled: false
                        property real pressX: 0
                        property real pressY: 0

                        ToolTip.visible: containsMouse && !dragging && !brokerView.dragActive && !tile.isFolder &&
                                         tile.tipText !== ""
                        ToolTip.delay: 500
                        ToolTip.text: tile.tipText

                        onPressed: function(mouse) {
                            moved = false
                            dragging = false
                            dragCancelled = false
                            pressX = mouse.x
                            pressY = mouse.y
                        }
                        onPositionChanged: function(mouse) {
                            if (!pressed || (pressedButtons & Qt.LeftButton) === 0 || dragCancelled) {
                                return
                            }
                            if (!dragging) {
                                if (Math.abs(mouse.x - pressX) + Math.abs(mouse.y - pressY) < 12) {
                                    return
                                }
                                dragging = true
                                moved = true
                                hostGrid.currentIndex = index
                                brokerView.beginDrag(modelData, index)
                            }
                            var p = tileMouse.mapToItem(brokerView, mouse.x, mouse.y)
                            brokerView.updateDrag(p.x, p.y)
                        }
                        onReleased: {
                            if (dragging) {
                                dragging = false
                                brokerView.endDrag()
                            }
                        }
                        onCanceled: {
                            if (dragging) {
                                dragging = false
                                brokerView.cancelDrag()
                            }
                        }
                        onClicked: function(mouse) {
                            if (moved) {
                                moved = false
                                return
                            }
                            hostGrid.currentIndex = index
                            hostGrid.forceActiveFocus()
                            if (mouse.button === Qt.RightButton) {
                                if (tile.isFolder) {
                                    folderMenu.popup()
                                }
                                else {
                                    tileMenu.popup()
                                }
                            }
                            else {
                                tile.activate()
                            }
                        }
                    }

                    // Escape cancels a drag from the keyboard: the press is still
                    // held, so the mouse must not start a new drag or finish this one.
                    Connections {
                        target: brokerView
                        function onDragActiveChanged() {
                            if (!brokerView.dragActive && tileMouse.dragging) {
                                tileMouse.dragging = false
                                tileMouse.dragCancelled = true
                            }
                        }
                    }

                    Menu {
                        id: tileMenu
                        MenuItem {
                            text: qsTr("Stream settings…")
                            onTriggered: brokerView.openHostSettings(modelData.id)
                        }
                        MenuItem {
                            text: qsTr("Move out of folder")
                            visible: brokerView.currentFolderId !== ""
                            height: visible ? implicitHeight : 0
                            onTriggered: {
                                var id = modelData.id
                                Qt.callLater(function() { BrokerController.moveOutOfFolder(id) })
                            }
                        }
                    }

                    Menu {
                        id: folderMenu
                        MenuItem {
                            text: qsTr("Open")
                            onTriggered: tile.activate()
                        }
                        MenuItem {
                            text: qsTr("Rename folder…")
                            onTriggered: brokerView.askFolderName(modelData.id)
                        }
                        MenuItem {
                            text: qsTr("Remove folder")
                            onTriggered: {
                                var id = modelData.id
                                Qt.callLater(function() { BrokerController.removeFolder(id) })
                            }
                        }
                    }

                    // Settings (gear) button, top right of a workstation tile
                    Button {
                        id: gearButton
                        visible: !tile.isFolder
                        anchors.top: parent.top
                        anchors.right: parent.right
                        anchors.margins: theme.spaceSmall
                        width: 32
                        height: 32
                        text: "⚙"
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
