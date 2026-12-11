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
    Uint32 m_StatQueued = 0;
    Uint32 m_StatDropped = 0;
    Uint32 m_StatUnderruns = 0;
    Uint32 m_StatMaxPendingMs = 0;
    Uint32 m_StatMaxDeviceMs = 0;
    bool m_StartedPlaying = false;
    // Catch-up drops are spread out (at most every other chunk) so a burst of
    // late packets costs a few short gaps instead of a run of missing audio.
    bool m_DroppedLastChunk = false;
    // Audio waiting beyond this is dropped to keep delay down. Starts at 30 ms
    // and rises to 50 ms when packets arrive in bursts (Wi-Fi), where the queue
    // swings past 30 ms on its own and dropping cost ~3% of the audio.
    Uint32 m_DropThresholdMs = 30;
    Uint32 m_DropCalmSeconds = 0;
    Uint32 m_StreamSeconds = 0;        // seconds of stats so far (startup grace)

    // Adaptive speaker buffer, for the lowest latency the link allows: keep
    // 20 ms queued for the speaker, grow by 10 ms (to 60 ms) in any second where
    // it ran dry twice, and shrink by 5 ms after 5 calm seconds.
    Uint32 m_TargetDeviceMs = 20;
    Uint32 m_MinTargetDeviceMs = 20;
    Uint32 m_CalmSeconds = 0;
};
