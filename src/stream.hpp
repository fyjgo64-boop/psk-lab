#pragma once

#include "media.hpp"

#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>

class NativePreview;
class StreamSymbolFeed;
namespace diagnostics { class ReplayHistory; }
struct GpuVideoFrame;

struct TimestampStats {
    void observe(qint64 us);
    QJsonObject json() const;

    qint64 count = 0;
    qint64 missing = 0;
    qint64 duplicates = 0;
    qint64 backwards = 0;
    qint64 firstUs = 0;
    qint64 lastUs = 0;
    qint64 maxStepUs = 0;
};

struct VideoPacketTimestamps {
    TimestampStats pts;
    TimestampStats dts;
    qint64 invalidRecords = 0;
};

// Source-side measurements in native sample frames, separate from decoded PCM and playback.
struct AudioCaptureInputStats {
    QString source;
    QString format;
    TimestampStats readyRead;
    TimestampStats reads;
    qint64 requestedBufferFrames = 0;
    qint64 bufferFrames = 0;
    qint64 nativePeriodFrames = 0;
    qint64 peakAvailableFrames = 0;
    qint64 maxReadFrames = 0;
    qint64 bytesRead = 0;
    qint64 framesRead = 0;
    qint64 partialFrameBytes = 0;
    qint64 sourceProcessedUs = 0;
    qint64 overrunEvents = 0;
    qint64 knownLostFrames = 0; // -1 when the source reports a loss without a count
    int sourceError = 0;
};

struct CaptureStats {
    QSize inputSize;
    QString error;
    std::uint64_t received = 0;
    std::uint64_t rateLimited = 0;
    std::uint64_t overwritten = 0;
    std::uint64_t discardedAtClose = 0;
    qint64 videoQueueLimit = 0;
    qint64 videoQueuePeak = 0;
    double inputFps = 0;
    double timestampFps = 0;
    double peakRateWindowFps = 0;
    bool sustainedOverrate = false;
    std::uint64_t audioSamples = 0;
    qint64 audioSubmittedSamples = 0;
    qint64 audioDequeuedSamples = 0;
    qint64 audioQueuePeakSamples = 0;
    qint64 audioQueueLimitSamples = 0;
    qint64 audioQueueRejectedSamples = 0;
    qint64 audioDiscardedAtClose = 0;
    QString audioFailure;
    qint64 audioFailureUs = -1;
    AudioCaptureInputStats audioInput;
    qint64 deviceWarmupUs = 0;
    qint64 deviceWindowUs = 0;
    qint64 firstAudioOffsetUs = 0;
    qint64 audioTargetSamples = 0;
    qint64 maxVideoGapUs = 0;
    std::uint64_t warmupVideoFrames = 0;
    std::uint64_t warmupAudioFrames = 0;
    std::uint64_t audioPrerollFrames = 0;
    std::uint64_t audioHeadTrimSamples = 0;
    std::uint64_t audioTailTrimSamples = 0;
    std::uint64_t videoTimestampFallbacks = 0;
    std::uint64_t videoBoundaryFrames = 0;
    std::uint64_t videoBoundaryRoundedFrames = 0;
    std::uint64_t videoLongGaps = 0;
    TimestampStats deviceVideoTime;
    TimestampStats arrivalVideoTime;
    TimestampStats mappedVideoPts;
};

struct TimedCaptureFrame {
    QImage image;
    QByteArray pcm;
    qint64 ptsMs = 0;
    qint64 videoIndex = -1;
    qint64 audioFrames = 0;
    std::shared_ptr<const GpuVideoFrame> gpuImage;
    QByteArray nv12;

    bool hasVideo() const { return !image.isNull() || gpuImage || !nv12.isEmpty(); }
    qsizetype captureBytes() const { return image.sizeInBytes() + nv12.size(); }
};

class CaptureFrames {
public:
    enum class DeviceState { running, readyToStop, warmupTimedOut, drainTimedOut };
    // Dual-camera runs observed 1.915 s between microphone reads. Reserve
    // room for that burst without changing video memory or playback prefill.
    static constexpr int audioBufferMs = 3000;
    static constexpr int videoBufferMs = 1500;

    explicit CaptureFrames(int targetFps, bool synchronizeDevices = false, qint64 durationUs = 0);
    bool usesDeviceClock() const { return synchronizeDevices_; }
    void startDevices();
    qint64 arrivalUs() const;
    DeviceState deviceState() const;
    bool beginDeviceDrain(int audioRate);
    void submit(QImage image, qint64 deviceUs = -1, qint64 arrivalUs = -1);
    void submitNv12(QByteArray pixels, QSize size, qint64 deviceUs, qint64 arrivalUs);
    void submitAudio(QByteArray pcm, int sampleRate, int channels, qint64 arrivalUs = -1);
    void recordAudioInput(const AudioCaptureInputStats& input);
    void failAudio(QString reason, QString error);
    void finishDevices(DeviceState state);
    TimedCaptureFrame take(bool withAudio);
    void fail(QString error);
    void seal();
    bool sealed() const;
    void close();
    CaptureStats stats() const;
    qint64 takeCallbackGapUs();

private:
    void enqueueVideo(TimedCaptureFrame frame, QSize size, qint64 deviceUs, qint64 arrivalUs);
    qint64 videoTime(qint64 deviceUs, qint64 arrivalUs);
    void observeDeviceVideoRate();

    const int targetFps_;
    const bool synchronizeDevices_;
    qint64 durationUs_;
    mutable std::mutex mutex_;
    std::deque<TimedCaptureFrame> frames_;
    std::deque<TimedCaptureFrame> audio_;
    QByteArray warmupPcm_;
    qsizetype queuedBytes_ = 0;
    qint64 queuedAudioSamples_ = 0;
    CaptureStats stats_;
    qint64 previousCallbackUs_ = -1;
    qint64 callbackGapUs_ = -1;
    QElapsedTimer clock_;
    QElapsedTimer session_;
    qint64 audioFirstMs_ = -1;
    qint64 lastSlot_ = -1;
    qint64 firstWarmupVideoUs_ = -1;
    qint64 deviceWindowStartUs_ = -1;
    qint64 cameraFirstUs_ = -1;
    qint64 cameraOffsetUs_ = 0;
    qint64 audioClockOriginUs_ = 0;
    qint64 deviceAudioFrames_ = 0;
    qint64 lastVideoUs_ = -1;
    qint64 rateWindowStartUs_ = 0;
    std::uint64_t rateWindowStartCount_ = 1;
    int consecutiveFastWindows_ = 0;
    bool microphoneWarmed_ = false;
    bool videoBoundarySeen_ = false;
    bool devicesStarted_ = false;
    bool closed_ = false;
};

class LiveStreamControls {
public:
    struct LinkRevision {
        psk::LinkConfig config;
        std::uint64_t revision = 0;
    };

    explicit LiveStreamControls(const psk::LinkConfig& link) : link_{link, 0} {}
    void setLink(const psk::LinkConfig& link);
    LinkRevision link() const;
    std::atomic<qint64> endUs{0};
    // Per-segment video consumption on the audio playback clock.
    std::atomic<qint64> consumedVideo{0};

private:
    mutable std::mutex mutex_;
    LinkRevision link_;
};

struct StreamRequest {
    MediaRequest media;
    std::shared_ptr<StreamSymbolFeed> symbols;
    int bitrateKbps = 1800;
    int autoBitrateLimitKbps = 0;
    int workers = 2;
    bool hardwareInput = false;
    bool repeatFile = false;
    bool cameraInput = false;
    bool cameraNv12 = false;
    bool liveInput = false;
    bool audio = false;
    bool headlessAudio = false;
    bool avTiming = false;
    bool metricsOnly = false;
    bool carrierTrial = false;
    bool testOutputRestart = false;
    QString outputDeviceName;
    bool resourceTracking = false;
    bool previewMarkers = false;
    std::shared_ptr<NativePreview> nativePreview;
    QString previewDecodeTrace;
    QString cameraName;
    QString microphoneName;
    int captureAudioRate = 0;
    int captureAudioChannels = 0;
    int cameraPresetHeight = 0;
    int cameraPresetFps = 0;
    QSize cameraFormatSize;
    double cameraFormatMinFps = 0;
    double cameraFormatMaxFps = 0;
    QString cameraPixelFormat;
    std::shared_ptr<CaptureFrames> capture;
    std::shared_ptr<LiveStreamControls> controls;
    std::shared_ptr<diagnostics::ReplayHistory> replay;
    qint64 mediaStartUs = 0;

    bool usesHttpLiveInput() const;
};

struct StreamAudioResult {
    qint64 captureEncoderSamples = 0;
    int decodedBlocks = 0;
    qint64 decodedSamples = 0;
    qint64 decodedGapSamples = 0;
    qint64 decodedOverlapSamples = 0;
    qint64 firstPtsMs = 0;
    qint64 lastPtsMs = 0;
    qint64 playedSamples = 0;
    qint64 silenceSamples = 0;
    qint64 droppedSamples = 0;
    int underruns = 0;
    qint64 processedSamples = 0;
    qint64 sinkBufferFrames = 0;
    qint64 startupReserveSamples = 0;
    qint64 startupVideoMs = 0;
    qint64 queuePeakSamples = 0;
    qint64 firstQueueOverflowPtsMs = -1;
    qint64 minimumRefillReserveSamples = 0;
    double maxRefillIntervalMs = 0;
    double maxUnderrunMs = 0;
    int syncSamples = 0;
    double syncP95Ms = 0;
    double syncMaxMs = 0;
    double firstAtSinkMs = 0;
    QByteArray decodedSha256;
    QByteArray playedSha256;
    QString sink;
    QString outputDevice;
    int outputRestarts = 0;
    qint64 resubmittedSamples = 0;
    QString error;
};

struct StreamResult {
    MediaResult media;
    qint64 mediaDurationUs = 0;
    double airtimeSeconds = 0;
    qint64 retryIdleNs = 0; // Channel evolution during backoff, separate from occupied airtime.
    struct BitrateChange {
        int nextKbps = 0;
        double airKbps = 0;
        double drainKbps = 0;
        qint64 bufferedBytes = 0;
        QString reason;
    } bitrateChange;
    QJsonArray linkChanges;
    QJsonArray carrierTrialSamples;
    // A rejected RF attempt is never a delivered payload. Keep the two
    // counts separate even if automatic retransmission repairs the stream.
    std::uint64_t retryAttempts = 0;
    std::uint64_t repairedPackets = 0;
    std::uint64_t repairedRejections = 0;
    QString repairFailure;
    double recoveryMaxMs = 0;
    qsizetype recoveryQueuePeakBytes = 0;
    QJsonArray recoveryEvents;
    QJsonArray recoveryTransitions;
    double peakMobileMarginDb = 0;
    unsigned scheduledAhead = 0;
    double wallMs = 0;
    double firstFrameMs = 0;
    double lastFrameMs = 0;
    double decodeGapMaxMs = 0;
    double firstCompressedMs = 0;
    double packetDelay95Ms = 0;
    double packetDelayMaxMs = 0;
    qint64 videoFirstPtsMs = 0;
    qint64 videoLastPtsMs = 0;
    std::uint64_t videoNonmonotonicPts = 0;
    VideoPacketTimestamps encoderVideoTimestamps;
    VideoPacketTimestamps decoderVideoTimestamps;
    TimestampStats decodedVideoPts;
    std::uint64_t peakWorkingSetBytes = 0;
    std::uint64_t gpuDesktopStartBytes = 0;
    std::uint64_t gpuDesktopPeakBytes = 0;
    std::uint64_t compressedQueuePeakBytes = 0;
    QJsonArray compressedQueueOverflowHistory;
    bool encoderBackpressure = false;
    int workers = 0;
    QString bilibiliRoomId;
    QString bilibiliStreamFormat;
    std::uint64_t inFlightBytesPeak = 0;
    std::uint64_t decoderBytesPeak = 0;
    QJsonObject codecIo;
    QJsonObject codecFailure;
    QJsonObject previewDecoder;
    QJsonObject previewRenderer;
    QString previewError;
    QString previewFallback;
    QJsonArray previewResources;
    QJsonObject latestLoad;
    QJsonObject resourceReport;
    qint64 compressedQueueBytes = 0;
    std::uint64_t submittedPackets = 0;
    QByteArray txSha256;
    QByteArray rxSha256;
    CaptureStats capture;
    StreamAudioResult audio;
    std::uint64_t capturedFrames = 0;
    std::uint64_t presentedFrames = 0;
    std::uint64_t previewDroppedFrames = 0;
    double presentationFps = 0;
    double firstPresentedMs = 0;
    double presentationGapMaxMs = 0;
    bool encoderOk = false;
    bool decoderOk = false;
    bool recovered = false;
    bool previewEnabled = false;
    bool stopped = false;
    bool durationReached = false;
    bool keptUp = false;
    QJsonArray realtimeFailures;
    bool audioEnabled = false;

    double decodedFps() const;
    bool playbackKeptUp(int expectedFps) const;
};

using StreamPreview = std::function<void(TimedCaptureFrame, const StreamResult&)>;
QSize streamCanvasSize(int videoHeight);
psk::SignalSource streamSignalSource(const StreamRequest& request);
StreamResult streamVideo(const StreamRequest& request, const StreamPreview& preview = {},
                         const TransferCancelled& shouldStop = {});
QJsonObject streamReport(const StreamRequest& request, const StreamResult& result);
bool writeStreamReport(const QString& filename, const StreamRequest& request, const StreamResult& result);
