#pragma once

#include <QtGlobal>

// Freeze watchdog for the PLANK stream. Pure timing logic (no Qt objects, no
// SDL) so it can be unit tested. The session feeds it the time of the last
// received video frame and a monotonically growing "bytes/packets received"
// counter taken from the native transport stats; anything that moves either
// one counts as proof the path is alive. A static desktop may legitimately
// send no new frames, so before giving up the session also asks the host for
// an IDR frame (a live host always answers; a host that ended the session or
// a blackholed path never does).
namespace PlankWatchdog {
constexpr quint64 DefaultTimeoutMs = 10000;
// Before the first frame of a (re)connected stream arrives, be more patient.
constexpr quint64 FirstFrameFactor = 3;
constexpr quint64 ProbeAfterMs = 3000;
constexpr quint64 ProbeIntervalMs = 2000;
constexpr int MaxProbesPerEpisode = 2;
// Hard cap on one reconnect effort, counted after the unreachable prompt.
constexpr quint64 ReconnectCapMs = 180000;
// At most this many watchdog reconnects within WatchdogWindowMs.
constexpr int MaxWatchdogReconnects = 3;
constexpr quint64 WatchdogWindowMs = 600000;
// The loop normally wakes at least once a second. A longer gap means the
// computer slept or the process was stalled: not evidence about the network.
constexpr quint64 StallGapMs = 5000;

enum class Action { None, Probe, Trigger };

class State
{
public:
    void reset(quint64 now)
    {
        m_Progress = now;
        m_LastTick = now;
        m_NextProbe = 0;
        m_Probes = 0;
        m_LastCounter = 0;
        m_HaveCounter = false;
    }

    Action update(quint64 now, quint64 lastVideo, quint64 counter, quint64 timeoutMs)
    {
        if (m_LastTick == 0 || now < m_LastTick || now - m_LastTick >= StallGapMs) {
            reset(now);
            return Action::None;
        }
        m_LastTick = now;
        if (m_HaveCounter && counter != m_LastCounter) {
            m_Progress = now;
            m_Probes = 0;
        }
        m_LastCounter = counter;
        m_HaveCounter = true;
        if (lastVideo != 0 && lastVideo <= now && lastVideo > m_Progress) {
            m_Progress = lastVideo;
            m_Probes = 0;
        }
        const quint64 limit = lastVideo != 0 ? timeoutMs : timeoutMs * FirstFrameFactor;
        const quint64 silent = now - m_Progress;
        if (silent >= limit) {
            return Action::Trigger;
        }
        if (silent >= ProbeAfterMs && now >= m_NextProbe && m_Probes < MaxProbesPerEpisode) {
            ++m_Probes;
            m_NextProbe = now + ProbeIntervalMs;
            return Action::Probe;
        }
        return Action::None;
    }

    quint64 silentMs(quint64 now) const { return now >= m_Progress ? now - m_Progress : 0; }

private:
    quint64 m_Progress = 0;
    quint64 m_LastTick = 0;
    quint64 m_NextProbe = 0;
    quint64 m_LastCounter = 0;
    int m_Probes = 0;
    bool m_HaveCounter = false;
};

// Decide whether another watchdog reconnect is allowed. times holds the tick
// of each earlier watchdog reconnect (oldest first) and is pruned in place.
// Refuses if one is already queued with no video since, or if two have
// happened within WatchdogWindowMs (max 3 per window counting this one).
template <typename Vec>
inline bool mayReconnect(Vec& times, quint64 now, bool videoSinceLastReconnect)
{
    while (!times.empty() && now - times.front() >= WatchdogWindowMs) {
        times.erase(times.begin());
    }
    if (!times.empty() && !videoSinceLastReconnect) {
        return false;
    }
    return static_cast<int>(times.size()) < MaxWatchdogReconnects - 1;
}
}
