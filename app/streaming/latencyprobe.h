#pragma once

// !ink "Probe to screen" test mode (agreed with the host, off by default).
// Ctrl+Alt+Shift+P sends 10 probes 300 ms apart (control message 0x5513).
// For each, the host turns a black 32x32 block in the top-left corner of the
// captured frame white for 3 frames. The renderer samples the inner 16x16 of
// each decoded frame's luma plane while a probe is out and logs the time from
// sending the probe to rendering the first white frame. This covers the
// control path, capture conversion, encode, network, decode and render; not
// the game's own reaction to input.
// Needs INK_LATENCY_PROBE=1 on the Mac and ink_latency_probe on the host.

#include <Limelight.h>
#include <SDL.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <vector>

namespace LatencyProbe {

inline bool enabled()
{
    static const bool on = SDL_getenv("INK_LATENCY_PROBE") != nullptr &&
                           SDL_strcmp(SDL_getenv("INK_LATENCY_PROBE"), "1") == 0;
    return on;
}

struct State {
    std::atomic<bool> waiting{false};
    std::atomic<uint64_t> sentUs{0};
    std::atomic<int> probeId{0};
    int sent = 0;
    SDL_TimerID timer = 0;
    SDL_mutex* lock = SDL_CreateMutex();
    std::vector<double> results;
};

inline State& state()
{
    static State s;
    return s;
}

inline void finish()
{
    State& s = state();
    SDL_LockMutex(s.lock);
    std::vector<double> r = s.results;
    s.results.clear();
    s.sent = 0;
    SDL_UnlockMutex(s.lock);
    if (r.empty()) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Probe to screen: no white block seen (is ink_latency_probe on at the host?)");
        return;
    }
    std::sort(r.begin(), r.end());
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Probe to screen: %zu of 10 seen, median %.1f ms, p95 %.1f ms, best %.1f ms",
                r.size(), r[(r.size() - 1) / 2], r[std::min(r.size() - 1, (r.size() * 95 + 99) / 100 - 1)], r.front());
}

inline Uint32 tick(Uint32, void*)
{
    State& s = state();
    if (s.waiting.exchange(false)) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Probe to screen: probe %d not seen within 300 ms", s.probeId.load());
    }
    if (s.sent >= 10) {
        finish();
        s.timer = 0;
        return 0;
    }
    const int id = ++s.sent;
    s.probeId = id;
    s.sentUs = LiGetMicroseconds();
    s.waiting = true;
    if (LiSendLatencyProbe((uint16_t)id) != 0) {
        s.waiting = false;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Probe to screen: this connection cannot send probes (needs capture timing)");
        s.sent = 0;
        s.timer = 0;
        return 0;
    }
    return 300;
}

// Ctrl+Alt+Shift+P
inline void start()
{
    State& s = state();
    if (!enabled()) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Probe to screen: off (start !ink with INK_LATENCY_PROBE=1)");
        return;
    }
    if (s.timer != 0) {
        return;
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Probe to screen: sending 10 probes");
    s.timer = SDL_AddTimer(1, tick, nullptr);
}

// Renderer thread: luma plane of the frame about to be drawn
inline void checkFrame(const uint8_t* luma, size_t stride, int width, int height)
{
    State& s = state();
    if (!s.waiting.load(std::memory_order_relaxed) || luma == nullptr || width < 24 || height < 24) {
        return;
    }
    unsigned sum = 0;
    for (int y = 8; y < 24; y++) {
        const uint8_t* row = luma + (size_t)y * stride;
        for (int x = 8; x < 24; x++) {
            sum += row[x];
        }
    }
    if (sum / 256 > 200 && s.waiting.exchange(false)) {
        const double ms = (LiGetMicroseconds() - s.sentUs.load()) / 1000.0;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Probe to screen: probe %d, %.1f ms (send to render)", s.probeId.load(), ms);
        SDL_LockMutex(s.lock);
        s.results.push_back(ms);
        SDL_UnlockMutex(s.lock);
    }
}

}
