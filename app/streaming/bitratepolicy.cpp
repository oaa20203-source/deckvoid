#include "bitratepolicy.h"

#include <algorithm>

namespace {
// Ignore windows with too few frames to judge (a still screen sends few frames)
constexpr uint32_t kMinFramesPerWindow = 10;
// A window is "full" (can count as clean) when it carried this share of the expected frames
constexpr double kFullWindowShare = 0.5;
// Loss events this many windows apart or closer are "repeated" (5 s)
constexpr uint32_t kRepeatLossTicks = 10;
// One loss event spanning this much video (a third of a second) is an outage, not
// congestion, unless the link is also queueing (then recoveries are just slow)
constexpr int kOutageLossMs = 333;
// Standing queue: the window's lowest delay above the baseline, and for how long
constexpr int kQueueDelayTrendMs = 25;
constexpr int kQueueDelayTrendTicks = 3;
constexpr int kQueueDelaySevereMs = 100;
constexpr int kQueueDelaySevereTicks = 2;
// A clean window's delay stays within this much of the baseline
constexpr int kQueueDelayCleanMs = 20;
constexpr double kBackoffFactor = 0.85;
// The knee: 90% of the bitrate that failed
constexpr double kCapFactor = 0.9;
// Windows after a cut or an outage during which loss is ignored (2 s)
constexpr int kHoldTicks = 4;

// In-place hosts: cheap, frequent, small steps
constexpr int kFastCleanTicks = 4;          // 2 s clean
constexpr int kFastEveryTicks = 6;          // at most every 3 s
constexpr double kFastStep = 1.04;
constexpr double kFastStepNearKnee = 1.015;
constexpr double kNearKneeShare = 0.95;
constexpr int kInPlaceKneeRestTicks = 240;  // 2 min after a cut before passing the knee

// Keyframe hosts: every change costs a keyframe, so few and large steps
constexpr int kSlowCleanTicks = 20;         // 10 s
constexpr int kSlowCleanTicksAfterCut = 60; // 30 s
constexpr int kSlowEveryTicks = 18;         // 9 s
constexpr double kSlowStep = 1.15;
constexpr double kSlowMinStepShare = 0.04;
constexpr double kSlowKneeProbe = 1.03;
constexpr int kSlowKneeProbeTicks = 600;    // 5 min
constexpr int kSlowKneeProbeMaxTicks = 2400; // 20 min

// Busy scenes (in-place hosts): content demand is the share of the current
// bitrate the received frames used
constexpr int kDemandUsedPct = 70;
constexpr int kDemandTicks = 3;             // 1.5 s of busy content
constexpr double kBoostStep = 1.08;
constexpr int kLightUsedPct = 45;
constexpr int kLightTicks = 20;             // 10 s of light content
constexpr double kBoostReleaseStep = 0.9;

// Never go below this share of the user's bitrate, or below 10 Mbps
constexpr double kFloorShare = 0.35;
constexpr int kAbsoluteFloorKbps = 8000; // the Deck profile floor (host CR 7)
}

int BitratePolicy::roundKbps(double kbps)
{
    return (int)(kbps / 500.0 + 0.5) * 500;
}

BitratePolicy::State BitratePolicy::initial(int ceilingKbps, int fps, int startKbps, int boostCeilingKbps)
{
    State s;
    s.ceilingKbps = ceilingKbps;
    s.boostCeilingKbps = std::max(ceilingKbps, boostCeilingKbps);
    // A device profile can start below the ceiling (host CR 7); the ramp takes it up
    s.currentKbps = (startKbps > 0) ? std::min(startKbps, ceilingKbps) : ceilingKbps;
    s.capKbps = ceilingKbps;
    s.floorKbps = std::min(ceilingKbps, std::max(kAbsoluteFloorKbps, roundKbps(ceilingKbps * kFloorShare)));
    s.expectedFramesPerWindow = std::max(0, fps) * kTickMs / 1000;
    s.capLiftWaitTicks = kSlowKneeProbeTicks;
    s.rampWaitTicks = kSlowCleanTicks;
    return s;
}

int BitratePolicy::decide(State& s, const Window& in)
{
    Window w = in;
    s.cutReason = "";
    s.cutReasonValue = 0;
    bool lossFromUnrecoverable = false;
    // Packets keep arriving but every frame is lost: the decoder sits waiting
    // for a recovery frame, so it reports neither frames nor gaps, and the one
    // gap it reports afterwards looks like an outage. The link is carrying the
    // stream and losing most of it, which is repeated loss: cut. (Seen at 55
    // Mbps over Wi-Fi: half of every frame's packets lost for 60 s, no cut.)
    if (!w.outage && w.received < kMinFramesPerWindow && w.unrecoverableFrames >= kMinFramesPerWindow) {
        w.lossEvents = std::max<uint32_t>(w.lossEvents, 2);
        w.lostFrames = std::max(w.lostFrames, w.unrecoverableFrames);
        w.longestLossEvent = 0;
        lossFromUnrecoverable = true;
    }
    s.tick++;
    s.ticksSinceChange++;

    // How busy the content is: windows with too few frames (a still screen) are light
    const int usedPct = (w.usedKbps > 0 && s.currentKbps > 0) ? int((int64_t)w.usedKbps * 100 / s.currentKbps) :
                        (w.received < kMinFramesPerWindow ? 0 : -1);
    if (usedPct >= kDemandUsedPct) {
        s.demandTicks++;
        s.lightTicks = 0;
    }
    else if (usedPct >= 0 && usedPct < kLightUsedPct) {
        s.lightTicks++;
        s.demandTicks = 0;
    }
    else {
        s.demandTicks = 0;
        s.lightTicks = 0;
    }
    if (s.ticksSinceCut >= 0) {
        s.ticksSinceCut++;
    }
    const bool holding = s.holdTicks > 0;
    if (holding) {
        s.holdTicks--;
    }

    // An outage: frames were lost to a pause in the link, not to the bitrate. A
    // pause without loss is a still screen (the host sends nothing when nothing
    // changes): a neutral window. An outage holds, never cuts, is not clean, and
    // is not remembered as a loss event.
    const uint32_t fps = (uint32_t)s.expectedFramesPerWindow * 1000 / kTickMs;
    const uint32_t outageFrames = fps > 0 ? std::max<uint32_t>(20, fps * kOutageLossMs / 1000) : 40;
    const bool longEvent = w.longestLossEvent >= outageFrames && w.queueDelayMs < kQueueDelaySevereMs;
    if (w.lossEvents > 0 && (w.outage || longEvent)) {
        s.cleanTicks = 0;
        s.queueingTicks = 0;
        s.severeQueueingTicks = 0;
        s.holdTicks = std::max(s.holdTicks, kHoldTicks);
        return s.currentKbps;
    }

    // A standing queue (not counted during a hold: the queue built before the
    // cut is still draining)
    const bool delayed = w.received > 0 && !holding;
    s.queueingTicks = (delayed && w.queueDelayMs >= kQueueDelayTrendMs) ? s.queueingTicks + 1 : 0;
    s.severeQueueingTicks = (delayed && w.queueDelayMs >= kQueueDelaySevereMs) ? s.severeQueueingTicks + 1 : 0;
    const bool queueing = s.queueingTicks >= kQueueDelayTrendTicks ||
                          s.severeQueueingTicks >= kQueueDelaySevereTicks;

    // Repeated loss events. Loss during the hold is ignored entirely: frames
    // encoded at the old bitrate are still in flight.
    bool repeatedLoss = false;
    int lossGapMs = 0;
    if (w.lossEvents > 0) {
        s.cleanTicks = 0;
        if (!holding) {
            repeatedLoss = w.lossEvents >= 2 ||
                           (s.lastLossEventTick != 0 && s.tick - s.lastLossEventTick <= kRepeatLossTicks);
            if (s.lastLossEventTick != 0) {
                lossGapMs = (int)(s.tick - s.lastLossEventTick) * kTickMs;
            }
            s.lastLossEventTick = s.tick;
        }
    }

    if (repeatedLoss || queueing) {
        s.cleanTicks = 0;
        if (holding) {
            // The host is still applying the last cut; judge again once it has landed
            return s.currentKbps;
        }
        const int next = std::max(s.floorKbps, roundKbps(s.currentKbps * kBackoffFactor));
        if (next >= s.currentKbps) {
            // Already at the floor: nothing to change, and nothing to remember
            return s.currentKbps;
        }
        if (lossFromUnrecoverable) {
            s.cutReason = "frames lost beyond repair while waiting for recovery";
            s.cutReasonValue = (int)w.unrecoverableFrames;
        }
        else if (repeatedLoss && w.lossEvents >= 2) {
            s.cutReason = "loss events in one window";
            s.cutReasonValue = (int)w.lossEvents;
        }
        else if (repeatedLoss) {
            s.cutReason = "loss event soon after the last one (ms apart)";
            s.cutReasonValue = lossGapMs;
        }
        else if (s.severeQueueingTicks >= kQueueDelaySevereTicks) {
            s.cutReason = "severe standing queue (ms above the baseline)";
            s.cutReasonValue = w.queueDelayMs;
        }
        else {
            s.cutReason = "standing queue (ms above the baseline)";
            s.cutReasonValue = w.queueDelayMs;
        }
        s.capKbps = std::max(s.floorKbps, roundKbps(s.currentKbps * kCapFactor));
        s.holdTicks = kHoldTicks;
        s.ticksSinceCut = 0;
        // The losses behind this cut are spent: the next one starts a new count
        s.lastLossEventTick = 0;
        s.queueingTicks = 0;
        s.severeQueueingTicks = 0;
        s.rampWaitTicks = kSlowCleanTicksAfterCut;
        // Keyframe hosts: the first cut keeps the 5 min wait; each one after it doubles it
        if (s.cutsSinceReset++ > 0) {
            s.capLiftWaitTicks = std::min(kSlowKneeProbeMaxTicks, s.capLiftWaitTicks * 2);
        }
        s.ticksSinceChange = 0;
        return next;
    }

    if (w.lossEvents > 0) {
        // An isolated loss event: no cut, but not clean
        return s.currentKbps;
    }

    // Above the user's bitrate, lighter content hands the boost back
    if (s.inPlaceChanges && s.currentKbps > s.ceilingKbps && s.lightTicks >= kLightTicks &&
            s.ticksSinceChange >= kFastEveryTicks) {
        const int next = std::max(s.ceilingKbps, roundKbps(s.currentKbps * kBoostReleaseStep));
        s.cutReason = "lighter content (percent of the bitrate used)";
        s.cutReasonValue = usedPct;
        s.ticksSinceChange = 0;
        return next;
    }

    if (w.received < kMinFramesPerWindow) {
        // Too few frames to judge (a still screen): neither clean nor unclean
        return s.currentKbps;
    }

    if (w.queueDelayMs < kQueueDelayCleanMs) {
        // Only a window that carried most of the expected frames says anything about the link
        if ((double)w.received >= s.expectedFramesPerWindow * kFullWindowShare) {
            s.cleanTicks++;
        }
    }
    else {
        // Delay is rising: no step up
        s.cleanTicks = 0;
    }

    if (s.inPlaceChanges) {
        // A busy scene may go past the user's bitrate, up to the boost ceiling
        const bool boosting = s.demandTicks >= kDemandTicks && s.boostCeilingKbps > s.ceilingKbps &&
                              s.currentKbps >= s.ceilingKbps;
        const int limit = boosting ? s.boostCeilingKbps : s.ceilingKbps;
        if (s.cleanTicks < kFastCleanTicks || s.ticksSinceChange < kFastEveryTicks ||
                s.currentKbps >= limit) {
            return s.currentKbps;
        }
        // Shortly after a cut, the knee is a ceiling: the rate above it just failed
        const bool kneeResting = s.ticksSinceCut >= 0 && s.ticksSinceCut < kInPlaceKneeRestTicks &&
                                 s.capKbps > 0 && s.capKbps < limit;
        if (kneeResting && s.currentKbps >= s.capKbps) {
            return s.currentKbps;
        }
        const double step = boosting ? kBoostStep :
                            s.currentKbps < s.capKbps * kNearKneeShare ? kFastStep : kFastStepNearKnee;
        int next = std::min(limit, std::max(s.currentKbps + 500, roundKbps(s.currentKbps * step)));
        if (kneeResting) {
            next = std::min(next, s.capKbps);
        }
        // Holding a rate above the knee moves the knee up with it
        s.capKbps = std::max(s.capKbps, next);
        s.ticksSinceChange = 0;
        if (next >= s.ceilingKbps) {
            s.cutsSinceReset = 0;
            s.capLiftWaitTicks = kSlowKneeProbeTicks;
        }
        return next;
    }

    // Keyframe hosts
    if (s.cleanTicks < s.rampWaitTicks || s.ticksSinceChange < kSlowEveryTicks) {
        return s.currentKbps;
    }
    if (s.currentKbps < s.capKbps) {
        const int next = std::min(s.capKbps, roundKbps(s.currentKbps * kSlowStep));
        if (next - s.currentKbps >= s.currentKbps * kSlowMinStepShare) {
            s.ticksSinceChange = 0;
            s.rampWaitTicks = kSlowCleanTicks;
            return next;
        }
        // Close enough to the knee: treat it as reached instead of paying a keyframe for it
    }
    if (s.currentKbps >= s.ceilingKbps && s.cleanTicks >= kSlowKneeProbeTicks) {
        // The link carries the user's bitrate again: probe at the normal pace next time
        s.capLiftWaitTicks = kSlowKneeProbeTicks;
        s.cutsSinceReset = 0;
        return s.currentKbps;
    }
    if (s.capKbps < s.ceilingKbps && s.cleanTicks >= s.capLiftWaitTicks) {
        // Probe one small step past the knee (at least 500 kbps), in one change
        s.capKbps = std::min(s.ceilingKbps, std::max(s.capKbps + 500, roundKbps(s.capKbps * kSlowKneeProbe)));
        s.cleanTicks = 0;
        s.ticksSinceChange = 0;
        return s.capKbps;
    }
    return s.currentKbps;
}
