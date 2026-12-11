#include "sdl.h"

#ifdef Q_OS_DARWIN
#include <CoreAudio/CoreAudio.h>

// Sets the default output device's IO period for this process; logs and
// returns false if the device refuses
static bool setMacOutputBufferFrames(UInt32 frames)
{
    AudioObjectPropertyAddress defaultOut = { kAudioHardwarePropertyDefaultOutputDevice,
                                              kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &defaultOut, 0, nullptr, &size, &device) != noErr ||
            device == kAudioObjectUnknown) {
        return false;
    }
    AudioObjectPropertyAddress bufferSize = { kAudioDevicePropertyBufferFrameSize,
                                              kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    UInt32 previous = 0, now = 0;
    size = sizeof(previous);
    AudioObjectGetPropertyData(device, &bufferSize, 0, nullptr, &size, &previous);
    const OSStatus status = AudioObjectSetPropertyData(device, &bufferSize, 0, nullptr, sizeof(frames), &frames);
    size = sizeof(now);
    AudioObjectGetPropertyData(device, &bufferSize, 0, nullptr, &size, &now);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Audio device period: %u -> %u frames (asked %u, status %d)",
                (unsigned)previous, (unsigned)now, (unsigned)frames, (int)status);
    return status == noErr && now == frames;
}
#endif

#include <QtGlobal>

#include <Limelight.h>

SdlAudioRenderer::SdlAudioRenderer()
    : m_AudioDevice(0),
      m_AudioBuffer(nullptr)
{
    SDL_assert(!SDL_WasInit(SDL_INIT_AUDIO));

    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_InitSubSystem(SDL_INIT_AUDIO) failed: %s",
                     SDL_GetError());
        SDL_assert(SDL_WasInit(SDL_INIT_AUDIO));
    }
}

bool SdlAudioRenderer::prepareForPlayback(const OPUS_MULTISTREAM_CONFIGURATION* opusConfig)
{
    SDL_AudioSpec want, have;

    SDL_zero(want);
    want.freq = opusConfig->sampleRate;
    want.format = AUDIO_F32SYS;
    want.channels = opusConfig->channelCount;

    // On PulseAudio systems, setting a value too small can cause underruns for other
    // applications sharing this output device. We impose a floor of 480 samples (10 ms)
    // to mitigate this issue. Otherwise, we will buffer up to 3 frames of audio which
    // is 15 ms at regular 5 ms frames and 30 ms at 10 ms frames for slow connections.
    // The buffering helps avoid audio underruns due to network jitter.
#ifdef Q_OS_DARWIN
    // CoreAudio is the only user of its buffer. SDL3 (under sdl2-compat) pulls
    // more than 10 ms at a time, so a 10 ms queue target starved the speaker:
    // measured 194 of 200 chunks a second played, the rest arriving to a full
    // queue and dropped (~3% of the audio, as gaps). 15 ms keeps up; 20 ms
    // never runs empty.
    // !ink: the 20 ms floor came from the Mac's audio device pulling 512
    // frames (10.7 ms) at a time. Asking the device (for this process only)
    // for 240-frame periods makes it pull every 5 ms, matching the host's
    // 5 ms packets, so the queue can be shallower: 15 ms instead of 20, plus
    // 5.7 ms less in the device period (about 10.7 ms less audio delay).
    // Simulated: 10 ms underruns ~11 times in 2 min while the host still
    // sends 10 ms pairs and the Mac clock runs fast; 15 ms is clean with both
    // pairs and 5 ms singles. Underruns still grow the target by 10 ms.
    // INK_AUDIO_IO_FRAMES=0 keeps the old setup.
    const int ioFrames = qEnvironmentVariableIsSet("INK_AUDIO_IO_FRAMES") ?
        qEnvironmentVariableIntValue("INK_AUDIO_IO_FRAMES") : 240;
    if (ioFrames >= 64 && ioFrames <= 1024 && setMacOutputBufferFrames((UInt32)ioFrames)) {
        want.samples = ioFrames;
        m_MinTargetDeviceMs = 15;
        m_TargetDeviceMs = 15;
    }
    else {
        want.samples = SDL_max(480, opusConfig->samplesPerFrame * 2);
        m_MinTargetDeviceMs = 20;
        m_TargetDeviceMs = 20;
    }
#else
    want.samples = SDL_max(480, opusConfig->samplesPerFrame * 3);
#endif

    m_FrameDurationMs = opusConfig->samplesPerFrame / (opusConfig->sampleRate / 1000);
    m_FrameSize = opusConfig->samplesPerFrame *
                  opusConfig->channelCount *
                  getAudioBufferSampleSize();

    m_AudioDevice = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (m_AudioDevice == 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to open audio device: %s",
                     SDL_GetError());
        return false;
    }

    m_AudioBuffer = SDL_malloc(m_FrameSize);
    m_Channels = opusConfig->channelCount;
    // Room for a chunk stretched by up to 4% (and then some)
    m_StretchBuffer = (float*)SDL_malloc(m_FrameSize * 2);
    if (m_AudioBuffer == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to allocate audio buffer");
        return false;
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Desired audio buffer: %u samples (%u bytes)",
                want.samples,
                want.samples * want.channels * getAudioBufferSampleSize());

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Obtained audio buffer: %u samples (%u bytes)",
                have.samples,
                have.size);

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "SDL audio driver: %s",
                SDL_GetCurrentAudioDriver());

    // Start playback
    SDL_PauseAudioDevice(m_AudioDevice, 0);

    return true;
}

SdlAudioRenderer::~SdlAudioRenderer()
{
    if (m_AudioDevice != 0) {
        // Stop playback
        SDL_PauseAudioDevice(m_AudioDevice, 1);
        SDL_CloseAudioDevice(m_AudioDevice);
    }

    if (m_AudioBuffer != nullptr) {
        SDL_free(m_AudioBuffer);
    }
    SDL_free(m_StretchBuffer);

    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    SDL_assert(!SDL_WasInit(SDL_INIT_AUDIO));
}

void* SdlAudioRenderer::getAudioBuffer(int*)
{
    return m_AudioBuffer;
}

namespace {
constexpr Uint32 kEmergencyDropMs = 80;
// Squeeze while more than this is waiting in Moonlight's queue
constexpr Uint32 kSqueezeAboveMs = 20;
// Stretch while nothing is waiting and the speaker holds this much less than
// its target. At 5 ms (an absolute floor) stretching almost never ran (18
// stretched against 2136 squeezed), so a steady clock difference between the
// PC and the Mac's audio device was paid as a gap: the speaker ran dry once
// every 10.0 s, all stream long. SDL pulls ~10.7 ms per callback, so the
// stretch has to start well before the queue is nearly empty.
constexpr Uint32 kStretchBelowTargetMs = 5;
// 4% faster or slower: below what the ear notices as pitch on short spans
constexpr double kStretchShare = 0.04;
}

Uint32 SdlAudioRenderer::resample(const float* in, Uint32 inFrames, Uint32 outFrames)
{
    // Linear interpolation over the chunk, end points kept so chunks join
    for (Uint32 i = 0; i < outFrames; i++) {
        const double pos = outFrames > 1 ? (double)i * (inFrames - 1) / (outFrames - 1) : 0;
        const Uint32 a = (Uint32)pos;
        const Uint32 b = SDL_min(a + 1, inFrames - 1);
        const float t = (float)(pos - a);
        for (Uint32 c = 0; c < m_Channels; c++) {
            m_StretchBuffer[i * m_Channels + c] = in[a * m_Channels + c] * (1 - t) + in[b * m_Channels + c] * t;
        }
    }
    return outFrames * m_Channels * sizeof(float);
}

bool SdlAudioRenderer::submitAudio(int bytesWritten)
{
    if (bytesWritten == 0) {
        // Nothing to do
        return true;
    }

    const Uint32 pendingMs = (Uint32)LiGetPendingAudioDuration();
    const Uint32 deviceMsBefore = SDL_GetQueuedAudioSize(m_AudioDevice) / m_FrameSize * m_FrameDurationMs;

    // Emergencies only: with more than 80 ms waiting (a long stall that
    // released at once), squeezing would take seconds, so drop chunks (at most
    // every other one). Normal clumps are absorbed by squeezing below.
    if (pendingMs > kEmergencyDropMs && !m_DroppedLastChunk) {
        m_DroppedLastChunk = true;
        m_StatDropped++;
        logAudioStats(pendingMs, deviceMsBefore);
        return true;
    }
    m_DroppedLastChunk = false;

    // Provide backpressure on the queue to ensure too many frames don't build up
    // in SDL's audio queue, but don't wait forever to avoid a deadlock if the
    // audio device fails.
    for (int i = 0; i < 100; i++) {
        // Our device may enter a permanent error status upon removal, so we need
        // to recreate the audio device to pick up the new default audio device.
        if (SDL_GetAudioDeviceStatus(m_AudioDevice) == SDL_AUDIO_STOPPED) {
            return false;
        }

        // Only queue more samples while SDL's queue is at or below the adaptive target
        if (SDL_GetQueuedAudioSize(m_AudioDevice) / m_FrameSize * m_FrameDurationMs <= m_TargetDeviceMs) {
            break;
        }

        SDL_Delay(1);
    }

    // The speaker had nothing left to play: an audible gap. Checked after the
    // wait above, not before it: with audio backed up, this call starts while
    // the device is still full, and the gap opens during the wait (a check at
    // the start saw no underruns while the speaker ran empty 6 times a second).
    if (m_StartedPlaying && SDL_GetQueuedAudioSize(m_AudioDevice) == 0) {
        m_StatUnderruns++;
    }

    // Stretch or squeeze this chunk to follow the clumps (see m_StretchBuffer)
    const void* chunk = m_AudioBuffer;
    int chunkBytes = bytesWritten;
    if (m_StretchBuffer != nullptr) {
        const Uint32 inFrames = bytesWritten / (m_Channels * sizeof(float));
        const Uint32 waitingMs = (Uint32)LiGetPendingAudioDuration();
        const Uint32 deviceBytes = SDL_GetQueuedAudioSize(m_AudioDevice);
        const Uint32 deviceMs = deviceBytes * m_FrameDurationMs / m_FrameSize;
        Uint32 outFrames = inFrames;
        if (waitingMs > kSqueezeAboveMs) {
            outFrames = (Uint32)(inFrames * (1 - kStretchShare) + 0.5);
            m_StatSqueezed++;
        }
        else if (waitingMs == 0 && deviceMs + kStretchBelowTargetMs <= m_TargetDeviceMs && m_StartedPlaying) {
            outFrames = (Uint32)(inFrames * (1 + kStretchShare) + 0.5);
            m_StatStretched++;
        }
        if (outFrames != inFrames && inFrames > 1) {
            chunkBytes = (int)resample((const float*)m_AudioBuffer, inFrames, outFrames);
            chunk = m_StretchBuffer;
        }
    }

    if (SDL_QueueAudio(m_AudioDevice, chunk, chunkBytes) < 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to queue audio sample: %s",
                     SDL_GetError());
        return false;
    }
    else {
        m_StartedPlaying = true;
        m_StatQueued++;
    }

    {
        // PC send to Mac speaker, when the host sends audio send times:
        // this packet's age now, plus what is queued ahead of it
        const int64_t ageUs = LiGetAudioCaptureAgeUs(LiGetCurrentAudioRtpTimestamp());
        if (ageUs >= 0 && ageUs < 1000000) {
            m_SumEndToEndUs += (Uint64)ageUs + (Uint64)SDL_GetQueuedAudioSize(m_AudioDevice) * 1000 * m_FrameDurationMs / m_FrameSize;
            m_EndToEndSamples++;
        }
    }
    logAudioStats(pendingMs, SDL_GetQueuedAudioSize(m_AudioDevice) / m_FrameSize * m_FrameDurationMs);
    return true;
}

// The Mac output's fixed delay after SDL's queue: one device period plus the
// device's own latency and safety offset, in ms (0 when unknown)
static double macOutputHardwareMs()
{
#ifdef Q_OS_DARWIN
    AudioObjectPropertyAddress defaultOut = { kAudioHardwarePropertyDefaultOutputDevice,
                                              kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &defaultOut, 0, nullptr, &size, &device) != noErr) {
        return 0;
    }
    UInt32 period = 0, latency = 0, safety = 0;
    Float64 rate = 0;
    AudioObjectPropertyAddress a = { kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    size = sizeof(period); AudioObjectGetPropertyData(device, &a, 0, nullptr, &size, &period);
    a.mSelector = kAudioDevicePropertyLatency; a.mScope = kAudioObjectPropertyScopeOutput;
    size = sizeof(latency); AudioObjectGetPropertyData(device, &a, 0, nullptr, &size, &latency);
    a.mSelector = kAudioDevicePropertySafetyOffset;
    size = sizeof(safety); AudioObjectGetPropertyData(device, &a, 0, nullptr, &size, &safety);
    a.mSelector = kAudioDevicePropertyNominalSampleRate; a.mScope = kAudioObjectPropertyScopeGlobal;
    size = sizeof(rate); AudioObjectGetPropertyData(device, &a, 0, nullptr, &size, &rate);
    return rate > 0 ? (period + latency + safety) * 1000.0 / rate : 0;
#else
    return 0;
#endif
}

void SdlAudioRenderer::logAudioStats(Uint32 pendingMs, Uint32 deviceMs)
{
    // 10 s summary: how long sound spends on the Mac, arrival to speaker
    m_SumPendingMs += pendingMs;
    m_SumDeviceMs += deviceMs;
    m_SumSamples++;
    if (m_SummaryStartMs == 0) {
        m_SummaryStartMs = SDL_GetTicks();
    }
    else if (SDL_GetTicks() - m_SummaryStartMs >= 10000 && m_SumSamples != 0) {
        const double waiting = (double)m_SumPendingMs / m_SumSamples;
        const double queued = (double)m_SumDeviceMs / m_SumSamples;
        const double hardware = macOutputHardwareMs();
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Audio on the Mac (10 s avg): waiting %.1f + speaker queue %.1f + device %.1f = %.1f ms from arrival to speaker",
                    waiting, queued, hardware, waiting + queued + hardware);
        if (m_EndToEndSamples != 0) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Audio PC send to Mac speaker (10 s avg): %.1f ms (about %.1f ms from capture, adding the host's ~10 ms)",
                        m_SumEndToEndUs / 1000.0 / m_EndToEndSamples + hardware,
                        m_SumEndToEndUs / 1000.0 / m_EndToEndSamples + hardware + 10.0);
            m_SumEndToEndUs = 0;
            m_EndToEndSamples = 0;
        }
        m_SummaryStartMs = SDL_GetTicks();
        m_SumPendingMs = m_SumDeviceMs = 0;
        m_SumSamples = 0;
    }

    m_StatMaxPendingMs = SDL_max(m_StatMaxPendingMs, pendingMs);
    m_StatMaxDeviceMs = SDL_max(m_StatMaxDeviceMs, deviceMs);

    const Uint32 now = SDL_GetTicks();
    if (m_StatWindowStartMs == 0) {
        m_StatWindowStartMs = now;
        return;
    }
    if (now - m_StatWindowStartMs < 1000) {
        return;
    }

    // Adapt the speaker buffer: as small as possible without audible gaps
    const Uint32 previousTarget = m_TargetDeviceMs;
    // The first seconds of a stream deliver audio in bursts while the link
    // settles; underruns then grew the buffer to 50 ms in 3 s and it stayed
    // there. They do not count for 5 s.
    if (m_StreamSeconds < 5) {
        m_StreamSeconds++;
        m_StatUnderruns = 0;
    }
    // !ink: try a 10 ms floor after 30 clean seconds at 15 ms with audio
    // arriving evenly; any gap at 10 ms puts the floor back to 15 for good.
    // Opt-in (INK_AUDIO_FLOOR_TRIAL=1): the PC's audio device only offers a
    // 10 ms period, so audio arrives in 10 ms pairs and a 10 ms floor runs dry.
    if (m_MinTargetDeviceMs == 15 && !m_FloorTrialFailed &&
            qEnvironmentVariableIntValue("INK_AUDIO_FLOOR_TRIAL") == 1) {
        m_CleanSeconds = (m_StatUnderruns == 0 && m_StatMaxPendingMs <= 5) ? m_CleanSeconds + 1 : 0;
        if (m_CleanSeconds >= 30) {
            m_MinTargetDeviceMs = 10;
            m_TargetDeviceMs = SDL_min(m_TargetDeviceMs, 10u);
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Audio: 30 s clean, trying a 10 ms speaker buffer floor");
        }
    }
    else if (m_MinTargetDeviceMs == 10 && m_StatUnderruns != 0) {
        m_MinTargetDeviceMs = 15;
        m_TargetDeviceMs = SDL_max(m_TargetDeviceMs, 15u);
        m_FloorTrialFailed = true;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Audio: gap at the 10 ms floor, back to 15 ms for this stream");
    }

    if (m_StatUnderruns >= 2) {
        m_TargetDeviceMs = SDL_min(60u, m_TargetDeviceMs + 10);
        m_CalmSeconds = 0;
    }
    // Come back down 5 ms every 2 calm seconds (was 5: after a burst of late
    // audio the buffer took 45 s to fall from 60 to 15 ms)
    else if (m_StatUnderruns == 0 && ++m_CalmSeconds >= 2) {
        m_TargetDeviceMs = SDL_max(m_MinTargetDeviceMs, m_TargetDeviceMs - 5);
        m_CalmSeconds = 0;
    }

    // One line per second, only when something is worth seeing
    if (m_StatDropped != 0 || m_StatUnderruns != 0 || m_StatMaxPendingMs > kSqueezeAboveMs ||
            previousTarget != m_TargetDeviceMs || m_StatSqueezed != 0 || m_StatStretched != 0) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Audio 1s: played %u, dropped %u, speaker ran dry %u, max waiting %u ms, max device queue %u ms, speaker buffer %u -> %u ms, squeezed %u, stretched %u",
                    m_StatQueued, m_StatDropped, m_StatUnderruns, m_StatMaxPendingMs, m_StatMaxDeviceMs,
                    previousTarget, m_TargetDeviceMs, m_StatSqueezed, m_StatStretched);
    }
    m_StatWindowStartMs = now;
    m_StatQueued = m_StatDropped = m_StatUnderruns = 0;
    m_StatSqueezed = m_StatStretched = 0;
    m_StatMaxPendingMs = m_StatMaxDeviceMs = 0;
}

IAudioRenderer::AudioFormat SdlAudioRenderer::getAudioBufferFormat()
{
    return AudioFormat::Float32NE;
}
