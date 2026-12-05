import QtQuick 2.9

import BrokerBranding 1.0

// Colours for the remote access screens. Neutral by default (the PLANK client
// theme); an admin policy file or a build-time header can brand them, see
// BrokerBranding. Instantiated where needed (like PlankTheme) so components
// never depend on outer ids.
QtObject {
    id: brand

    property PlankTheme theme: PlankTheme {}

    function pick(configured, fallback) {
        return configured !== "" ? configured : fallback
    }

    readonly property string title: BrokerBranding.title
    readonly property url logo: BrokerBranding.logo
    readonly property url logoSmall: BrokerBranding.logoSmall
    readonly property bool hasLogo: logo.toString() !== ""
    readonly property bool hasLogoSmall: logoSmall.toString() !== ""

    // The accent: primary buttons, frames, the online dot
    readonly property color gold: pick(BrokerBranding.accent, theme.accent)
    readonly property color ground: pick(BrokerBranding.background, theme.canvas)
    readonly property color offWhite: pick(BrokerBranding.text, theme.textPrimary)
    readonly property color mutedText: pick(BrokerBranding.textMuted, theme.textSecondary)
    readonly property color hairline: Qt.rgba(gold.r, gold.g, gold.b, 0.45)
    readonly property color offlineDot: pick(BrokerBranding.offline, theme.textDisabled)
    // "In use by ..." line on a workstation tile: cool, distinct from the accent
    readonly property color inUse: pick(BrokerBranding.inUse, "#8FB4C7")
    readonly property color errorText: pick(BrokerBranding.error, theme.danger)
    readonly property color goldPressed: pick(BrokerBranding.accentPressed, Qt.darker(gold, 1.15))
    readonly property color goldDisabled: pick(BrokerBranding.accentDisabled, Qt.tint(ground, Qt.rgba(gold.r, gold.g, gold.b, 0.2)))
    readonly property color groundTranslucent: Qt.rgba(ground.r, ground.g, ground.b, 0.9)
}
