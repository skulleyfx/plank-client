import QtQuick 2.9

// Colours for the remote access screens (the PLANK client theme).
// Instantiated where needed (like PlankTheme) so components never depend on
// outer ids.
QtObject {
    readonly property color gold: "#5A9CE6"
    readonly property color ground: "#2D3035"
    readonly property color offWhite: "#F1F3F5"
    readonly property color mutedText: "#B7BDC5"
    readonly property color hairline: Qt.rgba(90 / 255, 156 / 255, 230 / 255, 0.45)
    readonly property color offlineDot: "#7E858E"
    readonly property color inUse: "#8FB4C7"
    readonly property color errorText: "#EF5858"
    readonly property color goldPressed: "#4E88C7"
    readonly property color goldDisabled: "#34475D"
}
