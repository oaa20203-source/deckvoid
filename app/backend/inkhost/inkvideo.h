#pragma once

#include "inkwire.h"

#include <QByteArray>
#include <QVector>
#include <cstdint>
#include <map>
#include <vector>

namespace ink {

// Reassembles ink video frames and decides what to ask the host for
// (to-do G steps 6 and 7):
// - Frames are rebuilt by frame number and packet index, checked against the
//   FNV-1a hash, and delivered in order.
// - A packet is missing once a higher index of the same frame has arrived, or
//   once a newer frame has started. Missing packets are asked for at once
//   (nack); a packet is asked for again after 2 x the measured ask-to-resend
//   time + 2 ms, kept within 4 to 60 ms.
// - 60 ms after a frame first missed a packet, it is given up: the client sends
//   recover with the last frame delivered, and frames are dropped until one
//   flagged recovery or keyframe arrives (it is decodable).
class FrameAssembler
{
public:
    struct Frame {
        uint32_t number = 0;
        uint8_t flags = 0;
        uint64_t captureUs = 0;
        QByteArray data;
    };
    struct Nack {
        uint32_t frame;
        uint16_t packetIndex;
    };

    // One video datagram (plain, header first). Returns false if malformed.
    bool addPacket(const uint8_t* data, size_t length, uint64_t nowUs);

    // Complete frames ready for the decoder, in order
    std::vector<Frame> takeFrames();
    // Packets to ask for now (first asks and due re-asks)
    std::vector<Nack> takeNacks(uint64_t nowUs);
    // If a frame was given up, the last delivered frame number to send in
    // recover (once per give-up); false otherwise
    bool takeRecover(uint64_t nowUs, uint32_t& lastDelivered);

    int retryIntervalUs() const;
    uint64_t framesDelivered() const { return m_Delivered; }
    uint64_t framesGivenUp() const { return m_GivenUp; }
    uint64_t hashMismatches() const { return m_HashMismatches; }

private:
    struct Pending {
        uint8_t flags = 0;
        uint16_t packetCount = 0;
        uint32_t frameBytes = 0;
        uint64_t frameHash = 0;
        uint64_t captureUs = 0;
        uint16_t highestIndex = 0;
        uint16_t received = 0;
        uint64_t firstMissingUs = 0;     // when a packet of this frame was first known missing
        std::vector<QByteArray> packets;
        std::vector<uint64_t> askedUs;   // last ask time per packet (0 = never)
        bool complete() const { return received == packetCount; }
    };

    void markMissing(Pending& p, uint16_t upTo, uint64_t nowUs);
    void deliverReady();

    std::map<uint32_t, Pending> m_Pending;   // by frame number
    std::vector<Frame> m_Ready;
    bool m_HaveDelivered = false;
    uint32_t m_LastDelivered = 0;
    uint32_t m_NewestFrame = 0;
    bool m_HaveNewest = false;
    bool m_WaitingForRecovery = false;
    bool m_HaveCursor = false;
    uint32_t m_Cursor = 0;                  // the last frame delivered, dropped or given up
    bool m_RecoverDue = false;
    uint64_t m_AskToResendUs = 10000;        // smoothed, starts at 10 ms
    uint64_t m_Delivered = 0, m_GivenUp = 0, m_HashMismatches = 0;
};

// Keyboard and mouse events are numbered, and every input datagram repeats the
// newest 8 (to-do G step 9), so a lost datagram costs nothing.
class InputRedundancy
{
public:
    // Returns the event's number
    uint32_t add(const QByteArray& event);
    // The newest events, oldest first, at most kInputRedundancy
    QVector<QPair<uint32_t, QByteArray>> recent() const;

private:
    uint32_t m_Next = 1;
    QVector<QPair<uint32_t, QByteArray>> m_Recent;
};

}
