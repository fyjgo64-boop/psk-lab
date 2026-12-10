#include "live_page.hpp"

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
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QtConcurrentRun>

#ifdef PSKLAB_QT_MULTIMEDIA
#include "camera_capture.hpp"
#include <QMediaDevices>
#endif

#include <algorithm>
#include <cmath>

namespace {

constexpr auto fileOptions = QFileDialog::DontUseNativeDialog;
constexpr double mib = 1048576.0;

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
    // Poll faster at high frame rates so timer jitter does not limit queue consumption.
    return std::max(4, (fps > 60 ? 500 : 1000) / std::max(1, fps));
}

void PlaybackBuffer::update(QImage image, const StreamResult& stats)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (image.isNull()) {
        stats_ = stats;
        return;
    }
    constexpr std::size_t capacity = 48;
    if (frames_.size() == capacity) {
        frames_.pop_front();
        ++dropped_;
    }
    frames_.push_back(std::move(image));
}

QImage PlaybackBuffer::take()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (frames_.empty()) return {};
    auto frame = std::move(frames_.front());
    frames_.pop_front();
    return frame;
}

StreamResult PlaybackBuffer::stats()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

bool PlaybackBuffer::empty()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return frames_.empty();
}

std::uint64_t PlaybackBuffer::dropped()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return dropped_;
}

StreamDisplay::StreamDisplay(QWidget* parent) : QWidget(parent)
{
    setMinimumSize(280, 190);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void StreamDisplay::display(QImage image)
{
    if (image.isNull()) return;
    image_ = std::move(image);
    changed_ = true;
    repaint();
}

void StreamDisplay::displayPending(PlaybackBuffer& playback, int fps)
{
    // A timer wake can cover multiple frames at high rates, especially on an occluded desktop.
    const int framesPerWake = fps > 60 ? 4 : 1;
    for (int count = 0; count < framesPerWake; ++count) {
        auto image = playback.take();
        if (image.isNull()) break;
        display(std::move(image));
    }
}

void StreamDisplay::reset()
{
    image_ = {};
    presented_ = 0;
    firstPresentationNs_ = 0;
    lastPresentationNs_ = 0;
    longestPresentationGapNs_ = 0;
    changed_ = false;
    presentation_.start();
    update();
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
        const auto now = presentation_.nsecsElapsed();
        if (presented_++ == 0) firstPresentationNs_ = now;
        else longestPresentationGapNs_ = std::max(longestPresentationGapNs_, now - lastPresentationNs_);
        lastPresentationNs_ = now;
        changed_ = false;
    }
}

LivePage::LivePage(QString outputRoot, std::function<psk::Configuration()> configuration,
                   std::function<void(const QString&)> status, QWidget* parent)
    : QWidget(parent), root_(std::move(outputRoot)), configuration_(std::move(configuration)), status_(std::move(status))
{
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(9);
    auto* heading = new QHBoxLayout;
    heading->addWidget(liveLabel(QStringLiteral("连续视频链路"), "title"), 1);
    qualityButton_ = liveButton(QStringLiteral("测量 PSNR / SSIM"));
    qualityButton_->setEnabled(false);
    heading->addWidget(qualityButton_);
    exportButton_ = liveButton(QStringLiteral("导出测量 JSON"));
    exportButton_->setEnabled(false);
    heading->addWidget(exportButton_);
    column->addLayout(heading);

    auto* panel = new QFrame;
    panel->setObjectName(QStringLiteral("panel"));
    auto* form = new QVBoxLayout(panel);
    form->setContentsMargins(12, 10, 12, 10);
    auto* pathRows = new QFormLayout;
    auto* inputRow = new QHBoxLayout;
    source_ = new QComboBox;
    source_->addItem(QStringLiteral("视频文件"));
#ifdef PSKLAB_QT_MULTIMEDIA
    source_->addItem(QStringLiteral("实时摄像头"));
#endif
    inputRow->addWidget(source_);
    input_ = new QLineEdit;
    input_->setPlaceholderText(QStringLiteral("按媒体时间读取本机视频"));
    inputRow->addWidget(input_, 1);
#ifdef PSKLAB_QT_MULTIMEDIA
    cameraDevice_ = new QComboBox;
    cameraDevice_->hide();
    inputRow->addWidget(cameraDevice_, 1);
    auto* mediaDevices = new QMediaDevices(this);
    connect(mediaDevices, &QMediaDevices::videoInputsChanged, this, &LivePage::refreshCameras);
#endif
    auto* browse = liveButton(QStringLiteral("选择视频"));
    inputRow->addWidget(browse);
    pathRows->addRow(QStringLiteral("发送端"), inputRow);
    auto* outputRow = new QHBoxLayout;
    output_ = new QLineEdit(suggestedOutput());
    outputRow->addWidget(output_, 1);
    auto* save = liveButton(QStringLiteral("接收路径"));
    outputRow->addWidget(save);
    pathRows->addRow(QStringLiteral("接收端"), outputRow);
    form->addLayout(pathRows);

    auto* options = new QGridLayout;
    preset_ = new QComboBox;
    preset_->addItem(QStringLiteral("360p30"), QPoint(360, 30));
    preset_->addItem(QStringLiteral("720p60"), QPoint(720, 60));
    preset_->addItem(QStringLiteral("1080p60"), QPoint(1080, 60));
    preset_->addItem(QStringLiteral("4K60"), QPoint(2160, 60));
    preset_->addItem(QStringLiteral("4K120"), QPoint(2160, 120));
    preset_->setCurrentIndex(1);
    codec_ = new QComboBox;
    codec_->addItems({QStringLiteral("HEVC / NVENC"), QStringLiteral("AV1 / NVENC")});
    link_ = new QComboBox;
    link_->addItems({QStringLiteral("单载波 PSK"), QStringLiteral("固定 PSK-OFDM"), QStringLiteral("自适应 PSK/QAM-OFDM")});
    link_->setCurrentIndex(2);
    sampleRate_ = new QComboBox;
    for (auto rate : {2, 4, 8, 16, 24, 32}) sampleRate_->addItem(QStringLiteral("%1 MS/s").arg(rate), rate);
    sampleRate_->setCurrentIndex(2);
    bitrate_ = new QSpinBox;
    bitrate_->setRange(100, 30000);
    bitrate_->setValue(1800);
    bitrate_->setSingleStep(100);
    bitrate_->setSuffix(QStringLiteral(" kbit/s"));
    seconds_ = new QSpinBox;
    seconds_->setRange(0, 1800);
    seconds_->setSpecialValueText(QStringLiteral("完整 / 手动停止"));
    seconds_->setSuffix(QStringLiteral(" s"));
    snr_ = new QDoubleSpinBox;
    snr_->setRange(-10, 60);
    snr_->setValue(37);
    snr_->setSuffix(QStringLiteral(" dB"));
    echo_ = new QDoubleSpinBox;
    echo_->setRange(0, 0.95);
    echo_->setSingleStep(0.05);
    fec_ = new QCheckBox(QStringLiteral("Hamming 纠错"));
    fec_->setChecked(true);
    hwInput_ = new QCheckBox(QStringLiteral("源视频 GPU 解码"));
    const QStringList names{QStringLiteral("分辨率 / 帧率"), QStringLiteral("硬件编码"), QStringLiteral("通信链路"),
        QStringLiteral("复基带采样率"), QStringLiteral("编码码率"), QStringLiteral("输入时长"),
        QStringLiteral("采样 SNR"), QStringLiteral("回波增益")};
    const std::array<QWidget*, 8> widgets{preset_, codec_, link_, sampleRate_, bitrate_, seconds_, snr_, echo_};
    for (int i = 0; i < static_cast<int>(widgets.size()); ++i) {
        const int row = i / 4;
        const int slot = (i % 4) * 2;
        options->addWidget(liveLabel(names.at(i)), row, slot);
        options->addWidget(widgets[static_cast<std::size_t>(i)], row, slot + 1);
    }
    options->addWidget(fec_, 2, 0, 1, 2);
    options->addWidget(hwInput_, 2, 2, 1, 2);
    form->addLayout(options);
    column->addWidget(panel);

    auto* actions = new QHBoxLayout;
    state_ = liveLabel(QStringLiteral("NVENC → 分帧 / 解调 → NVDEC → 接收端画面"));
    state_->setWordWrap(true);
    actions->addWidget(state_, 1);
    start_ = liveButton(QStringLiteral("开始连续收发"));
    start_->setProperty("primary", true);
    stopButton_ = liveButton(QStringLiteral("停止"));
    stopButton_->setEnabled(false);
    actions->addWidget(start_);
    actions->addWidget(stopButton_);
    column->addLayout(actions);

    auto* result = new QHBoxLayout;
    auto* screen = new QFrame;
    screen->setObjectName(QStringLiteral("panel"));
    auto* video = new QVBoxLayout(screen);
    video->setContentsMargins(7, 6, 7, 7);
    video->addWidget(liveLabel(QStringLiteral("接收端播放"), "section"));
    image_ = new StreamDisplay;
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
    result->addWidget(metrics_, 2);
    column->addLayout(result, 1);
    playbackTimer_ = new QTimer(this);
    playbackTimer_->setTimerType(Qt::PreciseTimer);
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
        input_->setVisible(index == 0);
        browse->setVisible(index == 0);
        hwInput_->setEnabled(index == 0);
#ifdef PSKLAB_QT_MULTIMEDIA
        cameraDevice_->setVisible(index == 1);
        refreshCameras();
#endif
    });
    connect(preset_, &QComboBox::currentIndexChanged, this, [this](int index) {
        constexpr std::array<int, 5> bitrates{900, 1800, 3500, 6500, 8000};
        constexpr std::array<int, 5> rateIndices{1, 2, 2, 3, 4};
        bitrate_->setValue(bitrates[static_cast<std::size_t>(index)]);
        sampleRate_->setCurrentIndex(rateIndices[static_cast<std::size_t>(index)]);
    });
    connect(start_, &QPushButton::clicked, this, &LivePage::start);
    connect(stopButton_, &QPushButton::clicked, this, &LivePage::requestStop);
    connect(playbackTimer_, &QTimer::timeout, this, &LivePage::poll);
    connect(qualityButton_, &QPushButton::clicked, this, &LivePage::startQuality);
    connect(exportButton_, &QPushButton::clicked, this, &LivePage::exportReport);
    connect(&qualityWatcher_, &QFutureWatcher<VideoQuality>::finished, this, [this] {
        quality_ = qualityWatcher_.result();
        qualityButton_->setEnabled(true);
        stopButton_->setEnabled(false);
        showStats(result_);
        state_->setText(quality_.error.isEmpty() ? QStringLiteral("画质测量完成") : quality_.error);
        status_(state_->text());
    });
}

LivePage::~LivePage() = default;

#ifdef PSKLAB_QT_MULTIMEDIA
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
#endif

QString LivePage::suggestedOutput() const
{
    return QDir(root_).filePath(QStringLiteral("连续接收-%1.mkv").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-hhmmss-zzz"))));
}

bool LivePage::running() const { return playback_ || qualityWatcher_.isRunning(); }

void LivePage::requestStop()
{
    stop_ = true;
    stopQuality_ = true;
    stopButton_->setEnabled(false);
    state_->setText(QStringLiteral("正在结束并排空链路…"));
#ifdef PSKLAB_QT_MULTIMEDIA
    if (camera_) camera_->stop();
#endif
}

void LivePage::start()
{
    if (running()) return;
    const auto config = configuration_();
    StreamRequest request;
    request.media.input = input_->text().trimmed();
    request.media.output = output_->text().trimmed();
    if (QFileInfo::exists(request.media.output)) {
        request.media.output = QFileDialog::getSaveFileName(this, QStringLiteral("确认接收视频路径"), request.media.output,
            QStringLiteral("Matroska 视频 (*.mkv)"), nullptr, fileOptions);
        if (request.media.output.isEmpty()) return;
    }
    const auto format = preset_->currentData().toPoint();
    request.media.videoHeight = format.x();
    request.media.videoFps = format.y();
    request.media.videoSeconds = seconds_->value();
    request.media.codec = codec_->currentIndex() == 0 ? VideoCodec::hevc : VideoCodec::av1;
    request.media.link.mode = static_cast<psk::PhysicalLink>(link_->currentIndex());
    request.media.link.modulation = config.modulation;
    request.media.link.backend = config.backend;
    request.media.link.seed = config.channel.seed;
    request.media.link.sampleRate = sampleRate_->currentData().toInt() * 1e6;
    request.media.link.sampleSnrDb = snr_->value();
    request.media.link.echoGain = echo_->value();
    request.media.link.echoSamples = config.channel.echoSamples;
    request.media.link.fadeDepth = config.channel.fadeDepth;
    request.media.link.fec = fec_->isChecked();
    request.bitrateKbps = bitrate_->value();
    request.hardwareInput = source_->currentIndex() == 0 && hwInput_->isChecked();
    request.workers = config.backend == psk::Backend::cuda ? 1 : 3;

#ifdef PSKLAB_QT_MULTIMEDIA
    if (source_->currentIndex() == 1) {
        const auto devices = QMediaDevices::videoInputs();
        const auto id = cameraDevice_->currentData().toByteArray();
        const auto device = std::find_if(devices.cbegin(), devices.cend(), [&](const auto& item) { return item.id() == id; });
        if (device == devices.cend()) {
            state_->setText(QStringLiteral("所选摄像头不可用。"));
            return;
        }
        camera_ = std::make_unique<CameraCapture>(*device, request);
    }
#endif
    request_ = request;
    result_ = {};
    quality_ = {};
    stop_ = false;
    playback_ = std::make_shared<PlaybackBuffer>();
    image_->reset();
    uiRefresh_.start();
    start_->setEnabled(false);
    stopButton_->setEnabled(true);
    qualityButton_->setEnabled(false);
    exportButton_->setEnabled(false);
    output_->setText(request.media.output);
    state_->setText(QStringLiteral("正在启动硬件编码、通信链路和接收解码…"));
    playbackTimer_->start(previewPollIntervalMs(format.y()));
    watcher_.setFuture(QtConcurrent::run([this, request, playback = playback_] {
        return streamVideo(request, [playback](QImage image, const StreamResult& stats) {
            playback->update(std::move(image), stats);
        }, [this] { return stop_.load(); });
    }));
#ifdef PSKLAB_QT_MULTIMEDIA
    if (camera_) camera_->start();
#endif
}

void LivePage::poll()
{
    if (!playback_) return;
    image_->displayPending(*playback_, request_.media.videoFps);
    if (uiRefresh_.elapsed() >= 200) {
        showStats(playback_->stats());
        uiRefresh_.restart();
    }
    if (watcher_.isFinished() && playback_->empty()) finish(watcher_.result());
}

void LivePage::finish(StreamResult result)
{
    playbackTimer_->stop();
    image_->recordPlayback(result, playback_->dropped());
    playback_.reset();
#ifdef PSKLAB_QT_MULTIMEDIA
    if (camera_) {
        camera_->stop();
        camera_.reset();
    }
#endif
    result_ = std::move(result);
    const auto& media = result_.media;
    start_->setEnabled(true);
    stopButton_->setEnabled(false);
    qualityButton_->setEnabled(media.written && !request_.capture);
    exportButton_->setEnabled(true);
    state_->setText(media.written && !result_.playbackKeptUp(request_.media.videoFps)
        ? media.message + QStringLiteral(" 当前实验未满足实时播放判据。") : media.message);
    status_(media.written ? QStringLiteral("连续视频恢复完成") : QStringLiteral("连续视频未完成"));
    showStats(result_);
}

void LivePage::startQuality()
{
    if (running()) return;
    qualityButton_->setEnabled(false);
    stopButton_->setEnabled(true);
    stopQuality_ = false;
    state_->setText(QStringLiteral("正在对齐源画面与接收画面并计算 PSNR / SSIM…"));
    const QString input = request_.media.input;
    const QString output = request_.media.output;
    qualityWatcher_.setFuture(QtConcurrent::run([this, input, output] {
        return measureQuality(input, output, QFileInfo(output).absolutePath(), [this] { return stopQuality_.load(); });
    }));
}

void LivePage::exportReport()
{
    const auto file = QFileDialog::getSaveFileName(this, QStringLiteral("导出连续实验测量"), result_.media.output + QStringLiteral(".json"),
        QStringLiteral("JSON 文件 (*.json)"), nullptr, fileOptions);
    if (file.isEmpty()) return;
    const bool ok = writeStreamReport(file, request_, result_);
    if (ok && quality_.error.isEmpty() && quality_.frames > 0) writeQualityReport(file + QStringLiteral(".quality.json"), quality_);
    status_(ok ? QStringLiteral("连续链路测量已导出  %1").arg(file) : QStringLiteral("导出测量失败"));
}

void LivePage::showStats(const StreamResult& stats)
{
    const auto& media = stats.media;
    const double airtime = request_.media.link.sampleRate > 0 ? media.samples / request_.media.link.sampleRate : 0;
    const auto count = playback_ ? image_->presentedFrames() : stats.presentedFrames;
    const auto previewFps = playback_ ? image_->framesPerSecond() : stats.presentationFps;
    const auto capture = playback_ && request_.capture ? request_.capture->stats() : stats.capture;
    const auto mibText = [](std::uint64_t bytes) { return bytes ? QStringLiteral("%1 MiB").arg(bytes / mib, 0, 'f', 1) : QStringLiteral("—"); };
    const QStringList labels{QStringLiteral("编码 / 解码 / 显示帧"), QStringLiteral("解码 / 显示帧率"),
        QStringLiteral("通信帧错误 / 总数"), QStringLiteral("纠错前位错误 / 总数"), QStringLiteral("视频丢帧 / 采集覆盖"),
        QStringLiteral("采集分辨率 / 实测帧率"), QStringLiteral("采集限速 / 预览队列丢帧"),
        QStringLiteral("净空口吞吐"), QStringLiteral("首帧到达"), QStringLiteral("通信延迟 P95 / 峰值"),
        QStringLiteral("三进程工作集峰值"), QStringLiteral("GPU 显存基线 / 峰值"), QStringLiteral("压缩在途峰值"),
        QStringLiteral("PSNR / SSIM")};
    const QStringList values{QStringLiteral("%1 / %2 / %3").arg(media.encodedFrames).arg(media.decodedFrames).arg(count),
        QStringLiteral("%1 / %2 fps").arg(stats.decodedFps(), 0, 'f', 1).arg(previewFps, 0, 'f', 1),
        QStringLiteral("%1 / %2").arg(media.dropped).arg(media.frames), QStringLiteral("%1 / %2").arg(media.errors).arg(media.bits),
        QStringLiteral("%1 / %2").arg(playback_ ? 0 : std::max(0, media.encodedFrames - media.decodedFrames)).arg(capture.overwritten),
        capture.received > 0 ? QStringLiteral("%1×%2 / %3 fps").arg(capture.inputSize.width()).arg(capture.inputSize.height())
            .arg(capture.inputFps, 0, 'f', 1) : QStringLiteral("—"),
        QStringLiteral("%1 / %2").arg(capture.rateLimited).arg(playback_ ? playback_->dropped() : stats.previewDroppedFrames),
        airtime > 0 ? QStringLiteral("%1 kbit/s").arg(media.recoveredBytes * 8 / airtime / 1000, 0, 'f', 1) : QStringLiteral("—"),
        stats.firstFrameMs > 0 ? QStringLiteral("%1 ms").arg(stats.firstFrameMs, 0, 'f', 1) : QStringLiteral("—"),
        QStringLiteral("%1 / %2 ms").arg(stats.packetDelay95Ms, 0, 'f', 0).arg(stats.packetDelayMaxMs, 0, 'f', 1),
        mibText(stats.peakWorkingSetBytes), QStringLiteral("%1 / %2").arg(mibText(stats.gpuDesktopStartBytes), mibText(stats.gpuDesktopPeakBytes)),
        QStringLiteral("%1 KiB").arg(stats.inFlightBytesPeak / 1024.0, 0, 'f', 1),
        quality_.frames > 0 ? QStringLiteral("%1 dB / %2").arg(quality_.infinitePsnr ? QStringLiteral("∞") : QString::number(quality_.psnr, 'f', 2))
            .arg(quality_.ssim, 0, 'f', 5) : QStringLiteral("—")};
    metrics_->setRowCount(labels.size());
    for (int i = 0; i < labels.size(); ++i) {
        if (!metrics_->item(i, 0)) metrics_->setItem(i, 0, new QTableWidgetItem(labels.at(i)));
        if (!metrics_->item(i, 1)) metrics_->setItem(i, 1, new QTableWidgetItem);
        auto* item = metrics_->item(i, 1);
        item->setText(values.at(i));
        item->setToolTip(values.at(i));
    }
}
