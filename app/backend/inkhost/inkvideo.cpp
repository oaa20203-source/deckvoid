#include "inkvideo.h"

#include <algorithm>

namespace ink {

int FrameAssembler::retryIntervalUs() const
{
    return int(std::clamp<uint64_t>(2 * m_AskToResendUs + 2000, kNackMinRetryUs, kNackMaxRetryUs));
}

void FrameAssembler::markMissing(Pending& p, uint16_t upTo, uint64_t nowUs)
{
    for (uint16_t i = 0; i < upTo && i < p.packetCount; i++) {
        if (p.packets[i].isNull() && p.firstMissingUs == 0) {
            p.firstMissingUs = nowUs;
        }
    }
}

bool FrameAssembler::addPacket(const uint8_t* data, size_t length, uint64_t nowUs)
{
    VideoHeader h;
    if (!parseVideoHeader(data, length, h)) {
        return false;
    }
    if (m_HaveCursor && int32_t(h.frameNumber - m_Cursor) <= 0) {
        return true;   // a late resend of a frame already delivered or given up
    }

    Pending& p = m_Pending[h.frameNumber];
    if (p.packetCount == 0) {
        p.flags = h.flags;
        p.packetCount = h.packetCount;
        p.frameBytes = h.frameBytes;
        p.frameHash = h.frameHash;
        p.captureUs = h.captureUs;
        p.packets.resize(h.packetCount);
        p.askedUs.assign(h.packetCount, 0);
    }
    else if (p.packetCount != h.packetCount) {
        return false;
    }

    if (p.packets[h.packetIndex].isNull()) {
        if (p.askedUs[h.packetIndex] != 0) {
            // A resend we asked for: measure the ask-to-resend time (EWMA 1/4)
            const uint64_t sample = nowUs - p.askedUs[h.packetIndex];
            m_AskToResendUs = (3 * m_AskToResendUs + sample) / 4;
        }
        p.packets[h.packetIndex] = QByteArray((const char*)data + sizeof(VideoHeader), int(length - sizeof(VideoHeader)));
        p.received++;
    }
    if (h.packetIndex > p.highestIndex) {
        p.highestIndex = h.packetIndex;
    }
    // Missing below the newest index received
    markMissing(p, p.highestIndex, nowUs);

    // A newer frame has started: everything an older frame lacks is missing
    if (!m_HaveNewest || int32_t(h.frameNumber - m_NewestFrame) > 0) {
        for (auto& [number, older] : m_Pending) {
            if (int32_t(number - h.frameNumber) < 0) {
                markMissing(older, older.packetCount, nowUs);
            }
        }
        m_NewestFrame = h.frameNumber;
        m_HaveNewest = true;
    }

    deliverReady();
    return true;
}

void FrameAssembler::deliverReady()
{
    while (!m_Pending.empty()) {
        auto it = m_Pending.begin();
        const uint32_t number = it->first;
        Pending& p = it->second;
        const bool next = !m_HaveCursor || number == m_Cursor + 1;
        const bool decodableAfterLoss = (p.flags & (kVideoRecovery | kVideoKeyframe)) != 0;

        if (!p.complete()) {
            const bool laterRecovery = std::any_of(std::next(it), m_Pending.end(), [](const auto& e) {
                return e.second.complete() && (e.second.flags & (kVideoRecovery | kVideoKeyframe));
            });
            if (m_WaitingForRecovery && !decodableAfterLoss && laterRecovery) {
                // It could not be decoded anyway: don't wait for its repair
                m_Cursor = number;
                m_HaveCursor = true;
                m_Pending.erase(it);
                continue;
            }
            return;
        }
        if (!next && !m_WaitingForRecovery) {
            return;   // an earlier frame is still being repaired
        }

        Frame frame;
        frame.number = number;
        frame.flags = p.flags;
        frame.captureUs = p.captureUs;
        for (const QByteArray& packet : p.packets) {
            frame.data += packet;
        }
        const bool sizeOk = p.frameBytes == 0 || uint32_t(frame.data.size()) == p.frameBytes;
        const bool hashOk = fnv1a64((const uint8_t*)frame.data.constData(), size_t(frame.data.size())) == p.frameHash;
        m_Pending.erase(it);
        m_Cursor = number;
        m_HaveCursor = true;

        if (!sizeOk || !hashOk) {
            // Corrupt: like a lost frame
            m_HashMismatches++;
            m_WaitingForRecovery = true;
            m_RecoverDue = true;
            continue;
        }
        if (m_WaitingForRecovery && !decodableAfterLoss) {
            continue;   // references what was lost: drop it
        }
        m_WaitingForRecovery = false;
        m_HaveDelivered = true;
        m_LastDelivered = number;
        m_Ready.push_back(std::move(frame));
        m_Delivered++;
    }
}

std::vector<FrameAssembler::Frame> FrameAssembler::takeFrames()
{
    std::vector<Frame> out;
    out.swap(m_Ready);
    return out;
}

std::vector<FrameAssembler::Nack> FrameAssembler::takeNacks(uint64_t nowUs)
{
    std::vector<Nack> nacks;
    const uint64_t retryUs = uint64_t(retryIntervalUs());
    for (auto it = m_Pending.begin(); it != m_Pending.end();) {
        Pending& p = it->second;
        if (p.firstMissingUs != 0 && nowUs - p.firstMissingUs >= uint64_t(kFrameGiveUpUs)) {
            // Give up on this frame; frames are dropped until a recovery frame
            // Give up on this frame and everything before it; frames are
            // dropped until a recovery frame or keyframe
            m_GivenUp++;
            m_WaitingForRecovery = true;
            m_RecoverDue = true;
            m_Cursor = it->first;
            m_HaveCursor = true;
            it = m_Pending.erase(m_Pending.begin(), std::next(it));
            continue;
        }
        if (p.firstMissingUs != 0) {
            const uint16_t limit = int32_t(it->first - m_NewestFrame) < 0 ? p.packetCount : p.highestIndex;
            for (uint16_t i = 0; i < limit; i++) {
                if (p.packets[i].isNull() && (p.askedUs[i] == 0 || nowUs - p.askedUs[i] >= retryUs)) {
                    p.askedUs[i] = nowUs;
                    nacks.push_back({ it->first, i });
                }
            }
        }
        ++it;
    }
    deliverReady();
    return nacks;
}

bool FrameAssembler::takeRecover(uint64_t, uint32_t& lastDelivered)
{
    if (!m_RecoverDue) {
        return false;
    }
    m_RecoverDue = false;
    lastDelivered = m_LastDelivered;
    return true;
}

uint32_t InputRedundancy::add(const QByteArray& event)
{
    const uint32_t number = m_Next++;
    m_Recent.append({ number, event });
    while (m_Recent.size() > kInputRedundancy) {
        m_Recent.removeFirst();
    }
    return number;
}

QVector<QPair<uint32_t, QByteArray>> InputRedundancy::recent() const
{
    return m_Recent;
}

}
