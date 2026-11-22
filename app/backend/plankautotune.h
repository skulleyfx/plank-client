#pragma once

#include <QVector>

// Decision logic for "Optimise for this PC". The measurement itself (a short
// test stream per candidate, filling PlankTuneMeasurement from the Session
// stats) is not wired up yet; this header is the part that judges the numbers.
struct PlankTuneMeasurement
{
    int profile = -1;
    int capture = -1;
    int bitrateKbps = 0;
    double decodeP95Ms = 0;      // decode time, 95th percentile
    double queueDropPercent = 0; // frames dropped by the client frame queue
    double lossPercent = 0;      // packet loss after FEC
    double fps = 0;              // achieved frame rate
    bool completed = false;      // the test stream ran for the whole window
};

namespace PlankTune {

constexpr double MaxDecodeP95Ms = 12.0;
constexpr double MaxDropPercent = 1.0;
constexpr double MaxLossPercent = 0.1;
constexpr double MinFps = 57.0; // "holds 60 fps"

inline bool holdsSmoothly(const PlankTuneMeasurement& m)
{
    return m.completed && m.decodeP95Ms < MaxDecodeP95Ms &&
           m.queueDropPercent < MaxDropPercent && m.lossPercent <= MaxLossPercent &&
           m.fps >= MinFps;
}

// Measurements arrive in the order Auto ranks the candidates (best picture
// first), so the first one that holds smoothly wins. -1 when none does.
inline int pickBest(const QVector<PlankTuneMeasurement>& measurements)
{
    for (int i = 0; i < measurements.size(); ++i) {
        if (holdsSmoothly(measurements[i])) {
            return i;
        }
    }
    return -1;
}

// Bitrate to try after a test with loss: step down 20 percent, in 500 kbps
// steps, never below the minimum. Returns 0 when there is nothing lower.
inline int nextBitrateKbps(int currentKbps, int minimumKbps = 10000, int stepKbps = 500)
{
    int next = (currentKbps * 4 / 5) / stepKbps * stepKbps;
    if (next < minimumKbps) {
        next = minimumKbps;
    }
    return next < currentKbps ? next : 0;
}

}
