#include "brokerbranding.h"

#include "settings/plankclientpolicy.h"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

// Optional build-time branding, injected at packaging time (never committed):
// a header that may define any of PLANK_BRAND_TITLE, PLANK_BRAND_ACCENT,
// PLANK_BRAND_ACCENT_PRESSED, PLANK_BRAND_ACCENT_DISABLED,
// PLANK_BRAND_BACKGROUND, PLANK_BRAND_TEXT, PLANK_BRAND_TEXT_MUTED,
// PLANK_BRAND_OFFLINE, PLANK_BRAND_IN_USE and PLANK_BRAND_ERROR as string
// literals. A logo is bundled by placing PNG files at
// app/res/branding/brand-logo.png (and brand-logo-small.png (both needed)).
#if defined(__has_include)
#  if __has_include("studio_branding.h")
#    include "studio_branding.h"
#  endif
#endif

#ifndef PLANK_BRAND_TITLE
#  define PLANK_BRAND_TITLE ""
#endif
#ifndef PLANK_BRAND_ACCENT
#  define PLANK_BRAND_ACCENT ""
#endif
#ifndef PLANK_BRAND_ACCENT_PRESSED
#  define PLANK_BRAND_ACCENT_PRESSED ""
#endif
#ifndef PLANK_BRAND_ACCENT_DISABLED
#  define PLANK_BRAND_ACCENT_DISABLED ""
#endif
#ifndef PLANK_BRAND_BACKGROUND
#  define PLANK_BRAND_BACKGROUND ""
#endif
#ifndef PLANK_BRAND_TEXT
#  define PLANK_BRAND_TEXT ""
#endif
#ifndef PLANK_BRAND_TEXT_MUTED
#  define PLANK_BRAND_TEXT_MUTED ""
#endif
#ifndef PLANK_BRAND_OFFLINE
#  define PLANK_BRAND_OFFLINE ""
#endif
#ifndef PLANK_BRAND_IN_USE
#  define PLANK_BRAND_IN_USE ""
#endif
#ifndef PLANK_BRAND_ERROR
#  define PLANK_BRAND_ERROR ""
#endif

namespace {
const char* const kBundledLogo = ":/res/branding/brand-logo.png";
const char* const kBundledLogoSmall = ":/res/branding/brand-logo-small.png";
}

QString BrokerBranding::defaultTitle()
{
    return QStringLiteral("PLANK Remote access");
}

QString BrokerBranding::normalizeColor(const QString& value)
{
    static const QRegularExpression re(QStringLiteral("^#[0-9a-fA-F]{6}$"));
    const QString v = value.trimmed();
    return re.match(v).hasMatch() ? v.toLower() : QString();
}

QUrl BrokerBranding::logoUrl(const QString& value)
{
    const QString v = value.trimmed();
    if (v.isEmpty()) {
        return QUrl();
    }
    if (v.startsWith(QStringLiteral(":/"))) {
        return QFile::exists(v) ? QUrl(QStringLiteral("qrc") + v) : QUrl();
    }
    // Only a local image file: never a network or UNC path (\\host\share or
    // //host/share could make the client reach out to another host), never a
    // relative path, and only .png or .svg. On Linux and macOS the path must
    // be absolute.
    if (v.startsWith(QStringLiteral("\\\\")) || v.startsWith(QStringLiteral("//")) ||
            v.startsWith(QStringLiteral("\\/")) || v.startsWith(QStringLiteral("/\\")) || v.contains(QStringLiteral("://"))) {
        return QUrl();
    }
    const QFileInfo info(v);
    const QString suffix = info.suffix().toLower();
    if (info.isRelative() || (suffix != QStringLiteral("png") && suffix != QStringLiteral("svg"))) {
        return QUrl();
    }
#ifdef Q_OS_WIN
    // Require a drive-letter path such as C:/ or C:\ on Windows.
    if (v.size() < 3 || !v.at(0).isLetter() || v.at(1) != QLatin1Char(':') ||
            (v.at(2) != QLatin1Char('/') && v.at(2) != QLatin1Char('\\'))) {
        return QUrl();
    }
#endif
    return info.exists() && info.isFile() ? QUrl::fromLocalFile(info.absoluteFilePath()) : QUrl();
}

BrokerBranding::BrokerBranding(const QString& policyPath, QObject* parent)
    : QObject(parent)
{
    // /etc/plank/client.conf on Linux and macOS, unless a path is given (tests).
    const PlankClientPolicy policy(policyPath.isEmpty() ? PlankClientPolicy::defaultBrokerConfigPath() : policyPath);
    auto pick = [&](const char* key, const char* builtIn) {
        const QString fromPolicy = policy.brandingValue(QString::fromLatin1(key));
        return fromPolicy.isEmpty() ? QString::fromUtf8(builtIn) : fromPolicy;
    };

    m_Title = pick("title", PLANK_BRAND_TITLE).trimmed();
    if (m_Title.isEmpty()) {
        m_Title = defaultTitle();
    }

    m_Logo = logoUrl(policy.brandingValue(QStringLiteral("logo")));
    if (m_Logo.isEmpty()) {
        m_Logo = logoUrl(QString::fromLatin1(kBundledLogo));
    }
    m_LogoSmall = logoUrl(policy.brandingValue(QStringLiteral("logo_small")));
    if (m_LogoSmall.isEmpty() && policy.brandingValue(QStringLiteral("logo")).isEmpty()) {
        m_LogoSmall = logoUrl(QString::fromLatin1(kBundledLogoSmall));
    }

    m_Colors[Accent] = normalizeColor(pick("accent", PLANK_BRAND_ACCENT));
    m_Colors[AccentPressed] = normalizeColor(pick("accent_pressed", PLANK_BRAND_ACCENT_PRESSED));
    m_Colors[AccentDisabled] = normalizeColor(pick("accent_disabled", PLANK_BRAND_ACCENT_DISABLED));
    m_Colors[Background] = normalizeColor(pick("background", PLANK_BRAND_BACKGROUND));
    m_Colors[Text] = normalizeColor(pick("text", PLANK_BRAND_TEXT));
    m_Colors[TextMuted] = normalizeColor(pick("text_muted", PLANK_BRAND_TEXT_MUTED));
    m_Colors[Offline] = normalizeColor(pick("offline", PLANK_BRAND_OFFLINE));
    m_Colors[InUse] = normalizeColor(pick("in_use", PLANK_BRAND_IN_USE));
    m_Colors[Error] = normalizeColor(pick("error", PLANK_BRAND_ERROR));
}
