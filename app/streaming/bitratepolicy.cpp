#include "bitratepolicy.h"

#include <algorithm>
#include <cstdlib>

namespace {
// Ignore windows with too few frames to judge (a still screen sends few frames)
constexpr uint32_t kMinFramesPerWindow = 10;
// A window is "full" (can count as clean) when it carried this share of the expected frames
constexpr double kFullWindowShare = 0.5;
// Sustained loss over the last 4 windows (2 s): loss in 3 of them, or 4 events
constexpr int kLossHistoryTicks = 4;
constexpr int kSustainedLossWindows = 3;
constexpr uint32_t kSustainedLossEvents = 4;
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
// After a cut, a queue within this much of its old length did not react to it
constexpr int kQueueUnmovedMs = 10;
constexpr double kBackoffFactor = 0.85;
// The knee: 90% of the bitrate that failed
constexpr double kCapFactor = 0.9;
// Windows after a cut or an outage during which loss is ignored (2 s)
constexpr int kHoldTicks = 4;

// In-place hosts: a change costs nothing, so recovery is one step back
constexpr int kFastCleanTicks = 6;          // 3 s clean
constexpr int kFastEveryTicks = 6;          // at most every 3 s
// A cut within 2 min of going back failed the restore (seen 2026-12-11: the
// link held 58.5 Mbps but not 60; failures 4 s and 47 s after each return to 60
// made it climb straight back each time, with a burst of loss)
constexpr int kRestoreFailTicks = 240;
constexpr int kKneeRestTicks = 120;         // then rest at the knee for 1 min
constexpr int kMaxKneeRestTicks = 960;      // doubling per failure in a row, up to 8 min
constexpr double kTopLowerShare = 0.93;
constexpr int kReturnResetTicks = 240;      // 2 min held at the user's bitrate resets the failures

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
constexpr int kDemandUsedPct = 60;
constexpr int kDemandTicks = 3;             // 1.5 s of busy content
constexpr double kBoostStep = 1.10;
constexpr int kLightUsedPct = 35;
// Network delay (control round trip over its baseline): a spike cuts at once; a
// boost backs off at the first rise and steps only while it is flat
constexpr int kLinkDelaySpikeMs = 50;
// A spike cuts only with a second sign on the video path: the video's own
// one-way delay this far over its baseline, any loss, or a host send stall
constexpr int kVideoDelayCorroborateMs = 15;
constexpr int kLinkDelayBoostBackoffMs = 25;
constexpr int kLinkDelayBoostFlatMs = 15;
// Going back up after a cut waits for the network delay to settle under this
// (seen: returns at +31 and +33 ms, each followed by another spike within seconds)
constexpr int kLinkDelaySettledMs = 20;
// Wi-Fi: smaller boost steps and a lower boost limit
constexpr double kCautiousBoostStep = 1.05;
constexpr double kCautiousBoostShare = 1.25;
// After a boost backs off for delay, it stays under this share of the rate
// that choked, for this long (2 min)
constexpr double kBoostMemoryShare = 0.9;
constexpr int kBoostMemoryTicks = 240;
constexpr int kLightTicks = 20;             // 10 s of light content
constexpr double kBoostReleaseStep = 0.9;

// Never go below this share of the user's bitrate, or below 10 Mbps
constexpr double kFloorShare = 0.35;
constexpr int kAbsoluteFloorKbps = 8000; // the Deck profile floor (host CR 7)
// The user asked never to go below 45 Mbps while their bitrate is at least that;
// a bitrate set lower by hand keeps the share-based floor
constexpr int kComfortFloorKbps = 45000;
}

namespace {
// A cut within 2 min of going back to the user's bitrate: that return failed.
// Two failures at the top rate in one stream lower the top for the rest of
// it (2026-12-11: 60 Mbps failed every time, 58.5 never; the knee rest only
// delayed the next failure)
void noteCutAfterReturn(BitratePolicy::State& s)
{
    // A cut while boosted above the user's bitrate says nothing about that bitrate
    if (s.currentKbps >= s.ceilingKbps * 97 / 100 && s.currentKbps <= s.ceilingKbps) {
        if (s.topFailuresToLower > 0 && ++s.topFailures >= s.topFailuresToLower) {
            const int lowered = std::max(s.floorKbps, BitratePolicy::roundKbps(s.ceilingKbps * kTopLowerShare));
            if (lowered < s.ceilingKbps) {
                s.ceilingKbps = lowered;
                s.loweredCeiling = true;
            }
            s.topFailures = 0;
        }
    }
    if (s.ticksSinceRestore >= 0 && s.ticksSinceRestore <= kRestoreFailTicks) {
        s.failedReturns++;
        s.kneeRestTicks = std::min(kMaxKneeRestTicks, kKneeRestTicks << std::min(s.failedReturns - 1, 3));
    }
    s.ticksSinceRestore = -1;
}
}

int BitratePolicy::roundKbps(double kbps)
{
    return (int)(kbps / 500.0 + 0.5) * 500;
}

BitratePolicy::State BitratePolicy::initial(int ceilingKbps, int fps, int startKbps, int boostCeilingKbps, int minimumKbps)
{
    State s;
    s.ceilingKbps = ceilingKbps;
    s.boostCeilingKbps = std::max(ceilingKbps, boostCeilingKbps);
    // A device profile can start below the ceiling (host CR 7); the ramp takes it up
    s.currentKbps = (startKbps > 0) ? std::min(startKbps, ceilingKbps) : ceilingKbps;
    s.capKbps = ceilingKbps;
    s.floorKbps = ceilingKbps >= kComfortFloorKbps ? kComfortFloorKbps :
                  std::min(ceilingKbps, std::max(kAbsoluteFloorKbps, roundKbps(ceilingKbps * kFloorShare)));
    s.floorKbps = std::max(s.floorKbps, std::min(ceilingKbps, minimumKbps));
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
    const bool demanding = w.encoderPressure >= 0 ? w.encoderPressure == 1 : usedPct >= kDemandUsedPct;
    if (demanding) {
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
    if (s.ticksSinceRestore >= 0) {
        s.ticksSinceRestore++;
        if (s.ticksSinceRestore >= kReturnResetTicks) {
            s.failedReturns = 0;
        }
    }
    if (s.kneeRestTicks > 0) {
        s.kneeRestTicks--;
    }
    if (s.boostMemoryTicks > 0 && --s.boostMemoryTicks == 0) {
        s.boostMemoryKbps = 0;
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

    // A collapse: most of the stream is being lost beyond repair. Straight to the
    // floor, even during a hold: 15% steps every 2 s took 20 s to get there
    // while the picture stayed frozen.
    const uint32_t collapseFrames = s.expectedFramesPerWindow > 0 ?
            std::max<uint32_t>(kMinFramesPerWindow, (uint32_t)s.expectedFramesPerWindow / 2) : 30;
    if (!w.outage && w.unrecoverableFrames >= collapseFrames && s.currentKbps > s.floorKbps) {
        s.cutReason = "nearly every frame lost beyond repair (frames)";
        s.cutReasonValue = (int)w.unrecoverableFrames;
        s.capKbps = std::max(s.floorKbps, roundKbps(std::min(s.currentKbps, s.ceilingKbps) * kCapFactor));
        s.queueCutDelayMs = 0;
        s.holdTicks = kHoldTicks;
        s.ticksSinceCut = 0;
        noteCutAfterReturn(s);
        s.kneeRestTicks = std::max(s.kneeRestTicks, kKneeRestTicks);
        s.lastLossEventTick = 0;
        for (auto& events : s.lossWindows) events = 0;
        s.cleanTicks = 0;
        s.queueingTicks = 0;
        s.severeQueueingTicks = 0;
        s.rampWaitTicks = kSlowCleanTicksAfterCut;
        s.cutsSinceReset++;
        s.ticksSinceChange = 0;
        return s.floorKbps;
    }

    // A network delay spike: the link is overloaded before any video frame shows
    // it (seen: the round trip went from 30 to 150 ms 3 s before every frame was
    // being lost, at 90 Mbps). Cut at once, to below the user's bitrate.
    // The round trip is measured on the control link, which can slow down
    // without the video suffering: in one stream five spikes cut the bitrate
    // with no frame lost, and the host saw nothing at any of them (no send
    // stall, no late frame). A spike alone only blocks raises.
    const bool stalled = w.sendStalls > 0;
    const bool spike = w.linkDelayMs >= kLinkDelaySpikeMs;
    const bool videoHurting = w.queueDelayMs >= kVideoDelayCorroborateMs || w.lossEvents > 0 ||
                              w.unrecoverableFrames > 0;
    if (spike && !videoHurting && !stalled) {
        s.cleanTicks = 0;
    }
    if (((spike && videoHurting) || stalled) && !holding) {
        const int next = std::max(s.floorKbps,
                                  std::min(roundKbps(s.ceilingKbps * kBackoffFactor),
                                           roundKbps(s.currentKbps * kBackoffFactor)));
        if (next < s.currentKbps) {
            s.cutReason = stalled ? "host send stalls (in the last 2 s)" : "network delay spike (ms above the baseline)";
            s.cutReasonValue = stalled ? w.sendStalls : w.linkDelayMs;
            s.capKbps = std::max(s.floorKbps, roundKbps(std::min(s.currentKbps, s.ceilingKbps) * kCapFactor));
            s.holdTicks = kHoldTicks;
            s.ticksSinceCut = 0;
            noteCutAfterReturn(s);
            s.lastLossEventTick = 0;
            for (auto& events : s.lossWindows) events = 0;
            s.cleanTicks = 0;
            s.rampWaitTicks = kSlowCleanTicksAfterCut;
            s.cutsSinceReset++;
            s.ticksSinceChange = 0;
            return next;
        }
    }

    // Boosted and the network delay starts to rise: back to the user's bitrate
    // (not a cut: no knee, no hold)
    if (s.currentKbps > s.ceilingKbps && w.linkDelayMs >= kLinkDelayBoostBackoffMs) {
        s.boostMemoryKbps = std::max(s.ceilingKbps, roundKbps(s.currentKbps * kBoostMemoryShare));
        s.boostMemoryTicks = kBoostMemoryTicks;
        s.cutReason = "network delay rising while boosted (ms above the baseline)";
        s.cutReasonValue = w.linkDelayMs;
        s.cleanTicks = 0;
        s.demandTicks = 0;
        s.ticksSinceChange = 0;
        return s.ceilingKbps;
    }

    // A standing queue (not counted during a hold: the queue built before the
    // cut is still draining)
    const bool delayed = w.received > 0 && !holding;
    s.queueingTicks = (delayed && w.queueDelayMs >= kQueueDelayTrendMs) ? s.queueingTicks + 1 : 0;
    s.severeQueueingTicks = (delayed && w.queueDelayMs >= kQueueDelaySevereMs) ? s.severeQueueingTicks + 1 : 0;
    // The last cut for a queue left it as long as it was, and nothing else is
    // wrong: the bitrate is not what delays these frames (a path change, or a
    // baseline that is off), so cutting again would only cost picture quality.
    if (w.received > 0 && !w.delayUnmeasured && w.queueDelayMs < kQueueDelayCleanMs) {
        s.queueCutDelayMs = 0;
    }
    const bool unmoved = s.queueCutDelayMs > 0 && w.lossEvents == 0 && w.unrecoverableFrames == 0 &&
                         w.linkDelayMs < kLinkDelaySettledMs &&
                         std::abs(w.queueDelayMs - s.queueCutDelayMs) <= kQueueUnmovedMs;
    const bool queueing = !unmoved && (s.queueingTicks >= kQueueDelayTrendTicks ||
                                       s.severeQueueingTicks >= kQueueDelaySevereTicks);

    // Sustained loss over the last 2 s. Loss during the hold is ignored entirely:
    // frames encoded at the old bitrate are still in flight.
    for (int i = kLossHistoryTicks - 1; i > 0; i--) {
        s.lossWindows[i] = s.lossWindows[i - 1];
    }
    s.lossWindows[0] = holding ? 0 : w.lossEvents;
    int lossyWindows = 0;
    uint32_t recentLossEvents = 0;
    for (int i = 0; i < kLossHistoryTicks; i++) {
        lossyWindows += s.lossWindows[i] > 0 ? 1 : 0;
        recentLossEvents += s.lossWindows[i];
    }
    bool repeatedLoss = false;
    if (w.lossEvents > 0) {
        s.cleanTicks = 0;
        if (!holding) {
            repeatedLoss = lossFromUnrecoverable ||
                           lossyWindows >= kSustainedLossWindows ||
                           recentLossEvents >= kSustainedLossEvents;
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
        else if (repeatedLoss && recentLossEvents >= kSustainedLossEvents) {
            s.cutReason = "loss events in 2 s";
            s.cutReasonValue = (int)recentLossEvents;
        }
        else if (repeatedLoss) {
            s.cutReason = "windows with loss out of the last 4";
            s.cutReasonValue = lossyWindows;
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
        s.queueCutDelayMs = repeatedLoss ? 0 : w.queueDelayMs;
        s.holdTicks = kHoldTicks;
        s.ticksSinceCut = 0;
        // The losses behind this cut are spent: the next one starts a new count
        s.lastLossEventTick = 0;
        for (auto& events : s.lossWindows) events = 0;
        // Going back to the user's bitrate failed again soon: rest at the knee
        noteCutAfterReturn(s);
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

    // The boost limit came down (the Wi-Fi got slower): back under it at once
    if (s.currentKbps > s.ceilingKbps && s.currentKbps > s.boostCeilingKbps) {
        s.cutReason = "boost limit lowered (kbps)";
        s.cutReasonValue = s.boostCeilingKbps;
        s.ticksSinceChange = 0;
        return std::max(s.ceilingKbps, s.boostCeilingKbps);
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

    if (stalled || spike) {
        // The host's socket is backing up, or the round trip spiked: no step up
        s.cleanTicks = 0;
    }
    else if (w.delayUnmeasured) {
        // Neither clean nor unclean
    }
    else if (w.queueDelayMs < kQueueDelayCleanMs) {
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
        int boostLimit = s.cautiousBoost ?
                std::min(s.boostCeilingKbps, roundKbps(s.ceilingKbps * kCautiousBoostShare)) : s.boostCeilingKbps;
        if (s.boostMemoryKbps > 0) {
            boostLimit = std::min(boostLimit, s.boostMemoryKbps);
        }
        if (s.loweredCeiling) {
            // The link failed twice at the old top: busy scenes stay under it too
            boostLimit = std::min(boostLimit, s.ceilingKbps);
        }
        const bool boosting = s.demandTicks >= kDemandTicks && boostLimit > s.ceilingKbps &&
                              s.currentKbps >= s.ceilingKbps && w.linkDelayMs < kLinkDelayBoostFlatMs;
        const int limit = boosting ? boostLimit : s.ceilingKbps;
        // Each failed return in a row doubles the clean time needed (3, 6, 12 s)
        const int cleanNeeded = s.currentKbps < s.ceilingKbps ?
                kFastCleanTicks << std::min(s.failedReturns, 2) : kFastCleanTicks;
        if (s.cleanTicks < cleanNeeded || s.ticksSinceChange < kFastEveryTicks ||
                s.currentKbps >= limit) {
            return s.currentKbps;
        }
        int next;
        if (s.currentKbps < s.ceilingKbps) {
            // Recovering from a cut: straight back to the user's bitrate, or to
            // the knee while resting after a failed return
            if (w.linkDelayMs >= kLinkDelaySettledMs) {
                return s.currentKbps;
            }
            const int target = s.kneeRestTicks > 0 ? std::min(s.ceilingKbps, s.capKbps) : s.ceilingKbps;
            next = target;
            if (s.failedReturns > 0 && target - s.currentKbps > target / 20) {
                // After a failed return, climb in halves of the gap
                next = std::min(target, roundKbps(s.currentKbps + std::max(1000, (target - s.currentKbps) / 2)));
            }
            if (next <= s.currentKbps) {
                return s.currentKbps;
            }
            if (next >= s.ceilingKbps) {
                s.ticksSinceRestore = 0;
                s.cutsSinceReset = 0;
                s.capLiftWaitTicks = kSlowKneeProbeTicks;
            }
        }
        else {
            // Boosting a busy scene: small steps, since this is new ground. For a
            // minute after a cut it stops at the knee: the rate above just failed.
            const double boostStep = s.cautiousBoost ? kCautiousBoostStep : kBoostStep;
            next = std::min(limit, std::max(s.currentKbps + 500, roundKbps(s.currentKbps * boostStep)));
            if (s.ticksSinceCut >= 0 && s.ticksSinceCut < kKneeRestTicks && s.capKbps > s.ceilingKbps) {
                next = std::min(next, s.capKbps);
            }
            if (next <= s.currentKbps) {
                return s.currentKbps;
            }
        }
        s.capKbps = std::max(s.capKbps, next);
        s.ticksSinceChange = 0;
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
