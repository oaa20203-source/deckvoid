#pragma once

#include <algorithm>
#include <cstdint>

// How long frames take to arrive, for the adaptive bitrate. No Qt or network code,
// so it can be unit tested (tests/streaming).
//
// A frame's delay is its arrival minus its RTP timestamp minus the time the host
// says it held the frame. After a freeze the host can stamp a frame LATER than the
// moment that held time starts counting (seen 2026-12-18 on the Steam Deck: 417 ms
// held, stamped 422 ms after its start). Taking the whole held time out then makes
// the frame look hundreds of ms too fast, and as the lowest delay of the last
// minute it made every normal frame look late: the bitrate was cut from 27.5 to
// 9.5 Mbps on a link that was fine.
//
// The error is never more than the held time itself, so frames held much longer
// than the host's recent best are left out. "Recent best" rather than a fixed
// limit, so a host that is always slow (a busy GPU) is still measured.
class FrameDelayMeter
{
public:
    static constexpr uint32_t kHeldMarginUs = 10000;
    static constexpr uint64_t kSlotUs = 500000;
    static constexpr int kSlots = 4;    // the host's best of the last 2 s

    struct Sample {
        bool known = false;             // at least one frame could be measured
        int64_t minDelayUs = 0;         // lowest delay, plus the constant clock offset
        uint32_t minHeldUs = 0;         // the held time of the frame that set it
        uint32_t maxHeldUs = 0;         // the longest held time, frames left out included
        uint32_t leftOut = 0;           // frames held too long to measure
    };

    void frame(uint64_t completeUs, uint32_t rtpTimestamp, uint32_t heldUs)
    {
        if (rtpTimestamp == 0) {
            return;
        }
        if (m_LastRtp != 0 && rtpTimestamp < m_LastRtp && m_LastRtp - rtpTimestamp > 0x80000000U) {
            m_Wraps++;
        }
        m_LastRtp = rtpTimestamp;
        m_Sample.maxHeldUs = std::max(m_Sample.maxHeldUs, heldUs);
        if (tooLong(completeUs, heldUs)) {
            m_Sample.leftOut++;
            return;
        }
        const int64_t rtpUs = int64_t(((m_Wraps << 32) | rtpTimestamp) * 1000 / 90);
        const int64_t delayUs = int64_t(completeUs) - rtpUs - int64_t(heldUs);
        if (!m_Sample.known || delayUs < m_Sample.minDelayUs) {
            m_Sample.known = true;
            m_Sample.minDelayUs = delayUs;
            m_Sample.minHeldUs = heldUs;
        }
    }

    // The frames since the last call
    Sample take()
    {
        const Sample sample = m_Sample;
        m_Sample = Sample();
        return sample;
    }

private:
    bool tooLong(uint64_t nowUs, uint32_t heldUs)
    {
        if (heldUs == 0) {
            return false;               // unknown: nothing is taken out
        }
        const uint64_t slot = nowUs / kSlotUs + 1;
        Slot& mine = m_Best[slot % kSlots];
        if (mine.number != slot) {
            mine = {slot, heldUs};
        }
        mine.heldUs = std::min(mine.heldUs, heldUs);
        uint32_t best = heldUs;
        for (const Slot& s : m_Best) {
            if (s.number != 0 && s.number + kSlots > slot) {
                best = std::min(best, s.heldUs);
            }
        }
        return heldUs > best + kHeldMarginUs;
    }

    struct Slot {
        uint64_t number = 0;
        uint32_t heldUs = 0;
    };
    Slot m_Best[kSlots];
    uint32_t m_LastRtp = 0;
    uint64_t m_Wraps = 0;
    Sample m_Sample;
};

// The uncongested delay: the lowest window of the last minute, long enough that a
// standing queue does not become the baseline
class DelayBaseline
{
public:
    static constexpr int kWindows = 120;

    // Adds one window; returns how far it sits above the baseline (0 when unknown)
    int add(const FrameDelayMeter::Sample& sample)
    {
        m_Index = (m_Index + 1) % kWindows;
        m_Windows[m_Index] = sample;
        m_Lowest = -1;
        for (int i = 0; i < kWindows; i++) {
            // Newest first, so the age is that of the latest window this low
            const int at = (m_Index - i + kWindows) % kWindows;
            if (m_Windows[at].known && (m_Lowest < 0 || m_Windows[at].minDelayUs < m_Windows[m_Lowest].minDelayUs)) {
                m_Lowest = at;
            }
        }
        if (!sample.known) {
            return 0;
        }
        return int(std::min<int64_t>((sample.minDelayUs - m_Windows[m_Lowest].minDelayUs) / 1000, 60000));
    }

    bool known() const { return m_Lowest >= 0; }
    int64_t delayUs() const { return known() ? m_Windows[m_Lowest].minDelayUs : 0; }
    uint32_t heldUs() const { return known() ? m_Windows[m_Lowest].minHeldUs : 0; }
    int ageWindows() const { return known() ? (m_Index - m_Lowest + kWindows) % kWindows : 0; }

private:
    FrameDelayMeter::Sample m_Windows[kWindows];
    int m_Index = 0;
    int m_Lowest = -1;
};
