#pragma once

#include "backend/apollo/apolloclipboardsync.h"
#include "backend/apollo/apolloquickmenu.h"
#include <QMap>

#include <QSemaphore>
#include <QQuickWindow>

#include <atomic>
#include <memory>

#include <Limelight.h>
#include <opus_multistream.h>
#include "settings/streamingpreferences.h"
#include "input/input.h"
#include "video/decoder.h"
#include "audio/renderers/renderer.h"
#include "video/overlaymanager.h"
#include "video/clientpacingwarning.h"
#include "diagnostics/diagnosticcapture.h"
#if defined(Q_OS_DARWIN) && defined(HAVE_FFMPEG)
#include "video/ffmpeg-renderers/macdisplaytiming.h"
#endif
#ifdef HAVE_KWIN_SCANOUT_GUARD
#include "streaming/kwinscanoutguard.h"
#endif

class SupportedVideoFormatList : public QList<int>
{
public:
    operator int() const
    {
        int value = 0;

        for (const int v : *this) {
            value |= v;
        }

        return value;
    }

    void
    removeByMask(int mask)
    {
        int i = 0;
        while (i < this->length()) {
            if (this->value(i) & mask) {
                this->removeAt(i);
            }
            else {
                i++;
            }
        }
    }

    void
    deprioritizeByMask(int mask)
    {
        QList<int> deprioritizedList;

        int i = 0;
        while (i < this->length()) {
            if (this->value(i) & mask) {
                deprioritizedList.append(this->takeAt(i));
            }
            else {
                i++;
            }
        }

        this->append(std::move(deprioritizedList));
    }

    int maskByServerCodecModes(int serverCodecModes)
    {
        int mask = 0;

        const QMap<int, int> mapping = {
            {SCM_H264, VIDEO_FORMAT_H264},
            {SCM_H264_HIGH8_444, VIDEO_FORMAT_H264_HIGH8_444},
            {SCM_HEVC, VIDEO_FORMAT_H265},
            {SCM_HEVC_MAIN10, VIDEO_FORMAT_H265_MAIN10},
            {SCM_HEVC_REXT8_444, VIDEO_FORMAT_H265_REXT8_444},
            {SCM_HEVC_REXT10_444, VIDEO_FORMAT_H265_REXT10_444},
            {SCM_AV1_MAIN8, VIDEO_FORMAT_AV1_MAIN8},
            {SCM_AV1_MAIN10, VIDEO_FORMAT_AV1_MAIN10},
            {SCM_AV1_HIGH8_444, VIDEO_FORMAT_AV1_HIGH8_444},
            {SCM_AV1_HIGH10_444, VIDEO_FORMAT_AV1_HIGH10_444},
            {SCM_PYROWAVE, VIDEO_FORMAT_PYROWAVE},
            {SCM_PYROWAVE_444, VIDEO_FORMAT_PYROWAVE_444},
            {SCM_PYROWAVE_HDR10, VIDEO_FORMAT_PYROWAVE_HDR10},
            {SCM_PYROWAVE_HDR10_444, VIDEO_FORMAT_PYROWAVE_HDR10_444},
        };

        for (QMap<int, int>::const_iterator it = mapping.cbegin(); it != mapping.cend(); ++it) {
            if (serverCodecModes & it.key()) {
                mask |= it.value();
                serverCodecModes &= ~it.key();
            }
        }

        // Make sure nobody forgets to update this for new SCM values
        SDL_assert(serverCodecModes == 0);

        int val = *this;
        return val & mask;
    }
};

class Session : public QObject
{
    Q_OBJECT

    friend class SdlInputHandler;
    friend class DeferredSessionCleanupTask;
    friend class AsyncConnectionStartThread;

public:
    explicit Session(NvComputer* computer, NvApp& app, StreamingPreferences *preferences = nullptr);
    virtual ~Session();

    Q_INVOKABLE bool recoverDockVrr(QQuickWindow* window);
    Q_INVOKABLE void cancelDockVrrRecovery();
    Q_INVOKABLE bool checkSteamPerformanceOverlay(QQuickWindow* window);
    Q_INVOKABLE bool initialize(QQuickWindow* qtWindow);

    // Per-launch display choice for Apollo hosts: -1 host decides, 0 physical,
    // 1 virtual. Unset (-2) uses the apolloVirtualDisplay preference.
    void setApolloVirtualDisplay(int value) { m_ApolloVirtualDisplay = value; }
    Q_INVOKABLE void start();
    Q_INVOKABLE void interrupt();
    // !ink auto-resume: true when this stream ran for a while and then dropped
    // for a network reason (not a host error or a quit), so the GUI should
    // join the same game again at once. INK_AUTO_RESUME=0 turns it off.
    Q_INVOKABLE bool shouldAutoResume() const;
    // A new session for the same host and game, for auto-resume
    Q_INVOKABLE Session* createResumeSession();
    // Called for every decoded frame. Keeps its wall-clock time, which (unlike SDL
    // ticks) runs on while the Mac sleeps: a long gap at termination means the
    // Mac slept or the player left, so no automatic rejoin.
    static void noteVideoFrame();
    // True when the session ended before any video started (a rejoin that
    // could not reach the host yet): the GUI retries a rejoin after a pause
    Q_INVOKABLE bool autoResumeEnabled() const { return qgetenv("INK_AUTO_RESUME") != "0"; }
    Q_INVOKABLE bool failedBeforeStreaming() const { return m_UnexpectedTermination && !m_RejoinDeclined && m_StreamStartedMs == 0; }
    Q_PROPERTY(QStringList launchWarnings MEMBER m_LaunchWarnings NOTIFY launchWarningsChanged);

    static
    void getDecoderInfo(SDL_Window* window,
                        bool& isHardwareAccelerated, bool& isFullScreenOnly,
                        bool& isHdrSupported, QSize& maxResolution);

    static Session* get()
    {
        return s_ActiveSession;
    }

    Overlay::OverlayManager& getOverlayManager()
    {
        return m_OverlayManager;
    }

    bool clientPacingWarningsEnabled() const { return m_Preferences->connectionWarnings && !m_Preferences->hideVrrBufferWarnings; }
    ClientPacingWarning& clientPacingWarning() { return m_ClientPacingWarning; }
    bool hevcPacingAlternative() const { return m_HevcPacingAlternative; }

    int streamColorRange() const
    {
        return m_StreamConfig.colorRange;
    }

    QString vrrCalibrationContext() const;

    void flushWindowEvents();

    void setShouldExit(bool quitHostApp = false);

signals:
    // A host message that is not a failure (Apollo status 410): no stream starts.
    void displayLaunchNotice(QString text);

    void dockVrrChecked(const QString& result);
    void stageStarting(QString stage);

    void stageFailed(QString stage, int errorCode, QString failingPorts);

    void connectionStarted();

    void displayLaunchError(QString text);

    void quitStarting();

    void sessionFinished(int portTestResult);

    // Emitted after sessionFinished() when the session is ready to be destroyed
    void readyForDeletion();

    void launchWarningsChanged();
    void steamPerformanceOverlayChecked(bool off);

private:
    void exec();

    bool startConnectionAsync();

    bool validateLaunch(SDL_Window* testWindow);
    void applyAutoPyroWaveBitrate(int packetSize);

    void emitLaunchWarning(QString text);

    bool populateDecoderProperties(SDL_Window* window, int frameRate, bool probeMacUltraLowLatency = false);

    void qualifyPresentation(SDL_Window* window, int refresh);
    void snapshotPresentationSettings();

#if defined(Q_OS_DARWIN) && defined(HAVE_FFMPEG)
    void qualifyMacUltraLowLatencyVrr();
#endif

    IAudioRenderer* createAudioRenderer(const POPUS_MULTISTREAM_CONFIGURATION opusConfig);

    bool initializeAudioRenderer();

    bool testAudio(int audioConfiguration);

    int getAudioRendererCapabilities(int audioConfiguration);

    int getWindowDimensions(int& x, int& y, int& width, int& height);
    SDL_Window* createStreamWindow(int x, int y, int width, int height, Uint32 flags);

    void toggleFullscreen();

    // DeckVoid in-stream quick menu (SDL main thread only)
    void openQuickMenu();

    void notifyMouseEmulationMode(bool enabled);

    void updateOptimalWindowDisplayMode();

    enum class DecoderAvailability {
        None,
        Software,
        Hardware
    };

    static
    DecoderAvailability getDecoderAvailability(SDL_Window* window,
                                               StreamingPreferences::VideoDecoderSelection vds,
                                               int videoFormat, int width, int height, int frameRate);

    static
    bool chooseDecoder(StreamingPreferences::VideoDecoderSelection vds,
                       StreamingPreferences::RendererSelection renderer,
                       SDL_Window* window, int videoFormat, int width, int height,
                       int frameRate, bool enableVsync,
                       bool testOnly, IVideoDecoder*& chosenDecoder,
                       bool enableVrr = false, bool preferVrrRenderer = false,
                       int vrrDisplayRefreshHz = 0,
                       bool smoothVrrFrameTiming = true,
                       bool gamescopeMailbox = false, int vrrLatencyMode = 0,
                       bool gamescopeRepaint = false,
                       VrrTimingOptions vrrTimingOptions = {}, bool ultraLowLatencyVrr = false,
                       bool vrrDisplay = false);

    static
    void clStageStarting(int stage);

    static
    void clStageFailed(int stage, int errorCode);

    static
    void clConnectionTerminated(int errorCode);

    static
    void clRumble(unsigned short controllerNumber, unsigned short lowFreqMotor, unsigned short highFreqMotor);

    static
    void clConnectionStatusUpdate(int connectionStatus);

    static
    void clSetHdrMode(bool enabled);

    static
    void clRumbleTriggers(uint16_t controllerNumber, uint16_t leftTrigger, uint16_t rightTrigger);

    static
    void clSetMotionEventState(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz);

    static
    void clSetControllerLED(uint16_t controllerNumber, uint8_t r, uint8_t g, uint8_t b);

    static
    void clSetAdaptiveTriggers(uint16_t controllerNumber, uint8_t eventFlags, uint8_t typeLeft, uint8_t typeRight, uint8_t *left, uint8_t *right);

    static
    int arInit(int audioConfiguration,
               const POPUS_MULTISTREAM_CONFIGURATION opusConfig,
               void* arContext, int arFlags);

    static
    void arCleanup();

    static
    void arDecodeAndPlaySample(char* sampleData, int sampleLength);

    static
    int drSetup(int videoFormat, int width, int height, int frameRate, void*, int);

    static
    void drCleanup();

    static
    int drSubmitDecodeUnit(PDECODE_UNIT du);

    struct PresentationSettings {
        bool effectiveVsync = false;
        bool requestLowLatency = false;
        bool hostAdaptiveHint = false;
        bool preferNativePresenter = false;
        // VRR setting with V-Sync and refresh headroom: the display follows
        // each submission. Otherwise V-Sync presents on fixed refreshes.
        bool vrrDisplay = false;
        bool ultraLowLatencyVrr = false;
        int vrrLatencyMode = 0;
        VrrTimingOptions vrrTimingOptions;
        bool gamescopeMailbox = false;
        bool gamescopeRepaint = false;
        bool smoothVrrFrameTiming = true;
        int refreshRate = 0;
        StreamingPreferences::WindowMode effectiveWindowMode = StreamingPreferences::WM_WINDOWED;
        StreamingPreferences::VideoDecoderSelection decoderSelection = StreamingPreferences::VDS_AUTO;
        StreamingPreferences::RendererSelection rendererSelection = StreamingPreferences::RS_AUTO;
    };

    StreamingPreferences* m_Preferences;
    const StreamingPreferences::StreamVideoSettings m_RequestedVideo;
    ClientPacingWarning m_ClientPacingWarning;
    std::shared_ptr<std::atomic_bool> m_DockVrrCancel;
    PresentationSettings m_PresentationSettings;
#if defined(Q_OS_DARWIN) && defined(HAVE_FFMPEG)
    MacDisplayTiming m_MacUltraLowLatencyTarget;
#endif
    std::unique_ptr<DiagnosticCapture> m_DiagnosticCapture;
#ifdef HAVE_KWIN_SCANOUT_GUARD
    std::unique_ptr<KWinScanoutGuard> m_ScanoutGuard;
#endif
    bool m_IsFullScreen;
    bool m_HevcPacingAlternative = false;
    SupportedVideoFormatList m_SupportedVideoFormats; // Sorted in order of descending priority
    STREAM_CONFIGURATION m_StreamConfig;
    DECODER_RENDERER_CALLBACKS m_VideoCallbacks;
    AUDIO_RENDERER_CALLBACKS m_AudioCallbacks;
    NvComputer* m_Computer;
    NvApp m_App;
    SDL_Window* m_Window;
    IVideoDecoder* m_VideoDecoder;
    SDL_mutex* m_DecoderLock;
    bool m_AudioDisabled;
    bool m_AudioMuted;
    Uint32 m_FullScreenFlag;
    QQuickWindow* m_QtWindow;
    bool m_UnexpectedTermination;
    bool m_EndedByUser = false;   // the stream loop ended without a connection error
    int m_TerminationError = 0;
    uint64_t m_StreamStartedMs = 0;
    // An automatic rejoin may only /resume: it must never start an app the
    // player closed (F1 25 relaunched itself this way on 2026-12-12)
    bool m_IsAutoRejoin = false;
    bool m_RejoinDeclined = false;
    uint64_t m_StreamEndedMs = 0;
    SdlInputHandler* m_InputHandler;
    int m_MouseEmulationRefCount;
    int m_FlushingWindowEventsRef;
    QStringList m_LaunchWarnings;
    QString m_HostLaunchWarning;
    int m_AbrCeilingKbps = 0; // the user's bitrate: the adaptive bitrate never goes above it
    int m_ApolloVirtualDisplay = -2;

    // Apollo clipboard sync. State is only touched on the SDL main thread while
    // streaming; network calls run on the thread pool (startClipboardTransfer).
    ApolloClipboardSync m_ClipboardSync;

    ApolloQuickMenu m_QuickMenu;
    bool m_QuitHostAppOnEnd = false; // "Quit app on PC" from the quick menu
    void closeQuickMenu();
    void refreshQuickMenuOverlay();
    bool handleQuickMenuInput(SDL_Event& event);
    void activateQuickMenuItem();
    void startClipboardTransfer(bool push, const QString& text);
    void handleClipboardResult(SDL_Event& event);
    bool m_ShouldExit;

    bool m_AsyncConnectionSuccess;
    int m_PortTestResults;

    int m_ActiveVideoFormat;
    int m_ActiveVideoWidth;
    int m_ActiveVideoHeight;
    int m_ActiveVideoFrameRate;

    OpusMSDecoder* m_OpusDecoder;
    IAudioRenderer* m_AudioRenderer;
    OPUS_MULTISTREAM_CONFIGURATION m_ActiveAudioConfig;
    OPUS_MULTISTREAM_CONFIGURATION m_OriginalAudioConfig;
    int m_AudioSampleCount;
    // Set while (re)creating the decoder: true for the stream's first decoder
    bool m_FirstDecoderForStream = false;
    bool m_DecoderCreatedForStream = false;
    Uint32 m_DropAudioEndTime;

    Overlay::OverlayManager m_OverlayManager;

    static CONNECTION_LISTENER_CALLBACKS k_ConnCallbacks;
    static Session* s_ActiveSession;
    static QSemaphore s_ActiveSessionSemaphore;
};
