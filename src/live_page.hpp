#pragma once

#include "stream.hpp"
#include "resource_trace.hpp"
#include "video_quality.hpp"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QPoint>
#include <QPointer>
#include <QWidget>

#include <atomic>
#include <deque>
#include <limits>
#include <optional>
#include <vector>

class CameraCapture;
class VideoCompare;
class AvPlayback;
struct ChannelProfile;
class RadioControls;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTimer;

int previewPollIntervalMs(int fps);

class PreviewCadence {
public:
    void reset(int fps);
    bool enabled() const { return periodNs_ > 0; }
    bool ready(qint64 nowNs, std::size_t queued, bool finished) const;
    void painted(qint64 nowNs, std::size_t rasterQueue = 0);
    int nextPollMs(qint64 nowNs) const;

private:
    qint64 periodNs_ = 0;
    qint64 idealNextNs_ = -1;
    qint64 earliestNextNs_ = 0;
    std::size_t prefillFrames_ = 0;
};

class PlaybackBuffer {
public:
    struct QueueState {
        qint64 firstVideoMs = 0;
        qint64 lastVideoMs = 0;
        qint64 firstAudioMs = 0;
        qint64 audioEndMs = 0;
        qint64 audioSampleFrames = 0;
        std::size_t videoFrames = 0;
        qint64 audioDroppedSamples = 0;
        qint64 audioPeakSamples = 0;
        qint64 firstAudioOverflowPtsMs = -1;
        bool hasVideo = false;
        bool hasAudio = false;
    };

    explicit PlaybackBuffer(bool audio = false) : videoCapacity_(audio ? 120 : 48) {}
    void update(TimedCaptureFrame frame, const StreamResult& stats);
    TimedCaptureFrame take(qint64 throughMs = std::numeric_limits<qint64>::max());
    TimedCaptureFrame takeAudio();
    QueueState queueState();
    StreamResult stats();
    bool empty();
    std::uint64_t dropped();

private:
    std::mutex mutex_;
    const std::size_t videoCapacity_;
    std::deque<TimedCaptureFrame> frames_;
    std::deque<TimedCaptureFrame> pcm_;
    StreamResult stats_;
    std::uint64_t dropped_ = 0;
    qint64 audioDroppedSamples_ = 0;
    qint64 audioPeakSamples_ = 0;
    qint64 firstAudioOverflowPtsMs_ = -1;
    qsizetype queuedPcmBytes_ = 0;
    qint64 lastVideoMs_ = -1;
};

class LiveSymbols;
class StreamDisplay final : public QWidget {
public:
    explicit StreamDisplay(QWidget* parent = nullptr);
    ~StreamDisplay() override;
    void display(QImage image);
    bool submit(TimedCaptureFrame frame);
    qint64 lastSubmittedIndex() const { return submittedIndex_; }
    qint64 lastSubmittedPts() const { return submittedPts_; }
    void attachHistory(StreamRequest& request, bool pictures);
    bool canSubmit();
    bool startNativeClock(std::function<void()> poll);
    void stopNativeClock();
    static int markerLightness(const TimedCaptureFrame& frame);
    bool configureNative(bool windowed, QSize size, bool trace, qint64 captureIndex);
    std::shared_ptr<NativePreview> nativePreview() const { return native_; }
    QString previewError() const;
    QImage snapshot();
    bool writeNativeTrace(const QString& filename);
    void displayPending(PlaybackBuffer& playback, bool endOfStream);
    void reset(int pacedFps = 0, bool tracePaint = false, qint64 captureIndex = -1);
    bool writePaintTrace(const QString& filename) const;
    bool traceTailReady() const;
    int nextPreviewPollMs() const;
    std::uint64_t presentedFrames() const { return presented_; }
    QSize previewFrameSize() const { return previewFrameSize_; }
    double framesPerSecond() const;
    void recordPlayback(StreamResult& result, std::uint64_t queueDrops) const;
    resources::Intervals takeIntervals();

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;

private:
    struct PaintSample {
        qint64 videoIndex;
        qint64 begin;
        qint64 returned;
    };
    void recordPresented();
    PreviewCadence cadence_;
    struct PollClock;
    std::unique_ptr<PollClock> clock_;
    std::vector<PaintSample> paintSamples_;
    bool tracePaint_ = false;
    QImage image_;
    qint64 submittedIndex_=-1,submittedPts_=-1;
    QSize previewFrameSize_;
    QImage captured_;
    qint64 captureIndex_ = -1;
    QWidget* nativeSurface_ = nullptr;
    std::shared_ptr<NativePreview> native_;
    std::shared_ptr<diagnostics::ReplayHistory> history_;
    std::shared_ptr<m8::Recorder> experiment_;
    int inferredFps_ = 0;
    QString nativeFallback_;
    QElapsedTimer presentation_;
    std::uint64_t presented_ = 0;
    qint64 firstPresentationNs_ = 0;
    qint64 lastPresentationNs_ = 0;
    qint64 longestPresentationGapNs_ = 0;
    resources::Intervals intervals_;
    bool changed_ = false;
};

class LivePage final : public QWidget {
public:
    LivePage(QString outputRoot, std::function<psk::Configuration()> configuration,
             std::function<void(const QString&)> status, std::shared_ptr<psk::SignalMonitor> instrument,
             QWidget* parent = nullptr);
    ~LivePage() override;
    bool running() const;
    psk::SignalSource signalSource() const;
    QJsonObject runReport() const;
    void requestStop();
    void closePreviews();
    std::function<void()> browseSamples;
    void loadSample(const QString& path,const QString& target,bool run);
    void applyChannel(const ChannelProfile& profile);

private:
    struct PipelineSettings {
        QPoint preset;
        VideoCodec codec = VideoCodec::hevc;
        QByteArray microphone;
        int bitrateKbps = 0;
        int previewMode = 0;
        bool autoBitrate = true;
        bool audio = false;
        bool hardwareInput = false;
        bool operator==(const PipelineSettings& other) const;
    };

    void start();
    bool startSegment(const PipelineSettings& settings, QString& error);
    void queueSettingsChange();
    void applySettings();
    void updateLink();
    void updateDuration();
    void restoreSettings(const PipelineSettings& settings);
    void endSession(const QString& error = {});
    PipelineSettings pipelineSettings() const;
    psk::LinkConfig linkSettings(psk::LinkConfig base) const;
    QString segmentOutput() const;
    void poll();
    void finish(StreamResult result);
    void startQuality();
    QList<ReceivedSegment> receivedSegments(const QString& original) const;
    void exportReport();
    void showStats(const StreamResult& stats);
    QString suggestedOutput() const;
#ifdef PSKLAB_QT_MULTIMEDIA
    void openComparison();
    void updateComparisonButton();
    void refreshCameras();
    void refreshMicrophones();
    void refreshOutputs();
    QPointer<VideoCompare> comparison_;
    QPushButton* comparisonButton_ = nullptr;
    std::unique_ptr<CameraCapture> camera_;
    QComboBox* cameraDevice_ = nullptr;
    QComboBox* microphoneDevice_ = nullptr;
    QComboBox* outputDevice_ = nullptr;
#endif

    QString root_;
    std::function<psk::Configuration()> configuration_;
    std::function<void(const QString&)> status_;
    std::shared_ptr<psk::SignalMonitor> instrument_;
    StreamRequest request_;
    StreamResult result_;
    VideoQuality quality_;
    std::shared_ptr<LiveStreamControls> controls_;
    QString baseOutput_;
    qint64 nextMediaUs_ = 0;
    QJsonArray segments_;
    PipelineSettings activeSettings_;
    std::optional<PipelineSettings> previousSettings_;
    std::optional<int> adaptiveBitrateKbps_;
    bool pendingRollover_ = false;
    bool restartedAfterGap_ = false;
    bool restoringSettings_ = false;
    bool segmentHasVideo_ = false;
    std::vector<QWidget*> sourceControls_;
    std::shared_ptr<PlaybackBuffer> playback_;
    std::unique_ptr<AvPlayback> avPlayback_;
    QFutureWatcher<StreamResult> watcher_;
    QFutureWatcher<VideoQuality> qualityWatcher_;
    std::atomic_bool stop_{false};
    std::atomic_bool stopQuality_{false};
    QElapsedTimer uiRefresh_;
    QTimer* playbackTimer_ = nullptr;
    QTimer* applyTimer_ = nullptr;
    QComboBox* source_ = nullptr;
    QComboBox* preset_ = nullptr;
    QComboBox* codec_ = nullptr;
    QComboBox* previewMode_ = nullptr;
    QComboBox* link_ = nullptr;
    QComboBox* sampleRate_ = nullptr;
    QSpinBox* bitrate_ = nullptr;
    QCheckBox* autoBitrate_ = nullptr;
    QSpinBox* seconds_ = nullptr;
    QDoubleSpinBox* snr_ = nullptr;
    QDoubleSpinBox* echo_ = nullptr;
    RadioControls* radio_ = nullptr;
    QCheckBox* fec_ = nullptr;
    QCheckBox* hwInput_ = nullptr;
    QCheckBox* audio_ = nullptr;
    QCheckBox* recordPictures_ = nullptr;
    QCheckBox* recordPrivate_ = nullptr;
    QLineEdit* input_ = nullptr;
    QLineEdit* output_ = nullptr;
    StreamDisplay* image_ = nullptr;
    QLabel* pictureLabel_ = nullptr;
    LiveSymbols* symbols_ = nullptr;
    QElapsedTimer symbolRefresh_;
    QTableWidget* metrics_ = nullptr;
    resources::Panel* resources_ = nullptr;
    std::unique_ptr<resources::Trace> trace_;
    QLabel* state_ = nullptr;
    QPushButton* start_ = nullptr;
    QPushButton *paths_=nullptr,*settings_=nullptr;
    QPushButton* stopButton_ = nullptr;
    QPushButton* qualityButton_ = nullptr;
    QPushButton* exportButton_ = nullptr;
};
