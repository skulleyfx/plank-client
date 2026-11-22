#pragma once

#include <QString>
#include <QStringList>

// Pure helpers for remote access Auto (see computermanager.cpp): which host
// platform to rank for, whether the host's serverinfo has settled enough to
// rank at all, which profiles the host's ServerCodecModeSupport advertises,
// and how many fallbacks one connect may take. Header-only so that
// tests/plankbroker can check them without a host.
//
// Platform values match NvOutputTopology::hostPlatform: 0 unknown, 1 Linux,
// 2 macOS, 3 Windows.
namespace PlankAutoPick
{

constexpr int PlatformUnknown = 0;
constexpr int PlatformLinux = 1;
constexpr int PlatformMac = 2;
constexpr int PlatformWindows = 3;

// One connect tries the first choice and at most this many fallbacks (after a
// host 400 or a client-side refusal before launch), then reports the error.
constexpr int MaximumFallbacks = 1;

inline bool mayAdvance(int attempt)
{
    return attempt >= 0 && attempt < MaximumFallbacks;
}

// A Windows host lists "ddup"/"wgc" in PlankCaptureSources, but the host
// fills that list from a background probe: until the first probe finishes
// (or while it is stalled) the list is empty and the host looks like Linux.
// The live answer is settled once it is not unknown and, for a Linux-looking
// host, once it lists its capture sources.
inline bool platformSettled(int livePlatform, const QString& captureSources)
{
    if (livePlatform == PlatformUnknown) return false;
    if (livePlatform == PlatformLinux && captureSources.trimmed().isEmpty()) return false;
    return true;
}

// The platform Auto ranks for: the live answer once settled, otherwise what
// was last seen for this workstation (cachedPlatform, 0 when none), otherwise
// whatever the live answer is.
inline int effectivePlatform(int livePlatform, const QString& captureSources, int cachedPlatform)
{
    if (platformSettled(livePlatform, captureSources)) return livePlatform;
    if (cachedPlatform == PlatformLinux || cachedPlatform == PlatformMac ||
            cachedPlatform == PlatformWindows) {
        return cachedPlatform;
    }
    return livePlatform;
}

// Whether ServerCodecModeSupport (SCM_* bits) advertises a profile's video
// format (VIDEO_FORMAT_* bit, plank_encoding_profiles video_format). The
// values are Limelight.h's; they are spelled out here so the header stays
// free of the streaming library. serverCodecModes 0 means "not known yet":
// everything passes.
inline bool serverAdvertisesVideoFormat(int serverCodecModes, int videoFormat)
{
    if (serverCodecModes == 0) return true;
    struct Pair { int scm; int format; };
    static constexpr Pair mapping[] = {
        {0x00000001, 0x0001}, // SCM_H264            -> VIDEO_FORMAT_H264
        {0x02000000, 0x0002}, // SCM_H264_HIGH8_422  -> VIDEO_FORMAT_H264_HIGH8_422
        {0x00040000, 0x0004}, // SCM_H264_HIGH8_444  -> VIDEO_FORMAT_H264_HIGH8_444
        {0x01000000, 0x0008}, // SCM_H264_HIGH10_444 -> VIDEO_FORMAT_H264_HIGH10_444
        {0x04000000, 0x0010}, // SCM_H264_HIGH10_422 -> VIDEO_FORMAT_H264_HIGH10_422
        {0x00000100, 0x0100}, // SCM_HEVC            -> VIDEO_FORMAT_H265
        {0x00000200, 0x0200}, // SCM_HEVC_MAIN10     -> VIDEO_FORMAT_H265_MAIN10
        {0x00080000, 0x0400}, // SCM_HEVC_REXT8_444  -> VIDEO_FORMAT_H265_REXT8_444
        {0x00100000, 0x0800}, // SCM_HEVC_REXT10_444 -> VIDEO_FORMAT_H265_REXT10_444
    };
    int advertised = 0;
    for (const Pair& pair : mapping) {
        if (serverCodecModes & pair.scm) advertised |= pair.format;
    }
    return (advertised & videoFormat) != 0;
}

}
