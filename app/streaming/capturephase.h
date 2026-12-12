#pragma once

// !ink capture phase: tells the host how far to shift its capture pickup so
// frames finish decoding just before the Mac's next vblank in fixed refresh.
//
// Each decoded frame's phase is measured against the vblank grid (taken from
// Metal presented times): slack = time from decoder output to the next vblank.
// A frame needs at least `floorUs` (render + latch) to make that vblank;
// otherwise it waits one more refresh. Every 2 s the controller picks the
// shift s that minimises the mean wait over the window,
//     wait_i(s) = floor + ((slack_i - floor - s) mod T),
// and moves the host's offset toward it by at most kMaxStepUs. The offset is
// a phase (mod T); the host applies the shortest signed change, so the offset
// can wrap to track drift. Control message 0x5514 (LiSendCapturePhaseOffset),
// only when the host lists "capture_phase_offset". INK_CAPTURE_PHASE=0 turns
// it off; INK_CAPTURE_PHASE_FLOOR_US overrides the floor (default 3000).

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <vector>

namespace InkCapturePhase {

// Pure controller logic, no I/O; unit-tested in tests/streaming.
class Controller {
public:
    static constexpr uint64_t kWindowUs = 2000000;
    static constexpr uint32_t kMaxStepUs = 500;
    static constexpr uint32_t kGridStepUs = 125;
    static constexpr uint32_t kMinGainUs = 300;
    static constexpr size_t kMinSamples = 120;

    // offsetUs: the shift the host already applies (kept when the decoder restarts)
    Controller(uint32_t intervalUs, uint32_t floorUs, uint32_t offsetUs = 0)
        : m_IntervalUs(intervalUs), m_FloorUs(std::min(floorUs, intervalUs)), m_OffsetUs(offsetUs % intervalUs) {}

    uint32_t intervalUs() const { return m_IntervalUs; }
    uint32_t offsetUs() const { return m_OffsetUs; }
    double lastMeanWaitUs() const { return m_LastMeanWaitUs; }
    double lastBestWaitUs() const { return m_LastBestWaitUs; }

    // slackUs: decoder output to the next vblank, in [0, T).
    void addSample(uint32_t slackUs) { m_Slack.push_back(slackUs % m_IntervalUs); }

    // Called every window. Returns true when the offset changed.
    bool update()
    {
        if (m_Slack.size() < kMinSamples) {
            m_Slack.clear();
            return false;
        }
        const double now = meanWait(0);
        uint32_t best = 0;
        double bestWait = now;
        for (uint32_t s = kGridStepUs; s < m_IntervalUs; s += kGridStepUs) {
            const double w = meanWait(s);
            if (w < bestWait - 1e-9) {
                bestWait = w;
                best = s;
            }
        }
        m_LastMeanWaitUs = now;
        m_LastBestWaitUs = bestWait;
        m_Slack.clear();
        if (best == 0 || now - bestWait < kMinGainUs) return false;

        // Move toward the best shift along the shorter way round, slewed.
        int64_t delta = best <= m_IntervalUs / 2 ? int64_t(best) : int64_t(best) - int64_t(m_IntervalUs);
        const int64_t maxStep = kMaxStepUs;
        delta = std::max<int64_t>(-maxStep, std::min<int64_t>(maxStep, delta));
        const int64_t next = (int64_t(m_OffsetUs) + delta) % int64_t(m_IntervalUs);
        m_OffsetUs = uint32_t(next < 0 ? next + m_IntervalUs : next);
        return true;
    }

    // Mean wait from decoder output to display if the host pickup moved s later.
    double meanWait(uint32_t s) const
    {
        if (m_Slack.empty()) return 0;
        const int64_t t = m_IntervalUs;
        double sum = 0;
        for (uint32_t slack : m_Slack) {
            int64_t r = (int64_t(slack) - int64_t(m_FloorUs) - int64_t(s)) % t;
            if (r < 0) r += t;
            sum += double(m_FloorUs) + double(r);
        }
        return sum / double(m_Slack.size());
    }

private:
    uint32_t m_IntervalUs;
    uint32_t m_FloorUs;
    uint32_t m_OffsetUs = 0;
    double m_LastMeanWaitUs = 0;
    double m_LastBestWaitUs = 0;
    std::vector<uint32_t> m_Slack;
};

// Runtime glue (defined in capturephase.cpp).
void newStream();  // the host starts every stream at offset 0, support unknown
void setHostSupported(bool supported);
void start(int displayRefreshHz, bool fixedRefresh);  // per decoder, also mid-stream
void stop();
void noteVblank(uint64_t presentedUs);    // Metal presented handler
void noteFrameReady(uint64_t decoderOutputUs);  // decode thread

} // namespace InkCapturePhase
