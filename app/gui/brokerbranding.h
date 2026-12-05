#pragma once

#include <QObject>
#include <QString>
#include <QUrl>

// Look of the Remote access screens. Everything is optional; an empty value
// means "use the PLANK client theme" (see BrokerBrand.qml). Sources, in order:
//   1. the [branding] section of client.conf (admin policy file),
//   2. a build-time header, app/gui/studio_branding.h (never committed), and
//      an optional logo file at app/res/branding/brand-logo.png,
//   3. nothing (neutral defaults).
// Keys: title, logo, logo_small, accent, accent_pressed, accent_disabled,
// background, text, text_muted, offline, in_use, error. Logos are file paths;
// colours are #RRGGBB.
class BrokerBranding : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString title READ title CONSTANT)
    Q_PROPERTY(QUrl logo READ logo CONSTANT)
    Q_PROPERTY(QUrl logoSmall READ logoSmall CONSTANT)
    Q_PROPERTY(QString accent READ accent CONSTANT)
    Q_PROPERTY(QString accentPressed READ accentPressed CONSTANT)
    Q_PROPERTY(QString accentDisabled READ accentDisabled CONSTANT)
    Q_PROPERTY(QString background READ background CONSTANT)
    Q_PROPERTY(QString text READ text CONSTANT)
    Q_PROPERTY(QString textMuted READ textMuted CONSTANT)
    Q_PROPERTY(QString offline READ offline CONSTANT)
    Q_PROPERTY(QString inUse READ inUse CONSTANT)
    Q_PROPERTY(QString error READ error CONSTANT)

public:
    explicit BrokerBranding(const QString& policyPath = QString(), QObject* parent = nullptr);

    static QString defaultTitle();

    QString title() const { return m_Title; }
    QUrl logo() const { return m_Logo; }
    QUrl logoSmall() const { return m_LogoSmall.isEmpty() ? m_Logo : m_LogoSmall; }
    QString accent() const { return m_Colors[Accent]; }
    QString accentPressed() const { return m_Colors[AccentPressed]; }
    QString accentDisabled() const { return m_Colors[AccentDisabled]; }
    QString background() const { return m_Colors[Background]; }
    QString text() const { return m_Colors[Text]; }
    QString textMuted() const { return m_Colors[TextMuted]; }
    QString offline() const { return m_Colors[Offline]; }
    QString inUse() const { return m_Colors[InUse]; }
    QString error() const { return m_Colors[Error]; }

    // "#RRGGBB" (any case) -> normalised lower-case; empty if not valid.
    static QString normalizeColor(const QString& value);
    // A logo setting: an existing local file or a qrc path -> URL; else empty.
    static QUrl logoUrl(const QString& value);

private:
    enum Color { Accent, AccentPressed, AccentDisabled, Background, Text, TextMuted,
                 Offline, InUse, Error, ColorCount };

    QString m_Title;
    QUrl m_Logo;
    QUrl m_LogoSmall;
    QString m_Colors[ColorCount];
};
