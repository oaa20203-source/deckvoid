#pragma once

#include "renderer.h"
#include "SDL_compat.h"

class SdlAudioRenderer : public IAudioRenderer
{
public:
    SdlAudioRenderer();

    virtual ~SdlAudioRenderer();

    virtual bool prepareForPlayback(const OPUS_MULTISTREAM_CONFIGURATION* opusConfig);

    virtual void* getAudioBuffer(int* size);

    virtual bool submitAudio(int bytesWritten);

    virtual AudioFormat getAudioBufferFormat();

private:
    SDL_AudioDeviceID m_AudioDevice;
    void* m_AudioBuffer;
    Uint32 m_FrameSize;
    Uint32 m_FrameDurationMs;

    // Once-a-second audio health line in the log, to line up audio trouble
    // with video loss: chunks played, chunks dropped to catch up, times the
    // speaker ran dry, and the deepest queues seen.
    void logAudioStats(Uint32 pendingMs, Uint32 deviceMs);
    Uint32 m_StatWindowStartMs = 0;
    Uint32 m_SummaryStartMs = 0;
    Uint64 m_SumPendingMs = 0;
    Uint64 m_SumDeviceMs = 0;
    Uint32 m_SumSamples = 0;
    Uint64 m_SumEndToEndUs = 0;
    Uint32 m_EndToEndSamples = 0;
    Uint32 m_StatQueued = 0;
    Uint32 m_StatDropped = 0;
    Uint32 m_StatUnderruns = 0;
    Uint32 m_StatMaxPendingMs = 0;
    Uint32 m_StatMaxDeviceMs = 0;
    bool m_StartedPlaying = false;
    // Catch-up drops (emergencies only, see submitAudio) are spread out, at
    // most every other chunk.
    bool m_DroppedLastChunk = false;
    Uint32 m_StreamSeconds = 0;        // seconds of stats so far (startup grace)

    // Stretch and squeeze: on Wi-Fi audio arrives in clumps, so the queue
    // swings between empty (a gap) and backed up (a drop). Instead, a chunk is
    // played up to 4% slower while the speaker runs low and up to 4% faster
    // while audio waits, which is inaudible and keeps the delay steady.
    Uint32 resample(const float* in, Uint32 inFrames, Uint32 outFrames);
    float* m_StretchBuffer = nullptr;
    Uint32 m_Channels = 2;
    Uint32 m_StatSqueezed = 0;
    Uint32 m_StatStretched = 0;

    // Adaptive speaker buffer, for the lowest latency the link allows: keep
    // 20 ms queued for the speaker, grow by 10 ms (to 60 ms) in any second where
    // it ran dry twice, and shrink by 5 ms after 5 calm seconds.
    Uint32 m_TargetDeviceMs = 20;
    Uint32 m_MinTargetDeviceMs = 20;
    Uint32 m_CleanSeconds = 0;
    bool m_FloorTrialFailed = false;
    Uint32 m_CalmSeconds = 0;
};
