#include "live_page.hpp"
#include "live_symbols.hpp"
#include "radio_controls.hpp"
#include "diagnostics.hpp"
#include "replay.hpp"
#include "experiment.hpp"
#include "av_container.hpp"
#include "av_playback.hpp"
#include "bilibili_live.hpp"
#include "native_preview.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QTextStream>
#include <QTimer>
#include <QTabWidget>
#include <QtConcurrentRun>

#ifdef PSKLAB_QT_MULTIMEDIA
#include "camera_capture.hpp"
#include "video_compare.hpp"
#include <QMediaDevices>
#endif

#include <algorithm>
#include <cmath>
#include <tuple>
#include <utility>

#ifdef Q_OS_WIN
#include <QWinEventNotifier>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace {

constexpr auto fileOptions = QFileDialog::DontUseNativeDialog;
constexpr double mib = 1048576.0;

qint64 paintClockTicks()
{
#ifdef Q_OS_WIN
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return now.QuadPart;
#else
    return 0;
#endif
}

QPushButton* liveButton(const QString& text)
{
    auto* button = new QPushButton(text);
    button->setCursor(Qt::PointingHandCursor);
    return button;
}

QLabel* liveLabel(const QString& text, const char* style = "muted")
{
    auto* label = new QLabel(text);
    label->setObjectName(QString::fromLatin1(style));
    return label;
}

} // namespace

int previewPollIntervalMs(int fps)
{
    // Leave another polling opportunity in each frame period when the GUI is busy drawing.
    return std::max(4, 500 / std::max(1, fps));
}

void PreviewCadence::reset(int fps)
{
    periodNs_ = fps > 0 ? 1000000000LL / fps : 0;
    prefillFrames_ = static_cast<std::size_t>(std::max(2, fps / 6 + (fps % 6 != 0)));
    idealNextNs_ = -1;
    earliestNextNs_ = 0;
}

bool PreviewCadence::ready(qint64 nowNs, std::size_t queued, bool finished) const
{
    return idealNextNs_ < 0 ? finished || queued >= prefillFrames_ : nowNs >= std::max(idealNextNs_, earliestNextNs_);
}

void PreviewCadence::painted(qint64 nowNs, std::size_t rasterQueue)
{
    // Keep the ideal timeline through late timer wakeups. Separately limit how
    // close consecutive backing-store updates can be while the queue catches up.
    idealNextNs_ = idealNextNs_ < 0 ? nowNs + periodNs_ : idealNextNs_ + periodNs_;
    // A large diagram repaint can delay the next widget paint. Give the
    // raster presenter room to catch up above 1.5 times the initial buffer.
    // ready() still enforces the ideal deadline and one frame per wake.
    const bool behind = rasterQueue > prefillFrames_ * 3 / 2;
    earliestNextNs_ = nowNs + periodNs_ * (behind ? 3 : 4) / 5;
}

int PreviewCadence::nextPollMs(qint64 nowNs) const
{
    const auto dueNs = std::max(idealNextNs_, earliestNextNs_);
    if (dueNs <= nowNs) return 2;
    return static_cast<int>((dueNs - nowNs + 999999) / 1000000);
}

void PlaybackBuffer::update(TimedCaptureFrame frame, const StreamResult& stats)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!frame.pcm.isEmpty()) {
        constexpr auto pcmLimit = playbackSampleRate * playbackFrameBytes * 2;
        if (queuedPcmBytes_ + frame.pcm.size() > pcmLimit) {
            if (!audioDroppedSamples_) firstAudioOverflowPtsMs_ = frame.ptsMs;
            audioDroppedSamples_ += frame.pcm.size() / playbackFrameBytes;
            return;
        }
        queuedPcmBytes_ += frame.pcm.size();
        audioPeakSamples_ = std::max(audioPeakSamples_, queuedPcmBytes_ / playbackFrameBytes);
        pcm_.push_back(std::move(frame));
        return;
    }
    if (!frame.hasVideo()) {
        stats_ = stats;
        return;
    }
    if (frames_.size() == videoCapacity_) {
        frames_.pop_front();
        ++dropped_;
    }
    lastVideoMs_ = frame.ptsMs;
    frames_.push_back(std::move(frame));
}

TimedCaptureFrame PlaybackBuffer::take(qint64 throughMs)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (frames_.empty() || frames_.front().ptsMs > throughMs) return {};
    auto frame = std::move(frames_.front());
    frames_.pop_front();
    return frame;
}

TimedCaptureFrame PlaybackBuffer::takeAudio()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (pcm_.empty()) return {};
    auto frame = std::move(pcm_.front());
    queuedPcmBytes_ -= frame.pcm.size();
    pcm_.pop_front();
    return frame;
}

PlaybackBuffer::QueueState PlaybackBuffer::queueState()
{
    std::lock_guard<std::mutex> lock(mutex_);
    QueueState state;
    state.hasVideo = !frames_.empty();
    state.videoFrames = frames_.size();
    state.hasAudio = !pcm_.empty();
    if (state.hasVideo) state.firstVideoMs = frames_.front().ptsMs;
    state.lastVideoMs = lastVideoMs_;
    if (state.hasAudio) {
        state.firstAudioMs = pcm_.front().ptsMs;
        state.audioEndMs = pcm_.back().ptsMs + pcm_.back().pcm.size() * 1000 / (playbackSampleRate * playbackFrameBytes);
        state.audioSampleFrames = queuedPcmBytes_ / playbackFrameBytes;
    }
    state.audioDroppedSamples = audioDroppedSamples_;
    state.audioPeakSamples = audioPeakSamples_;
    state.firstAudioOverflowPtsMs = firstAudioOverflowPtsMs_;
    return state;
}

StreamResult PlaybackBuffer::stats()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

bool PlaybackBuffer::empty()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return frames_.empty() && pcm_.empty();
}

std::uint64_t PlaybackBuffer::dropped()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return dropped_;
}

// Keep the media clock independent of the renderer. Windows may coalesce
// widget timers while the symbol diagram is repainting next to the video.
struct StreamDisplay::PollClock {
#ifdef Q_OS_WIN
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        SYNCHRONIZE | TIMER_MODIFY_STATE);
    std::unique_ptr<QWinEventNotifier> notifier;
    ~PollClock() {
        notifier.reset();
        if (timer) CloseHandle(timer);
    }
#endif
};

StreamDisplay::~StreamDisplay() = default;

StreamDisplay::StreamDisplay(QWidget* parent) : QWidget(parent)
{
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMinimumSize(280, 190);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void StreamDisplay::display(QImage image)
{
    if (image.isNull()) return;
    previewFrameSize_ = image.size();
    image_ = std::move(image);
    changed_ = true;
    repaint();
}

void StreamDisplay::attachHistory(StreamRequest& request, bool pictures)
{
    experiment_ = request.media.experiment;
    intervals_.begin(request.media.videoFps);
    inferredFps_ = !native_ && !request.audio ? request.media.videoFps : 0;
    history_ = request.replay = std::make_shared<diagnostics::ReplayHistory>(pictures && !request.metricsOnly);
}

bool StreamDisplay::submit(TimedCaptureFrame frame)
{
    const bool sample = history_ && history_->beginSample();
    const bool copy = sample || (experiment_ && experiment_->pictures());
    QImage image;
    if (frame.gpuImage) {
        if (!native_ || !native_->submit(*frame.gpuImage, frame.videoIndex, frame.ptsMs, copy ? &image : nullptr)) return false;
        previewFrameSize_ = NativePreview::frameSize(*frame.gpuImage);
        recordPresented();
    } else {
        const auto previous = presented_;
        display(std::move(frame.image));
        if (captureIndex_ >= 0 && frame.videoIndex == captureIndex_) captured_ = grab().toImage();
        if (presented_ == previous) return false;
        if (copy) image = image_;
    }
    submittedIndex_=frame.videoIndex;
    submittedPts_=frame.ptsMs;
    if (history_) {
        const auto pts = inferredFps_ > 0 ? (frame.videoIndex * 1000 + inferredFps_ / 2) / inferredFps_ : frame.ptsMs;
        if (experiment_) experiment_->submission(frame.videoIndex,pts,presented_,image);
        history_->submitted(frame.videoIndex, pts, presented_, sample ? std::move(image) : QImage{});
    }
    return true;
}

int StreamDisplay::markerLightness(const TimedCaptureFrame& frame)
{
    if (frame.gpuImage) return NativePreview::markerLightness(*frame.gpuImage);
    return frame.image.pixelColor(24, 20).lightness();
}

bool StreamDisplay::canSubmit() { return !native_ || native_->canSubmit(); }

bool StreamDisplay::startNativeClock(std::function<void()> poll)
{
#ifdef Q_OS_WIN
    if (clock_ || (!native_ && !cadence_.enabled())) return false;
    auto clock=std::make_unique<PollClock>();
    LARGE_INTEGER due{};
    due.QuadPart=-20000;
    if (!clock->timer || !SetWaitableTimerEx(clock->timer,&due,2,nullptr,nullptr,nullptr,0)) return false;
    clock->notifier=std::make_unique<QWinEventNotifier>(clock->timer);
    connect(clock->notifier.get(),&QWinEventNotifier::activated,this,[poll=std::move(poll)] {poll();});
    clock_=std::move(clock);
    return true;
#else
    Q_UNUSED(poll)
    return false;
#endif
}

void StreamDisplay::stopNativeClock()
{
#ifdef Q_OS_WIN
    if (!clock_) return;
    clock_->notifier->setEnabled(false);
    CancelWaitableTimer(clock_->timer);
#endif
}

bool StreamDisplay::configureNative(bool windowed, QSize size, bool trace, qint64 captureIndex)
{
    if (windowed) {
        nativeSurface_ = new QWidget(this);
        nativeSurface_->setAttribute(Qt::WA_NativeWindow);
        nativeSurface_->setAttribute(Qt::WA_NoSystemBackground);
        nativeSurface_->setAttribute(Qt::WA_OpaquePaintEvent);
        nativeSurface_->setAttribute(Qt::WA_TransparentForMouseEvents);
        nativeSurface_->setGeometry(rect());
    }
    native_ = std::make_shared<NativePreview>(nativeSurface_ ? nativeSurface_->winId() : 0, size, trace, captureIndex);
    if (native_->ready()) {
        if (nativeSurface_) nativeSurface_->show();
        return true;
    }
    nativeFallback_ = native_->error();
    native_.reset();
    delete std::exchange(nativeSurface_, nullptr);
    return false;
}

QString StreamDisplay::previewError() const { return native_ ? native_->error() : QString{}; }

QImage StreamDisplay::snapshot()
{
    if (native_) return native_->snapshot();
    return captureIndex_ >= 0 ? captured_ : grab().toImage();
}

bool StreamDisplay::writeNativeTrace(const QString& filename) { return native_ && native_->writeTrace(filename); }

void StreamDisplay::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (nativeSurface_) nativeSurface_->setGeometry(rect());
}

void StreamDisplay::displayPending(PlaybackBuffer& playback, bool endOfStream)
{
    const auto queued = cadence_.enabled() ? playback.queueState().videoFrames : 0;
    if (cadence_.enabled() && !cadence_.ready(presentation_.nsecsElapsed(), queued, endOfStream))
        return;
    const int framesPerWake = cadence_.enabled() ? 1 : 4;
    for (int count = 0; count < framesPerWake && canSubmit(); ++count) {
        auto frame = playback.take();
        if (!frame.hasVideo()) break;
        const auto index = frame.videoIndex;
        const auto paintStartNs = cadence_.enabled() ? presentation_.nsecsElapsed() : 0;
        const auto begin = tracePaint_ ? paintClockTicks() : 0;
        const auto submitted = submit(std::move(frame));
        if (cadence_.enabled()) cadence_.painted(paintStartNs, native_ ? 0 : queued);
        if (tracePaint_ && submitted) paintSamples_.push_back({index, begin, paintClockTicks()});
    }
}

void StreamDisplay::reset(int pacedFps, bool tracePaint, qint64 captureIndex)
{
    submittedIndex_=submittedPts_=-1;
    clock_.reset();
    history_.reset();
    experiment_.reset();
    native_.reset();
    delete std::exchange(nativeSurface_, nullptr);
    nativeFallback_.clear();
    captured_ = {};
    captureIndex_ = captureIndex;
    image_ = {};
    previewFrameSize_ = QSize{};
    presented_ = 0;
    firstPresentationNs_ = 0;
    lastPresentationNs_ = 0;
    longestPresentationGapNs_ = 0;
    changed_ = false;
    cadence_.reset(pacedFps);
    tracePaint_ = tracePaint;
    paintSamples_.clear();
    presentation_.start();
    update();
}

bool StreamDisplay::traceTailReady() const
{
    if (native_ && captureIndex_ >= 0) return !presented_ || presentation_.nsecsElapsed() - lastPresentationNs_ >= 120000000;
    return !tracePaint_ || paintSamples_.empty() || presentation_.nsecsElapsed() - lastPresentationNs_ >= 200000000;
}

int StreamDisplay::nextPreviewPollMs() const
{
    return cadence_.nextPollMs(presentation_.nsecsElapsed());
}

bool StreamDisplay::writePaintTrace(const QString& filename) const
{
    QSaveFile file(filename);
    if (!file.open(QIODevice::WriteOnly)) return false;
    QTextStream out(&file);
    out << "video_index,paint_begin_qpc,paint_return_qpc\n";
    for (const auto& sample : paintSamples_) out << sample.videoIndex << ',' << sample.begin << ',' << sample.returned << '\n';
    out.flush();
    return out.status() == QTextStream::Ok && file.commit();
}

double StreamDisplay::framesPerSecond() const
{
    return presented_ > 1 && lastPresentationNs_ > firstPresentationNs_
        ? (presented_ - 1) * 1e9 / (lastPresentationNs_ - firstPresentationNs_) : 0;
}

void StreamDisplay::recordPlayback(StreamResult& result, std::uint64_t queueDrops) const
{
    result.presentedFrames = presented_;
    result.presentationFps = framesPerSecond();
    result.firstPresentedMs = firstPresentationNs_ / 1e6;
    result.presentationGapMaxMs = longestPresentationGapNs_ / 1e6;
    result.previewDroppedFrames = queueDrops;
    result.previewError = previewError();
    result.previewFallback = nativeFallback_;
    if (native_) result.previewRenderer = native_->report();
    else result.previewRenderer = {{"backend", "qt-widget-raster"}, {"target_width", qRound(width() * devicePixelRatioF())},
        {"target_height", qRound(height() * devicePixelRatioF())}, {"scale", "QPainter SmoothPixmapTransform"},
        {"application_painted_frames", static_cast<qint64>(presented_)}};
    result.previewRenderer.insert("playback_wake_clock",clock_?"windows-high-resolution-waitable-timer":"qt-precise-timer");
}

resources::Intervals StreamDisplay::takeIntervals()
{
    auto result = intervals_;
    if (result.endedNs) result.endedNs = presentation_.nsecsElapsed() - result.endedNs;
    intervals_.maxNs = intervals_.endedNs = intervals_.gaps = 0;
    return result;
}

void StreamDisplay::recordPresented()
{
    const auto now = presentation_.nsecsElapsed();
    if (presented_++ == 0) firstPresentationNs_ = now;
    else {
        intervals_.observe(now,lastPresentationNs_);
        longestPresentationGapNs_ = std::max(longestPresentationGapNs_, now - lastPresentationNs_);
    }
    lastPresentationNs_ = now;
}

void StreamDisplay::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.fillRect(rect(), QColor("#071220"));
    if (image_.isNull()) {
        painter.setPen(QColor("#9cb0c8"));
        painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("等待 NVDEC 解码后的接收画面"));
        return;
    }
    const auto size = image_.size().scaled(this->size(), Qt::KeepAspectRatio);
    const auto position = QPoint((width() - size.width()) / 2, (height() - size.height()) / 2);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(QRect(position, size), image_);
    if (changed_) {
        recordPresented();
        changed_ = false;
    }
}

LivePage::LivePage(QString outputRoot, std::function<psk::Configuration()> configuration,
                   std::function<void(const QString&)> status, std::shared_ptr<psk::SignalMonitor> instrument, QWidget* parent)
    : QWidget(parent), root_(std::move(outputRoot)), configuration_(std::move(configuration)), status_(std::move(status)),
      instrument_(std::move(instrument))
{
    setObjectName(QStringLiteral("livePage"));
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(9);
    auto* heading = new QHBoxLayout;
    heading->addWidget(liveLabel(QStringLiteral("连续音视频链路"), "title"), 1);
    paths_=liveButton("路径与录制");
    paths_->setObjectName("livePaths");
    paths_->setCheckable(true);
    paths_->setChecked(true);
    heading->addWidget(paths_);
    settings_=liveButton("传输设置");
    settings_->setObjectName("liveSettings");
    settings_->setCheckable(true);
    settings_->setChecked(true);
    heading->addWidget(settings_);
#ifdef PSKLAB_QT_MULTIMEDIA
    comparisonButton_ = liveButton(QStringLiteral("原片与接收片"));
    comparisonButton_->setObjectName(QStringLiteral("liveCompare"));
    comparisonButton_->setEnabled(false);
    heading->addWidget(comparisonButton_);
    connect(comparisonButton_, &QPushButton::clicked, this, &LivePage::openComparison);
#endif
    qualityButton_ = liveButton(QStringLiteral("测量 PSNR / SSIM"));
    qualityButton_->setObjectName(QStringLiteral("liveQuality"));
    qualityButton_->setEnabled(false);
    heading->addWidget(qualityButton_);
    exportButton_ = liveButton(QStringLiteral("导出测量 JSON"));
    exportButton_->setObjectName(QStringLiteral("liveExport"));
    exportButton_->setEnabled(false);
    heading->addWidget(exportButton_);
    column->addLayout(heading);

    auto* panel = new QFrame;
    panel->setObjectName(QStringLiteral("panel"));
    auto* form = new QVBoxLayout(panel);
    form->setContentsMargins(12, 10, 12, 10);
    auto* sourcePanel=new QWidget;
    auto* pathRows = new QFormLayout(sourcePanel);
    pathRows->setContentsMargins(0,0,0,0);
    connect(paths_,&QPushButton::toggled,sourcePanel,&QWidget::setVisible);
    connect(settings_,&QPushButton::toggled,panel,&QWidget::setVisible);
    connect(paths_,&QPushButton::clicked,this,[this](bool on){if (on) settings_->setChecked(true);});
    auto* inputRow = new QHBoxLayout;
    source_ = new QComboBox;
    source_->setObjectName(QStringLiteral("liveSource"));
    source_->addItem(QStringLiteral("视频文件"));
#ifdef PSKLAB_QT_MULTIMEDIA
    source_->addItem(QStringLiteral("实时摄像头"));
#endif
    source_->addItem(QStringLiteral("实时流 URL"), QStringLiteral("live-url"));
    inputRow->addWidget(source_);
    input_ = new QLineEdit;
    input_->setObjectName(QStringLiteral("liveInput"));
    input_->setPlaceholderText(QStringLiteral("按媒体时间读取本机视频"));
    inputRow->addWidget(input_, 1);
#ifdef PSKLAB_QT_MULTIMEDIA
    cameraDevice_ = new QComboBox;
    cameraDevice_->setObjectName("liveCamera");
    cameraDevice_->hide();
    inputRow->addWidget(cameraDevice_, 1);
    auto* mediaDevices = new QMediaDevices(this);
    connect(mediaDevices, &QMediaDevices::videoInputsChanged, this, &LivePage::refreshCameras);
    connect(mediaDevices, &QMediaDevices::audioInputsChanged, this, &LivePage::refreshMicrophones);
#endif
    auto* browse = liveButton(QStringLiteral("选择视频"));
    inputRow->addWidget(browse);
    auto* sample=liveButton("内置样例");
    inputRow->addWidget(sample);
    connect(sample,&QPushButton::clicked,this,[this]{if(browseSamples) browseSamples();});
    pathRows->addRow(QStringLiteral("发送端"), inputRow);
    auto* outputRow = new QHBoxLayout;
    output_ = new QLineEdit(suggestedOutput());
    output_->setObjectName(QStringLiteral("liveOutput"));
    outputRow->addWidget(output_, 1);
    auto* save = liveButton(QStringLiteral("接收路径"));
    outputRow->addWidget(save);
    pathRows->addRow(QStringLiteral("接收端"), outputRow);
    sourceControls_ = {source_, input_, output_, browse, save, sample};
#ifdef PSKLAB_QT_MULTIMEDIA
    sourceControls_.push_back(cameraDevice_);
#endif
    form->addWidget(sourcePanel);
    auto* audioRow = new QHBoxLayout;
    audio_ = new QCheckBox(QStringLiteral("传输并播放音轨（Opus）"));
    audio_->setObjectName(QStringLiteral("liveAudio"));
    audioRow->addWidget(audio_);
#ifdef PSKLAB_QT_MULTIMEDIA
    microphoneDevice_ = new QComboBox;
    microphoneDevice_->hide();
    audioRow->addWidget(microphoneDevice_, 1);
    connect(audio_, &QCheckBox::toggled, this, &LivePage::refreshMicrophones);
    outputDevice_ = new QComboBox;
    outputDevice_->setObjectName(QStringLiteral("liveAudioOutput"));
    outputDevice_->setAccessibleName(QStringLiteral("声音输出"));
    outputDevice_->setToolTip(QStringLiteral("切换播放设备，保留传输会话和未播放的 PCM。"));
    outputDevice_->hide();
    audioRow->addWidget(outputDevice_, 1);
    connect(audio_, &QCheckBox::toggled, outputDevice_, &QWidget::setVisible);
    connect(mediaDevices, &QMediaDevices::audioOutputsChanged, this, &LivePage::refreshOutputs);
    connect(outputDevice_, &QComboBox::currentIndexChanged, this, [this] {
        if (avPlayback_) avPlayback_->selectOutput(outputDevice_->currentData().toString());
    });
    refreshOutputs();
#else
    audio_->setEnabled(false);
#endif
    audioRow->addStretch(1);
    recordPictures_ = new QCheckBox(QStringLiteral("异常时将接收画面存入日志"));
    recordPictures_->setObjectName(QStringLiteral("recordReplayFrames"));
    recordPictures_->setToolTip(QStringLiteral("仅保存异常前的接收画面采样，不录音。日志含图像，分享前请核对。切换到摄像头或直播时默认关闭。"));
    recordPictures_->setChecked(true);
    audioRow->addWidget(recordPictures_);
    sourceControls_.push_back(recordPictures_);
    recordPrivate_ = new QCheckBox(QStringLiteral("允许 M8 保存摄像头或直播原始音视频"));
    recordPrivate_->setObjectName("m8Consent");
    recordPrivate_->setToolTip(QStringLiteral("在标准复现、完整实验和长时同步模式生效。可能含麦克风、画面及原始码流，切换来源后自动取消。"));
    audioRow->addWidget(recordPrivate_);
    connect(paths_,&QPushButton::toggled,recordPictures_,&QWidget::setVisible);
    connect(paths_,&QPushButton::toggled,recordPrivate_,&QWidget::setVisible);
    sourceControls_.push_back(recordPrivate_);
    connect(input_, &QLineEdit::textChanged, this, [this] {
        recordPrivate_->setChecked(false);
        if (isBilibiliLiveLink(input_->text().trimmed())) recordPictures_->setChecked(false);
    });
    form->addLayout(audioRow);

    auto* options = new QGridLayout;
    preset_ = new QComboBox;
    preset_->setObjectName(QStringLiteral("livePreset"));
    preset_->addItem(QStringLiteral("360p30"), QPoint(360, 30));
    preset_->addItem(QStringLiteral("720p60"), QPoint(720, 60));
    preset_->addItem(QStringLiteral("1080p60"), QPoint(1080, 60));
    preset_->addItem(QStringLiteral("4K60"), QPoint(2160, 60));
    preset_->addItem(QStringLiteral("4K120"), QPoint(2160, 120));
    preset_->setCurrentIndex(1);
    codec_ = new QComboBox;
    codec_->setObjectName(QStringLiteral("liveCodec"));
    codec_->addItems({QStringLiteral("HEVC / NVENC"), QStringLiteral("AV1 / NVENC")});
    link_ = new QComboBox;
    link_->setObjectName(QStringLiteral("liveLink"));
    link_->addItems({QStringLiteral("单载波 PSK"), QStringLiteral("固定 PSK-OFDM"), QStringLiteral("自适应 PSK/QAM-OFDM")});
    link_->setCurrentIndex(2);
    sampleRate_ = new QComboBox;
    sampleRate_->setObjectName(QStringLiteral("liveSampleRate"));
    for (auto rate : {2, 4, 8, 16, 24, 32}) sampleRate_->addItem(QStringLiteral("%1 MS/s").arg(rate), rate);
    sampleRate_->setCurrentIndex(2);
    bitrate_ = new QSpinBox;
    bitrate_->setObjectName(QStringLiteral("liveBitrate"));
    bitrate_->setRange(100, 30000);
    bitrate_->setValue(1800);
    bitrate_->setSingleStep(100);
    bitrate_->setSuffix(QStringLiteral(" kbit/s"));
    bitrate_->setKeyboardTracking(false);
    autoBitrate_ = new QCheckBox(QStringLiteral("自动码率"));
    autoBitrate_->setObjectName(QStringLiteral("liveAutoBitrate"));
    autoBitrate_->setChecked(true);
    autoBitrate_->setToolTip(QStringLiteral("按实测空口净速率调节编码目标，积压时自动降码率续传。勾选时右侧为上限，取消勾选可直接手动设定。"));
    seconds_ = new QSpinBox;
    seconds_->setObjectName(QStringLiteral("liveSeconds"));
    seconds_->setRange(0, 1800);
    seconds_->setSpecialValueText(QStringLiteral("完整视频"));
    seconds_->setSuffix(QStringLiteral(" s"));
    seconds_->setKeyboardTracking(false);
    seconds_->setToolTip(QStringLiteral("运行中修改按本次实验已处理的媒体时长计时。"));
    snr_ = new QDoubleSpinBox;
    snr_->setObjectName(QStringLiteral("liveSnr"));
    snr_->setRange(-30, 60);
    snr_->setValue(37);
    snr_->setSuffix(QStringLiteral(" dB"));
    snr_->setKeyboardTracking(false);
    echo_ = new QDoubleSpinBox;
    echo_->setObjectName(QStringLiteral("liveEcho"));
    echo_->setRange(0, 0.95);
    echo_->setSingleStep(0.05);
    echo_->setKeyboardTracking(false);
    fec_ = new QCheckBox(QStringLiteral("Hamming 纠错"));
    fec_->setObjectName(QStringLiteral("liveFec"));
    fec_->setChecked(true);
    hwInput_ = new QCheckBox(QStringLiteral("源视频 GPU 解码"));
    hwInput_->setObjectName(QStringLiteral("liveHardwareInput"));
    hwInput_->setToolTip(QStringLiteral("适用于视频文件和实时流 URL。摄像头直接采集画面。"));
    const QStringList names{QStringLiteral("分辨率 / 帧率"), QStringLiteral("硬件编码"), QStringLiteral("通信链路"),
        QStringLiteral("复基带采样率"), QStringLiteral("视频码率"), QStringLiteral("输入时长"),
        QStringLiteral("采样 SNR"), QStringLiteral("回波增益")};
    const std::array<QWidget*, 8> widgets{preset_, codec_, link_, sampleRate_, bitrate_, seconds_, snr_, echo_};
    for (int i = 0; i < static_cast<int>(widgets.size()); ++i) {
        const int row = i / 4;
        const int slot = (i % 4) * 2;
        auto* widget = widgets[static_cast<std::size_t>(i)];
        auto* label = liveLabel(widget == bitrate_ ? QStringLiteral("码率上限") : names.at(i));
        options->addWidget(label, row, slot);
        if (widget == bitrate_) {
            auto* rate = new QHBoxLayout;
            rate->addWidget(autoBitrate_);
            rate->addWidget(bitrate_, 1);
            options->addLayout(rate, row, slot + 1);
            connect(autoBitrate_, &QCheckBox::toggled, label, [label](bool automatic) {
                label->setText(automatic ? QStringLiteral("码率上限") : QStringLiteral("视频码率"));
            });
        } else {
            options->addWidget(widget, row, slot + 1);
        }
    }
    options->addWidget(fec_, 2, 0, 1, 2);
    options->addWidget(hwInput_, 2, 2, 1, 2);
    previewMode_ = new QComboBox;
    previewMode_->setObjectName(QStringLiteral("livePreviewMode"));
    previewMode_->addItems({QStringLiteral("自动"), QStringLiteral("GPU 全分辨率"), QStringLiteral("省资源（480×270）")});
    previewMode_->setToolTip(QStringLiteral("Windows 自动模式优先以 GPU 全分辨率预览文件、摄像头和 B 站直播。省资源模式固定为 480×270。"));
    options->addWidget(liveLabel(QStringLiteral("接收预览")), 2, 4);
    options->addWidget(previewMode_, 2, 5, 1, 3);
    form->addLayout(options);
    radio_ = new RadioControls;
    form->addWidget(radio_);
    radio_->changed = [this] { updateLink(); };
    column->addWidget(panel);

    auto* actions = new QHBoxLayout;
    state_ = liveLabel(QStringLiteral("NVENC → 分帧 / 解调 → NVDEC → 接收端画面"));
    state_->setObjectName(QStringLiteral("liveState"));
    state_->setWordWrap(true);
    actions->addWidget(state_, 1);
    start_ = liveButton(QStringLiteral("开始连续收发"));
    start_->setObjectName(QStringLiteral("liveStart"));
    start_->setProperty("primary", true);
    stopButton_ = liveButton(QStringLiteral("停止"));
    stopButton_->setObjectName(QStringLiteral("liveStop"));
    stopButton_->setEnabled(false);
    actions->addWidget(start_);
    actions->addWidget(stopButton_);
    column->addLayout(actions);

    auto* result = new QHBoxLayout;
    auto* screen = new QFrame;
    screen->setObjectName(QStringLiteral("panel"));
    auto* video = new QVBoxLayout(screen);
    video->setContentsMargins(7, 6, 7, 7);
    pictureLabel_=liveLabel(QStringLiteral("接收端播放"), "section");
    pictureLabel_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    video->addWidget(pictureLabel_);
    image_ = new StreamDisplay;
    image_->setObjectName(QStringLiteral("liveReceivedDisplay"));
    video->addWidget(image_, 1);
    result->addWidget(screen, 3);
    metrics_ = new QTableWidget;
    metrics_->setColumnCount(2);
    metrics_->setHorizontalHeaderLabels({QStringLiteral("测量项"), QStringLiteral("结果")});
    metrics_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    metrics_->verticalHeader()->hide();
    metrics_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    metrics_->setAlternatingRowColors(true);
    metrics_->setMinimumWidth(285);
    auto* tabs = new QTabWidget;
    tabs->setObjectName("liveStatusTabs");
    tabs->addTab(metrics_,QStringLiteral("链路测量"));
    resources_ = new resources::Panel(true);
    tabs->addTab(resources_,QStringLiteral("系统资源"));
    symbols_=new LiveSymbols;
    tabs->addTab(symbols_,QStringLiteral("码元链路"));
    tabs->setCurrentWidget(symbols_);
    result->addWidget(tabs, 3);
    column->addLayout(result, 1);
    playbackTimer_ = new QTimer(this);
    playbackTimer_->setTimerType(Qt::PreciseTimer);
    applyTimer_ = new QTimer(this);
    applyTimer_->setSingleShot(true);
    applyTimer_->setInterval(250);
    connect(applyTimer_, &QTimer::timeout, this, &LivePage::applySettings);
    showStats({});

    connect(browse, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("选择发送视频"), root_, {}, nullptr, fileOptions);
        if (!path.isEmpty()) {
            input_->setText(path);
            output_->setText(suggestedOutput());
        }
    });
    connect(save, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("接收视频路径"), output_->text(),
            QStringLiteral("Matroska 视频 (*.mkv)"), nullptr, fileOptions);
        if (!path.isEmpty()) output_->setText(path);
    });
    connect(source_, &QComboBox::currentIndexChanged, this, [this, browse](int index) {
        recordPictures_->setChecked(index == 0);
        recordPrivate_->setChecked(false);
        const bool url = source_->currentData().toString() == QStringLiteral("live-url");
        input_->setVisible(index == 0 || url);
        input_->setPlaceholderText(url ? QStringLiteral("粘贴 B 站直播间链接或实时媒体流地址")
                                       : QStringLiteral("按媒体时间读取本机视频"));
        browse->setVisible(index == 0);
        hwInput_->setEnabled(index == 0 || url);
        seconds_->setSpecialValueText(index == 0 ? QStringLiteral("完整视频") : QStringLiteral("手动停止"));
#ifdef PSKLAB_QT_MULTIMEDIA
        updateComparisonButton();
        cameraDevice_->setVisible(!url && index == 1);
        refreshCameras();
        refreshMicrophones();
#endif
    });
    connect(input_, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (!running() && source_->currentIndex() == 0 && isBilibiliLiveLink(text)) {
            source_->setCurrentIndex(source_->findData(QStringLiteral("live-url")));
        }
#ifdef PSKLAB_QT_MULTIMEDIA
        updateComparisonButton();
#endif
    });
    connect(preset_, &QComboBox::currentIndexChanged, this, [this](int index) {
        constexpr std::array<int, 5> bitrates{900, 1800, 3500, 6500, 8000};
        constexpr std::array<int, 5> rateIndices{1, 2, 2, 3, 4};
        if (restoringSettings_ || index < 0 || index >= static_cast<int>(bitrates.size())) return;
        const QSignalBlocker blockBitrate(bitrate_);
        const QSignalBlocker blockRate(sampleRate_);
        bitrate_->setValue(bitrates[static_cast<std::size_t>(index)]);
        sampleRate_->setCurrentIndex(rateIndices[static_cast<std::size_t>(index)]);
        queueSettingsChange();
    });
    connect(codec_, &QComboBox::currentIndexChanged, this, &LivePage::queueSettingsChange);
    connect(previewMode_, &QComboBox::currentIndexChanged, this, &LivePage::queueSettingsChange);
    connect(bitrate_, &QSpinBox::valueChanged, this, &LivePage::queueSettingsChange);
    connect(autoBitrate_, &QCheckBox::toggled, this, &LivePage::queueSettingsChange);
    connect(hwInput_, &QCheckBox::toggled, this, &LivePage::queueSettingsChange);
    connect(audio_, &QCheckBox::toggled, this, &LivePage::queueSettingsChange);
#ifdef PSKLAB_QT_MULTIMEDIA
    connect(microphoneDevice_, &QComboBox::currentIndexChanged, this, &LivePage::queueSettingsChange);
#endif
    connect(seconds_, &QSpinBox::valueChanged, this, &LivePage::updateDuration);
    connect(link_, &QComboBox::currentIndexChanged, this, &LivePage::updateLink);
    connect(sampleRate_, &QComboBox::currentIndexChanged, this, &LivePage::updateLink);
    connect(snr_, &QDoubleSpinBox::valueChanged, this, &LivePage::updateLink);
    connect(echo_, &QDoubleSpinBox::valueChanged, this, &LivePage::updateLink);
    connect(fec_, &QCheckBox::toggled, this, &LivePage::updateLink);
    connect(start_, &QPushButton::clicked, this, &LivePage::start);
    connect(stopButton_, &QPushButton::clicked, this, &LivePage::requestStop);
    connect(playbackTimer_, &QTimer::timeout, this, &LivePage::poll);
    connect(qualityButton_, &QPushButton::clicked, this, &LivePage::startQuality);
    connect(exportButton_, &QPushButton::clicked, this, &LivePage::exportReport);
    connect(&qualityWatcher_, &QFutureWatcher<VideoQuality>::finished, this, [this] {
        quality_ = qualityWatcher_.result();
        if (!quality_.error.isEmpty()) diagnostics::failure("quality", quality_.error, {{"run_id", request_.media.runId}});
        qualityButton_->setEnabled(true);
        stopButton_->setEnabled(false);
        showStats(result_);
        state_->setText(quality_.error.isEmpty() ? QStringLiteral("已测量全部成功接收片段，共 %1 段、%2 帧。")
            .arg(quality_.segments.size()).arg(quality_.frames) : quality_.error);
        status_(state_->text());
    });
}

LivePage::~LivePage() = default;

QList<ReceivedSegment> LivePage::receivedSegments(const QString& original) const
{
    QList<ReceivedSegment> result;
    const QFileInfo source(original);
    for (const auto& entry : segments_) {
        const auto part = entry.toObject();
        if (!part.value("written").toBool() || part.value("source_kind").toString() != QStringLiteral("file")
            || source != QFileInfo(part.value("input").toString())) continue;
        result.append(ReceivedSegment{QFileInfo(part.value("output").toString()).absoluteFilePath(),
            part.value("session_start_us").toInteger(), part.value("media_duration_us").toInteger(),
            part.value("decoded_frames").toInt()});
    }
    return result;
}

#ifdef PSKLAB_QT_MULTIMEDIA
void LivePage::updateComparisonButton()
{
    comparisonButton_->setEnabled(source_->currentIndex() == 0 && QFileInfo(input_->text().trimmed()).isFile());
}

void LivePage::openComparison()
{
    const QFileInfo original(input_->text().trimmed());
    if (source_->currentIndex() != 0 || !original.isFile()) return;
    if (!comparison_) {
        comparison_ = new VideoCompare(root_, this);
        comparison_->setAttribute(Qt::WA_DeleteOnClose);
    }
    comparison_->setOriginal(original.absoluteFilePath());
    comparison_->setSegments(receivedSegments(original.absoluteFilePath()));
    comparison_->show();
    comparison_->raise();
    comparison_->activateWindow();
}

void LivePage::refreshCameras()
{
    if (source_->currentIndex() != 1) return;
    const auto previous = cameraDevice_->currentData();
    cameraDevice_->clear();
    for (const auto& device : QMediaDevices::videoInputs()) {
        cameraDevice_->addItem(device.description(), device.id());
    }
    int index = cameraDevice_->findData(previous);
    if (index < 0) index = cameraDevice_->findData(QMediaDevices::defaultVideoInput().id());
    if (index >= 0) cameraDevice_->setCurrentIndex(index);
    if (cameraDevice_->count() == 0) cameraDevice_->addItem(QStringLiteral("未发现摄像头"));
}

void LivePage::refreshMicrophones()
{
    const bool select = source_->currentIndex() == 1 && audio_->isChecked();
    microphoneDevice_->setVisible(select);
    if (!select) return;
    const QSignalBlocker blocked(microphoneDevice_);
    const auto previous = microphoneDevice_->currentData();
    microphoneDevice_->clear();
    microphoneDevice_->addItem(QStringLiteral("请选择要使用的麦克风"));
    for (const auto& device : QMediaDevices::audioInputs())
        microphoneDevice_->addItem(device.description(), device.id());
    if (previous.isValid()) microphoneDevice_->setCurrentIndex(std::max(0, microphoneDevice_->findData(previous)));
}

void LivePage::refreshOutputs()
{
    const QSignalBlocker blocked(outputDevice_);
    const auto previous = outputDevice_->currentData().toString();
    outputDevice_->clear();
    outputDevice_->addItem(QStringLiteral("声音输出 · 跟随系统"), QString{});
    for (const auto& device : QMediaDevices::audioOutputs())
        outputDevice_->addItem(QStringLiteral("输出 · ") + device.description(), device.description());
    if (!previous.isEmpty()) {
        if (outputDevice_->findData(previous) < 0)
            outputDevice_->addItem(QStringLiteral("已断开 · ") + previous, previous);
        outputDevice_->setCurrentIndex(outputDevice_->findData(previous));
    }
    if (avPlayback_) avPlayback_->selectOutput(previous);
}
#endif

QString LivePage::suggestedOutput() const
{
    return QDir(root_).filePath(QStringLiteral("连续接收-%1.mkv").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-hhmmss-zzz"))));
}

bool LivePage::running() const { return controls_ || qualityWatcher_.isRunning(); }

psk::SignalSource LivePage::signalSource() const
{
    using psk::SignalSource;
    if (playback_) return streamSignalSource(request_);
    if (source_->currentData().toString() == QStringLiteral("live-url")) return SignalSource::liveUrl;
    if (source_->currentIndex() != 0) return SignalSource::camera;
    return audio_->isChecked() ? SignalSource::continuousAv : SignalSource::continuousVideo;
}

void LivePage::requestStop()
{
    if (playback_ && request_.media.experiment) request_.media.experiment->action(QStringLiteral("请求停止"));
    applyTimer_->stop();
    pendingRollover_ = false;
    previousSettings_.reset();
    stop_ = true;
    stopQuality_ = true;
    stopButton_->setEnabled(false);
    state_->setText(QStringLiteral("正在结束并排空链路…"));
#ifdef PSKLAB_QT_MULTIMEDIA
    if (camera_ && !request_.audio) camera_->stop();
#endif
    if (controls_ && !playback_) endSession();
}

void LivePage::closePreviews()
{
#ifdef PSKLAB_QT_MULTIMEDIA
    if (comparison_) comparison_->close();
#endif
    image_->stopNativeClock();
    request_.nativePreview.reset();
    image_->reset();
}

bool LivePage::PipelineSettings::operator==(const PipelineSettings& other) const
{
    return std::tie(preset, codec, microphone, bitrateKbps, previewMode, autoBitrate, audio, hardwareInput)
        == std::tie(other.preset, other.codec, other.microphone, other.bitrateKbps, other.previewMode,
                    other.autoBitrate, other.audio, other.hardwareInput);
}

LivePage::PipelineSettings LivePage::pipelineSettings() const
{
    PipelineSettings settings;
    settings.preset = preset_->currentData().toPoint();
    settings.codec = codec_->currentIndex() == 0 ? VideoCodec::hevc : VideoCodec::av1;
    settings.bitrateKbps = bitrate_->value();
    settings.autoBitrate = autoBitrate_->isChecked();
    settings.previewMode = previewMode_->currentIndex();
    settings.audio = audio_->isChecked();
    settings.hardwareInput = hwInput_->isEnabled() && hwInput_->isChecked();
#ifdef PSKLAB_QT_MULTIMEDIA
    if (source_->currentIndex() == 1 && settings.audio) settings.microphone = microphoneDevice_->currentData().toByteArray();
#endif
    return settings;
}

void LivePage::applyChannel(const ChannelProfile& profile)
{
    const QSignalBlocker blockSnr(snr_),blockEcho(echo_);
    if (profile.full()) {
        snr_->setValue(profile.packetSnr);
        echo_->setValue(profile.path.echoGain);
    }
    snr_->setEnabled(profile.path.noise);
    radio_->restore(profile);
    updateLink();
}

psk::LinkConfig LivePage::linkSettings(psk::LinkConfig link) const
{
    radio_->configure(link);
    link.mode = static_cast<psk::PhysicalLink>(link_->currentIndex());
    link.sampleRate = sampleRate_->currentData().toInt() * 1e6;
    link.sampleSnrDb = snr_->value();
    link.echoGain = echo_->value();
    link.fec = fec_->isChecked();
    return link;
}

QString LivePage::segmentOutput() const
{
    if (segments_.isEmpty()) return baseOutput_;
    const QFileInfo base(baseOutput_);
    for (auto part = segments_.size() + 1; ; ++part) {
        const auto candidate = base.dir().filePath(QStringLiteral("%1-%2.mkv").arg(base.completeBaseName()).arg(part, 3, 10, u'0'));
        if (!QFileInfo::exists(candidate)) return candidate;
    }
}

void LivePage::loadSample(const QString& path,const QString& target,bool run)
{
    if (running()) return;
    source_->setCurrentIndex(0);
    input_->setText(path);
    output_->setText(target);
    paths_->setChecked(true);
    settings_->setChecked(true);
    if (!run) {
        state_->setText("已载入本地音画同步样例。检查编码、链路和音轨后，点击开始连续收发。");
        return;
    }
    preset_->setCurrentIndex(preset_->findData(QPoint(720,60)));
    codec_->setCurrentIndex(0);
    link_->setCurrentIndex(int(psk::PhysicalLink::adaptiveOfdm));
    sampleRate_->setCurrentIndex(sampleRate_->findData(8));
    fec_->setChecked(true);
    hwInput_->setChecked(false);
    autoBitrate_->setChecked(true);
    bitrate_->setValue(1800);
    seconds_->setValue(0);
    previewMode_->setCurrentIndex(0);
    audio_->setChecked(true);
    start();
}

void LivePage::start()
{
    if (running()) return;
    auto destination = output_->text().trimmed();
    if (QFileInfo::exists(destination)) {
        destination = QFileDialog::getSaveFileName(this, QStringLiteral("确认接收视频路径"), destination,
            QStringLiteral("Matroska 视频 (*.mkv)"), nullptr, fileOptions);
        if (destination.isEmpty()) return;
    }
    const QFileInfo file(destination);
    if (destination.isEmpty() || file.suffix().compare(QStringLiteral("mkv"), Qt::CaseInsensitive) != 0 || !file.dir().exists()) {
        state_->setText(QStringLiteral("请选择已有目录中的 MKV 接收路径。"));
        return;
    }

    const auto config = configuration_();
    psk::LinkConfig link;
    link.modulation = config.modulation;
    link.backend = config.backend;
    controls_ = std::make_shared<LiveStreamControls>(linkSettings(link));
    updateDuration();
    baseOutput_ = file.absoluteFilePath();
    nextMediaUs_ = 0;
    restartedAfterGap_ = false;
    auto previousSegments = std::move(segments_);
    segments_ = {};
    previousSettings_.reset();
    adaptiveBitrateKbps_.reset();
    pendingRollover_ = false;
    QString error;
    if (!startSegment(pipelineSettings(), error)) {
        controls_.reset();
        segments_ = std::move(previousSegments);
        state_->setText(error);
        return;
    }
    for (auto* control : sourceControls_) control->setEnabled(false);
    paths_->setChecked(false);
    if (window()->height()<890) settings_->setChecked(false);
#ifdef PSKLAB_QT_MULTIMEDIA
    if (comparison_) comparison_->setRecovered({});
#endif
}

bool LivePage::startSegment(const PipelineSettings& settings, QString& error)
{
    StreamRequest request;
#ifdef PSKLAB_QT_MULTIMEDIA
    if (settings.audio) request.outputDeviceName = outputDevice_->currentData().toString();
#endif
    request.media.instrument = instrument_;
    request.resourceTracking = true;
    request.media.input = input_->text().trimmed();
    request.media.output = segmentOutput();
    request.media.videoHeight = settings.preset.x();
    request.media.videoFps = settings.preset.y();
    request.media.videoSeconds = seconds_->value();
    request.media.codec = settings.codec;
    request.controls = controls_;
    request.mediaStartUs = nextMediaUs_;
    controls_->setLink(linkSettings(controls_->link().config));
    request.media.link = controls_->link().config;
    request.bitrateKbps = settings.bitrateKbps;
    if (settings.autoBitrate) {
        request.autoBitrateLimitKbps = settings.bitrateKbps;
        request.bitrateKbps = std::min(settings.bitrateKbps, adaptiveBitrateKbps_.value_or(settings.bitrateKbps));
    }
    const bool urlSource = source_->currentData().toString() == QStringLiteral("live-url");
    const bool bilibili = (urlSource || source_->currentIndex() == 0) && isBilibiliLiveLink(request.media.input);
    request.liveInput = bilibili || urlSource;
    request.audio = settings.audio;
    request.hardwareInput = settings.hardwareInput;
    request.workers = request.media.link.backend == psk::Backend::cuda ? 1 : 3;

#ifdef PSKLAB_QT_MULTIMEDIA
    if (source_->currentIndex() == 1) {
        request.cameraInput = true;
        const auto devices = QMediaDevices::videoInputs();
        const auto id = cameraDevice_->currentData().toByteArray();
        const auto device = std::find_if(devices.cbegin(), devices.cend(), [&](const auto& item) { return item.id() == id; });
        if (device == devices.cend()) {
            error = QStringLiteral("所选摄像头不可用。");
            diagnostics::streamStartFailed(request, error);
            return false;
        }
        QAudioDevice microphone;
        if (request.audio) {
            for (const auto& candidate : QMediaDevices::audioInputs())
                if (candidate.id() == settings.microphone) { microphone = candidate; break; }
            if (microphone.isNull()) {
                error = QStringLiteral("请选择可用的麦克风，或取消音轨传输。");
                diagnostics::streamStartFailed(request, error);
                return false;
            }
        }
        camera_ = std::make_unique<CameraCapture>(*device, request, microphone);
    }
#endif

    request_.nativePreview.reset();
    const bool windows = QGuiApplication::platformName() == QStringLiteral("windows");
    const bool pacedPreview = !request.audio && !request.capture && !request.liveInput && windows;
    image_->reset(pacedPreview ? request.media.videoFps : 0);
    const bool forceNative = settings.previewMode == 1;
    const bool autoNative = settings.previewMode == 0 && windows && (!request.liveInput || bilibili);
    if ((forceNative || autoNative) && image_->configureNative(windows, image_->size(), false, -1))
        request.nativePreview = image_->nativePreview();
    if (forceNative && !request.nativePreview) {
#ifdef PSKLAB_QT_MULTIMEDIA
        camera_.reset();
#endif
        StreamResult failure;
        image_->recordPlayback(failure, 0);
        error = failure.previewFallback;
        diagnostics::streamStartFailed(request, error);
        return false;
    }

    if (request.audio) {
        avPlayback_ = std::make_unique<AvPlayback>(request);
        // The audio endpoint can take time to open, especially after a track switch.
        if (!avPlayback_->prepareOutput()) {
            error = avPlayback_->error();
            diagnostics::streamStartFailed(request, error);
            avPlayback_.reset();
#ifdef PSKLAB_QT_MULTIMEDIA
            camera_.reset();
#endif
            image_->reset();
            return false;
        }
    }
    quality_ = {};
    result_ = {};
    activeSettings_ = settings;
    if (!settings.autoBitrate) adaptiveBitrateKbps_.reset();
    segmentHasVideo_ = false;
    stop_ = false;
    playback_ = std::make_shared<PlaybackBuffer>(request.audio);
    if ((!request.cameraInput && !request.liveInput && !request.capture) || recordPrivate_->isChecked())
        m8::Recorder::start(request.media,m8::options(window()),&request);
    image_->attachHistory(request, recordPictures_->isChecked());
    trace_ = std::make_unique<resources::Trace>();
    resources_->render({});
    request.symbols=std::make_shared<StreamSymbolFeed>();
    symbols_->begin(request.symbols, request.audio);
    pictureLabel_->setText("接收端播放");
    const auto initialLink=controls_->link();
    symbols_->pending(initialLink.config,initialLink.revision);
    symbolRefresh_.start();
    request_ = request;
    instrument_->clear(streamSignalSource(request_));
    uiRefresh_.start();
    start_->setEnabled(false);
    stopButton_->setEnabled(true);
    qualityButton_->setEnabled(false);
    exportButton_->setEnabled(false);
    output_->setText(request.media.output);
    state_->setText(segments_.isEmpty()
        ? (bilibili ? QStringLiteral("正在解析 B 站直播间并接入收发链路…")
                    : QStringLiteral("正在启动硬件编码、通信链路和接收解码…"))
        : QStringLiteral("正在以 %1 kbit/s 连接第 %2 段…").arg(request.bitrateKbps).arg(segments_.size() + 1));
    const bool nativeClock = image_->startNativeClock([this] { poll(); });
    playbackTimer_->setSingleShot(pacedPreview && !nativeClock);
    if (!nativeClock) playbackTimer_->start(request.audio ? (request.nativePreview ? 2 : 4)
        : pacedPreview ? image_->nextPreviewPollMs() : previewPollIntervalMs(request.media.videoFps));
    watcher_.setFuture(QtConcurrent::run([this, request, playback = playback_] {
        return streamVideo(request, [playback](TimedCaptureFrame frame, const StreamResult& stats) {
            playback->update(std::move(frame), stats);
        }, [this] { return stop_.load(); });
    }));
#ifdef PSKLAB_QT_MULTIMEDIA
    if (camera_) camera_->start();
#endif
    return true;
}

void LivePage::queueSettingsChange()
{
    if (controls_ && playback_ && !stop_ && !restoringSettings_) applyTimer_->start();
}

void LivePage::applySettings()
{
    if (!controls_ || !playback_ || stop_) return;
    const auto settings = pipelineSettings();
    if (settings == activeSettings_) {
        updateLink();
        return;
    }
    if (request_.cameraInput && settings.audio && settings.microphone.isEmpty()) {
        updateLink();
        state_->setText(QStringLiteral("选择麦克风后会启用音轨。"));
        return;
    }
    pendingRollover_ = true;
    if (request_.media.experiment) request_.media.experiment->action(QStringLiteral("切换编码或预览设置"),
        {{"next_height",settings.preset.x()},{"next_fps",settings.preset.y()},{"next_bitrate",settings.bitrateKbps},
         {"next_codec",int(settings.codec)},{"next_audio",settings.audio},{"next_preview",settings.previewMode}});
    stop_ = true;
    state_->setText(QStringLiteral("正在保存当前接收片段并切换设置…"));
#ifdef PSKLAB_QT_MULTIMEDIA
    if (camera_ && !request_.audio) camera_->stop();
#endif
}

void LivePage::updateLink()
{
    if (!controls_ || !playback_ || stop_ || applyTimer_->isActive() || restoringSettings_) return;
    controls_->setLink(linkSettings(controls_->link().config));
    const auto active=controls_->link();
    symbols_->pending(active.config,active.revision);
}

void LivePage::updateDuration()
{
    if (controls_) controls_->endUs = seconds_->value() * 1000000LL;
    if (playback_ && request_.media.experiment)
        request_.media.experiment->action(QStringLiteral("调整输入时长"),{{"seconds",seconds_->value()}});
}

void LivePage::restoreSettings(const PipelineSettings& settings)
{
    const QScopedValueRollback restoring(restoringSettings_, true);
    preset_->setCurrentIndex(preset_->findData(QVariant::fromValue(settings.preset)));
    codec_->setCurrentIndex(settings.codec == VideoCodec::hevc ? 0 : 1);
    bitrate_->setValue(settings.bitrateKbps);
    autoBitrate_->setChecked(settings.autoBitrate);
    previewMode_->setCurrentIndex(settings.previewMode);
    hwInput_->setChecked(settings.hardwareInput);
    audio_->setChecked(settings.audio);
#ifdef PSKLAB_QT_MULTIMEDIA
    if (!settings.microphone.isEmpty()) microphoneDevice_->setCurrentIndex(microphoneDevice_->findData(settings.microphone));
#endif
}

void LivePage::poll()
{
    if (!playback_) return;
    const bool finished = watcher_.isFinished();
    bool drained = false;
    if (avPlayback_) {
        drained = avPlayback_->poll(*playback_, *image_, finished);
        if (avPlayback_->failed()) stop_ = true;
    } else {
        image_->displayPending(*playback_, finished);
        drained = playback_->empty();
    }
    if (!segmentHasVideo_ && image_->presentedFrames() > 0) {
        segmentHasVideo_ = true;
        previousSettings_.reset();
        if (!stop_) {
            auto message = QStringLiteral("连续收发中 · 第 %1 段 · %2 %3 kbit/s").arg(segments_.size() + 1)
                .arg(request_.autoBitrateLimitKbps ? QStringLiteral("自动码率") : QStringLiteral("手动码率"))
                .arg(request_.bitrateKbps);
            if (restartedAfterGap_) message += QStringLiteral(" · 前段有缺口，已重新接入直播");
            if (request_.cameraInput) {
                const auto size = streamCanvasSize(request_.media.videoHeight);
                message += QStringLiteral(" · 摄像头实际编码 %1×%2 @ %3 fps")
                    .arg(size.width()).arg(size.height()).arg(request_.media.videoFps);
            }
            state_->setText(message);
        }
    }
    if (trace_->poll(request_,*playback_,*image_,avPlayback_.get(),resources_->pingEnabled()))
        resources_->render(trace_->samples());
    // Reduce only the statistics redraw rate, preserving audio and video deadlines.
    const bool reduce = resources_->reduceRefresh() && trace_->slowUi();
    if (uiRefresh_.elapsed() >= (reduce ? 1000 : 200)) {
        const auto stats = playback_->stats();
        if (stats.bitrateChange.nextKbps && !stop_) {
            state_->setText(QStringLiteral("正在将视频码率自动调至 %1 kbit/s 并续传…").arg(stats.bitrateChange.nextKbps));
        }
        if (metrics_->isVisible()) showStats(stats);
        uiRefresh_.restart();
    }
    if ((finished && drained) || symbolRefresh_.elapsed()>=100) {
        const auto index=image_->lastSubmittedIndex();
        const auto pts=request_.audio || request_.nativePreview ? image_->lastSubmittedPts() : -1;
        if (index>=0) pictureLabel_->setText(QString("接收端播放   ·   画面 #%1").arg(index)
            +(pts>=0?QString("   ·   %1 ms").arg(pts):QString()));
        if (symbols_->isVisible() || (finished && drained)) symbols_->sample(index,pts,finished && drained);
        symbolRefresh_.restart();
    }
    if (!image_->previewError().isEmpty()) stop_ = true;
    if (finished && drained) finish(watcher_.result());
    else if (playbackTimer_->isSingleShot()) playbackTimer_->start(image_->nextPreviewPollMs());
}

void LivePage::finish(StreamResult result)
{
    playbackTimer_->stop();
    applyTimer_->stop();
    image_->stopNativeClock();
    image_->recordPlayback(result, playback_->dropped());
    trace_->poll(request_,*playback_,*image_,avPlayback_.get(),resources_->pingEnabled(),&result);
    resources_->render(trace_->samples());
    trace_.reset();
    if (avPlayback_) {
        avPlayback_->record(result.audio);
        avPlayback_.reset();
    }
    playback_.reset();
#ifdef PSKLAB_QT_MULTIMEDIA
    if (camera_) {
        camera_->stop();
        result.capture = request_.capture->stats();
        camera_.reset();
    }
#endif
    diagnostics::streamFinished(request_, result);
    if (request_.media.experiment) request_.media.experiment->finish(result.media,&result);
    result_ = std::move(result);
    auto segment=streamReport(request_,result_);
    segment.insert("symbol_sync",symbols_->evidence());
    segments_.append(segment);
    // Never concatenate data after an unrecoverable hole. A fresh URL
    // segment supplies its own container header and decodable first frame.
    // One restart per session avoids polling a persistently bad link.
    const bool restartLive = request_.liveInput && !result_.repairFailure.isEmpty() && !stop_
        && !restartedAfterGap_ && !result_.durationReached && segmentHasVideo_;
    if (result_.media.written || restartLive) nextMediaUs_ = request_.mediaStartUs + result_.mediaDurationUs;
    const bool automaticChange = result_.recovered && result_.bitrateChange.nextKbps && (!stop_ || pendingRollover_);
    if (automaticChange) adaptiveBitrateKbps_ = result_.bitrateChange.nextKbps;
    const bool naturalEnd = result_.recovered && !result_.stopped && !result_.bitrateChange.nextKbps;
    const bool changedSettings = (pendingRollover_ || automaticChange || restartLive) && !naturalEnd && !result_.durationReached;
    const bool rollback = !changedSettings && !result_.durationReached && previousSettings_ && !segmentHasVideo_
        && (!result_.recovered || !result_.audio.error.isEmpty() || !result_.previewError.isEmpty());
    if (changedSettings || rollback) {
        pendingRollover_ = true;
        const auto backup = rollback ? *previousSettings_ : activeSettings_;
        const auto why = result_.media.message;
        QTimer::singleShot(0, this, [this, session = controls_, backup, rollback, restartLive, why] {
            if (controls_ != session || !pendingRollover_) return;
            pendingRollover_ = false;
            const auto endUs = controls_->endUs.load();
            if (endUs > 0 && nextMediaUs_ >= endUs) {
                endSession();
                return;
            }
            auto settings = pipelineSettings();
            if (rollback) {
                restoreSettings(backup);
                settings = backup;
                previousSettings_.reset();
            } else if (!(settings == backup)) {
                previousSettings_ = backup;
            }
            QString error;
            if (startSegment(settings, error)) {
                if (restartLive) {
                    restartedAfterGap_ = true;
                    state_->setText(why + QStringLiteral(" 正在从新片段重新接入直播…"));
                }
                if (rollback) status_(QStringLiteral("切换失败，已恢复上一组设置。%1").arg(why));
                return;
            }
            if (!(settings == backup)) {
                previousSettings_.reset();
                restoreSettings(backup);
                QString backupError;
                if (startSegment(backup, backupError)) {
                    status_(QStringLiteral("切换失败，已恢复上一组设置。%1").arg(error));
                    return;
                }
                error += u'\n' + backupError;
            }
            endSession(error);
        });
        return;
    }
    endSession();
}

void LivePage::endSession(const QString& error)
{
    pendingRollover_ = false;
    previousSettings_.reset();
    controls_.reset();
    for (auto* control : sourceControls_) control->setEnabled(true);
    settings_->setChecked(true);
    paths_->setChecked(true);
    const auto& media = result_.media;
#ifdef PSKLAB_QT_MULTIMEDIA
    if (comparison_ && comparison_->isVisible() && source_->currentIndex() == 0) {
        const QFileInfo original(input_->text().trimmed());
        if (original.isFile()) {
            comparison_->setOriginal(original.absoluteFilePath());
            comparison_->setSegments(receivedSegments(original.absoluteFilePath()));
        }
    }
#endif
    start_->setEnabled(true);
    stopButton_->setEnabled(false);
    qualityButton_->setEnabled(!request_.capture && !request_.liveInput && !receivedSegments(request_.media.input).isEmpty());
    exportButton_->setEnabled(true);
    state_->setText(media.written && !result_.playbackKeptUp(request_.media.videoFps)
        ? media.message + QStringLiteral(" 当前实验未满足实时播放判据。") : media.message);
    if (!result_.audio.error.isEmpty()) state_->setText(state_->text() + u'\n' + result_.audio.error);
    if (!result_.previewError.isEmpty()) state_->setText(state_->text() + u'\n' + result_.previewError);
    if (!result_.previewFallback.isEmpty()) state_->setText(state_->text() + u'\n' + QStringLiteral("省资源预览。") + result_.previewFallback);
    const auto saved = std::count_if(segments_.cbegin(), segments_.cend(), [](const auto& item) {
        return item.toObject().value(QStringLiteral("written")).toBool();
    });
    if (segments_.size() > 1) state_->setText(state_->text() + QStringLiteral(" 已保存 %1 段接收文件。").arg(saved));
    if (restartedAfterGap_) state_->setText(state_->text() + QStringLiteral(" 前段存在未补回的缺口，完整性结论仅适用于当前片段。"));
    if (!error.isEmpty()) state_->setText(state_->text() + u'\n' + error);
    showStats(result_);
    if (restartedAfterGap_ && media.written && error.isEmpty())
        status_(QStringLiteral("直播已重新接入，前段存在缺口"));
    else status_(media.written && error.isEmpty() ? QStringLiteral("连续流恢复完成") : QStringLiteral("连续流未完成"));
}

void LivePage::startQuality()
{
    if (running()) return;
    qualityButton_->setEnabled(false);
    stopButton_->setEnabled(true);
    stopQuality_ = false;
    state_->setText(QStringLiteral("正在对齐源画面与接收画面并计算 PSNR / SSIM…"));
    const QString input = request_.media.input;
    const auto parts = receivedSegments(input);
    qualityWatcher_.setFuture(QtConcurrent::run([this, input, parts] {
        return measureSegments(input, parts, [this] { return stopQuality_.load(); });
    }));
}

QJsonObject LivePage::runReport() const
{
    auto report = segments_.isEmpty() ? streamReport(request_, result_) : segments_.last().toObject();
    report.insert("symbol_sync",symbols_->evidence());
    if (segments_.size() > 1) report.insert(QStringLiteral("segments"), segments_);
    if (restartedAfterGap_) report.insert("live_restart_after_gap",true);
    if (quality_.error.isEmpty() && !quality_.segments.isEmpty()) {
        report.insert("quality", QJsonObject{{"segments", quality_.segments}, {"frames", quality_.frames},
            {"ssim", quality_.ssim}, {"psnr_db", quality_.infinitePsnr ? QJsonValue(QStringLiteral("inf")) : QJsonValue(quality_.psnr)}});
    }
    return report;
}

void LivePage::exportReport()
{
    const auto file = QFileDialog::getSaveFileName(this, QStringLiteral("导出连续实验测量"), result_.media.output + QStringLiteral(".json"),
        QStringLiteral("JSON 文件 (*.json)"), nullptr, fileOptions);
    if (file.isEmpty()) return;
    QStringList protectedFiles{request_.media.input, result_.media.output};
    for (const auto& segment : segments_) protectedFiles << segment.toObject().value("output").toString();
    const bool includeQuality = quality_.error.isEmpty() && quality_.frames > 0;
    const auto qualityPath = includeQuality ? file + QStringLiteral(".quality.json") : QString{};
    if (!checkOutputPaths(protectedFiles, {file, qualityPath})) {
        status_(QStringLiteral("测量文件不能覆盖源片或接收片。"));
        return;
    }
    QSaveFile output(file);
    const auto document = QJsonDocument(runReport()).toJson();
    const bool ok = output.open(QIODevice::WriteOnly) && output.write(document) == document.size() && output.commit()
        && (!includeQuality || writeQualityReport(qualityPath, quality_));
    status_(ok ? QStringLiteral("连续链路测量已导出  %1").arg(file) : QStringLiteral("导出测量失败"));
}

void LivePage::showStats(const StreamResult& stats)
{
    const auto& media = stats.media;
    const double airtime = stats.airtimeSeconds;
    const auto count = playback_ ? image_->presentedFrames() : stats.presentedFrames;
    const auto previewFps = playback_ ? image_->framesPerSecond() : stats.presentationFps;
    const auto capture = playback_ && request_.capture ? request_.capture->stats() : stats.capture;
    const auto mibText = [](std::uint64_t bytes) { return bytes ? QStringLiteral("%1 MiB").arg(bytes / mib, 0, 'f', 1) : QStringLiteral("—"); };
    const auto resolution = [](QSize size) {
        return size.isEmpty() ? QStringLiteral("—") : QStringLiteral("%1×%2").arg(size.width()).arg(size.height());
    };
    const auto videoStage = request_.nativePreview ? QStringLiteral("GPU 提交") : QStringLiteral("预览绘制");
    QStringList labels{QStringLiteral("编码 / 解码 / %1帧").arg(videoStage), QStringLiteral("解码 / %1帧率").arg(videoStage),
        QStringLiteral("已处理媒体时长"),
        QStringLiteral("通信帧错误 / 总数"), QStringLiteral("纠错前位错误 / 总数"), QStringLiteral("视频丢帧 / 采集覆盖"),
        QStringLiteral("采集分辨率 / 实测帧率"), QStringLiteral("摄像头编码尺寸 / 帧率"),
        QStringLiteral("接收预览分辨率"), QStringLiteral("采集限速 / 预览队列丢帧"),
        QStringLiteral("净空口吞吐"), QStringLiteral("视频编码目标"), QStringLiteral("首帧到达"), QStringLiteral("通信延迟 P95 / 峰值"),
        QStringLiteral("三进程工作集峰值"), QStringLiteral("GPU 显存基线 / 峰值"), QStringLiteral("压缩在途峰值"),
        QStringLiteral("PSNR / SSIM")};
    QStringList values{QStringLiteral("%1 / %2 / %3").arg(media.encodedFrames).arg(media.decodedFrames).arg(count),
        QStringLiteral("%1 / %2 fps").arg(stats.decodedFps(), 0, 'f', 1).arg(previewFps, 0, 'f', 1),
        QStringLiteral("%1 s").arg((request_.mediaStartUs + stats.mediaDurationUs) / 1e6, 0, 'f', 1),
        QStringLiteral("%1 / %2").arg(media.dropped).arg(media.frames), QStringLiteral("%1 / %2").arg(media.errors).arg(media.bits),
        QStringLiteral("%1 / %2").arg(playback_ ? 0 : std::max(0, media.encodedFrames - media.decodedFrames)).arg(capture.overwritten),
        capture.received > 0 ? QStringLiteral("%1×%2 / %3 fps").arg(capture.inputSize.width()).arg(capture.inputSize.height())
            .arg(capture.inputFps, 0, 'f', 1) : QStringLiteral("—"),
        request_.cameraInput ? QStringLiteral("%1 / %2 fps").arg(resolution(streamCanvasSize(request_.media.videoHeight)))
            .arg(request_.media.videoFps) : QStringLiteral("—"),
        resolution(image_->previewFrameSize()),
        QStringLiteral("%1 / %2").arg(capture.rateLimited).arg(playback_ ? playback_->dropped() : stats.previewDroppedFrames),
        airtime > 0 ? QStringLiteral("%1 kbit/s").arg(media.recoveredBytes * 8 / airtime / 1000, 0, 'f', 1) : QStringLiteral("—"),
        playback_ || !segments_.isEmpty() ? QStringLiteral("%1 kbit/s").arg(request_.bitrateKbps) : QStringLiteral("—"),
        stats.firstFrameMs > 0 ? QStringLiteral("%1 ms").arg(stats.firstFrameMs, 0, 'f', 1) : QStringLiteral("—"),
        QStringLiteral("%1 / %2 ms").arg(stats.packetDelay95Ms, 0, 'f', 0).arg(stats.packetDelayMaxMs, 0, 'f', 1),
        mibText(stats.peakWorkingSetBytes), QStringLiteral("%1 / %2").arg(mibText(stats.gpuDesktopStartBytes), mibText(stats.gpuDesktopPeakBytes)),
        QStringLiteral("%1 KiB").arg(stats.inFlightBytesPeak / 1024.0, 0, 'f', 1),
        quality_.frames > 0 ? QStringLiteral("%1 dB / %2").arg(quality_.infinitePsnr ? QStringLiteral("∞") : QString::number(quality_.psnr, 'f', 2))
            .arg(quality_.ssim, 0, 'f', 5) : QStringLiteral("—")};
    if (request_.audio) {
        auto audio = stats.audio;
        if (avPlayback_) avPlayback_->record(audio);
        labels << QStringLiteral("声音输出") << QStringLiteral("重开设备 / 补交采样帧");
        values << (audio.outputDevice.isEmpty() ? QStringLiteral("—") : audio.outputDevice)
               << QStringLiteral("%1 / %2").arg(audio.outputRestarts).arg(audio.resubmittedSamples);
        labels << QStringLiteral("PCM 解码 / 播放采样帧") << QStringLiteral("音频欠载 / 丢弃采样帧")
               << QStringLiteral("音画绝对偏差 P95");
        values << QStringLiteral("%1 / %2").arg(audio.decodedSamples).arg(audio.playedSamples)
               << QStringLiteral("%1 / %2").arg(audio.underruns).arg(audio.droppedSamples)
               << (audio.syncSamples ? QStringLiteral("%1 ms").arg(audio.syncP95Ms, 0, 'f', 0) : QStringLiteral("—"));
    }
    if (request_.cameraInput || request_.liveInput) {
        labels << QStringLiteral("重传次数 / 补回分组") << QStringLiteral("最长补包等待 / 接收积压峰值");
        values << QStringLiteral("%1 / %2").arg(stats.retryAttempts).arg(stats.repairedPackets)
               << QStringLiteral("%1 ms / %2 KiB").arg(stats.recoveryMaxMs,0,'f',1)
                      .arg(stats.recoveryQueuePeakBytes / 1024.0,0,'f',1);
    }
    metrics_->setRowCount(labels.size());
    for (int i = 0; i < labels.size(); ++i) {
        if (!metrics_->item(i, 0)) metrics_->setItem(i, 0, new QTableWidgetItem);
        metrics_->item(i, 0)->setText(labels.at(i));
        if (!metrics_->item(i, 1)) metrics_->setItem(i, 1, new QTableWidgetItem);
        auto* item = metrics_->item(i, 1);
        item->setText(values.at(i));
        item->setToolTip(values.at(i));
    }
}
