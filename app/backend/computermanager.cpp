#include "computermanager.h"
#include "clientdisplays.h"
#include "nvhttp.h"
#include "plankautopick.h"
#include "settings/plankclientpolicy.h"

#include <Limelight.h>
#include <QDateTime>
#include <QHostAddress>
#include <QSettings>
#include <QSize>
#include <QUrl>
#include <QtEndian>

#include <QThread>
#include <QThreadPool>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QScreen>
#ifdef Q_OS_DARWIN
#include "streaming/macdisplays.h"
#include "streaming/macdisplaygeometry.h"
#include <ApplicationServices/ApplicationServices.h>
#endif

#include <utility>
#include <atomic>
#include <limits>

#define SER_HOSTS "hosts"
#define SER_HOSTS_BACKUP "hostsbackup"

namespace {
bool parseManualAddress(const QString& address, NvAddress& manualAddress)
{
    // Accept an unbracketed IPv6 literal through the same bookmark path, so
    // it also retains the requested settings and independent bookmark ID.
    if (QHostAddress(address.trimmed()).protocol() == QAbstractSocket::IPv6Protocol) {
        manualAddress = NvAddress(address.trimmed(), PlankClientPolicy().networkPort());
        return true;
    }
    const QUrl url = QUrl::fromUserInput("plank://" + address.trimmed());
    if (!url.isValid() || url.host().isEmpty() || url.scheme() != "plank") {
        return false;
    }

    const PlankClientPolicy policy;
    manualAddress = NvAddress(url.host(), url.port(policy.networkPort()));
    return true;
}

QString hostLayoutFromChoice(int choice)
{
    switch (choice) {
    case 0: return QString::fromLatin1(NvOutputTopology::MatchClientHostLayout);
    case 1: return QString::fromLatin1(NvOutputTopology::PhysicalHostLayout);
    case 2: return QString::fromLatin1(NvOutputTopology::SingleHostLayout);
    case 3: return QString::fromLatin1(NvOutputTopology::DualHorizontalHostLayout);
    default: return QString();
    }
}

QString virtualModeFromChoice(int choice)
{
    return NvOutputTopology::qualifiedVirtualModes().value(choice);
}

QString scalingFromChoice(int choice)
{
    switch (choice) {
    case 0: return QString::fromLatin1(NvOutputTopology::NativeScalingMode);
    case 1: return QString::fromLatin1(NvOutputTopology::ScaledSpanMode);
    default: return QString();
    }
}

bool virtualModesValidForProfile(const QString& hostLayout,
                                 const QString& virtualMode1,
                                 const QString& virtualMode2,
                                 int videoProfile)
{
    if (hostLayout == NvOutputTopology::SingleHostLayout ||
            hostLayout == NvOutputTopology::DualHorizontalHostLayout) {
        if (!StreamingPreferences::isPlankVirtualModeValidForProfile(
                    virtualMode1, videoProfile)) {
            return false;
        }
    }

    return hostLayout != NvOutputTopology::DualHorizontalHostLayout ||
            StreamingPreferences::isPlankVirtualModeValidForProfile(
                virtualMode2, videoProfile);
}

bool parseProfileBitrates(const QVariantList& values,
                          bool allowDefaultValues,
                          QVector<int>& profileBitratesKbps)
{
    if (values.isEmpty() && allowDefaultValues) {
        profileBitratesKbps =
                StreamingPreferences::plankDefaultProfileBitrates();
        return true;
    }
    return StreamingPreferences::plankProfileBitratesFromVariantList(
                values, profileBitratesKbps);
}

// ---- Remote access: Auto, inheritance and per-workstation settings ----
//
// Mapped onto this Client line's model: a bookmark holds one capture source
// and one encoding profile (plankprofiles.h catalog), plus layout, virtual
// modes, scaling, client displays and per-profile bitrates. Auto ranks the
// catalog by host platform (NvOutputTopology::hostPlatform: Linux, macOS or
// Windows, the last told apart by its advertised capture sources) and lets
// the host refuse (HTTP 400) to move on to the next combination.

// Host ids are case-insensitive as settings keys.
QString brokerEncoded(const QString& hostId)
{
    return QString::fromLatin1(QUrl::toPercentEncoding(hostId.toLower()));
}

// Primary-screen size, refreshed on the UI thread (QGuiApplication must not
// be asked from the session thread).
std::atomic<int> g_screenWidth{2560};
std::atomic<int> g_screenHeight{1440};

void refreshScreenPixels()
{
    if (QScreen* screen = QGuiApplication::primaryScreen()) {
        const qreal ratio = screen->devicePixelRatio();
        g_screenWidth.store(qRound(screen->size().width() * ratio));
        g_screenHeight.store(qRound(screen->size().height() * ratio));
    }
}

bool brokerHostIdUsable(const QString& hostId)
{
    return !hostId.isEmpty() && hostId.size() <= 253;
}

QString normalizeHostName(QString name)
{
    name = name.trimmed().toLower();
    while (name.endsWith(QLatin1Char('.'))) {
        name.chop(1);
    }
    return name;
}

bool isIpLiteral(const QString& name)
{
    return !QHostAddress(name).isNull();
}

// Same workstation by name: equal FQDN/host name, or equal short name when
// neither side is an IP address. Case-insensitive.
bool hostNamesMatch(const QStringList& left, const QStringList& right)
{
    for (const QString& l : left) {
        const QString a = normalizeHostName(l);
        if (a.isEmpty()) continue;
        for (const QString& r : right) {
            const QString b = normalizeHostName(r);
            if (b.isEmpty()) continue;
            if (a == b) return true;
            if (!isIpLiteral(a) && !isIpLiteral(b) &&
                    a.section(QLatin1Char('.'), 0, 0) == b.section(QLatin1Char('.'), 0, 0)) {
                return true;
            }
        }
    }
    return false;
}

constexpr int HostPlatformUnknown = 0;
constexpr int HostPlatformLinux = 1;
constexpr int HostPlatformMac = 2;
constexpr int HostPlatformWindows = 3;

// The host layout a capture source accepts: ScreenCaptureKit only knows
// Match Client and its fixed virtual display ("fixed"); the others never
// use "fixed".
QString layoutForCapture(const QString& layout, int capture)
{
    if (capture == StreamingPreferences::PLANK_CAPTURE_SCREENCAPTUREKIT) {
        return layout == NvOutputTopology::MatchClientHostLayout ?
                    layout : QStringLiteral("fixed");
    }
    return layout == QLatin1String("fixed") ?
                QString::fromLatin1(NvOutputTopology::MatchClientHostLayout) : layout;
}

struct StreamBundle
{
    // Defaults are those of a new bookmark on this line.
    QString scaling = QString::fromLatin1(NvOutputTopology::NativeScalingMode);
    QString layout = QString::fromLatin1(NvOutputTopology::MatchClientHostLayout);
    QString vm1 = QStringLiteral("3840x2160");
    QString vm2 = QStringLiteral("1280x2160");
    int profile = StreamingPreferences::PLANK_PROFILE_H264_10BIT_444;
    int capture = StreamingPreferences::PLANK_CAPTURE_NVFBC_8BIT;
    QVector<int> bitrates = StreamingPreferences::plankDefaultProfileBitrates();
    int autoMask = NvComputer::AUTO_ALL;
    QString clientDisplays = QStringLiteral("current");
    QString importedFrom; // uuid of the saved bookmark these came from
};

// Caller holds c.lock.
StreamBundle bundleFromComputer(const NvComputer& c)
{
    StreamBundle b;
    b.scaling = c.plankScalingMode;
    b.layout = c.plankHostLayout;
    b.vm1 = c.plankVirtualMode1;
    b.vm2 = c.plankVirtualMode2;
    b.profile = c.plankVideoProfile;
    b.capture = c.plankCaptureSource;
    b.bitrates = c.plankProfileBitratesKbps;
    b.autoMask = c.plankAutoMask;
    b.clientDisplays = c.plankClientDisplays;
    b.importedFrom = c.uuid;
    return b;
}

void applyBundle(NvComputer* computer, const StreamBundle& b)
{
    QWriteLocker lock(&computer->lock);
    computer->plankScalingMode = b.scaling;
    computer->plankHostLayout = b.layout;
    computer->plankVirtualMode1 = b.vm1;
    computer->plankVirtualMode2 = b.vm2;
    computer->plankVideoProfile = b.profile;
    computer->plankCaptureSource = b.capture;
    computer->plankProfileBitratesKbps = b.bitrates;
    computer->plankAutoMask = b.autoMask;
    computer->plankClientDisplays = b.clientDisplays;
}

bool bundleValid(const StreamBundle& b)
{
    return (b.scaling == NvOutputTopology::NativeScalingMode ||
            b.scaling == NvOutputTopology::ScaledSpanMode) &&
           (b.layout == NvOutputTopology::MatchClientHostLayout ||
            b.layout == NvOutputTopology::PhysicalHostLayout ||
            b.layout == NvOutputTopology::SingleHostLayout ||
            b.layout == NvOutputTopology::DualHorizontalHostLayout ||
            (b.layout == QLatin1String("fixed") &&
             b.capture == StreamingPreferences::PLANK_CAPTURE_SCREENCAPTUREKIT)) &&
           NvOutputTopology::qualifiedVirtualModes().contains(b.vm1) &&
           NvOutputTopology::qualifiedVirtualModes().contains(b.vm2) &&
           StreamingPreferences::isPlankProfileValidForCaptureSource(b.profile, b.capture) &&
           virtualModesValidForProfile(b.layout, b.vm1, b.vm2, b.profile) &&
           ClientDisplays::validChoice(b.clientDisplays) &&
           (b.autoMask & ~NvComputer::AUTO_ALL) == 0;
}

QString brokerSettingsPrefix(const QString& hostId)
{
    return QStringLiteral("broker-host-settings/") + brokerEncoded(hostId) + QLatin1Char('/');
}

bool loadExplicitBundle(const QString& hostId, StreamBundle& out)
{
    if (!brokerHostIdUsable(hostId)) return false;
    QSettings settings;
    const QString prefix = brokerSettingsPrefix(hostId);
    if (!settings.contains(prefix + QStringLiteral("profile"))) return false;
    StreamBundle b;
    b.scaling = settings.value(prefix + QStringLiteral("scaling")).toString();
    b.layout = settings.value(prefix + QStringLiteral("layout")).toString();
    b.vm1 = settings.value(prefix + QStringLiteral("vm1")).toString();
    b.vm2 = settings.value(prefix + QStringLiteral("vm2")).toString();
    b.profile = settings.value(prefix + QStringLiteral("profile"), -1).toInt();
    b.capture = settings.value(prefix + QStringLiteral("capture"), -1).toInt();
    b.autoMask = settings.value(prefix + QStringLiteral("auto-mask"), NvComputer::AUTO_ALL).toInt();
    b.clientDisplays = settings.value(prefix + QStringLiteral("client-displays"),
                                      QStringLiteral("current")).toString();
    if (!StreamingPreferences::plankProfileBitratesFromVariantList(
                settings.value(prefix + QStringLiteral("bitrates")).toList(), b.bitrates) ||
            !bundleValid(b)) {
        return false;
    }
    out = b;
    return true;
}

void writeExplicitBundle(const QString& hostId, const StreamBundle& b)
{
    QSettings settings;
    const QString prefix = brokerSettingsPrefix(hostId);
    settings.setValue(prefix + QStringLiteral("scaling"), b.scaling);
    settings.setValue(prefix + QStringLiteral("layout"), b.layout);
    settings.setValue(prefix + QStringLiteral("vm1"), b.vm1);
    settings.setValue(prefix + QStringLiteral("vm2"), b.vm2);
    settings.setValue(prefix + QStringLiteral("profile"), b.profile);
    settings.setValue(prefix + QStringLiteral("capture"), b.capture);
    settings.setValue(prefix + QStringLiteral("auto-mask"), b.autoMask);
    settings.setValue(prefix + QStringLiteral("client-displays"), b.clientDisplays);
    settings.setValue(prefix + QStringLiteral("bitrates"),
                      StreamingPreferences::plankProfileBitratesToVariantList(b.bitrates));
}

// One-time import of a saved bookmark's settings into the broker entry, so
// they stay with it when the bookmark is deleted. Only when the broker host
// has no explicit settings yet. Saved bookmarks on this line have Auto mask
// 0: every imported setting stays manual, exactly as the bookmark had it.
void importBundleOnce(const QString& hostId, const StreamBundle& saved)
{
    if (!brokerHostIdUsable(hostId)) return;
    StreamBundle existing;
    if (loadExplicitBundle(hostId, existing)) return;
    if (!bundleValid(saved)) return;
    writeExplicitBundle(hostId, saved);
    QSettings settings;
    const QString prefix = brokerSettingsPrefix(hostId);
    settings.setValue(prefix + QStringLiteral("imported-from"), saved.importedFrom);
    settings.setValue(prefix + QStringLiteral("imported-at"),
                      QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
}

// Caller holds the manager lock (read is enough).
bool findSavedBundle(const QMap<QString, NvComputer*>& known,
                     const QStringList& brokerNames, const QString& serverUuid,
                     StreamBundle& out)
{
    for (NvComputer* c : known) {
        QReadLocker lock(&c->lock);
        if (c->brokerLease || !c->manualBookmark) continue;
        bool match = !serverUuid.isEmpty() && c->serverUuid == serverUuid;
        if (!match) {
            match = hostNamesMatch(brokerNames, {c->name, c->manualAddress.address()});
        }
        if (match) {
            out = bundleFromComputer(*c);
            return true;
        }
    }
    return false;
}

QString profileLabel(int profile)
{
    switch (profile) {
    case StreamingPreferences::PLANK_PROFILE_H264_8BIT_422: return QStringLiteral("H.264 8-bit 4:2:2");
    case StreamingPreferences::PLANK_PROFILE_H264_8BIT_444: return QStringLiteral("H.264 8-bit 4:4:4");
    case StreamingPreferences::PLANK_PROFILE_H264_10BIT_422: return QStringLiteral("H.264 10-bit 4:2:2");
    case StreamingPreferences::PLANK_PROFILE_H264_10BIT_444: return QStringLiteral("H.264 10-bit 4:4:4");
    case StreamingPreferences::PLANK_PROFILE_NVENC_H264_8BIT_444: return QStringLiteral("H.264 8-bit 4:4:4 NVENC");
    case StreamingPreferences::PLANK_PROFILE_NVENC_HEVC_8BIT_444: return QStringLiteral("H.265 8-bit 4:4:4 NVENC");
    case StreamingPreferences::PLANK_PROFILE_NVENC_HEVC_10BIT_444: return QStringLiteral("H.265 10-bit 4:4:4 NVENC");
    case StreamingPreferences::PLANK_PROFILE_APPLE_HEVC_10BIT_420: return QStringLiteral("H.265 10-bit 4:2:0 VideoToolbox");
    case StreamingPreferences::PLANK_PROFILE_APPLE_HEVC_10BIT_444: return QStringLiteral("H.265 10-bit 4:4:4 VideoToolbox");
    default: return QStringLiteral("?");
    }
}

struct AutoCandidate
{
    int profile;
    int capture;
};

// Best first, for the host platform. Only profiles the UI offers on this
// line, and only combinations the catalog allows.
QVector<AutoCandidate> rankedAutoCandidates(int platform, int featureFlags)
{
    QVector<AutoCandidate> result;
    if (platform == HostPlatformMac) {
        result.append({StreamingPreferences::PLANK_PROFILE_APPLE_HEVC_10BIT_420,
                       StreamingPreferences::PLANK_CAPTURE_SCREENCAPTUREKIT});
        result.append({StreamingPreferences::PLANK_PROFILE_APPLE_HEVC_10BIT_444,
                       StreamingPreferences::PLANK_CAPTURE_SCREENCAPTUREKIT});
        return result;
    }
    if (platform == HostPlatformWindows) {
        // Our Windows host: "nvfbc" is its automatic capture (DXGI Desktop
        // Duplication, then Windows.Graphics.Capture) and the only source
        // name its encoding tuples accept; it has no software (CUDA) H.264
        // encoder, so only the NVENC profiles. H.264 8-bit 4:4:4 first: the
        // combination artists' Macs have connected with.
        result.append({StreamingPreferences::PLANK_PROFILE_NVENC_H264_8BIT_444,
                       StreamingPreferences::PLANK_CAPTURE_NVFBC_8BIT});
        result.append({StreamingPreferences::PLANK_PROFILE_NVENC_HEVC_8BIT_444,
                       StreamingPreferences::PLANK_CAPTURE_NVFBC_8BIT});
        return result;
    }
    if (platform != HostPlatformLinux) {
        // Nothing known about the host yet: the default saved Linux bookmarks
        // use, with an NVENC profile as the second choice.
        result.append({StreamingPreferences::PLANK_PROFILE_H264_10BIT_444,
                       StreamingPreferences::PLANK_CAPTURE_NVFBC_8BIT});
        result.append({StreamingPreferences::PLANK_PROFILE_NVENC_HEVC_8BIT_444,
                       StreamingPreferences::PLANK_CAPTURE_NVFBC_8BIT});
        return result;
    }

    const int captures[] = {StreamingPreferences::PLANK_CAPTURE_NVFBC_8BIT,
                            StreamingPreferences::PLANK_CAPTURE_X11_NATIVE10};
    const int order[] = {StreamingPreferences::PLANK_PROFILE_H264_10BIT_444,
                         StreamingPreferences::PLANK_PROFILE_NVENC_HEVC_8BIT_444,
                         StreamingPreferences::PLANK_PROFILE_NVENC_H264_8BIT_444,
                         StreamingPreferences::PLANK_PROFILE_H264_8BIT_444,
                         StreamingPreferences::PLANK_PROFILE_H264_8BIT_422,
                         StreamingPreferences::PLANK_PROFILE_H264_10BIT_422,
                         StreamingPreferences::PLANK_PROFILE_NVENC_HEVC_10BIT_444};
    for (int capture : captures) {
        for (int profile : order) {
            if (!StreamingPreferences::isPlankProfileValidForCaptureSource(profile, capture)) continue;
            // The Session refuses HEVC 10-bit 4:4:4 NVENC on NvFBC unless the
            // host advertises the feature.
            if (profile == StreamingPreferences::PLANK_PROFILE_NVENC_HEVC_10BIT_444 &&
                    capture == StreamingPreferences::PLANK_CAPTURE_NVFBC_8BIT &&
                    (featureFlags & NvOutputTopology::NvfbcHevc10NvencFeature) == 0) {
                continue;
            }
            result.append({profile, capture});
        }
    }
    return result;
}

// A qualified virtual mode that fits this PC's main monitor: same shape as
// the monitor first, then the largest, never above 3840x2160.
QString autoVirtualMode(int profile, const QString& current)
{
    const QSize pixels(g_screenWidth.load(), g_screenHeight.load());
    const double ratio = pixels.height() > 0 ?
                static_cast<double>(pixels.width()) / pixels.height() : 16.0 / 9.0;
    QString best;
    double bestDiff = 0;
    qint64 bestArea = 0;
    for (const QString& mode : NvOutputTopology::qualifiedVirtualModes()) {
        const QSize size = NvOutputTopology::virtualModeSize(mode);
        if (!size.isValid() || size.width() > 3840 || size.height() > 2160 ||
                size.width() > pixels.width() || size.height() > pixels.height() ||
                !StreamingPreferences::isPlankVirtualModeValidForProfile(mode, profile)) {
            continue;
        }
        const double diff = qAbs(static_cast<double>(size.width()) / size.height() - ratio);
        const qint64 area = static_cast<qint64>(size.width()) * size.height();
        if (best.isEmpty() || diff < bestDiff - 0.02 ||
                (qAbs(diff - bestDiff) <= 0.02 && area > bestArea)) {
            best = mode;
            bestDiff = diff;
            bestArea = area;
        }
    }
    return best.isEmpty() ? current : best;
}

struct AutoChoice
{
    bool ok = true;
    int profile = 0;
    int capture = 0;
    QString vm1;
    int bitrateKbps = 0;
    QString summary;
    // Windows host with the resolution on Auto: Match Client asks for the
    // Mac's own monitor size, which is rarely a qualified virtual mode
    // (6720x3780, 3024x1964...), so stream one screen at vm1 instead.
    bool singleScreen = false;
};

QString autoHostLayout(const QString& layout, const AutoChoice& a)
{
    return a.singleScreen && layout == NvOutputTopology::MatchClientHostLayout ?
                QString::fromLatin1(NvOutputTopology::SingleHostLayout) : layout;
}

// PlankAutoPick spells the Limelight values out; keep them in step.
static_assert(SCM_H264 == 0x00000001 && SCM_H264_HIGH8_422 == 0x02000000 &&
              SCM_H264_HIGH8_444 == 0x00040000 && SCM_H264_HIGH10_444 == 0x01000000 &&
              SCM_H264_HIGH10_422 == 0x04000000 && SCM_HEVC == 0x00000100 &&
              SCM_HEVC_MAIN10 == 0x00000200 && SCM_HEVC_REXT8_444 == 0x00080000 &&
              SCM_HEVC_REXT10_444 == 0x00100000, "SCM values changed");
static_assert(VIDEO_FORMAT_H264 == 0x0001 && VIDEO_FORMAT_H264_HIGH8_422 == 0x0002 &&
              VIDEO_FORMAT_H264_HIGH8_444 == 0x0004 && VIDEO_FORMAT_H264_HIGH10_444 == 0x0008 &&
              VIDEO_FORMAT_H264_HIGH10_422 == 0x0010 && VIDEO_FORMAT_H265 == 0x0100 &&
              VIDEO_FORMAT_H265_MAIN10 == 0x0200 && VIDEO_FORMAT_H265_REXT8_444 == 0x0400 &&
              VIDEO_FORMAT_H265_REXT10_444 == 0x0800, "VIDEO_FORMAT values changed");

// Whether the host's ServerCodecModeSupport (0 = not known yet) offers the
// profile's video format. The Session refuses a profile the host does not
// advertise before launching, so Auto never picks one when it knows.
bool serverAdvertisesProfile(int serverCodecModes, int profile)
{
    const auto* item = plank_encoding_profile(profile);
    return item != nullptr &&
            PlankAutoPick::serverAdvertisesVideoFormat(serverCodecModes, item->video_format);
}

AutoChoice computeAutoChoice(int platform, int featureFlags, int serverCodecModes,
                             int prefProfile, int prefCapture,
                             int attempt, int mask, int curProfile, int curCapture,
                             const QString& curVm1, int curBitrateKbps)
{
    AutoChoice r;
    r.profile = curProfile;
    r.capture = curCapture;
    r.vm1 = curVm1;
    r.bitrateKbps = curBitrateKbps;
    if (mask & (NvComputer::AUTO_CAPTURE | NvComputer::AUTO_PROFILE)) {
        QVector<AutoCandidate> filtered, advertised;
        for (const AutoCandidate& c : rankedAutoCandidates(platform, featureFlags)) {
            if (!(mask & NvComputer::AUTO_CAPTURE) && c.capture != curCapture) continue;
            if (!(mask & NvComputer::AUTO_PROFILE) && c.profile != curProfile) continue;
            filtered.append(c);
            if (serverAdvertisesProfile(serverCodecModes, c.profile)) advertised.append(c);
        }
        // Only what the host advertises, unless that leaves nothing (then the
        // host or the Session has the last word).
        if (!advertised.isEmpty()) {
            filtered = advertised;
        }
        // The combination that last worked goes first (when still offered).
        for (int i = 1; i < filtered.size(); ++i) {
            if (filtered[i].profile == prefProfile && filtered[i].capture == prefCapture) {
                filtered.move(i, 0);
                break;
            }
        }
        if (attempt < filtered.size()) {
            r.profile = filtered[attempt].profile;
            r.capture = filtered[attempt].capture;
        }
        else if (attempt > 0) {
            r.ok = false;
            return r;
        }
    }
    // A Mac host sizes its display from the client (Match Client) or uses
    // its fixed display: nothing to size here.
    if ((mask & NvComputer::AUTO_RESOLUTION) &&
            r.capture != StreamingPreferences::PLANK_CAPTURE_SCREENCAPTUREKIT) {
        r.vm1 = autoVirtualMode(r.profile, curVm1);
        r.singleScreen = platform == HostPlatformWindows;
    }
    if (mask & NvComputer::AUTO_BITRATE) {
        r.bitrateKbps = StreamingPreferences::plankDefaultBitrateForProfile(r.profile);
    }
    QString mode = r.vm1;
    mode.replace(QLatin1Char('x'), QChar(0x00D7));
    r.summary = QStringLiteral("Auto: %1, %2, %3 Mbps")
            .arg(profileLabel(r.profile), mode,
                 QString::number(r.bitrateKbps / 1000.0, 'f', 1));
    return r;
}

// Caller holds c.lock for writing.
void applyAutoChoice(NvComputer& c, const AutoChoice& a)
{
    if (c.plankAutoMask & (NvComputer::AUTO_CAPTURE | NvComputer::AUTO_PROFILE)) {
        c.plankVideoProfile = a.profile;
        c.plankCaptureSource = a.capture;
        c.plankHostLayout = layoutForCapture(c.plankHostLayout, a.capture);
    }
    if ((c.plankAutoMask & NvComputer::AUTO_RESOLUTION) &&
            a.capture != StreamingPreferences::PLANK_CAPTURE_SCREENCAPTUREKIT) {
        c.plankVirtualMode1 = a.vm1;
        c.plankHostLayout = autoHostLayout(c.plankHostLayout, a);
    }
    // A manual second virtual mode may not fit the profile Auto picked.
    if (!virtualModesValidForProfile(c.plankHostLayout, c.plankVirtualMode1,
                                     c.plankVirtualMode2, c.plankVideoProfile)) {
        c.plankVirtualMode2 = autoVirtualMode(c.plankVideoProfile, c.plankVirtualMode2);
    }
    if (c.plankAutoMask & NvComputer::AUTO_BITRATE) {
        while (c.plankProfileBitratesKbps.size() < StreamingPreferences::PLANK_PROFILE_COUNT) {
            c.plankProfileBitratesKbps.append(
                        StreamingPreferences::plankDefaultBitrateForProfile(
                            c.plankProfileBitratesKbps.size()));
        }
        c.plankProfileBitratesKbps[a.profile] = a.bitrateKbps;
    }
    c.plankAutoSummary = a.summary;
}

int bitrateForProfile(const QVector<int>& bitrates, int profile)
{
    return StreamingPreferences::plankBitrateForProfile(bitrates, profile);
}

int hostLayoutToChoice(const QString& layout)
{
    if (layout == NvOutputTopology::PhysicalHostLayout || layout == QLatin1String("fixed")) return 1;
    if (layout == NvOutputTopology::SingleHostLayout) return 2;
    if (layout == NvOutputTopology::DualHorizontalHostLayout) return 3;
    return 0;
}

// Caller holds c.lock. What the host's serverinfo says now.
int liveHostPlatformOf(const NvComputer& c)
{
    return NvOutputTopology::hostPlatform(c.plankTopologyVersion, c.plankFeatureFlags,
                                          c.plankCaptureSources);
}

// Caller holds c.lock. The live answer once settled; until then (no
// serverinfo yet, or a Windows host whose capture probe has not answered)
// what was last seen for this remote access workstation.
int hostPlatformOf(const NvComputer& c)
{
    return PlankAutoPick::effectivePlatform(liveHostPlatformOf(c), c.plankCaptureSources,
                                            c.brokerLease ? c.brokerCachedPlatform : 0);
}

// Caller holds c.lock.
bool livePlatformSettled(const NvComputer& c)
{
    return PlankAutoPick::platformSettled(liveHostPlatformOf(c), c.plankCaptureSources);
}

QString brokerCapsPrefix(const QString& hostId)
{
    return QStringLiteral("broker-host-caps/") + brokerEncoded(hostId) + QLatin1Char('/');
}

void saveCachedCaps(const QString& hostId, int platform, int flags)
{
    if (!brokerHostIdUsable(hostId) || platform == HostPlatformUnknown) return;
    QSettings settings;
    settings.setValue(brokerCapsPrefix(hostId) + QStringLiteral("platform"), platform);
    settings.setValue(brokerCapsPrefix(hostId) + QStringLiteral("flags"), flags);
}

void loadCachedCaps(const QString& hostId, int& platform, int& flags)
{
    QSettings settings;
    platform = settings.value(brokerCapsPrefix(hostId) + QStringLiteral("platform"), 0).toInt();
    flags = settings.value(brokerCapsPrefix(hostId) + QStringLiteral("flags"), 0).toInt();
}

// What last worked, per workstation and per user. kind: "broker" (host id) or
// "pc" (bookmark uuid).
QString autoResultPrefix(const QString& kind, const QString& id)
{
    return QStringLiteral("plank-auto/") + kind + QLatin1Char('/') + brokerEncoded(id) + QLatin1Char('/');
}

bool loadAutoResult(const QString& kind, const QString& id, int& profile, int& capture,
                    QString& summary)
{
    if (id.isEmpty()) return false;
    QSettings settings;
    const QString prefix = autoResultPrefix(kind, id);
    if (!settings.contains(prefix + QStringLiteral("profile"))) return false;
    profile = settings.value(prefix + QStringLiteral("profile"), -1).toInt();
    capture = settings.value(prefix + QStringLiteral("capture"), -1).toInt();
    summary = settings.value(prefix + QStringLiteral("summary")).toString();
    return StreamingPreferences::isPlankProfileValidForCaptureSource(profile, capture);
}

// Remembered workstation user names for broker leases (a transient bookmark
// is never serialized, so its NvComputer copy is lost with the lease). Kept
// per broker host id, and only under the same admin opt-in as bookmarks.
QString brokerUsernameKey(const QString& hostId)
{
    return QStringLiteral("plank-last-username/broker/") + brokerEncoded(hostId);
}
}

class PcMonitorThread : public PollingThread
{
    Q_OBJECT

#define TRIES_BEFORE_OFFLINING 2

public:
    PcMonitorThread(NvComputer* computer)
        : m_Computer(computer)
    {
        setObjectName("Polling thread for " + computer->name);
    }

private:
    bool tryPollComputer(QNetworkAccessManager* nam, NvAddress address, bool& changed)
    {
        QString sessionToken;
        QByteArray sessionIdentity;
        NvAddress trustAddress;
        {
            QReadLocker lock(&m_Computer->lock);
            sessionToken = m_Computer->sessionToken;
            sessionIdentity = m_Computer->sessionIdentityKey;
            trustAddress = m_Computer->manualAddress.isNull() ? address : m_Computer->manualAddress;
        }
        NvHTTP http(address, nam);
        {
            QReadLocker lock(&m_Computer->lock);
            if (m_Computer->brokerLease) {
                http.setPinnedCertificateSha256(m_Computer->brokerHostCertSha256);
                if (m_Computer->brokerRetired || !http.isCertificatePinned()) return false;
            }
        }
        http.setTrustAddress(trustAddress);
        http.setPlankSessionToken(sessionToken, sessionIdentity);

        QString serverInfo;
        try {
            serverInfo = http.getServerInfo(NvHTTP::NvLogLevel::NVLL_NONE, true);
        } catch (const QtNetworkReplyException& error) {
            if (sessionToken.isEmpty() || error.getError() != QNetworkReply::SslHandshakeFailedError) return false;
            // Keep an otherwise reachable replacement available for explicit
            // sign-in/consent, but never retry a bearer token to the new key.
            {
                QWriteLocker lock(&m_Computer->lock);
                m_Computer->sessionToken.clear();
                m_Computer->sessionIdentityKey.clear();
                m_Computer->authorizationState = NvComputer::AS_UNAUTHORIZED;
                changed = true;
            }
            http.setPlankSessionToken({}, {});
            try { serverInfo = http.getServerInfo(NvHTTP::NVLL_NONE, true); }
            catch (...) { return false; }
        } catch (...) {
            return false;
        }

        NvComputer newState;
        try {
            // The constructor throws for a malformed or unexpected reply; that
            // must never escape this thread.
            newState = NvComputer(http, serverInfo);
        } catch (...) {
            return false;
        }

        if (!newState.plankAuthentication) {
            return false;
        }

        // Ensure the machine that responded is the one we intended to contact.
        // An unresolved manual bookmark binds to the first identity it reaches.
        if (!m_Computer->acceptsServerUuid(newState.uuid)) {
            QWriteLocker lock(&m_Computer->lock);
            if (m_Computer->manualBookmark && address == m_Computer->manualAddress) {
                // This is reachability, not trust. Only authenticated sign-in
                // below may bind a replacement UUID/update its capabilities.
                m_Computer->state = NvComputer::CS_ONLINE;
                m_Computer->activeAddress = address;
                m_Computer->authorizationState = NvComputer::AS_UNAUTHORIZED;
                m_Computer->sessionToken.clear();
                m_Computer->sessionIdentityKey.clear();
                changed = true;
                return true;
            }
            qInfo() << "Found unexpected PC" << newState.name << "looking for" << m_Computer->name;
            return false;
        }

        changed = m_Computer->update(newState, address) || changed;
        return true;
    }

    void run() override
    {
        // Reduce the power and performance impact of our
        // computer status polling while it's running.
        setPriority(QThread::LowPriority);
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
        setServiceLevel(QThread::QualityOfService::Eco);
#endif

        // Share the QNetworkAccessManager to conserve resources when polling.
        // Each instance creates a worker thread, so sharing them ensures that
        // we are not spamming a new thread for every single polling attempt.
        //
        // Since QThread inherit the priority of the current thread, this also
        // ensures that the NAM's worker thread will inherit our lower priority.
        QNetworkAccessManager nam;

        while (!stopping()) {
            bool stateChanged = false;
            bool online = false;
            bool wasOnline = m_Computer->state == NvComputer::CS_ONLINE;
            for (int i = 0; i < (wasOnline ? TRIES_BEFORE_OFFLINING : 1) && !online; i++) {
                for (auto& address : m_Computer->uniqueAddresses()) {
                    if (stopping()) {
                        return;
                    }

                    if (tryPollComputer(&nam, address, stateChanged)) {
                        if (!wasOnline) {
                            qInfo() << m_Computer->name << "is now online at" << m_Computer->activeAddress.toString();
                        }
                        online = true;
                        break;
                    }
                }
            }

            if (stopping()) {
                return;
            }

            // Check if we failed after all retry attempts
            // Note: we don't need to acquire the read lock here,
            // because we're on the writing thread.
            if (!online && m_Computer->state != NvComputer::CS_OFFLINE) {
                qInfo() << m_Computer->name << "is now offline";
                m_Computer->state = NvComputer::CS_OFFLINE;
                stateChanged = true;
            }

            // The desktop contract is fetched during authenticated launch.
            // Status polling does not refresh an immutable game/application list.

            if (stateChanged) {
                // Tell anyone listening that we've changed state
                emit computerStateChanged(m_Computer);
            }

            waitForNextPoll(3000);
        }
    }

signals:
   void computerStateChanged(NvComputer* computer);

private:
    NvComputer* m_Computer;
};

ComputerManager::ComputerManager(StreamingPreferences* prefs)
    : m_Prefs(prefs),
      m_PollingRef(0),
      m_MdnsBrowser(nullptr),
      m_NeedsDelayedFlush(false)
{
    QSettings settings;

    if (!PlankClientPolicy().rememberUsername()) {
        // Purge both copies, including stale backup entries outside array size.
        // Otherwise a restored backup could revive a disabled saved username.
        for (const auto array : {SER_HOSTS, SER_HOSTS_BACKUP}) {
            NvComputer::forgetSavedUsernames(settings, QString::fromLatin1(array));
        }
    }

    // If there's a hosts backup copy, we must have failed to commit
    // a previous update before exiting. Restore the backup now.
    int hosts = settings.beginReadArray(SER_HOSTS_BACKUP);
    if (hosts == 0) {
        // If there's no host backup, read from the primary location.
        settings.endArray();
        hosts = settings.beginReadArray(SER_HOSTS);
    }

    // Inflate our hosts from QSettings
    for (int i = 0; i < hosts; i++) {
        settings.setArrayIndex(i);
        NvComputer* computer = new NvComputer(settings);
        m_KnownHosts[computer->uuid] = computer;
        m_LastSerializedHosts[computer->uuid] = *computer;
    }
    settings.endArray();

    // Start the delayed flush thread to handle saveHosts() calls
    m_DelayedFlushThread = new DelayedFlushThread(this);
    m_DelayedFlushThread->start();

    // To quit in a timely manner, we must block additional requests
    // after we receive the aboutToQuit() signal. This is necessary
    // because NvHTTP uses aboutToQuit() to abort requests in progress
    // while quitting, however this is a one time signal - additional
    // requests would not be aborted and block termination.
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, &ComputerManager::handleAboutToQuit);
}

ComputerManager::~ComputerManager()
{
    {
        QMutexLocker credentialLock(&m_ReconnectCredentialLock);
        for (auto& credentials : m_ReconnectCredentials) {
            credentials.second.fill(QChar('\0'));
        }
        m_ReconnectCredentials.clear();
    }

    // Stop the delayed flush thread before acquiring the lock in write mode
    // to avoid deadlocking with a flush that needs the lock in read mode.
    {
        // Wake the delayed flush thread
        {
            QMutexLocker flushLock(&m_DelayedFlushMutex);
            m_DelayedFlushThread->requestInterruption();
            m_DelayedFlushCondition.wakeOne();
        }

        // Wait for it to terminate (and finish any pending flush)
        m_DelayedFlushThread->wait();
        delete m_DelayedFlushThread;

        // Delayed flushes should have completed by now
        Q_ASSERT(!m_NeedsDelayedFlush);
    }

    // Let queued deletions and authentication tasks finish before the host
    // table is locked (they take that lock) and before retired hosts are freed.
    const bool poolIdle = QThreadPool::globalInstance()->waitForDone(5000);

    QWriteLocker lock(&m_Lock);

    // Delete machines that haven't been resolved yet
    while (!m_PendingResolution.isEmpty()) {
        MdnsPendingComputer* computer = m_PendingResolution.first();
        delete computer;
        m_PendingResolution.removeFirst();
    }

    // Delete the browser to stop discovery
    delete m_MdnsBrowser;
    m_MdnsBrowser = nullptr;

    // Interrupt polling
    for (ComputerPollingEntry* entry : std::as_const(m_PollEntries)) {
        entry->interrupt();
    }

    // Delete all polling entries (and associated threads)
    for (ComputerPollingEntry* entry : std::as_const(m_PollEntries)) {
        delete entry;
    }

    // Destroy all NvComputer objects now that polling is halted
    for (NvComputer* computer : std::as_const(m_KnownHosts)) {
        delete computer;
    }
    // A retired broker bookmark's polling entry is torn down on the thread
    // pool and an authentication task may still hold the object: only free
    // the objects once the pool is idle. If it does not settle, leave them
    // (we are exiting).
    if (poolIdle) {
        for (NvComputer* computer : std::as_const(m_RetiredBrokerHosts)) {
            delete computer;
        }
    }
    m_RetiredBrokerHosts.clear();
}

void DelayedFlushThread::run() {
    for (;;) {
        // Wait for a delayed flush request or an interruption
        {
            QMutexLocker locker(&m_ComputerManager->m_DelayedFlushMutex);

            while (!QThread::currentThread()->isInterruptionRequested() && !m_ComputerManager->m_NeedsDelayedFlush) {
                m_ComputerManager->m_DelayedFlushCondition.wait(&m_ComputerManager->m_DelayedFlushMutex);
            }

            // Bail without flushing if we woke up for an interruption alone.
            // If we have both an interruption and a flush request, do the flush.
            if (!m_ComputerManager->m_NeedsDelayedFlush) {
                Q_ASSERT(QThread::currentThread()->isInterruptionRequested());
                break;
            }

            // Reset the delayed flush flag to ensure any racing saveHosts() call will set it again
            m_ComputerManager->m_NeedsDelayedFlush = false;

            // Update the last serialized hosts map under the delayed flush mutex
            QReadLocker hostsLock(&m_ComputerManager->m_Lock);
            m_ComputerManager->m_LastSerializedHosts.clear();
            for (const NvComputer* computer : std::as_const(m_ComputerManager->m_KnownHosts)) {
                // Copy the current state of the NvComputer to allow us to check later if we need
                // to serialize it again when attribute updates occur.
                QReadLocker computerLock(&computer->lock);
                m_ComputerManager->m_LastSerializedHosts[computer->uuid] = *computer;
            }
        }

        // Perform the flush
        {
            QSettings settings;

            // First, write to the backup location
            settings.beginWriteArray(SER_HOSTS_BACKUP);
            {
                QReadLocker lock(&m_ComputerManager->m_Lock);
                int i = 0;
                for (const NvComputer* computer : std::as_const(m_ComputerManager->m_KnownHosts)) {
                    if (computer->brokerLease) {
                        // Transient remote access bookmark: never saved.
                        continue;
                    }
                    settings.setArrayIndex(i++);
                    computer->serialize(settings, false);
                }
            }
            settings.endArray();

            // Next, write to the primary location
            settings.remove(SER_HOSTS);
            settings.beginWriteArray(SER_HOSTS);
            {
                QReadLocker lock(&m_ComputerManager->m_Lock);
                int i = 0;
                for (const NvComputer* computer : std::as_const(m_ComputerManager->m_KnownHosts)) {
                    if (computer->brokerLease) {
                        // Transient remote access bookmark: never saved.
                        continue;
                    }
                    settings.setArrayIndex(i++);
                    computer->serialize(settings, true);
                }
            }
            settings.endArray();

            // Finally, delete the backup copy
            settings.remove(SER_HOSTS_BACKUP);
        }
    }
}

void ComputerManager::saveHosts()
{
    Q_ASSERT(m_DelayedFlushThread != nullptr && m_DelayedFlushThread->isRunning());

    // Punt to a worker thread because QSettings on macOS can take ages (> 500 ms)
    // to persist our host list to disk (especially when a host has a bunch of apps).
    QMutexLocker locker(&m_DelayedFlushMutex);
    m_NeedsDelayedFlush = true;
    m_DelayedFlushCondition.wakeOne();
}

QHostAddress ComputerManager::getBestGlobalAddressV6(QVector<QHostAddress> &addresses)
{
    for (const QHostAddress& address : addresses) {
        if (address.protocol() == QAbstractSocket::IPv6Protocol) {
            if (address.isInSubnet(QHostAddress("fe80::"), 10)) {
                // Link-local
                continue;
            }

            if (address.isInSubnet(QHostAddress("fec0::"), 10)) {
                qInfo() << "Ignoring site-local address:" << address;
                continue;
            }

            if (address.isInSubnet(QHostAddress("fc00::"), 7)) {
                qInfo() << "Ignoring ULA:" << address;
                continue;
            }

            if (address.isInSubnet(QHostAddress("2002::"), 16)) {
                qInfo() << "Ignoring 6to4 address:" << address;
                continue;
            }

            if (address.isInSubnet(QHostAddress("2001::"), 32)) {
                qInfo() << "Ignoring Teredo address:" << address;
                continue;
            }

            return address;
        }
    }

    return QHostAddress();
}

void ComputerManager::startPolling()
{
    QWriteLocker lock(&m_Lock);

    if (++m_PollingRef > 1) {
        return;
    }

    if (m_Prefs->enableMdns) {
        // Start an MDNS query for GameStream hosts
        m_MdnsServer.reset(new QMdnsEngine::Server());
        m_MdnsBrowser = new QMdnsEngine::Browser(m_MdnsServer.data(), "_nvstream._tcp.local.");
        connect(m_MdnsBrowser, &QMdnsEngine::Browser::serviceAdded,
                this, [this](const QMdnsEngine::Service& service) {
            qInfo() << "Discovered mDNS host:" << service.hostname();

            MdnsPendingComputer* pendingComputer = new MdnsPendingComputer(m_MdnsServer, service);
            connect(pendingComputer, &MdnsPendingComputer::resolvedHost,
                    this, &ComputerManager::handleMdnsServiceResolved);
            m_PendingResolution.append(pendingComputer);
        });
    }
    else {
        qWarning() << "mDNS is disabled by user preference";
    }

    // Start polling threads for each known host
    QMapIterator<QString, NvComputer*> i(m_KnownHosts);
    while (i.hasNext()) {
        i.next();
        startPollingComputer(i.value());
    }
}

// Must hold m_Lock for write
void ComputerManager::startPollingComputer(NvComputer* computer)
{
    if (m_PollingRef == 0) {
        return;
    }

    ComputerPollingEntry* pollingEntry;

    if (!m_PollEntries.contains(computer->uuid)) {
        pollingEntry = m_PollEntries[computer->uuid] = new ComputerPollingEntry();
    }
    else {
        pollingEntry = m_PollEntries[computer->uuid];
    }

    if (!pollingEntry->isActive()) {
        PcMonitorThread* thread = new PcMonitorThread(computer);
        connect(thread, &PcMonitorThread::computerStateChanged,
                this, &ComputerManager::handleComputerStateChanged);
        pollingEntry->setActiveThread(thread);
        thread->start();
    }
}

void ComputerManager::handleMdnsServiceResolved(MdnsPendingComputer* computer,
                                                QVector<QHostAddress>& addresses)
{
    QHostAddress v6Global = getBestGlobalAddressV6(addresses);
    bool added = false;

    // Add the host using the IPv4 address
    for (const QHostAddress& address : std::as_const(addresses)) {
        if (address.protocol() == QAbstractSocket::IPv4Protocol) {
            // NB: We don't just call addNewHost() here with v6Global because the IPv6
            // address may not be reachable (if the user hasn't installed the IPv6 helper yet
            // or if this host lacks outbound IPv6 capability). We want to add IPv6 even if
            // it's not currently reachable.
            addNewHost(NvAddress(address, computer->port()),
                       true, computer->hostname(),
                       NvAddress(v6Global, computer->port()));
            added = true;
            break;
        }
    }

    if (!added) {
        // If we get here, there wasn't an IPv4 address so we'll do it v6-only
        for (const QHostAddress& address : std::as_const(addresses)) {
            if (address.protocol() == QAbstractSocket::IPv6Protocol) {
                // Use a link-local or site-local address for the "local address"
                if (address.isInSubnet(QHostAddress("fe80::"), 10) ||
                        address.isInSubnet(QHostAddress("fec0::"), 10) ||
                        address.isInSubnet(QHostAddress("fc00::"), 7)) {
                    addNewHost(NvAddress(address, computer->port()),
                               true, computer->hostname(),
                               NvAddress(v6Global, computer->port()));
                    break;
                }
            }
        }
    }

    m_PendingResolution.removeOne(computer);
    computer->deleteLater();
}

void ComputerManager::saveHost(NvComputer *computer)
{
    // A broker lease bookmark is never persisted
    if (computer->brokerLease) {
        return;
    }

    // If no serializable properties changed, don't bother saving hosts
    QMutexLocker lock(&m_DelayedFlushMutex);
    QReadLocker computerLock(&computer->lock);
    if (!m_LastSerializedHosts.value(computer->uuid).isEqualSerialized(*computer)) {
        // Queue a request for a delayed flush to QSettings outside of the lock
        computerLock.unlock();
        lock.unlock();
        saveHosts();
    }
}

void ComputerManager::handleComputerStateChanged(NvComputer* computer)
{
    emit computerStateChanged(computer);

    // Save updates to this host
    saveHost(computer);
}

QVector<NvComputer*> ComputerManager::getComputers()
{
    QReadLocker lock(&m_Lock);

    // Return a sorted host list
    auto hosts = QVector<NvComputer*>::fromList(m_KnownHosts.values());
    std::stable_sort(hosts.begin(), hosts.end(), [](const NvComputer* host1, const NvComputer* host2) {
        return host1->name.toLower() < host2->name.toLower();
    });
    return hosts;
}

class DeferredHostDeletionTask : public QRunnable
{
public:
    DeferredHostDeletionTask(ComputerManager* cm, NvComputer* computer)
        : m_Computer(computer),
          m_ComputerManager(cm) {}

    void run()
    {
        ComputerPollingEntry* pollingEntry;

        // Only do the minimum amount of work while holding the writer lock.
        // We must release it before calling saveHosts().
        {
            QWriteLocker lock(&m_ComputerManager->m_Lock);

            pollingEntry = m_ComputerManager->m_PollEntries.take(m_Computer->uuid);

            m_ComputerManager->m_KnownHosts.remove(m_Computer->uuid);
        }

        // Persist the new host list with this computer deleted
        m_ComputerManager->saveHosts();

        // Delete the polling entry first. This will stop all polling threads too.
        delete pollingEntry;

        // Finally, delete the computer itself. This must be done
        // last because the polling thread might be using it.
        delete m_Computer;
    }

private:
    NvComputer* m_Computer;
    ComputerManager* m_ComputerManager;
};

void ComputerManager::deleteHost(NvComputer* computer)
{
    {
        QReadLocker lock(&computer->lock);
        if (computer->brokerLease) {
            // Remote access bookmarks are only ever retired, never deleted.
            lock.unlock();
            retireBrokerHosts();
            return;
        }
    }

    {
        QMutexLocker credentialLock(&m_ReconnectCredentialLock);
        auto credentials = m_ReconnectCredentials.find(computer);
        if (credentials != m_ReconnectCredentials.end()) {
            credentials.value().second.fill(QChar('\0'));
            m_ReconnectCredentials.erase(credentials);
        }
    }

    // Punt to a worker thread to avoid stalling the
    // UI while waiting for the polling thread to die
    QThreadPool::globalInstance()->start(new DeferredHostDeletionTask(this, computer));
}

void ComputerManager::renameHost(NvComputer* computer, QString name)
{
    {
        QWriteLocker lock(&computer->lock);

        computer->name = name;
        computer->hasCustomName = true;
    }

    // Notify the UI of the state change
    handleComputerStateChanged(computer);
}

void ComputerManager::clientSideAttributeUpdated(NvComputer* computer)
{
    // Notify the UI of the state change
    handleComputerStateChanged(computer);
}

void ComputerManager::handleAboutToQuit()
{
    QReadLocker lock(&m_Lock);

    // Interrupt polling threads immediately, so they
    // avoid making additional requests while quitting
    for (ComputerPollingEntry* entry : std::as_const(m_PollEntries)) {
        entry->interrupt();
    }
}

class PendingAuthenticationTask : public QObject, public QRunnable
{
    Q_OBJECT

public:
    PendingAuthenticationTask(ComputerManager* computerManager, NvComputer* computer,
                              QString username, QString password, QString matchedDesktopMode, int matchedDesktopScale,
                              bool allowTakeoverPrompt)
        : m_ComputerManager(computerManager),
          m_Computer(computer),
          m_Username(std::move(username)),
          m_Password(std::move(password)),
          m_MatchedDesktopMode(std::move(matchedDesktopMode)),
          m_MatchedDesktopScale(matchedDesktopScale),
          m_TakeoverDecision(allowTakeoverPrompt ? AuthenticationTakeover::create() : AuthenticationTakeover()),
          m_TrustDecision(allowTakeoverPrompt ? AuthenticationTakeover::create() : AuthenticationTakeover())
    {
        connect(this, &PendingAuthenticationTask::authenticationCompleted,
                computerManager, &ComputerManager::authenticationCompleted);
        qRegisterMetaType<AuthenticationTakeover>();
        connect(this, &PendingAuthenticationTask::authenticationTakeoverRequested,
                computerManager, &ComputerManager::authenticationTakeoverRequested);
        connect(this, &PendingAuthenticationTask::authenticationCancelled,
                computerManager, &ComputerManager::authenticationCancelled);
        connect(this, &PendingAuthenticationTask::authenticationTrustRequested,
                computerManager, &ComputerManager::authenticationTrustRequested);
        // Register before starting the worker. Shutdown may occur while TLS
        // authentication is still in progress, before a conflict is received.
        if (m_TakeoverDecision) {
            connect(qApp, &QCoreApplication::aboutToQuit, this,
                    [decision = m_TakeoverDecision] { decision->respond(false); }, Qt::DirectConnection);
            connect(qApp, &QCoreApplication::aboutToQuit, this,
                    [decision = m_TrustDecision] { decision->respond(false); }, Qt::DirectConnection);
        }
    }

    ~PendingAuthenticationTask()
    {
        m_Password.fill(QChar('\0'));
        m_Password.clear();
    }

signals:
    // rejection: 0 = not a credential refusal, 1 = PAM denied the credentials
    void authenticationCompleted(NvComputer* computer, QString error, int rejection);
    void authenticationTakeoverRequested(NvComputer* computer, AuthenticationTakeover decision);
    void authenticationTrustRequested(NvComputer* computer, QString endpoint, QString previousKey,
                                      QString replacementKey, AuthenticationTakeover decision);
    void authenticationCancelled(NvComputer* computer);

private:
    void run()
    {
        try {
            // An explicit sign-in starts a new conversation, not a request
            // authorized with a previous (possibly expired) session token.
            NvAddress address;
            NvAddress trustAddress;
            bool leased;
            QString leasePin;
            {
                QReadLocker lock(&m_Computer->lock);
                if (m_Computer->brokerRetired) {
                    throw GfeHttpResponseException(401, "The remote connection has ended");
                }
                address = m_Computer->activeAddress;
                trustAddress = m_Computer->manualAddress.isNull() ? address : m_Computer->manualAddress;
                leased = m_Computer->brokerLease;
                leasePin = m_Computer->brokerHostCertSha256;
            }
            NvHTTP http(address);
            if (leased) {
                // Pin from the bookmark itself, never only from the global
                // table: a lease retired (and its relay port re-leased) since
                // the check above must not leave this sign-in unpinned.
                http.setPinnedCertificateSha256(leasePin);
                if (!http.isCertificatePinned()) {
                    throw GfeHttpResponseException(401, "The remote connection has ended");
                }
            }
            http.setTrustAddress(trustAddress);
            if (m_TrustDecision) http.setTrustPrompt([this](const HostIdentityChangedException& change) {
                emit authenticationTrustRequested(m_Computer, change.endpoint,
                    HostTrustStore::displayFingerprint(change.previousKey),
                    HostTrustStore::displayFingerprint(change.replacementKey), m_TrustDecision);
                return m_TrustDecision->wait();
            });
            bool greeter = false;
            const QString token = http.authenticate(m_Username, m_Password, &greeter);
            NvComputer authenticated(http, http.getServerInfo(NvHTTP::NVLL_NONE));
            {
                QWriteLocker lock(&m_Computer->lock);
                if (m_Computer->manualBookmark) m_Computer->serverUuid = authenticated.uuid;
            }
            if (!m_Computer->acceptsServerUuid(authenticated.uuid))
                throw GfeHttpResponseException(409, "Workstation identity changed. Recreate its bookmark.");
            m_Computer->update(authenticated, address);
            NvOutputTopology topology;
            bool topologySupported;
            bool macDesktop;
            QString desktopMode;
            QString appleEncodingMode;
            {
                QReadLocker lock(&m_Computer->lock);
                topologySupported = NvOutputTopology::supportsDescription(
                            m_Computer->plankTopologyVersion, m_Computer->plankFeatureFlags);
                macDesktop = m_Computer->plankFeatureFlags == NvOutputTopology::FixedCaptureFlags;
                desktopMode = m_MatchedDesktopMode.isEmpty() ? m_Computer->plankVirtualMode1 : m_MatchedDesktopMode;
                appleEncodingMode = StreamingPreferences::plankAppleEncodingMode(m_Computer->plankVideoProfile);
            }
            if (topologySupported) {
                try {
                    topology = macDesktop ? http.prepareMacDisplay(desktopMode, appleEncodingMode, m_MatchedDesktopScale) : http.getOutputTopology();
                } catch (const MacSessionActiveException& conflict) {
                    // Only a fresh user-initiated GUI connection may request
                    // consent. CLI and automatic reconnect never evict a peer.
                    if (!m_TakeoverDecision) throw;
                    emit authenticationTakeoverRequested(m_Computer, m_TakeoverDecision);
                    const bool accepted = m_TakeoverDecision->wait();
                    if (!accepted) {
                        emit authenticationCancelled(m_Computer);
                        return;
                    }
                    topology = http.prepareMacDisplay(desktopMode, appleEncodingMode,
                                                      m_MatchedDesktopScale, conflict.sessionId());
                }
            }
            const QVector<NvApp> apps = http.getAppList();
            if (!m_ComputerManager->rememberPlankReconnectCredentials(
                        m_Computer, m_Username, std::move(m_Password))) {
                throw GfeHttpResponseException(401, "The remote connection has ended");
            }
            m_Password.fill(QChar('\0'));
            m_Password.clear();
            {
                QWriteLocker lock(&m_Computer->lock);
                if (m_Computer->brokerRetired) {
                    throw GfeHttpResponseException(401, "The remote connection has ended");
                }
                m_Computer->sessionToken = token;
                m_Computer->sessionIdentityKey = http.hostIdentityKey();
                m_Computer->authorizationState = NvComputer::AS_AUTHORIZED;
                if (topologySupported) {
                    m_Computer->outputTopology = topology;
                    qInfo() << "PLANK retained scaling mode"
                            << m_Computer->plankScalingMode
                            << "for topology generation" << topology.generation;
                }
                m_Computer->updateAppList(apps);
            }
            m_Computer->rememberAuthenticatedUsername(m_Username, trustAddress);
            m_ComputerManager->rememberBrokerUsername(m_Computer, m_Username);
            m_ComputerManager->clientSideAttributeUpdated(m_Computer);
            emit authenticationCompleted(m_Computer, nullptr, 0);
        } catch (const PlankCredentialsRejectedException& error) {
            m_Password.fill(QChar('\0'));
            m_Password.clear();
            emit authenticationCompleted(m_Computer, error.toQString(), 1);
        } catch (const GfeHttpResponseException& error) {
            m_Password.fill(QChar('\0'));
            m_Password.clear();
            emit authenticationCompleted(m_Computer, error.toQString(), 0);
        } catch (const QtNetworkReplyException& error) {
            m_Password.fill(QChar('\0'));
            m_Password.clear();
            if (error.getError() == QNetworkReply::OperationCanceledError)
                emit authenticationCancelled(m_Computer);
            else emit authenticationCompleted(m_Computer, error.toQString(), 0);
        }
    }

    ComputerManager* m_ComputerManager;
    NvComputer* m_Computer;
    QString m_Username;
    QString m_Password;
    QString m_MatchedDesktopMode;
    int m_MatchedDesktopScale;
    AuthenticationTakeover m_TakeoverDecision;
    AuthenticationTakeover m_TrustDecision;
};

void ComputerManager::authenticateHost(NvComputer* computer, QString username,
                                       QString password, bool allowTakeoverPrompt)
{
    QString matchedMode;
    int matchedScale = 1;
    Q_ASSERT(QThread::currentThread() == qApp->thread());
    // Settings on Auto (remote access) must be resolved before sign-in: a
    // Mac host prepares its display for the chosen profile while signing in.
    prepareStreamSettings(computer, false);
    const auto clientOutputs = ClientDisplays::snapshot();
    ClientDisplays::Selection clientSelection;
    {
        QWriteLocker lock(&computer->lock);
        clientSelection = ClientDisplays::resolve(computer->plankClientDisplays,
                                                  clientOutputs, ClientDisplays::currentScreenName());
        computer->plankSessionClientDisplays = clientSelection.names;
        computer->plankSessionTargetDisplay = clientSelection.target;
        computer->plankSessionDisplayNotice = clientSelection.notice;
    }
    bool matchMac;
    {
        QReadLocker lock(&computer->lock);
        matchMac = computer->plankCaptureSource == StreamingPreferences::PLANK_CAPTURE_SCREENCAPTUREKIT &&
                computer->plankHostLayout == NvOutputTopology::MatchClientHostLayout;
    }
    if (matchMac) {
        // Snapshot on the GUI thread before authentication. On macOS use the
        // current backing pixels AND logical size used by Session. Panel-native
        // pixels alone lose the user's Retina "Looks like" setting.
        Q_ASSERT(QThread::currentThread() == qApp->thread());
        QVector<NvClientDisplay> displays;
#ifdef Q_OS_DARWIN
        CGDirectDisplayID ids[16];
        uint32_t count = 0;
        if (CGGetActiveDisplayList(16, ids, &count) == kCGErrorSuccess) {
            for (uint32_t index = 0; index < count; ++index) {
                QSize mode;
                QRect safeArea;
                if (!MacDisplays::currentMode(ids[index], mode, safeArea,
                        m_Prefs->windowMode != StreamingPreferences::WM_WINDOWED &&
                        MacDisplayGeometry::useNativeFullscreen(count))) {
                    displays.clear();
                    break;
                }
                displays.append({safeArea, mode, mode});
            }
        }
#else
        for (const auto& output : clientOutputs) {
            if (clientSelection.names.contains(output.name))
                displays.append({output.bounds, output.pixels, {}, output.name == clientSelection.target});
        }
#endif
        QString error;
        matchedMode = NvOutputTopology::resolveMacClientDisplayMode(displays, &error, &matchedScale);
        if (matchedMode.isEmpty()) {
            password.fill(QChar('\0'));
            // Preserve the asynchronous completion contract even for local
            // validation errors, so callers can finish opening their wait UI.
            QMetaObject::invokeMethod(this, [this, computer, error]() {
                emit authenticationCompleted(computer, error, 0);
            }, Qt::QueuedConnection);
            return;
        }
    }
    PendingAuthenticationTask* authentication = new PendingAuthenticationTask(
        this, computer, std::move(username), std::move(password), matchedMode, matchedScale, allowTakeoverPrompt);
    QThreadPool::globalInstance()->start(authentication);
}

bool ComputerManager::rememberPlankReconnectCredentials(
        NvComputer* computer, QString username, QString password)
{
    QMutexLocker lock(&m_ReconnectCredentialLock);
    if (m_RetiredForCredentials.contains(computer)) {
        // A retired remote bookmark never receives credentials.
        password.fill(QChar('\0'));
        return false;
    }
    auto existing = m_ReconnectCredentials.find(computer);
    if (existing != m_ReconnectCredentials.end()) {
        existing.value().second.fill(QChar('\0'));
    }
    m_ReconnectCredentials.insert(computer,
                                  qMakePair(std::move(username), std::move(password)));
    return true;
}

QString ComputerManager::rememberedUsername(NvComputer* computer)
{
    if (computer == nullptr) {
        return QString();
    }
    QString hostId;
    {
        QReadLocker lock(&computer->lock);
        if (!computer->brokerLease) {
            lock.unlock();
            return computer->rememberedUsername();
        }
        hostId = computer->brokerHostId;
    }
    QSettings settings;
    QString username;
    if (PlankClientPolicy().rememberUsername() && brokerHostIdUsable(hostId)) {
        username = settings.value(brokerUsernameKey(hostId)).toString();
    }
    if (username.isEmpty()) {
        // Nothing stored for this workstation: offer the broker sign-in name
        // (BrokerController keeps it as broker/last-username).
        username = settings.value(QStringLiteral("broker/last-username")).toString();
    }
    return username;
}

void ComputerManager::rememberBrokerUsername(NvComputer* computer, const QString& username)
{
    QString hostId;
    {
        QReadLocker lock(&computer->lock);
        if (!computer->brokerLease || computer->brokerRetired) {
            return;
        }
        hostId = computer->brokerHostId;
    }
    if (!brokerHostIdUsable(hostId) || username.isEmpty() || username.size() > 256) {
        return;
    }
    QSettings settings;
    if (PlankClientPolicy().rememberUsername()) {
        settings.setValue(brokerUsernameKey(hostId), username);
    }
    else {
        settings.remove(brokerUsernameKey(hostId));
    }
}

bool ComputerManager::takePlankReconnectCredentials(
        NvComputer* computer, QString& username, QString& password)
{
    QMutexLocker lock(&m_ReconnectCredentialLock);
    auto existing = m_ReconnectCredentials.find(computer);
    if (existing == m_ReconnectCredentials.end()) {
        return false;
    }
    username = std::move(existing.value().first);
    password = std::move(existing.value().second);
    m_ReconnectCredentials.erase(existing);
    return !username.isEmpty() && !password.isEmpty();
}

void ComputerManager::stopPollingAsync()
{
    QWriteLocker lock(&m_Lock);

    Q_ASSERT(m_PollingRef > 0);
    if (--m_PollingRef > 0) {
        return;
    }

    // Delete machines that haven't been resolved yet
    while (!m_PendingResolution.isEmpty()) {
        MdnsPendingComputer* computer = m_PendingResolution.first();
        computer->deleteLater();
        m_PendingResolution.removeFirst();
    }

    // Delete the browser and server to stop discovery and refresh polling
    delete m_MdnsBrowser;
    m_MdnsBrowser = nullptr;
    m_MdnsServer.reset();

    // Interrupt all threads, but don't wait for them to terminate
    for (ComputerPollingEntry* entry : std::as_const(m_PollEntries)) {
        entry->interrupt();
    }
}

class HostPlatformProbe : public QObject, public QRunnable
{
    Q_OBJECT
public:
    explicit HostPlatformProbe(NvAddress address) : m_Address(std::move(address)) {}
    void run() override {
        int platform = 0;
        int displayPolicy = -1;
        try {
            NvHTTP http(m_Address);
            const QString info = http.getServerInfo(NvHTTP::NVLL_NONE, true);
            if (NvHTTP::getXmlString(info, "PlankAuth") == QLatin1String("1") &&
                    NvHTTP::getXmlString(info, "PlankHostMetadataVersion") == QLatin1String("1")) {
                platform = NvOutputTopology::hostPlatform(
                    NvHTTP::getXmlString(info, "PlankTopologyVersion").toInt(),
                    NvHTTP::getXmlString(info, "PlankFeatureFlags").toInt(),
                    NvHTTP::getXmlString(info, "PlankCaptureSources"));
                displayPolicy = NvOutputTopology::hostDisplayPolicy(
                    NvHTTP::getXmlString(info, "PlankDisplayPolicyVersion").toInt(),
                    NvHTTP::getXmlString(info, "PlankDisplayPolicy"));
            }
        } catch (const GfeHttpResponseException&) {
        } catch (const QtNetworkReplyException&) {
        }
        emit completed(platform, displayPolicy);
    }
signals:
    void completed(int platform, int displayPolicy);
private:
    NvAddress m_Address;
};

int ComputerManager::probeHostPlatform(QString address)
{
    Q_ASSERT(QThread::currentThread() == thread());
    NvAddress parsed;
    if (!parseManualAddress(address, parsed)) return -1;
    if (m_HostPlatformProbePending) return 0;
    m_HostPlatformProbePending = true;
    // Bounded requests, no unbounded per-keystroke worker queue. Responses are
    // only a UI hint, never a certificate pin or an authentication decision.
    if (m_HostPlatformProbeSequence == std::numeric_limits<int>::max()) m_HostPlatformProbeSequence = 0;
    const int requestId = ++m_HostPlatformProbeSequence;
    auto* task = new HostPlatformProbe(parsed);
    connect(task, &HostPlatformProbe::completed, this, [this, requestId, address](int platform, int displayPolicy) {
        m_HostPlatformProbePending = false;
        emit hostPlatformDetected(requestId, address, platform, displayPolicy);
    }, Qt::QueuedConnection);
    QThreadPool::globalInstance()->start(task);
    return requestId;
}

QStringList ComputerManager::plankVirtualModeChoices() const
{
    QStringList choices = NvOutputTopology::qualifiedVirtualModes();
    for (QString& choice : choices) {
        choice.replace(QLatin1Char('x'), QChar(0x00D7));
    }
    return choices;
}

void ComputerManager::addNewHostManually(QString address, QString nickname,
                                         int hostLayoutChoice, int virtualMode1Choice,
                                         int virtualMode2Choice,
                                         int scalingChoice, int videoProfile,
                                         int captureSource,
                                         QVariantList profileBitrates,
                                         QString clientDisplays)
{
    NvAddress manualAddress;
    const QString hostLayout = captureSource == StreamingPreferences::PLANK_CAPTURE_SCREENCAPTUREKIT && hostLayoutChoice != 0 ?
                QStringLiteral("fixed") : hostLayoutFromChoice(hostLayoutChoice);
    const QString virtualMode1 = virtualModeFromChoice(virtualMode1Choice);
    const QString virtualMode2 = virtualModeFromChoice(virtualMode2Choice);
    const QString scalingMode = scalingFromChoice(scalingChoice);
    QVector<int> profileBitratesKbps;
    if (ClientDisplays::validChoice(clientDisplays) && parseManualAddress(address, manualAddress) &&
            !hostLayout.isEmpty() && !virtualMode1.isEmpty() &&
            !virtualMode2.isEmpty() &&
            !scalingMode.isEmpty() &&
            StreamingPreferences::isPlankProfileValidForCaptureSource(
                videoProfile, captureSource) &&
            virtualModesValidForProfile(hostLayout, virtualMode1,
                                        virtualMode2, videoProfile) &&
            parseProfileBitrates(profileBitrates, true,
                                 profileBitratesKbps)) {
        if (nickname.trimmed().isEmpty()) {
            nickname = manualAddress.address();
        }

        // Add always creates a distinct configuration. Only Edit may change
        // an existing bookmark; the Host address is not a bookmark identity.
        auto* bookmark = new NvComputer(manualAddress, nickname.trimmed(), videoProfile,
                                        captureSource, profileBitratesKbps);
        bookmark->plankScalingMode = scalingMode;
        bookmark->plankClientDisplays = clientDisplays;
        bookmark->plankHostLayout = hostLayout;
        bookmark->plankVirtualMode1 = virtualMode1;
        bookmark->plankVirtualMode2 = virtualMode2;
        {
            QWriteLocker lock(&m_Lock);
            m_KnownHosts[bookmark->uuid] = bookmark;
            startPollingComputer(bookmark);
        }
        saveHosts();
        emit computerStateChanged(bookmark);
        emit computerAddCompleted(true);
    }
    else {
        emit computerAddCompleted(false);
    }
}

// A retired broker bookmark leaves the host list, the polling table and the
// pinned-endpoint table at once, but the NvComputer object itself is kept
// until exit: a Session may still point at it, and a pointer must never be
// reused (reconnect credentials are keyed by it). One small object per lease.
// The object keeps its pin (brokerHostCertSha256) so that anything still
// running against it stays pinned.
void ComputerManager::retireBrokerHosts()
{
    QVector<NvComputer*> retired;
    {
        QWriteLocker lock(&m_Lock);
        m_BrokerTargetUuid.clear();
        for (auto it = m_KnownHosts.begin(); it != m_KnownHosts.end();) {
            NvComputer* computer = it.value();
            if (!computer->brokerLease) {
                ++it;
                continue;
            }
            // First: nothing may be stored on it or sent from it any more.
            {
                QWriteLocker computerLock(&computer->lock);
                computer->brokerRetired = true;
                computer->sessionToken.fill(QChar('\0'));
                computer->sessionToken.clear();
                computer->sessionIdentityKey.clear();
                computer->authorizationState = NvComputer::AS_UNAUTHORIZED;
            }
            retired.append(computer);
            it = m_KnownHosts.erase(it);
        }
    }

    if (retired.isEmpty()) {
        return;
    }

    // Second: stop polling it (the interrupt is immediate; the threads are
    // reaped on the thread pool below).
    QVector<ComputerPollingEntry*> entries;
    {
        QWriteLocker lock(&m_Lock);
        for (NvComputer* computer : std::as_const(retired)) {
            m_RetiredBrokerHosts.append(computer);
            if (ComputerPollingEntry* entry = m_PollEntries.take(computer->uuid)) {
                entry->interrupt();
                entries.append(entry);
            }
        }
    }

    // Third: unregister the pin, and forget any reconnect credentials. The
    // blocklist keeps an in-flight sign-in from storing new ones.
    for (NvComputer* computer : std::as_const(retired)) {
        NvHTTP::unregisterPinnedEndpoint(computer->manualAddress);
    }
    {
        QMutexLocker credentialLock(&m_ReconnectCredentialLock);
        for (NvComputer* computer : std::as_const(retired)) {
            m_RetiredForCredentials.insert(computer);
            auto credentials = m_ReconnectCredentials.find(computer);
            if (credentials != m_ReconnectCredentials.end()) {
                credentials.value().second.fill(QChar('\0'));
                m_ReconnectCredentials.erase(credentials);
            }
        }
    }

    // Tell the host list before anything is torn down.
    emit computerListChanged();

    // Stopping the polling threads can block: do it off the UI thread.
    class PollingEntryDisposal : public QRunnable
    {
    public:
        explicit PollingEntryDisposal(QVector<ComputerPollingEntry*> entries)
            : m_Entries(std::move(entries)) {}
        void run() override
        {
            qDeleteAll(m_Entries);
        }
    private:
        QVector<ComputerPollingEntry*> m_Entries;
    };
    QThreadPool::globalInstance()->start(new PollingEntryDisposal(std::move(entries)));
}

QString ComputerManager::addBrokerHost(QString hostId, QString endpoint, int port,
                                       QString nickname, QString hostCertSha256)
{
    if (endpoint.trimmed().isEmpty() || port < 1 || port > 65535 ||
            hostCertSha256.trimmed().isEmpty()) {
        return tr("The remote access server returned an unusable endpoint.");
    }

    // Every lease starts from nothing: earlier broker bookmarks (and their
    // tokens and pins) are retired, never reused by address.
    retireBrokerHosts();

    const NvAddress address(endpoint.trimmed(), static_cast<uint16_t>(port));
    // Only the broker's own workstation name may identify a saved bookmark;
    // never the leased relay endpoint used as a fallback nickname.
    const QString brokerName = nickname.trimmed();
    if (nickname.trimmed().isEmpty()) {
        nickname = address.address();
    }

    NvComputer* bookmark = nullptr;
    {
        QWriteLocker lock(&m_Lock);
        // Always a pinned lease bookmark, even when a saved bookmark already
        // uses this address and port (the office LAN route of a "direct"
        // lease): connecting through the saved one would trust whatever its
        // own trust store says (or enrol on first use) instead of the
        // certificate the broker vouched for. While the lease lasts the pin
        // applies to that address:port for every bookmark.

        bookmark = new NvComputer(address, nickname.trimmed(),
                                  StreamingPreferences::PLANK_PROFILE_H264_10BIT_444,
                                  StreamingPreferences::PLANK_CAPTURE_NVFBC_8BIT,
                                  StreamingPreferences::plankDefaultProfileBitrates());
        // Stream settings. Precedence: the user's settings for this
        // workstation, then a saved bookmark for the same workstation (by
        // name; by host uuid once it has been polled), then Auto. Memory
        // only: the transient bookmark is never persisted.
        StreamBundle bundle;
        int source = 1;
        if (loadExplicitBundle(hostId, bundle)) {
            source = 3;
        }
        else if (!brokerName.isEmpty() &&
                 findSavedBundle(m_KnownHosts, {brokerName}, QString(), bundle)) {
            source = 2;
            importBundleOnce(hostId, bundle);
        }
        applyBundle(bookmark, bundle);
        bookmark->brokerSettingsSource = source;
        bookmark->brokerLease = true;
        bookmark->brokerHostId = hostId;
        bookmark->brokerHostCertSha256 = hostCertSha256.trimmed().toLower();
        {
            // What this workstation was last seen as, until its serverinfo
            // settles (Auto must not rank the Linux list for a Windows host).
            int cachedFlags = 0;
            loadCachedCaps(hostId, bookmark->brokerCachedPlatform, cachedFlags);
        }
        NvHTTP::registerPinnedEndpoint(address, bookmark->brokerHostCertSha256);
        m_KnownHosts[bookmark->uuid] = bookmark;
        m_BrokerTargetUuid = bookmark->uuid;
        startPollingComputer(bookmark);
    }

    emit computerStateChanged(bookmark);
    return QString();
}

QVariantMap ComputerManager::brokerHostSettings(QString hostId, QString hostName)
{
    QVariantMap map;
    if (!brokerHostIdUsable(hostId)) {
        return map;
    }
    StreamBundle bundle;
    QString source = QStringLiteral("auto");
    int platform = HostPlatformUnknown;
    int flags = 0;
    refreshScreenPixels();
    loadCachedCaps(hostId, platform, flags);
    {
        QReadLocker lock(&m_Lock);
        for (NvComputer* c : std::as_const(m_KnownHosts)) {
            QReadLocker computerLock(&c->lock);
            if (c->brokerLease && !c->brokerRetired && c->brokerHostId == hostId &&
                    hostPlatformOf(*c) != HostPlatformUnknown) {
                platform = hostPlatformOf(*c);
                flags = c->plankFeatureFlags;
            }
        }
        if (loadExplicitBundle(hostId, bundle)) {
            source = QStringLiteral("saved");
        }
        else if (!hostName.trimmed().isEmpty() &&
                 findSavedBundle(m_KnownHosts, {hostName}, QString(), bundle)) {
            source = QStringLiteral("inherited");
        }
    }
    int prefProfile = -1, prefCapture = -1;
    QString lastResult;
    loadAutoResult(QStringLiteral("broker"), hostId, prefProfile, prefCapture, lastResult);
    const AutoChoice choice = computeAutoChoice(
                platform, flags, 0, prefProfile, prefCapture, 0, bundle.autoMask,
                bundle.profile, bundle.capture, bundle.vm1,
                bitrateForProfile(bundle.bitrates, bundle.profile));
    // Show Auto's pick in the controls that are on Auto.
    if (bundle.autoMask & (NvComputer::AUTO_CAPTURE | NvComputer::AUTO_PROFILE)) {
        bundle.profile = choice.profile;
        bundle.capture = choice.capture;
        bundle.layout = layoutForCapture(bundle.layout, choice.capture);
    }
    if (bundle.autoMask & NvComputer::AUTO_RESOLUTION) {
        bundle.vm1 = choice.vm1;
        bundle.layout = autoHostLayout(bundle.layout, choice);
    }
    map.insert(QStringLiteral("source"), source);
    map.insert(QStringLiteral("autoMask"), bundle.autoMask);
    map.insert(QStringLiteral("scalingChoice"),
               bundle.scaling == NvOutputTopology::NativeScalingMode ? 0 : 1);
    map.insert(QStringLiteral("hostLayoutChoice"), hostLayoutToChoice(bundle.layout));
    map.insert(QStringLiteral("virtualMode1Choice"),
               NvOutputTopology::qualifiedVirtualModes().indexOf(bundle.vm1));
    map.insert(QStringLiteral("virtualMode2Choice"),
               NvOutputTopology::qualifiedVirtualModes().indexOf(bundle.vm2));
    map.insert(QStringLiteral("videoProfile"), bundle.profile);
    map.insert(QStringLiteral("captureSource"), bundle.capture);
    map.insert(QStringLiteral("clientDisplays"), bundle.clientDisplays);
    map.insert(QStringLiteral("profileBitratesKbps"),
               StreamingPreferences::plankProfileBitratesToVariantList(bundle.bitrates));
    // 0 unknown, 1 Linux, 2 macOS, 3 Windows (as PlankCaptureSourceBox.hostPlatform).
    map.insert(QStringLiteral("hostPlatform"), platform);
    map.insert(QStringLiteral("autoSummary"), bundle.autoMask != 0 ? choice.summary : QString());
    map.insert(QStringLiteral("lastResult"), lastResult);
    return map;
}

bool ComputerManager::saveBrokerHostSettings(QString hostId, int scalingChoice,
                                             int hostLayoutChoice,
                                             int virtualMode1Choice,
                                             int virtualMode2Choice,
                                             int videoProfile, int captureSource,
                                             QVariantList profileBitratesKbps,
                                             int autoMask, QString clientDisplays)
{
    if (!brokerHostIdUsable(hostId)) {
        return false;
    }
    StreamBundle b;
    b.scaling = scalingFromChoice(scalingChoice);
    b.layout = captureSource == StreamingPreferences::PLANK_CAPTURE_SCREENCAPTUREKIT &&
            hostLayoutChoice != 0 ? QStringLiteral("fixed") : hostLayoutFromChoice(hostLayoutChoice);
    b.vm1 = virtualModeFromChoice(virtualMode1Choice);
    b.vm2 = virtualModeFromChoice(virtualMode2Choice);
    b.profile = videoProfile;
    b.capture = captureSource;
    b.autoMask = autoMask;
    b.clientDisplays = clientDisplays.isEmpty() ? QStringLiteral("current") : clientDisplays;
    if (b.scaling.isEmpty() || b.layout.isEmpty() || b.vm1.isEmpty() || b.vm2.isEmpty() ||
            !parseProfileBitrates(profileBitratesKbps, false, b.bitrates) ||
            !bundleValid(b)) {
        return false;
    }

    writeExplicitBundle(hostId, b);

    // A lease for this workstation that is already open takes them too.
    QReadLocker lock(&m_Lock);
    for (NvComputer* c : std::as_const(m_KnownHosts)) {
        bool match;
        {
            QReadLocker computerLock(&c->lock);
            match = c->brokerLease && !c->brokerRetired && c->brokerHostId == hostId;
        }
        if (match) {
            applyBundle(c, b);
            QWriteLocker computerLock(&c->lock);
            c->brokerSettingsSource = 3;
        }
    }
    return true;
}

void ComputerManager::resetBrokerHostSettings(QString hostId)
{
    if (!brokerHostIdUsable(hostId)) {
        return;
    }
    QSettings settings;
    settings.remove(brokerSettingsPrefix(hostId).chopped(1));
}

void ComputerManager::prepareStreamSettings(NvComputer* computer, bool beforeSession)
{
    if (computer == nullptr) {
        return;
    }
    bool lease;
    QString hostId, serverUuid;
    int source, flags, platform;
    bool settled;
    refreshScreenPixels();
    {
        QWriteLocker lock(&computer->lock);
        if (computer->brokerRetired) {
            return;
        }
        if (computer->plankAutoRetryPending) {
            // The failed session already moved Auto to the next combination
            // for this replacement connect: keep it (through a sign-in too,
            // until the replacement Session is created).
            if (beforeSession) {
                computer->plankAutoRetryPending = false;
            }
            return;
        }
        flags = computer->plankFeatureFlags;
        platform = liveHostPlatformOf(*computer);
        settled = livePlatformSettled(*computer);
        lease = computer->brokerLease;
        hostId = computer->brokerHostId;
        serverUuid = computer->serverUuid;
        source = computer->brokerSettingsSource;
    }

    if (lease) {
        // Only a settled answer is remembered: an empty capture list (the
        // host's probe still running) must not record a Windows host as Linux.
        if (settled) {
            saveCachedCaps(hostId, platform, flags);
        }
        if (source == 1 && !serverUuid.isEmpty()) {
            // Nothing explicit or inherited by name: the polled host uuid may
            // still identify a saved bookmark for this workstation.
            StreamBundle bundle;
            bool found;
            {
                QReadLocker lock(&m_Lock);
                found = findSavedBundle(m_KnownHosts, QStringList(), serverUuid, bundle);
            }
            if (found) {
                importBundleOnce(hostId, bundle);
                applyBundle(computer, bundle);
                QWriteLocker lock(&computer->lock);
                computer->brokerSettingsSource = 2;
            }
        }
    }

    // What last worked for this workstation is tried first.
    int prefProfile = -1, prefCapture = -1;
    {
        QString lastSummary;
        QString kind, id;
        {
            QReadLocker readLock(&computer->lock);
            kind = computer->brokerLease ? QStringLiteral("broker") : QStringLiteral("pc");
            id = computer->brokerLease ? computer->brokerHostId : computer->uuid;
        }
        loadAutoResult(kind, id, prefProfile, prefCapture, lastSummary);
    }

    QWriteLocker lock(&computer->lock);
    computer->plankAutoAttempt = 0;
    computer->plankAutoPreferredProfile = prefProfile;
    computer->plankAutoPreferredCapture = prefCapture;
    if (computer->plankAutoMask == 0) {
        computer->plankAutoSummary.clear();
        return;
    }
    const AutoChoice choice = computeAutoChoice(
                hostPlatformOf(*computer), computer->plankFeatureFlags,
                computer->serverCodecModeSupport, prefProfile, prefCapture, 0,
                computer->plankAutoMask, computer->plankVideoProfile,
                computer->plankCaptureSource, computer->plankVirtualMode1,
                bitrateForProfile(computer->plankProfileBitratesKbps,
                                  computer->plankVideoProfile));
    applyAutoChoice(*computer, choice);
    qInfo() << "PLANK" << computer->plankAutoSummary
            << "(capture" << computer->plankCaptureSource << ")";
}

QString ComputerManager::autoPreviewSummary(NvComputer* computer)
{
    if (computer == nullptr) {
        return QString();
    }
    refreshScreenPixels();
    QReadLocker lock(&computer->lock);
    if (computer->plankAutoMask == 0) {
        return QString();
    }
    return computeAutoChoice(
                hostPlatformOf(*computer), computer->plankFeatureFlags,
                computer->serverCodecModeSupport,
                computer->plankAutoPreferredProfile, computer->plankAutoPreferredCapture, 0,
                computer->plankAutoMask, computer->plankVideoProfile,
                computer->plankCaptureSource, computer->plankVirtualMode1,
                bitrateForProfile(computer->plankProfileBitratesKbps,
                                  computer->plankVideoProfile)).summary;
}

bool ComputerManager::advanceAutoSettings(NvComputer* computer)
{
    if (computer == nullptr) {
        return false;
    }
    QWriteLocker lock(&computer->lock);
    if (computer->brokerRetired ||
            !(computer->plankAutoMask & (NvComputer::AUTO_CAPTURE | NvComputer::AUTO_PROFILE)) ||
            !PlankAutoPick::mayAdvance(computer->plankAutoAttempt)) {
        return false;
    }
    // Uses only the screen size cached on the UI thread.
    const AutoChoice choice = computeAutoChoice(
                hostPlatformOf(*computer), computer->plankFeatureFlags,
                computer->serverCodecModeSupport,
                computer->plankAutoPreferredProfile, computer->plankAutoPreferredCapture,
                computer->plankAutoAttempt + 1, computer->plankAutoMask,
                computer->plankVideoProfile, computer->plankCaptureSource,
                computer->plankVirtualMode1,
                bitrateForProfile(computer->plankProfileBitratesKbps,
                                  computer->plankVideoProfile));
    if (!choice.ok) {
        return false;
    }
    // The combination tried first was refused: do not try it first again.
    const bool stale = computer->plankAutoPreferredProfile >= 0;
    const QString kind = computer->brokerLease ? QStringLiteral("broker") : QStringLiteral("pc");
    const QString id = computer->brokerLease ? computer->brokerHostId : computer->uuid;
    computer->plankAutoPreferredProfile = -1;
    computer->plankAutoPreferredCapture = -1;
    if (stale && !id.isEmpty()) {
        QSettings().remove(autoResultPrefix(kind, id).chopped(1));
    }
    ++computer->plankAutoAttempt;
    computer->plankAutoRetryPending = true;
    applyAutoChoice(*computer, choice);
    qInfo() << "PLANK stream settings refused; Auto trying" << computer->plankAutoSummary;
    return true;
}

bool ComputerManager::hostPlatformKnown(NvComputer* computer)
{
    if (computer == nullptr) {
        return true;
    }
    QReadLocker lock(&computer->lock);
    if (!computer->brokerLease || computer->plankAutoMask == 0) {
        return true;
    }
    return livePlatformSettled(*computer) ||
            computer->brokerCachedPlatform != PlankAutoPick::PlatformUnknown;
}

void ComputerManager::rememberWorkingCombination(NvComputer* computer)
{
    if (computer == nullptr) {
        return;
    }
    QString kind, id, summary;
    int profile, capture;
    {
        QReadLocker lock(&computer->lock);
        if (computer->brokerRetired ||
                !(computer->plankAutoMask & (NvComputer::AUTO_CAPTURE | NvComputer::AUTO_PROFILE))) {
            return;
        }
        kind = computer->brokerLease ? QStringLiteral("broker") : QStringLiteral("pc");
        id = computer->brokerLease ? computer->brokerHostId : computer->uuid;
        profile = computer->plankVideoProfile;
        capture = computer->plankCaptureSource;
        summary = computer->plankAutoSummary;
    }
    if (id.isEmpty() || id.size() > 253) {
        return;
    }
    QSettings settings;
    const QString prefix = autoResultPrefix(kind, id);
    settings.setValue(prefix + QStringLiteral("profile"), profile);
    settings.setValue(prefix + QStringLiteral("capture"), capture);
    settings.setValue(prefix + QStringLiteral("summary"), summary);
}

void ComputerManager::resetAutoResult(QString kind, QString id)
{
    if ((kind != QLatin1String("broker") && kind != QLatin1String("pc")) || id.isEmpty()) {
        return;
    }
    QSettings().remove(autoResultPrefix(kind, id).chopped(1));
}

QString ComputerManager::autoResultSummary(QString kind, QString id)
{
    int profile, capture;
    QString summary;
    if ((kind != QLatin1String("broker") && kind != QLatin1String("pc")) ||
            !loadAutoResult(kind, id, profile, capture, summary)) {
        return QString();
    }
    return summary;
}

QString ComputerManager::brokerTargetUuid()
{
    QReadLocker lock(&m_Lock);
    return m_BrokerTargetUuid;
}

void ComputerManager::removeBrokerHosts()
{
    retireBrokerHosts();
}

bool ComputerManager::editManualBookmark(NvComputer* computer, QString address,
                                         QString nickname, QString scalingMode,
                                         QString hostLayout, QString virtualMode1,
                                         QString virtualMode2,
                                         int videoProfile, int captureSource,
                                         const QVariantList& profileBitrates,
                                         const QString& clientDisplays)
{
    NvAddress manualAddress;
    QVector<int> profileBitratesKbps;
    nickname = nickname.trimmed();
    if (captureSource == StreamingPreferences::PLANK_CAPTURE_SCREENCAPTUREKIT && hostLayout != NvOutputTopology::MatchClientHostLayout) {
        hostLayout = QStringLiteral("fixed");
    }
    if (computer == nullptr || nickname.isEmpty() || !ClientDisplays::validChoice(clientDisplays) ||
            !StreamingPreferences::isPlankProfileValidForCaptureSource(
                videoProfile, captureSource) ||
            !parseProfileBitrates(profileBitrates, false,
                                  profileBitratesKbps) ||
            (scalingMode != NvOutputTopology::NativeScalingMode &&
             scalingMode != NvOutputTopology::ScaledSpanMode) ||
            (hostLayout != NvOutputTopology::MatchClientHostLayout &&
             hostLayout != NvOutputTopology::PhysicalHostLayout &&
             hostLayout != NvOutputTopology::SingleHostLayout &&
             hostLayout != NvOutputTopology::DualHorizontalHostLayout &&
             !(hostLayout == QStringLiteral("fixed") && captureSource == StreamingPreferences::PLANK_CAPTURE_SCREENCAPTUREKIT)) ||
            !NvOutputTopology::qualifiedVirtualModes().contains(virtualMode1) ||
            !NvOutputTopology::qualifiedVirtualModes().contains(virtualMode2) ||
            !virtualModesValidForProfile(hostLayout, virtualMode1,
                                         virtualMode2, videoProfile) ||
            !parseManualAddress(address, manualAddress)) {
        return false;
    }

    bool addressChanged;
    {
        QReadLocker computerLock(&computer->lock);
        if (!computer->manualBookmark || computer->brokerLease) {
            return false;
        }
        addressChanged = computer->manualAddress != manualAddress;
    }

    if (addressChanged) {
        {
            QWriteLocker managerLock(&m_Lock);
            auto* pollingEntry = m_PollEntries.value(computer->uuid);
            if (pollingEntry != nullptr) {
                pollingEntry->interrupt();
            }

            computer->updateManualBookmark(manualAddress, nickname, scalingMode,
                                           hostLayout,
                                           virtualMode1, virtualMode2,
                                           videoProfile, captureSource,
                                           profileBitratesKbps, clientDisplays);
            startPollingComputer(computer);
        }

        QMutexLocker credentialLock(&m_ReconnectCredentialLock);
        auto credentials = m_ReconnectCredentials.find(computer);
        if (credentials != m_ReconnectCredentials.end()) {
            credentials.value().second.fill(QChar('\0'));
            m_ReconnectCredentials.erase(credentials);
        }
    }
    else {
        computer->updateManualBookmark(manualAddress, nickname, scalingMode,
                                       hostLayout,
                                       virtualMode1, virtualMode2, videoProfile,
                                       captureSource,
                                       profileBitratesKbps, clientDisplays);
    }

    handleComputerStateChanged(computer);
    return true;
}

class PendingAddTask : public QObject, public QRunnable
{
    Q_OBJECT

public:
    PendingAddTask(ComputerManager* computerManager, QString name, NvAddress address, NvAddress mdnsIpv6Address, bool mdns)
        : m_ComputerManager(computerManager),
          m_Name(name),
          m_Address(address),
          m_MdnsIpv6Address(mdnsIpv6Address),
          m_Mdns(mdns),
          m_AboutToQuit(false)
    {
        connect(this, &PendingAddTask::computerAddCompleted,
                computerManager, &ComputerManager::computerAddCompleted);
        connect(this, &PendingAddTask::computerStateChanged,
                computerManager, &ComputerManager::handleComputerStateChanged);
        connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit,
                this, &PendingAddTask::handleAboutToQuit);
    }

signals:
    void computerAddCompleted(QVariant success);

    void computerStateChanged(NvComputer* computer);

private:
    void handleAboutToQuit()
    {
        m_AboutToQuit = true;
    }

    QString fetchServerInfo(NvHTTP& http)
    {
        QString serverInfo;

        // Do nothing if we're quitting
        if (m_AboutToQuit) {
            return QString();
        }

        try {
            // There's a race condition between GameStream servers reporting presence over
            // mDNS and the HTTPS server being ready to respond to our queries. To work
            // around this issue, we will issue the request again after a few seconds if
            // we see a ServiceUnavailableError error.
            try {
                serverInfo = http.getServerInfo(NvHTTP::NVLL_VERBOSE);
            } catch (const QtNetworkReplyException& e) {
                if (e.getError() == QNetworkReply::ServiceUnavailableError) {
                    qWarning() << "Retrying request in 5 seconds after ServiceUnavailableError";
                    QThread::sleep(5);
                    serverInfo = http.getServerInfo(NvHTTP::NVLL_VERBOSE);
                    qInfo() << "Retry successful";
                }
                else {
                    // Rethrow other errors
                    throw e;
                }
            }
            return serverInfo;
        } catch (...) {
            if (!m_Mdns) {
                emit computerAddCompleted(false);
            }
            return QString();
        }
    }

    void run()
    {
        NvHTTP http(m_Address);

        if (m_Mdns) {
            if (m_MdnsIpv6Address.isNull()) {
                qInfo() << "Processing new PC" << m_Name << "from mDNS with local address" << m_Address.toString();
            }
            else {
                qInfo() << "Processing new PC" << m_Name << "from mDNS with local address" << m_Address.toString()
                        << "and IPv6 address" << m_MdnsIpv6Address.toString();
            }
        }
        else {
            qInfo() << "Processing new PC at" << m_Address.toString() << "from user";
        }

        // Certificate-profile-validated HTTPS discovers the PLANK identity.
        QString serverInfo = fetchServerInfo(http);
        if (serverInfo.isEmpty() && !m_MdnsIpv6Address.isNull()) {
            // Retry using the global IPv6 address if the IPv4 or link-local IPv6 address fails
            http.setAddress(m_MdnsIpv6Address);
            serverInfo = fetchServerInfo(http);
        }
        if (serverInfo.isEmpty()) {
            return;
        }

        // Create the initial host state from discovery data.
        NvComputer* newComputer = new NvComputer(http, serverInfo);

        if (!newComputer->plankAuthentication) {
            qWarning() << "Rejecting a host outside the PLANK protocol";
            delete newComputer;
            if (!m_Mdns) {
                emit computerAddCompleted(false);
            }
            return;
        }

        // Reuse only the in-memory PAM bearer token for this host.
        NvComputer* existingComputer;
        {
            QReadLocker lock(&m_ComputerManager->m_Lock);
            existingComputer = m_ComputerManager->m_KnownHosts.value(newComputer->uuid);
            if (existingComputer == nullptr) {
                for (NvComputer* candidate : m_ComputerManager->m_KnownHosts) {
                    QReadLocker candidateLock(&candidate->lock);
                    if (!candidate->brokerLease && candidate->manualBookmark &&
                            (candidate->serverUuid == newComputer->uuid ||
                             (!m_Mdns && candidate->manualAddress == m_Address))) {
                        existingComputer = candidate;
                        break;
                    }
                }
            }
            QString token;
            QByteArray identityKey;
            if (existingComputer != nullptr) {
                QReadLocker computerLock(&existingComputer->lock);
                token = existingComputer->sessionToken;
                identityKey = existingComputer->sessionIdentityKey;
                http.setTrustAddress(existingComputer->manualAddress.isNull() ? m_Address : existingComputer->manualAddress);
            }
            newComputer->sessionToken = token;
            newComputer->sessionIdentityKey = identityKey;
            if (!token.isEmpty()) {
                newComputer->authorizationState = NvComputer::AS_AUTHORIZED;
            }
            http.setPlankSessionToken(token, identityKey);
        }

        if (!newComputer->sessionToken.isEmpty()) {
            serverInfo = fetchServerInfo(http);
            if (serverInfo.isEmpty()) {
                delete newComputer;
                return;
            }

            NvComputer authenticatedComputer(http, serverInfo);
            newComputer->update(authenticatedComputer);
        }

        // Update addresses depending on the context
        if (m_Mdns) {
            // Only update local address if we actually reached the PC via this address.
            // If we reached it via the IPv6 address after the local address failed,
            // don't store the non-working local address.
            if (http.address() == m_Address) {
                newComputer->localAddress = m_Address;
            }

            if (!m_MdnsIpv6Address.isNull()) {
                Q_ASSERT(QHostAddress(m_MdnsIpv6Address.address()).protocol() == QAbstractSocket::IPv6Protocol);
                newComputer->ipv6Address = m_MdnsIpv6Address;
            }
        }
        else {
            newComputer->manualAddress = m_Address;
        }

        {
            // Check if this PC already exists using opportunistic read lock
            m_ComputerManager->m_Lock.lockForRead();
            NvComputer* existingComputer = m_ComputerManager->m_KnownHosts.value(newComputer->uuid);
            if (existingComputer == nullptr) {
                for (NvComputer* candidate : m_ComputerManager->m_KnownHosts) {
                    QReadLocker candidateLock(&candidate->lock);
                    if (!candidate->brokerLease && candidate->manualBookmark &&
                            (candidate->serverUuid == newComputer->uuid ||
                             (!m_Mdns && candidate->manualAddress == m_Address))) {
                        existingComputer = candidate;
                        break;
                    }
                }
            }

            // If it doesn't already exist, convert to a write lock in preparation for updating.
            //
            // NB: ComputerManager's lock protects the host map itself, not the elements inside.
            // Those are protected by their individual locks. Since we only mutate the map itself
            // when the PC doesn't exist, we need the lock in write-mode for that case only.
            if (existingComputer == nullptr) {
                m_ComputerManager->m_Lock.unlock();
                m_ComputerManager->m_Lock.lockForWrite();

                // Since we had to unlock to lock for write, someone could have raced and added
                // this PC before us. We have to check again whether it already exists.
                existingComputer = m_ComputerManager->m_KnownHosts.value(newComputer->uuid);
            }

            if (existingComputer != nullptr) {
                // Fold it into the existing PC
                bool changed = existingComputer->update(*newComputer);
                delete newComputer;

                // Drop the lock before notifying
                m_ComputerManager->m_Lock.unlock();

                // For non-mDNS clients, let them know it succeeded
                if (!m_Mdns) {
                    emit computerAddCompleted(true);
                }

                // Tell our client if something changed
                if (changed) {
                    qInfo() << existingComputer->name << "is now at" << existingComputer->activeAddress.toString();
                    emit computerStateChanged(existingComputer);
                }
            }
            else {
                // Store this in our active sets
                m_ComputerManager->m_KnownHosts[newComputer->uuid] = newComputer;

                // Start polling if enabled (write lock required)
                m_ComputerManager->startPollingComputer(newComputer);

                // Drop the lock before notifying
                m_ComputerManager->m_Lock.unlock();

                // For non-mDNS clients, let them know it succeeded
                if (!m_Mdns) {
                    emit computerAddCompleted(true);
                }

                // Tell our client about this new PC
                emit computerStateChanged(newComputer);
            }
        }
    }

    ComputerManager* m_ComputerManager;
    QString m_Name;
    NvAddress m_Address;
    NvAddress m_MdnsIpv6Address;
    bool m_Mdns;
    bool m_AboutToQuit;
};

void ComputerManager::addNewHost(NvAddress address, bool mdns, QString name, NvAddress mdnsIpv6Address)
{
    // Punt to a worker thread to avoid stalling the
    // UI while waiting for serverinfo query to complete
    PendingAddTask* addTask = new PendingAddTask(this, name, address, mdnsIpv6Address, mdns);
    QThreadPool::globalInstance()->start(addTask);
}

#include "computermanager.moc"
