#pragma once

// The !ink host protocol ("ink/0"), client side. Written 2026-11-11 from the
// host session's to-do list (INK-TODO-FROM-HOST.md, "New host (ink-host)"),
// without the ink-host source. Everything marked ASSUMED must be checked
// against ink-host src/wire.h, src/control.h and src/secure_channel.h before
// the first real stream; all such choices live in this file.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ink {

// ---- Control connection (TLS 1.3 over TCP, same port number as UDP) --------
// Messages: 2-byte little-endian length, then that many bytes of text.
constexpr const char* kHello = "HELLO ink/0";
constexpr const char* kPaired = "PAIRED";
constexpr const char* kUnpaired = "UNPAIRED";
constexpr const char* kPairOk = "PAIR-OK";
constexpr const char* kStart = "START";
constexpr const char* kOk = "OK";
constexpr size_t kMaxControlMessage = 65535;

// Pairing code: first 4 bytes (little-endian) of
// SHA-256("ink pairing v0" + V + H + client fingerprint + host fingerprint),
// modulo 1,000,000, shown as six digits.
constexpr const char* kPairingLabel = "ink pairing v0";
// ASSUMED: the fingerprints enter that hash as their raw 32 SHA-256 bytes, not
// as 64 hex characters.
constexpr bool kPairingHashesRawFingerprints = true;

// Media key: 32 bytes from the TLS exporter with this label and no context
constexpr const char* kMediaExporterLabel = "ink media v0";
constexpr size_t kMediaKeyBytes = 32;

// ---- Datagrams (both directions) --------------------------------------------
// [8-byte sequence number][AES-256-GCM ciphertext][16-byte tag]
// Nonce = 4-byte direction tag + the 8-byte sequence number; the sequence
// number bytes are also the associated data.
constexpr size_t kSeqBytes = 8;
constexpr size_t kTagBytes = 16;
constexpr size_t kNonceBytes = 12;
constexpr size_t kReplayWindow = 1024;
constexpr uint8_t kDirHostToClient[4] = { 'h', '2', 'c', 0 };
constexpr uint8_t kDirClientToHost[4] = { 'c', '2', 'h', 0 };
// ASSUMED: the sequence number is little-endian on the wire (the control
// framing is little-endian).
inline void putSeq(uint8_t* out, uint64_t seq) { for (int i = 0; i < 8; i++) out[i] = uint8_t(seq >> (8 * i)); }
inline uint64_t getSeq(const uint8_t* in) { uint64_t v = 0; for (int i = 0; i < 8; i++) v |= uint64_t(in[i]) << (8 * i); return v; }

// ---- Plain datagram contents: a type byte first -----------------------------
// ASSUMED values: the to-do names these messages but not their numbers.
enum class Type : uint8_t {
    Video = 1,
    Audio = 2,
    Input = 3,
    Nack = 4,
    Recover = 5,
    Hello = 6,
    Bye = 7,
};

// ASSUMED layout of the 32-byte video header (all little-endian). The to-do
// gives only its size and that frames carry a number, a packet index, an
// FNV-1a frame hash and "recovery" / "keyframe" flags.
struct VideoHeader {
    uint8_t type;          // Type::Video
    uint8_t flags;         // kVideoKeyframe | kVideoRecovery
    uint16_t packetIndex;
    uint16_t packetCount;
    uint16_t reserved;
    uint32_t frameNumber;
    uint32_t frameBytes;   // the reassembled frame's size
    uint64_t frameHash;    // FNV-1a 64 over the reassembled frame (ASSUMED 64-bit)
    uint64_t captureUs;    // host capture time
};
static_assert(sizeof(VideoHeader) == 32, "the video header is 32 bytes");
constexpr uint8_t kVideoKeyframe = 0x01;
constexpr uint8_t kVideoRecovery = 0x02;

inline bool parseVideoHeader(const uint8_t* data, size_t length, VideoHeader& h)
{
    if (length < sizeof(VideoHeader) || data[0] != uint8_t(Type::Video)) {
        return false;
    }
    auto u16 = [&](size_t o) { return uint16_t(data[o] | data[o + 1] << 8); };
    auto u32 = [&](size_t o) { return uint32_t(u16(o)) | uint32_t(u16(o + 2)) << 16; };
    auto u64 = [&](size_t o) { return uint64_t(u32(o)) | uint64_t(u32(o + 4)) << 32; };
    h.type = data[0];
    h.flags = data[1];
    h.packetIndex = u16(2);
    h.packetCount = u16(4);
    h.reserved = u16(6);
    h.frameNumber = u32(8);
    h.frameBytes = u32(12);
    h.frameHash = u64(16);
    h.captureUs = u64(24);
    return h.packetCount > 0 && h.packetIndex < h.packetCount;
}

inline uint64_t fnv1a64(const uint8_t* data, size_t length)
{
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < length; i++) {
        hash ^= data[i];
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

// ---- Timing ------------------------------------------------------------------
constexpr int kHelloIntervalMs = 500;     // sealed hello at once and every 500 ms
constexpr int kHostSilenceTimeoutMs = 5000;
constexpr int kNackMinRetryUs = 4000;     // ask again after 2 x ask-to-resend + 2 ms, within 4..60 ms
constexpr int kNackMaxRetryUs = 60000;
constexpr int kFrameGiveUpUs = 60000;     // then send recover with the last frame delivered
constexpr int kInputRedundancy = 8;       // repeat the newest 8 keyboard/mouse events per datagram

}
