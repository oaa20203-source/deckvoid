#include "bitrateadapter.h"
#include "capturephase.h"

#include "backend/nvhttp.h"
#include "backend/nvcomputer.h"

#include <Limelight.h>

#ifdef Q_OS_DARWIN
#include "macwifi.h"
#endif

#include <QHostAddress>
#include <QNetworkInterface>
#include <QThread>
#include <SDL.h>

#include <algorithm>
#include <climits>
#include <cstring>
#include <iterator>

std::atomic<uint32_t> BitrateAdapter::s_Received{0};
std::atomic<uint64_t> BitrateAdapter::s_ReceivedBytes{0};
std::atomic<uint32_t> BitrateAdapter::s_LossEvents{0};
std::atomic<uint32_t> BitrateAdapter::s_LostFrames{0};
std::atomic<uint32_t> BitrateAdapter::s_LongestLossEvent{0};
std::atomic<uint64_t> BitrateAdapter::s_LastKeyFrameUs{0};
std::atomic<int64_t> BitrateAdapter::s_WindowMinDelayUs{INT64_MAX};
std::atomic<uint32_t> BitrateAdapter::s_WindowMaxHostUs{0};
std::atomic<bool> BitrateAdapter::s_ResetTiming{false};
std::atomic<bool> BitrateAdapter::s_Stop{false};
QThread* BitrateAdapter::s_Thread = nullptr;

namespace {
constexpr int kAbsoluteFloorKbps = 8000; // matches BitratePolicy
// The uncongested one-way delay is the lowest window minimum over this many windows
// (60 s): long enough that a standing queue does not become the baseline
constexpr int kDelayBaselineWindows = 120;
// A window in which no video packet arrived for this long held a Wi-Fi outage
constexpr uint64_t kOutageGapUs = 250000;
// A keyframe this soon after a bitrate change means the host sends one with every change
constexpr uint64_t kKeyFrameAfterChangeUs = 200000;
// Failed requests are retried after a wait that doubles up to this many windows (60 s)
constexpr int kMaxRetryBackoffTicks = 120;
// The uncongested control round trip is the lowest sample over this many windows (60 s)
constexpr int kRttBaselineWindows = 120;
// Packets arriving but no frame decoded for this many windows (2.5 s): the
// stream is stuck waiting for a recovery frame that keeps getting lost. Ask for
// a keyframe, and again at most this often.
constexpr int kFrozenTicks = 5;
constexpr int kFrozenRetryTicks = 6;
// On Wi-Fi a boost may use this share of the link's transmit rate
constexpr double kWifiBoostShare = 0.2;
// and the rate is read again this often (5 s)
constexpr int kWifiRateTicks = 10;

// The kind of link the stream uses, from the local interface whose subnet holds
// the host's address: "wifi", "wired" or "unknown"
const char* linkKind(const QString& hostAddress)
{
    const QHostAddress host(hostAddress);
    if (host.isNull()) {
        return "unknown";
    }
    for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
        if (!(iface.flags() & QNetworkInterface::IsUp) || (iface.flags() & QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
            if (entry.prefixLength() > 0 && host.isInSubnet(entry.ip(), entry.prefixLength())) {
                switch (iface.type()) {
                case QNetworkInterface::Wifi:
                    return "wifi";
                case QNetworkInterface::Ethernet:
                    return "wired";
                default:
                    return "unknown";
                }
            }
        }
    }
    return "unknown";
}
}

void BitrateAdapter::noteLossEvent(uint32_t lostFrames)
{
    s_LossEvents.fetch_add(1, std::memory_order_relaxed);
    s_LostFrames.fetch_add(lostFrames, std::memory_order_relaxed);
    uint32_t longest = s_LongestLossEvent.load(std::memory_order_relaxed);
    while (lostFrames > longest &&
           !s_LongestLossEvent.compare_exchange_weak(longest, lostFrames, std::memory_order_relaxed)) {
    }
}

void BitrateAdapter::noteFrameTiming(uint64_t completeUs, uint32_t rtpTimestamp, uint32_t hostProcessingUs)
{
    // Decoder thread only
    static uint32_t s_LastRtp = 0;
    static uint64_t s_Wraps = 0;
    if (s_ResetTiming.exchange(false, std::memory_order_relaxed)) {
        // A new stream: its RTP clock starts over
        s_LastRtp = 0;
        s_Wraps = 0;
    }
    if (rtpTimestamp == 0) {
        return;
    }
    if (s_LastRtp != 0 && rtpTimestamp < s_LastRtp && s_LastRtp - rtpTimestamp > 0x80000000U) {
        s_Wraps++;
    }
    s_LastRtp = rtpTimestamp;
    const int64_t rtpUs = int64_t(((s_Wraps << 32) | rtpTimestamp) * 1000 / 90);
    // One-way delay plus the (constant) offset between the two clocks. The stamp
    // is the capture time, so the host's own capture-to-send time is taken out:
    // a slower encoder under GPU load is not a queue on the link (host item 18).
    const int64_t delayUs = int64_t(completeUs) - rtpUs - int64_t(hostProcessingUs);
    uint32_t maxHost = s_WindowMaxHostUs.load(std::memory_order_relaxed);
    while (hostProcessingUs > maxHost &&
           !s_WindowMaxHostUs.compare_exchange_weak(maxHost, hostProcessingUs, std::memory_order_relaxed)) {
    }
    int64_t current = s_WindowMinDelayUs.load(std::memory_order_relaxed);
    while (delayUs < current &&
           !s_WindowMinDelayUs.compare_exchange_weak(current, delayUs, std::memory_order_relaxed)) {
    }

}

void BitrateAdapter::start(NvComputer* computer, int ceilingKbps, int fps, int startKbps, int boostCeilingKbps)
{
    stop();
    if (qgetenv("DECKVOID_ADAPTIVE_BITRATE") == "0" || computer == nullptr || ceilingKbps <= kAbsoluteFloorKbps) {
        return;
    }
    s_Stop = false;
    s_Received = 0;
    s_ReceivedBytes = 0;
    s_LossEvents = 0;
    s_LostFrames = 0;
    s_LongestLossEvent = 0;
    s_LastKeyFrameUs = 0;
    s_WindowMinDelayUs = INT64_MAX;
    s_ResetTiming = true;
    s_Thread = QThread::create([computer, ceilingKbps, fps, startKbps, boostCeilingKbps]() {
        run(computer, ceilingKbps, fps, startKbps, boostCeilingKbps);
    });
    s_Thread->setObjectName("BitrateAdapter");
    s_Thread->start(QThread::LowPriority);
}

void BitrateAdapter::stop()
{
    if (s_Thread == nullptr) {
        return;
    }
    s_Stop = true;
    s_Thread->wait();
    delete s_Thread;
    s_Thread = nullptr;
}

void BitrateAdapter::run(NvComputer* computer, int ceilingKbps, int fps, int startKbps, int boostCeilingKbps)
{
    BitratePolicy::State state = BitratePolicy::initial(ceilingKbps, fps, startKbps, boostCeilingKbps);
    const char* link = linkKind(computer->activeAddress.address());
    // Wi-Fi: the boost limit follows the link speed (20% of it: a 300 Mbps,
    // 40 MHz link choked at 63-75 Mbps), or no boost when the speed is unknown;
    // unknown links: a cautious one
    const bool wifi = strcmp(link, "wifi") == 0;
    int userBoostCeilingKbps = state.boostCeilingKbps;  // lowered when the host clamps or refuses
    // The transmit rate jumps around (seen: 400 at stream start, 300 seven
    // seconds later), so the limit uses the lowest reading of the last minute
    int wifiRates[12];
    std::fill(std::begin(wifiRates), std::end(wifiRates), 0);
    int wifiRateIndex = 0;
    int wifiRateReadings = 0;
    auto wifiBoostCeiling = [&]() {
        int rateMbps = 0;
#ifdef Q_OS_DARWIN
        rateMbps = macWifiTransmitRateMbps();
#endif
        wifiRates[wifiRateIndex] = rateMbps;
        wifiRateIndex = (wifiRateIndex + 1) % 12;
        wifiRateReadings = std::min(12, wifiRateReadings + 1);
        rateMbps = *std::min_element(wifiRates, wifiRates + wifiRateReadings);
        // Until a minute of readings exists, no boost at all
        if (wifiRateReadings < 12) {
            rateMbps = 0;
        }
        return std::min(userBoostCeilingKbps,
                        std::max(state.ceilingKbps, BitratePolicy::roundKbps(rateMbps * 1000 * kWifiBoostShare)));
    };
    if (wifi) {
        state.boostCeilingKbps = wifiBoostCeiling();
        state.cautiousBoost = true;
    }
    if (strcmp(link, "unknown") == 0) {
        state.cautiousBoost = true;
        state.boostCeilingKbps = std::min(state.boostCeilingKbps,
                                          BitratePolicy::roundKbps(state.ceilingKbps * 1.25));
    }
    uint32_t rttMins[kRttBaselineWindows];
    std::fill(std::begin(rttMins), std::end(rttMins), UINT32_MAX);
    int rttIndex = 0;
    int frozenTicks = 0;
    bool encoderPressureSeen = false;
    int abrStatusFailures = 0;
    bool sendStallsSeen = false;
    int lastSendStalls = 0;
    bool hostHasAbrStatus = false;
    uint32_t abrStatusRetryTick = 0;

    NvHTTP http(computer);
    int64_t windowMins[kDelayBaselineWindows];
    std::fill(std::begin(windowMins), std::end(windowMins), INT64_MAX);
    int windowIndex = 0;
    int retryBackoffTicks = 0;      // windows to wait after a failed request
    int retryWaitTicks = 0;
    uint64_t changeRequestedUs = 0; // the last change, until checked for a keyframe
    uint64_t changeAppliedUs = 0;
    int changesWithoutKeyFrame = 0;
    int unconfirmedKbps = 0;        // safest rate to settle on after an unanswered request
    uint64_t windowStartUs = LiGetMicroseconds();
    bool modeKnown = false;
    bool hostDeclaredInPlace = false; // from /api/abr/capabilities: skip keyframe detection

    // omar_apollo hosts say up front whether a change costs a keyframe (host item 17)
    {
        bool wireBudget = false, inPlace = false, runningTotals = false, gamepadLatest = false, capturePhase = false;
        if (http.getAbrCapabilities(2000, &wireBudget, &inPlace, &runningTotals, &gamepadLatest, &capturePhase)) {
            hostHasAbrStatus = true;
            // Mouse as running totals, unsequenced (agreed with the host);
            // Off unless INK_RUNNING_TOTALS=1 (since 2026-12-11: the mouse as
            // it was with stock Vibepollo, standard reliable packets)
            const bool totalsOff = qgetenv("INK_RUNNING_TOTALS") != "1";
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Host input_running_totals: %s%s",
                        runningTotals ? "yes" : "no", (runningTotals && totalsOff) ? " (off unless INK_RUNNING_TOTALS=1)" : "");
            LiSetInputRunningTotals(runningTotals && !totalsOff);
            // Gamepad as latest state, unsequenced; INK_GAMEPAD_LATEST=0 keeps the old packets
            const bool gamepadOff = qgetenv("INK_GAMEPAD_LATEST") == "0";
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Host input_gamepad_latest: %s%s",
                        gamepadLatest ? "yes" : "no", (gamepadLatest && gamepadOff) ? " (off by INK_GAMEPAD_LATEST=0)" : "");
            LiSetInputGamepadLatest(gamepadLatest && !gamepadOff);
            // Capture phase offset (control 0x5514), agreed with the host 2026-12-11
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Host capture_phase_offset: %s", capturePhase ? "yes" : "no");
            InkCapturePhase::setHostSupported(capturePhase);
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Adaptive bitrate: host capabilities: wire_budget=%d in_place=%d", wireBudget, inPlace);
            if (inPlace) {
                state.inPlaceChanges = true;
                modeKnown = true;
                hostDeclaredInPlace = true;
            }
        }
        else {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Adaptive bitrate: host has no /api/abr/capabilities; detecting keyframes after changes");
        }
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Adaptive bitrate: on (start %d kbps, ceiling %d kbps, busy scenes up to %d kbps, floor %d kbps, %d frames expected per %d ms, %s link%s)",
                state.currentKbps, state.ceilingKbps, state.boostCeilingKbps, state.floorKbps,
                state.expectedFramesPerWindow, BitratePolicy::kTickMs, link,
                wifi ? (state.boostCeilingKbps > state.ceilingKbps ? ", boost limited by Wi-Fi speed" : ", no boost (Wi-Fi speed)") :
                state.cautiousBoost ? ", cautious boost" : "");

    while (!s_Stop) {
        for (int slept = 0; slept < BitratePolicy::kTickMs && !s_Stop; slept += 50) {
            QThread::msleep(50);
        }
        if (s_Stop) {
            break;
        }

        BitratePolicy::Window window;
        // The requests to the host below take time too (up to seconds on a bad
        // link), so a window can be longer than a tick: judge it per tick
        const uint64_t windowEndUs = LiGetMicroseconds();
        const uint64_t windowMs = std::max<uint64_t>(BitratePolicy::kTickMs, (windowEndUs - windowStartUs) / 1000);
        windowStartUs = windowEndUs;
        auto perTick = [windowMs](uint32_t count) {
            return count == 0 ? 0 : std::max<uint32_t>(1, uint32_t(uint64_t(count) * BitratePolicy::kTickMs / windowMs));
        };
        window.received = perTick(s_Received.exchange(0));
        // bytes x 8 / ms = kbit/s
        window.usedKbps = int(std::min<uint64_t>(s_ReceivedBytes.exchange(0) * 8 / windowMs, 10000000));
        window.lossEvents = perTick(s_LossEvents.exchange(0));
        window.lostFrames = perTick(s_LostFrames.exchange(0));
        window.longestLossEvent = s_LongestLossEvent.exchange(0);

        // How far this window's best-case delay sits above the uncongested baseline
        const int64_t windowMin = s_WindowMinDelayUs.exchange(INT64_MAX);
        const uint32_t windowMaxHostUs = s_WindowMaxHostUs.exchange(0);
        windowMins[windowIndex] = windowMin;
        windowIndex = (windowIndex + 1) % kDelayBaselineWindows;
        const int64_t baseline = *std::min_element(std::begin(windowMins), std::end(windowMins));
        window.queueDelayMs = (windowMin != INT64_MAX && baseline != INT64_MAX) ?
                                  int(std::min<int64_t>((windowMin - baseline) / 1000, 60000)) : 0;
        // No video packets at all for this long is an outage; waiting for a
        // recovery frame still receives (dropped) packets, so it is not one
        window.outage = LiGetAndResetLongestVideoPacketGapUs() >= kOutageGapUs;
        window.unrecoverableFrames = perTick(LiGetAndResetUnrecoverableVideoFrames());

#ifdef Q_OS_DARWIN
        // The Mac's radio every 10 s (and at once when it changes), to line
        // up drops and clumps with the link
        if (wifi && state.tick % kWifiRateTicks == 0) {
            const char* link = macWifiLinkChange(state.tick % (2 * kWifiRateTicks) == 0);
            if (link[0] != '\0') {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Mac Wi-Fi: %s", link);
            }
        }
#endif
        // The Wi-Fi link speed changes as the Mac moves or the air gets busy
        if (wifi && state.tick % kWifiRateTicks == 0) {
            const int limit = wifiBoostCeiling();
            if (limit != state.boostCeilingKbps) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Adaptive bitrate: Wi-Fi speed changed; busy scenes up to %d kbps", limit);
                state.boostCeilingKbps = limit;
            }
        }

        // The host's view of the last window: send stalls (its socket backing
        // up, before the round trip rises) and how hard its encoder works.
        // Asked only of hosts with /api/abr/capabilities. One unanswered ask is
        // usually a Wi-Fi spike (the 300 ms timeout), exactly when stalls
        // matter: backing off a minute after one blinded the stall signal for
        // ~1 min after each spike. Only 5 unanswered in a row back off.
        if (hostHasAbrStatus && state.tick >= abrStatusRetryTick) {
            if (!http.getAbrStatus(300, &window.encoderPressure, &window.sendStalls)) {
                if (++abrStatusFailures >= 5) {
                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Adaptive bitrate: host status unanswered 5 times in a row; asking again in 1 min");
                    abrStatusRetryTick = state.tick + 120;
                    abrStatusFailures = 0;
                }
            }
            else {
                abrStatusFailures = 0;
            }
            if (window.encoderPressure >= 0 && !encoderPressureSeen) {
                encoderPressureSeen = true;
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Adaptive bitrate: host reports encoder pressure; busy scenes judged by it");
            }
            // "stalls" counts the last 2 s, so one stall shows in four windows in
            // a row; only a rising count is a new stall (else the cut after
            // the 2 s hold would repeat for the same stall)
            if (window.sendStalls >= 0) {
                const int reported = window.sendStalls;
                window.sendStalls = std::max(0, reported - lastSendStalls);
                lastSendStalls = reported;
            }
            if (window.sendStalls >= 0 && !sendStallsSeen) {
                sendStallsSeen = true;
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Adaptive bitrate: host reports send stalls; any stall cuts at once");
            }
        }

        // The control link's round trip over its uncongested baseline: it rises
        // with a Wi-Fi queue before video frames show any delay
        uint32_t rtt = 0, rttVariance = 0;
        if (LiGetEstimatedRttInfo(&rtt, &rttVariance) && rtt > 0) {
            rttMins[rttIndex] = rtt;
            rttIndex = (rttIndex + 1) % kRttBaselineWindows;
            const uint32_t rttBaseline = *std::min_element(std::begin(rttMins), std::end(rttMins));
            window.linkDelayMs = int(std::min<uint32_t>(rtt - std::min(rtt, rttBaseline), 60000));
        }

        // Stuck: packets arrive (no outage) but no frame has been decoded for
        // 2.5 s. The recovery frame keeps getting lost; ask for a keyframe now
        // rather than waiting for a frame to arrive whole first.
        if (window.received == 0 && !window.outage) {
            if (++frozenTicks >= kFrozenTicks && (frozenTicks - kFrozenTicks) % kFrozenRetryTicks == 0) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Adaptive bitrate: no picture for %d ms while packets arrive; requesting a keyframe",
                            frozenTicks * BitratePolicy::kTickMs);
                LiRequestIdrFrameWithReason("client: no picture while packets arrive");
            }
        }
        else {
            frozenTicks = 0;
        }

        // Does this host send a keyframe with every bitrate change? Watch the first changes.
        if (hostDeclaredInPlace) {
            changeAppliedUs = 0;
        }
        else if (changeAppliedUs != 0 && LiGetMicroseconds() - changeAppliedUs >= kKeyFrameAfterChangeUs) {
            // The keyframe can arrive before the HTTP answer does, so look from the request on
            const uint64_t keyFrameUs = s_LastKeyFrameUs.load(std::memory_order_relaxed);
            const bool keyFrame = keyFrameUs >= changeRequestedUs && keyFrameUs < changeAppliedUs + kKeyFrameAfterChangeUs;
            changeAppliedUs = 0;
            if (keyFrame) {
                changesWithoutKeyFrame = 0;
                if (!modeKnown || state.inPlaceChanges) {
                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Adaptive bitrate: the host sends a keyframe with each change; few, large steps");
                }
                state.inPlaceChanges = false;
                modeKnown = true;
            }
            else if (++changesWithoutKeyFrame >= 2 && !state.inPlaceChanges) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Adaptive bitrate: the host changes the bitrate in place (no keyframe); small, frequent steps");
                state.inPlaceChanges = true;
                modeKnown = true;
            }
        }

        if (retryWaitTicks > 0) {
            // Waiting after a failed request: time still passes for the policy
            retryWaitTicks--;
            state.tick++;
            state.ticksSinceChange++;
            continue;
        }

        const int previous = state.currentKbps;
        const BitratePolicy::State beforeDecision = state;
        const int topBefore = state.ceilingKbps;
        int next = BitratePolicy::decide(state, window);
        if (next == previous && unconfirmedKbps != 0) {
            // An earlier request got no answer, so the host may have applied it
            // or not. Ask for the lower of the two rates so both sides agree.
            next = unconfirmedKbps;
        }
        else if (next == previous) {
            continue;
        }
        if (state.ceilingKbps < topBefore && state.loweredCeiling) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Adaptive bitrate: %d kbps failed twice at the top this stream; top lowered to %d kbps",
                        topBefore, state.ceilingKbps);
        }

        int applied = next;
        const uint64_t requestUs = LiGetMicroseconds();
        const int status = http.setRuntimeBitrate(next, 2000, &applied);
        LiLogEvent(LI_EVENT_CURRENT_FRAME, "bitrate-request kbps=%d status=%d applied=%d", next, status, applied);
        unconfirmedKbps = status == 0 ? std::min(next, previous) : 0;
        if (status == 200) {
            retryBackoffTicks = 0;
            state.currentKbps = applied;
            changeRequestedUs = requestUs;
            changeAppliedUs = LiGetMicroseconds();
            if (applied < next) {
                // The host clamped it: never ramp past what it accepts
                state.boostCeilingKbps = std::min(state.boostCeilingKbps, std::max(applied, previous));
                userBoostCeilingKbps = std::min(userBoostCeilingKbps, state.boostCeilingKbps);
                if (applied < state.ceilingKbps) {
                    state.capKbps = std::min(state.capKbps, applied);
                    state.ceilingKbps = std::min(state.ceilingKbps, applied);
                    state.floorKbps = std::min(state.floorKbps, applied);
                }
            }
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Adaptive bitrate: %d -> %d kbps%s (%u loss events, %u frames lost, longest %u, queue delay %d ms, "
                        "network delay +%d ms%s, host processing up to %.1f ms, %u frames using %d kbps, knee %d kbps, %s)",
                        previous, applied, applied != next ? " (host clamped the request)" : "",
                        window.lossEvents, window.lostFrames, window.longestLossEvent, window.queueDelayMs, window.linkDelayMs,
                        window.outage ? ", outage" : "", windowMaxHostUs / 1000.0, window.received, window.usedKbps, state.capKbps,
                        state.inPlaceChanges ? "in-place host" : "keyframe host");
            if (applied > previous && applied > state.ceilingKbps) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Adaptive bitrate: busy scene, content used %d of %d kbps; boosted to %d kbps (up to %d)",
                            window.usedKbps, previous, applied, state.boostCeilingKbps);
            }
            if (next < previous && state.cutReason[0] != '\0') {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Adaptive bitrate: step down triggered by %s: %d",
                            state.cutReason, state.cutReasonValue);
            }
        }
        else if (status == 400) {
            // The bitrate does not fit the host's pacing ceiling. Going up: treat the
            // current bitrate as the ceiling and stop trying.
            if (next > previous && next > state.ceilingKbps && previous >= state.ceilingKbps) {
                // A busy-scene boost the host will not take: boost no further
                state.boostCeilingKbps = previous;
                userBoostCeilingKbps = previous;
            }
            else if (next > previous) {
                state.capKbps = state.ceilingKbps = state.boostCeilingKbps = previous;
                state.floorKbps = std::min(state.floorKbps, previous);
            }
            else {
                // A refused cut was not applied: undo what the decision recorded
                const int ticks = state.ticksSinceChange;
                state = beforeDecision;
                state.ticksSinceChange = ticks;
            }
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Adaptive bitrate: host refused %d kbps (over its pacing ceiling); staying at %d kbps",
                        next, previous);
        }
        else {
            // The change was not applied: undo what the decision recorded (knee,
            // hold, cut count) so a failed cut is not counted as a real one, and
            // retry after a wait that doubles each time. A timeout (a lossy or relayed
            // link) is not a refusal, so the adapter never gives up.
            const int ticks = state.ticksSinceChange;
            state = beforeDecision;
            state.ticksSinceChange = ticks;
            retryBackoffTicks = std::min(kMaxRetryBackoffTicks, std::max(2, retryBackoffTicks * 2));
            retryWaitTicks = retryBackoffTicks;
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Adaptive bitrate: request for %d kbps failed (host answered %d); retrying in %d ms",
                        next, status, retryBackoffTicks * BitratePolicy::kTickMs);
        }
    }
}
