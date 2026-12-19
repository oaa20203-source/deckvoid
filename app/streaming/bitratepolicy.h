#pragma once

#include <cstdint>

// The decision logic of the adaptive bitrate, with no Qt or network code in it so
// it can be unit tested (tests/streaming). BitrateAdapter feeds it one half-second
// window at a time.
//
// Cutting:
// - Loss is counted in loss events (one gap in the frame numbers, however many
//   frames it spans), not in frames: every frame discarded while waiting for a
//   recovery frame belongs to the same event.
// - Only sustained loss cuts: loss in 3 of the last 4 windows (2 s), or 4 loss
//   events within them. An isolated loss, even a few close together, is answered
//   by the recovery frame alone: a busy scene's bigger frames are the likeliest
//   to lose a packet, and cutting for that lowered the bitrate when demand rose.
// - A standing queue cuts even without loss: every frame of 3 windows in a row
//   (1.5 s) arrived 25 ms or more later than the uncongested baseline, or 2 windows
//   in a row 100 ms or more later. A queue that stays exactly as long after a cut,
//   with no loss and no slower control link, is not caused by the bitrate (a real
//   one drains or keeps growing), so it is not cut for again.
// - A Wi-Fi outage (loss after no video packets at all for 250 ms or more, or one
//   event spanning a third of a second of video without a standing queue) is not
//   congestion: a lower bitrate would not prevent the next one. It holds the bitrate
//   for 2 s, never cuts, and is not counted as a loss event. A pause with no loss is
//   a still screen (the host sends nothing when nothing changes): a neutral window.
// - A network delay spike (the control link's round trip 50 ms or more over its
//   uncongested baseline) cuts at once, to 15% below the user's bitrate or lower,
//   when the video path shows it too (video delay 15 ms over its baseline, any
//   loss, or a host send stall). A spike alone only blocks raises: the control
//   link can slow without the video suffering.
// - A collapse (half or more of a window's expected frames lost beyond repair)
//   drops straight to the floor, even during a hold.
// - A cut is 15%, and remembers 90% of the bitrate that failed (the knee).
// - The floor is 45 Mbps when the user's bitrate is 45 Mbps or more; below that,
//   35% of it (at least 8 Mbps), or the device's own minimum when that is higher
//   (Steam Deck: 20 Mbps).
// - For 2 s after a cut, loss is ignored (not even counted toward a repeat): frames
//   encoded at the old bitrate are still in flight. The losses behind a cut are not
//   counted toward the next one either. At the floor, nothing more happens.
// - A window counts as clean only with no loss event and a flat delay (under 20 ms
//   above the baseline). Every step up waits for clean windows.
//
// Stepping up depends on the host (BitrateAdapter finds out by watching for a
// keyframe after each change):
// - In-place hosts change the bitrate on the next frame without a keyframe, so
//   recovery is quick: after 3 clean seconds, once the network delay has
//   settled (under 20 ms over its baseline), the bitrate goes straight back to
//   the user's. A return that fails within 2 min rests at the knee (90% of the
//   rate that failed) for 1 minute, doubling with each failure in a row (up to
//   8 minutes); the clean time before a return doubles too (3, 6, 12 s), and
//   later returns climb in halves of the gap instead of one jump. Two failures
//   at the top rate in one stream lower the top to 93% of it for the rest of
//   the stream (it can be lowered again, never below the floor). Two minutes
//   held at the user's bitrate reset this. (Host advice: the encoder settles
//   in a few hundred ms; avoid up-down-up within seconds.)
// - Host send stalls (its socket buffer full past a retry: the Wi-Fi card
//   backing up, seen before the round trip rises) cut at once like a delay
//   spike, and block every step up while they last.
// - Hosts that send a keyframe with every change (and hosts not yet identified)
//   get few, large steps: the first step after a cut waits for 30 clean seconds,
//   then +15% at most every 9 s up to the knee; a step under 4% is skipped. Above
//   the knee it probes 3% after 5 clean minutes since the cut, a wait that doubles
//   with each further cut (up to 20 min) and resets after 5 clean minutes at the
//   user's bitrate.
//
// The user's bitrate is the ceiling: the stream starts there. Busy scenes can go
// above it (in-place hosts only, where a change costs no keyframe):
// - Demand is how much of the current bitrate the encoded frames actually use.
//   (The encoder fills whatever bitrate it gets, so when the host reports how
//   hard its encoder works, that replaces the share used: a boost needs the
//   encoder to be losing detail.)
//   A scene that keeps using 60% or more of it for 1.5 s, on a clean link, may
//   step past the ceiling, +10% every 3 s, up to the boost ceiling (the user's
//   bitrate plus the boost they chose; 0% turns it off).
// - When the content gets lighter (under 35% used for 10 s) it steps back toward
//   the ceiling, 10% every 3 s. That is not a cut: no knee, no hold.
// - A boost needs a flat network delay (under 15 ms over the baseline) for every
//   step, and goes straight back to the user's bitrate at the first rise (25 ms).
// - On Wi-Fi there is no boost: the link chokes just above the user's bitrate
//   (seen: delay spikes every 10-20 s at 63-75 Mbps, and a 2 s stall at 73).
//   On an unknown link the boost is cautious: +5% steps, at most 25% over.
// - Where the boost backed off for delay, it stays under 90% of that rate for
//   2 minutes.
// - Loss and queueing above the ceiling cut as they do anywhere else.
class BitratePolicy
{
public:
    static constexpr int kTickMs = 500;

    struct Window {
        uint32_t received = 0;          // frames the decoder received
        uint32_t lossEvents = 0;        // gaps in the frame numbers
        uint32_t lostFrames = 0;        // frames in those gaps
        uint32_t longestLossEvent = 0;  // frames in the largest gap
        int queueDelayMs = 0;           // lowest frame delay above the baseline (0 when unknown)
        bool delayUnmeasured = false;   // the host held every frame too long to tell: says nothing about the link
        bool outage = false;            // no video packets at all for 250 ms or more
        uint32_t unrecoverableFrames = 0; // frames the network lost beyond repair, decoded or not
        int usedKbps = 0;               // what the received frames carried, as a bitrate (0 when unknown)
        int linkDelayMs = 0;            // control round trip above its baseline (0 when unknown)
        int sendStalls = -1;            // host: send-buffer stalls in the last 2 s (-1 unknown)
        int encoderPressure = -1;       // host: 1 encoder losing detail, 0 not, -1 unknown
    };

    struct State {
        int currentKbps = 0;
        int ceilingKbps = 0;            // the user's bitrate
        int boostCeilingKbps = 0;       // how far a busy scene may go above it (= ceiling when off)
        int demandTicks = 0;            // consecutive windows using most of the bitrate
        int lightTicks = 0;             // consecutive windows using little of it
        int floorKbps = 0;
        int capKbps = 0;                // the knee: 90% of the bitrate that last failed
        int expectedFramesPerWindow = 0; // stream fps / 2; 0 when unknown
        bool inPlaceChanges = false;    // the host changes the bitrate without a keyframe
        bool cautiousBoost = false;     // an unknown link: small boost steps, lower boost limit
        int boostMemoryKbps = 0;        // the boost stays under this after a delay back-off (0: none)
        int boostMemoryTicks = 0;       // windows left for that limit
        uint32_t tick = 0;
        uint32_t lastLossEventTick = 0; // 0 when none yet
        int cleanTicks = 0;             // consecutive clean, full windows
        int ticksSinceChange = 0;
        int holdTicks = 0;              // windows left in which loss is ignored
        int queueingTicks = 0;          // consecutive windows 25 ms or more over the baseline
        int severeQueueingTicks = 0;    // consecutive windows 100 ms or more over it
        int rampWaitTicks = 0;          // clean windows needed before the next step up
        int capLiftWaitTicks = 0;       // keyframe hosts: clean windows before probing past the knee
        int cutsSinceReset = 0;         // cuts since the stream last held the ceiling
        uint32_t lossWindows[4] = {};   // loss events in each of the last 4 windows (2 s)
        int ticksSinceRestore = -1;     // in-place: windows since the jump back to the ceiling
        int queueCutDelayMs = 0;        // how late frames were at the last cut for a standing queue (0: none)
        int kneeRestTicks = 0;          // in-place: windows left resting at the knee
        int failedReturns = 0;          // in-place: returns to the user's bitrate that failed in a row
        int ticksSinceCut = -1;         // windows since the last cut; -1 before the first
        int topFailures = 0;            // cuts at the top rate this stream
        int topFailuresToLower = 2;     // that many lower the top (0: never; tests of the knee rest)
        bool loweredCeiling = false;    // the top was lowered this stream (busy scenes stay under it)
        // Why the last decide() cut, for the log (host item 18); "" when it did not
        const char* cutReason = "";
        int cutReasonValue = 0;         // the value that crossed the line (events, ms or frames)
    };

    static State initial(int ceilingKbps, int fps, int startKbps = 0, int boostCeilingKbps = 0,
                         int minimumKbps = 0);
    // Returns the bitrate for the next window (the current one when nothing changes)
    static int decide(State& s, const Window& w);
    static int roundKbps(double kbps);
};
