#pragma once

// !ink in-stream A/B state, shared between the renderer (which switches)
// and the decoder (which splits the capture-to-display numbers by arm)
#include <atomic>
#include <cstdint>

namespace InkAb {
// current drawable count while INK_AB_DRAWABLES=1 runs, else 0
inline std::atomic<unsigned>& drawables() { static std::atomic<unsigned> v{0}; return v; }
// LiGetMicroseconds() of the last switch
inline std::atomic<uint64_t>& switchedUs() { static std::atomic<uint64_t> v{0}; return v; }

// Time blocked in Metal's nextDrawable: waiting for the display, not rendering
inline std::atomic<uint64_t>& drawableWaitUs() { static std::atomic<uint64_t> v{0}; return v; }
inline void noteDrawableWait(uint64_t us) { drawableWaitUs().fetch_add(us, std::memory_order_relaxed); }
}
