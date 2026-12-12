#include "capturephase.h"

#include <Limelight.h>
#include <SDL.h>
#include <QtGlobal>

#include <memory>
#include <mutex>

namespace InkCapturePhase {

namespace {
std::atomic<bool> g_HostSupported{false};
std::atomic<bool> g_Active{false};
std::atomic<uint64_t> g_LastVblankUs{0};
std::atomic<uint32_t> g_IntervalUs{0};

std::mutex g_Lock;  // decode thread only, plus start/stop
std::unique_ptr<Controller> g_Controller;
uint64_t g_WindowStartUs = 0;
uint64_t g_LastLogUs = 0;
uint32_t g_OffsetUs = 0;  // what the host applies; outlives a decoder restart
}

void newStream()
{
    std::lock_guard<std::mutex> guard(g_Lock);
    g_HostSupported = false;
    g_OffsetUs = 0;
}

void setHostSupported(bool supported)
{
    g_HostSupported = supported;
}

void start(int displayRefreshHz, bool fixedRefresh)
{
    std::lock_guard<std::mutex> guard(g_Lock);
    g_Active = false;
    g_Controller.reset();
    g_LastVblankUs = 0;
    const bool disabled = qEnvironmentVariableIsSet("INK_CAPTURE_PHASE") &&
        qEnvironmentVariableIntValue("INK_CAPTURE_PHASE") == 0;
    if (disabled || !fixedRefresh || displayRefreshHz <= 0) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Capture phase: off (%s)",
                    disabled ? "INK_CAPTURE_PHASE=0" : "not fixed refresh");
        return;
    }
    bool ok = false;
    int floorUs = qEnvironmentVariableIntValue("INK_CAPTURE_PHASE_FLOOR_US", &ok);
    if (!ok || floorUs <= 0) floorUs = 3000;
    const uint32_t interval = uint32_t(1000000 / displayRefreshHz);
    g_IntervalUs = interval;
    g_Controller = std::make_unique<Controller>(interval, uint32_t(floorUs), g_OffsetUs);
    g_WindowStartUs = 0;
    g_LastLogUs = 0;
    g_Active = true;
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Capture phase: armed, refresh interval %u us, floor %d us (sends only if the host lists capture_phase_offset)",
                interval, floorUs);
}

void stop()
{
    std::lock_guard<std::mutex> guard(g_Lock);
    g_Active = false;
    g_Controller.reset();
}

void noteVblank(uint64_t presentedUs)
{
    if (g_Active.load(std::memory_order_relaxed)) {
        g_LastVblankUs.store(presentedUs, std::memory_order_relaxed);
    }
}

void noteFrameReady(uint64_t readyUs)
{
    if (!g_Active.load(std::memory_order_relaxed) || !g_HostSupported.load(std::memory_order_relaxed)) {
        return;
    }
    const uint64_t vblank = g_LastVblankUs.load(std::memory_order_relaxed);
    const uint32_t interval = g_IntervalUs.load(std::memory_order_relaxed);
    if (vblank == 0 || interval == 0) return;
    // Ignore a grid sample older than 100 ms: the display may have paused.
    const int64_t sinceVblank = int64_t(readyUs) - int64_t(vblank);
    if (sinceVblank > 100000 || sinceVblank < -100000) return;
    int64_t phase = sinceVblank % int64_t(interval);
    if (phase < 0) phase += interval;
    const uint32_t slack = uint32_t(int64_t(interval) - phase) % interval;

    std::lock_guard<std::mutex> guard(g_Lock);
    if (!g_Controller) return;
    g_Controller->addSample(slack);
    if (g_WindowStartUs == 0) g_WindowStartUs = readyUs;
    if (readyUs - g_WindowStartUs < Controller::kWindowUs) return;
    g_WindowStartUs = readyUs;

    if (g_Controller->update()) {
        g_OffsetUs = g_Controller->offsetUs();
        if (LiSendCapturePhaseOffset(g_OffsetUs) != 0) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Capture phase: sending offset %u us failed", g_OffsetUs);
        }
    }
    if (readyUs - g_LastLogUs >= 10000000) {
        g_LastLogUs = readyUs;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Capture phase (2 s window): offset %u us; Mac wait decode-to-vblank mean %.2f ms, best possible %.2f ms",
                    g_Controller->offsetUs(), g_Controller->lastMeanWaitUs() / 1000.0,
                    g_Controller->lastBestWaitUs() / 1000.0);
    }
}

} // namespace InkCapturePhase
