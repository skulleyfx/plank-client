import QtQuick 2.9

// Brand for the remote access screens. Instantiated where needed (like
// PlankTheme) so components never depend on outer ids. Studio logos are not
// part of the tracked client: an empty logo URL hides the image.
QtObject {
    readonly property string title: qsTr("PLANK Remote")
    readonly property string stackedLogo: ""
    readonly property string markLogo: ""
    readonly property color gold: "#5A9CE6"
    readonly property color ground: "#2D3035"
    readonly property color offWhite: "#F1F3F5"
    readonly property color mutedText: "#B7BDC5"
    readonly property color hairline: Qt.rgba(90 / 255, 156 / 255, 230 / 255, 0.45)
    readonly property color offlineDot: "#7E858E"
    // "In use by ..." line on a workstation tile: cool, distinct from the gold
    readonly property color inUse: "#8FB4C7"
    readonly property color errorText: "#EF5858"
    readonly property color goldPressed: "#4E88C7"
    readonly property color goldDisabled: "#34475D"
}
