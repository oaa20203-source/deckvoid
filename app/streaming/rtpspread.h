#pragma once

#include <cstdint>
#include <cstdio>

// Receive-side RTP stamp spread, in the same buckets as the host's
// "Video RTP stamp spread" line, so the two can be compared every 10 s (host R17
// item 4). A gap in RTP time with consecutive frame numbers is the host skipping
// an unchanged frame or the game's own cadence, never loss (R17 item 5, R18 item 5);
// it is counted here and nowhere else. A 1-tick delta is a frame the host clamped
// to keep stamps strictly increasing (R19 item 2): it is counted as "clamped".
class RtpSpread
{
public:
    void add(uint32_t rtpTimestamp, int frameNumber)
    {
        if (m_HaveLast) {
            const int32_t ticks = int32_t(rtpTimestamp - m_LastRtp);
            const bool consecutive = frameNumber == m_LastFrame + 1;
            if (ticks <= 0) {
                m_Backward++;
            }
            else if (ticks == 1) {
                m_Clamped++;
            }
            else if (consecutive) {
                const double ms = ticks / 90.0;
                if (ms < 2) m_Under2++;
                else if (ms < 4) m_Under4++;
                else if (ms < 12) m_Under12++;
                else if (ms < 20) m_Under20++;
                else m_Over20++;
            }
            if (consecutive) {
                m_Frames++;
            }
            else {
                m_FrameGaps++;
            }
        }
        m_HaveLast = true;
        m_LastRtp = rtpTimestamp;
        m_LastFrame = frameNumber;
    }

    // Formats the line and starts a new period
    void takeLine(char* out, size_t size)
    {
        snprintf(out, size,
                 "Video RTP spread (client): frames=%u <2ms=%u 2-4ms=%u 4-12ms=%u 12-20ms=%u >20ms=%u "
                 "clamped=%u backward=%u frame_gaps=%u",
                 m_Frames, m_Under2, m_Under4, m_Under12, m_Under20, m_Over20, m_Clamped, m_Backward, m_FrameGaps);
        m_Frames = m_Under2 = m_Under4 = m_Under12 = m_Under20 = m_Over20 = 0;
        m_Clamped = m_Backward = m_FrameGaps = 0;
    }

    void reset() { *this = RtpSpread(); }

private:
    bool m_HaveLast = false;
    uint32_t m_LastRtp = 0;
    int m_LastFrame = 0;
    uint32_t m_Frames = 0, m_Under2 = 0, m_Under4 = 0, m_Under12 = 0, m_Under20 = 0, m_Over20 = 0;
    uint32_t m_Clamped = 0, m_Backward = 0, m_FrameGaps = 0;
};
