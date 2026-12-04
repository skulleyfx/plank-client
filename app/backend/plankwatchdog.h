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
        }
        m_LastCounter = counter;
        m_HaveCounter = true;
        if (lastVideo != 0 && lastVideo <= now && lastVideo > m_Progress) {
            m_Progress = lastVideo;
        }
        const quint64 limit = lastVideo != 0 ? timeoutMs : timeoutMs * FirstFrameFactor;
        const quint64 silent = now - m_Progress;
        if (silent >= limit) {
            return Action::Trigger;
        }
        if (silent >= ProbeAfterMs && now >= m_NextProbe) {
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
    bool m_HaveCounter = false;
};
}
