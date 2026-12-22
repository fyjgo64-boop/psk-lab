#include "window.hpp"
#include "radio_controls.hpp"
#include "experiment.hpp"
#include "diagnostics.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QMimeDatabase>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#ifdef Q_OS_WIN
#include "pdf_preview.hpp"
#endif
#ifdef PSKLAB_QT_MULTIMEDIA
#include <QAudioOutput>
#include <QCamera>
#include <QMediaCaptureSession>
#include <QMediaDevices>
#include <QMediaFormat>
#include <QMediaPlayer>
#include <QMediaRecorder>
#include <QVideoWidget>
#endif

namespace {

#ifdef PSKLAB_QT_MULTIMEDIA
QString playbackTime(qint64 milliseconds)
{
    const auto seconds = qMax<qint64>(0, milliseconds / 1000);
    return QStringLiteral("%1:%2").arg(seconds / 60, 2, 10, u'0').arg(seconds % 60, 2, 10, u'0');
}
#endif

QPushButton* action(const QString& caption)
{
    auto* control = new QPushButton(caption);
    control->setCursor(Qt::PointingHandCursor);
    return control;
}

QLabel* mediaLabel(const QString& content, const char* style)
{
    auto* item = new QLabel(content);
    item->setObjectName(QString::fromLatin1(style));
    return item;
}

QDoubleSpinBox* measurement(double from, double to, double value, double step, const QString& suffix = {})
{
    auto* field = new QDoubleSpinBox;
    field->setRange(from, to);
    field->setValue(value);
    field->setSingleStep(step);
    field->setSuffix(suffix);
    return field;
}

} // namespace

QWidget* Window::buildMedia()
{
    auto* page = new QWidget;
    auto* stack = new QVBoxLayout(page);
    stack->setContentsMargins(0, 0, 0, 0);
    stack->setSpacing(10);
    auto* header = new QHBoxLayout;
    header->addWidget(mediaLabel(QStringLiteral("文件传输"), "title"), 1);
    header->addWidget(mediaLabel(QStringLiteral("复基带采样率"),"muted"));
    fileRate_=new QComboBox;
    fileRate_->setObjectName("transferSampleRate");
    for (int rate:{2,4,8,16,24,32}) fileRate_->addItem(QStringLiteral("%1 MS/s").arg(rate),rate*1e6);
    header->addWidget(fileRate_);
    frameDetails_=action(QStringLiteral("帧内时序"));
    frameDetails_->setObjectName("transferTimeline");
    frameDetails_->setCheckable(true);
    frameDetails_->setToolTip(QStringLiteral("按实际空口样点检查最近一帧。拖动游标只改变读数，不改变收发进度。"));
    header->addWidget(frameDetails_);
    auto* exportButton = action(QStringLiteral("导出测量 JSON"));
    header->addWidget(exportButton);
    stack->addLayout(header);

    auto* card = new QFrame;
    card->setObjectName(QStringLiteral("panel"));
    auto* controls = new QVBoxLayout(card);
    controls->setContentsMargins(13, 11, 13, 11);
    controls->setSpacing(8);
    auto* paths = new QFormLayout;
    paths->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    inputFile_ = new QLineEdit;
    inputFile_->setObjectName(QStringLiteral("transferInput"));
    inputFile_->setPlaceholderText(QStringLiteral("文本、图片、音频或视频"));
    outputFile_ = new QLineEdit;
    outputFile_->setObjectName(QStringLiteral("transferOutput"));
    outputFile_->setPlaceholderText(QStringLiteral("接收文件路径"));
    auto* browseInput = action(QStringLiteral("选择文件"));
    auto* browseOutput = action(QStringLiteral("另存为"));
    auto* inputLine = new QHBoxLayout;
    inputLine->addWidget(inputFile_, 1);
    inputLine->addWidget(browseInput);
#ifdef PSKLAB_QT_MULTIMEDIA
    auto* capture = action(QStringLiteral("摄像头采集"));
    inputLine->addWidget(capture);
    connect(capture, &QPushButton::clicked, this, &Window::captureVideo);
#endif
    paths->addRow(QStringLiteral("发送文件"), inputLine);
    auto* outputLine = new QHBoxLayout;
    outputLine->addWidget(outputFile_, 1);
    outputLine->addWidget(browseOutput);
    paths->addRow(QStringLiteral("接收文件"), outputLine);
    controls->addLayout(paths);
    auto* fields = new QGridLayout;
    fields->setHorizontalSpacing(10);
    fields->setVerticalSpacing(7);
    physicalLink_ = new QComboBox;
    physicalLink_->setObjectName(QStringLiteral("transferLink"));
    physicalLink_->addItems({QStringLiteral("单载波 PSK"), QStringLiteral("固定 PSK-OFDM"), QStringLiteral("自适应 PSK/QAM-OFDM")});
    physicalLink_->setCurrentIndex(1);
    codec_ = new QComboBox;
    codec_->addItems({QStringLiteral("原文件"), QStringLiteral("HEVC / NVENC"), QStringLiteral("AV1 / NVENC")});
    packetSnr_ = measurement(-30, 60, 23, 1, QStringLiteral(" dB"));
    packetSnr_->setObjectName(QStringLiteral("transferSnr"));
    packetEcho_ = measurement(0, 0.95, 0, 0.05);
    packetEcho_->setObjectName("transferEcho");
    packetEcho_->setKeyboardTracking(false);
    packetSnr_->setKeyboardTracking(false);
    fec_ = new QCheckBox(QStringLiteral("Hamming 纠错"));
    fec_->setChecked(true);
    videoHeight_ = new QComboBox;
    videoHeight_->addItem(QStringLiteral("源分辨率"), 0);
    for (const int height : {360, 720, 1080, 2160}) videoHeight_->addItem(QStringLiteral("%1p").arg(height), height);
    videoFps_ = new QComboBox;
    videoFps_->addItem(QStringLiteral("源帧率"), 0);
    for (const int fps : {30, 60, 120}) videoFps_->addItem(QStringLiteral("%1 fps").arg(fps), fps);
    videoSeconds_ = measurement(0, 3600, 0, 1, QStringLiteral(" s"));
    videoSeconds_->setSpecialValueText(QStringLiteral("完整视频"));
    fields->addWidget(mediaLabel(QStringLiteral("链路"), "muted"), 0, 0);
    fields->addWidget(physicalLink_, 0, 1);
    fields->addWidget(mediaLabel(QStringLiteral("采样 SNR"), "muted"), 0, 2);
    fields->addWidget(packetSnr_, 0, 3);
    fields->addWidget(mediaLabel(QStringLiteral("回波增益"), "muted"), 0, 4);
    fields->addWidget(packetEcho_, 0, 5);
    fields->addWidget(fec_, 0, 6);
    fields->addWidget(mediaLabel(QStringLiteral("编码"), "muted"), 1, 0);
    fields->addWidget(codec_, 1, 1);
    fields->addWidget(videoHeight_, 1, 2, 1, 2);
    fields->addWidget(videoFps_, 1, 4, 1, 2);
    fields->addWidget(videoSeconds_, 1, 6);
    fields->setColumnStretch(1, 2);
    fields->setColumnStretch(3, 1);
    fields->setColumnStretch(5, 1);
    controls->addLayout(fields);
    packetRadio_ = new RadioControls;
    controls->addWidget(packetRadio_);
    packetRadio_->changed=[this]{updateFileLink();};
    for (auto* field:{packetEcho_,packetSnr_})
        connect(field,&QDoubleSpinBox::valueChanged,this,&Window::updateFileLink);
    for (auto* combo:{physicalLink_,fileRate_,modulation_})
        connect(combo,&QComboBox::currentIndexChanged,this,&Window::updateFileLink);
    connect(fec_,&QCheckBox::toggled,this,&Window::updateFileLink);
    const auto suggestedOutput = [this] {
        const QFileInfo input(inputFile_->text());
        if (input.fileName().isEmpty()) return;
        const auto file = codec_->currentIndex() == 0 ? input.fileName() : input.completeBaseName() + QStringLiteral(".mp4");
        outputFile_->setText(QDir(outputRoot_).filePath(QStringLiteral("接收-%1").arg(file)));
    };
    const auto videoSettings = [this, suggestedOutput](int index) {
        videoHeight_->setEnabled(index != 0);
        videoFps_->setEnabled(index != 0);
        videoSeconds_->setEnabled(index != 0);
        suggestedOutput();
    };
    connect(codec_, &QComboBox::currentIndexChanged, this, videoSettings);
    videoSettings(0);
    connect(browseInput, &QPushButton::clicked, this, [this, suggestedOutput] {
        const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("选择发送文件"), outputRoot_,
            QStringLiteral("所有文件 (*)"), nullptr, QFileDialog::DontUseNativeDialog);
        if (!path.isEmpty()) {
            inputFile_->setText(path);
            suggestedOutput();
        }
    });
    connect(inputFile_, &QLineEdit::editingFinished, this, [this, suggestedOutput] {
        if (outputFile_->text().isEmpty()) suggestedOutput();
    });
    connect(browseOutput, &QPushButton::clicked, this, [this] {
        const auto location = outputFile_->text().isEmpty() ? outputRoot_ : outputFile_->text();
        const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("选择接收文件路径"), location,
            QStringLiteral("所有文件 (*)"), nullptr, QFileDialog::DontUseNativeDialog);
        if (!path.isEmpty()) outputFile_->setText(path);
    });
    stack->addWidget(card);

    medium_=mediaLabel({},"section");
    medium_->setObjectName("transferMedium");
    medium_->setWordWrap(true);
    stack->addWidget(medium_);
    auto* work = new QHBoxLayout;
    progress_ = new QProgressBar;
    progress_->setObjectName("transferAirProgress");
    progress_->setRange(0, 1000);
    progress_->setFormat(QStringLiteral("等待发射"));
    progress_->setToolTip(QStringLiteral("仅表示已发送进度。固定链路按数据码元或 OFDM 数据块统计，自适应链路按已映射的编码位统计。拒收仍占用空口。"));
    progress_->setValue(0);
    work->addWidget(progress_, 1);
    transferButton_ = action(QStringLiteral("发送并恢复文件"));
    transferButton_->setObjectName(QStringLiteral("transferStart"));
    transferButton_->setProperty("primary", true);
    work->addWidget(transferButton_);
    cancelButton_ = action(QStringLiteral("取消"));
    cancelButton_->setEnabled(false);
    work->addWidget(cancelButton_);
    stack->addLayout(work);
    connect(transferButton_, &QPushButton::clicked, this, &Window::startMedia);
    connect(cancelButton_, &QPushButton::clicked, this, [this] {
        cancelMedia_ = true;
        cancelButton_->setEnabled(false);
        transferStatus_->setText(QStringLiteral("正在取消…"));
    });
    airStatus_=mediaLabel({},"muted");
    airStatus_->setObjectName("transferAirStats");
    airStatus_->setWordWrap(true);
    stack->addWidget(airStatus_);
    auto* detailPanel=new QFrame;
    detailPanel->setObjectName("panel");
    auto* timing=new QVBoxLayout(detailPanel);
    timing->setContentsMargins(12,6,12,6);
    timing->setSpacing(3);
    frameReadout_=mediaLabel(QStringLiteral("等待首个物理帧"),"muted");
    frameReadout_->setObjectName("frameReadout");
    frameReadout_->setWordWrap(true);
    timing->addWidget(frameReadout_);
    frameSample_=new QSlider(Qt::Horizontal);
    frameSample_->setObjectName("frameSample");
    frameSample_->setRange(0,0);
    frameSample_->setToolTip(QStringLiteral("左右键逐样点移动，Page Up / Down 按数据码元或 OFDM 块移动。"));
    timing->addWidget(frameSample_);
    stack->addWidget(detailPanel);
    detailPanel->hide();
    connect(frameDetails_,&QPushButton::toggled,detailPanel,&QWidget::setVisible);
    connect(frameSample_,&QSlider::valueChanged,this,&Window::showFrameSample);
    updateFileLink();
    transferStatus_ = mediaLabel(QStringLiteral("每帧最多 1 KiB，尾帧补齐。接收端逐帧检验 CRC32，整文件核对 SHA-256。"), "muted");
    transferStatus_->setObjectName("transferState");
    transferStatus_->setWordWrap(true);
    stack->addWidget(transferStatus_);

    auto* details = new QHBoxLayout;
    report_ = new QTableWidget;
    report_->setColumnCount(2);
    report_->setHorizontalHeaderLabels({QStringLiteral("测量项"), QStringLiteral("结果")});
    report_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    report_->verticalHeader()->hide();
    report_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    report_->setAlternatingRowColors(true);
    report_->setShowGrid(false);
    report_->setMinimumWidth(330);
    details->addWidget(report_, 1);

    auto* receiver = new QFrame;
    receiver->setObjectName(QStringLiteral("panel"));
    auto* receiverLayout = new QVBoxLayout(receiver);
    receiverLayout->setContentsMargins(11, 10, 11, 11);
    auto* controlsLine = new QHBoxLayout;
    controlsLine->addWidget(mediaLabel(QStringLiteral("接收端预览"), "section"), 1);
    openReceivedFolder_ = action(QStringLiteral("打开所在文件夹"));
    openReceivedFolder_->hide();
    controlsLine->addWidget(openReceivedFolder_);
    connect(openReceivedFolder_, &QPushButton::clicked, this, [this] {
        if (media_.written && !QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(media_.output).absolutePath())))
            setStatus(QStringLiteral("无法打开接收文件所在文件夹。"));
    });
    play_ = action(QStringLiteral("播放"));
    play_->hide();
    controlsLine->addWidget(play_);
    receiverLayout->addLayout(controlsLine);
    previews_ = new QStackedWidget;
    preview_ = mediaLabel(QStringLiteral("等待接收文件"), "muted");
    preview_->setWordWrap(true);
    preview_->setAlignment(Qt::AlignCenter);
    preview_->setTextFormat(Qt::PlainText);
    preview_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    previews_->addWidget(preview_);
    receiverLayout->addWidget(previews_, 1);
#ifdef PSKLAB_QT_MULTIMEDIA
    mediaPlaybackControls_ = new QWidget;
    auto* positionRow = new QHBoxLayout(mediaPlaybackControls_);
    positionRow->setContentsMargins(0, 0, 0, 0);
    mediaTimeline_ = new QSlider(Qt::Horizontal);
    mediaTimeline_->setObjectName(QStringLiteral("receivedMediaTimeline"));
    mediaTimeline_->setAccessibleName(QStringLiteral("接收文件播放进度"));
    mediaTimeline_->setRange(0, 10000);
    mediaTime_ = mediaLabel({}, "muted");
    positionRow->addWidget(mediaTimeline_, 1);
    positionRow->addWidget(mediaTime_);
    receiverLayout->addWidget(mediaPlaybackControls_);
    mediaPlaybackControls_->hide();
#endif
    details->addWidget(receiver, 1);
    stack->addLayout(details, 1);

    connect(exportButton, &QPushButton::clicked, this, [this] {
        if (media_.frames == 0) { setStatus(QStringLiteral("运行文件传输后可导出测量数据。")); return; }
        const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("导出文件链路测量"),
            QDir(outputRoot_).filePath(QStringLiteral("transfer.json")), QStringLiteral("JSON 文件 (*.json)"),
            nullptr, QFileDialog::DontUseNativeDialog);
        if (!path.isEmpty()) {
            setStatus(writeMediaReport(path, mediaRequest_, media_) ? QStringLiteral("测量已导出  %1").arg(path)
                                                                 : QStringLiteral("导出失败"));
        }
    });

#ifdef PSKLAB_QT_MULTIMEDIA
    connect(play_, &QPushButton::clicked, this, [this] {
        if (!player_) return;
        if (player_->playbackState() == QMediaPlayer::PlayingState) player_->pause();
        else player_->play();
    });
#endif
    return page;
}

#ifdef PSKLAB_QT_MULTIMEDIA
void Window::loadReceivedMedia(bool showVideo)
{
    if (!player_) {
        player_ = new QMediaPlayer(this);
        player_->setObjectName(QStringLiteral("receivedMediaPlayer"));
        auto* audio = new QAudioOutput(player_);
        audio->setVolume(0.55f);
        player_->setAudioOutput(audio);
        auto* screen = new QVideoWidget;
        previews_->addWidget(screen);
        player_->setVideoOutput(screen);
        connect(player_, &QMediaPlayer::errorOccurred, this, [this](auto, const QString& error) {
            diagnostics::failure("file.playback", error, {{"run_id", mediaRequest_.runId}});
            previews_->setCurrentWidget(preview_);
            mediaPlaybackControls_->hide();
            play_->hide();
            preview_->setText(QStringLiteral("系统播放器无法解码\n%1").arg(error));
        });
        connect(player_, &QMediaPlayer::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState state) {
            play_->setText(state == QMediaPlayer::PlayingState ? QStringLiteral("暂停") : QStringLiteral("播放"));
        });
        const auto updatePosition = [this] {
            const auto duration = player_->duration();
            const auto position = player_->position();
            if (!mediaTimeline_->isSliderDown()) {
                const QSignalBlocker blocked(mediaTimeline_);
                mediaTimeline_->setValue(duration > 0 ? qRound(double(position) / duration * mediaTimeline_->maximum()) : 0);
            }
            mediaTimeline_->setEnabled(player_->isSeekable() && duration > 0);
            mediaTime_->setText(QStringLiteral("%1 / %2").arg(playbackTime(position), playbackTime(duration)));
        };
        const auto seek = [this] {
            if (player_->isSeekable())
                player_->setPosition(qRound64(double(mediaTimeline_->value()) / mediaTimeline_->maximum() * player_->duration()));
        };
        connect(player_, &QMediaPlayer::positionChanged, this, updatePosition);
        connect(player_, &QMediaPlayer::durationChanged, this, updatePosition);
        connect(player_, &QMediaPlayer::seekableChanged, this, updatePosition);
        connect(mediaTimeline_, &QSlider::sliderReleased, this, seek);
        connect(mediaTimeline_, &QSlider::valueChanged, this, [this, seek] { if (!mediaTimeline_->isSliderDown()) seek(); });
    }
    previews_->setCurrentWidget(showVideo ? qobject_cast<QWidget*>(player_->videoOutput()) : preview_);
    play_->show();
    mediaPlaybackControls_->show();
    mediaTimeline_->setEnabled(false);
    player_->setSource(QUrl::fromLocalFile(QFileInfo(media_.output).absoluteFilePath()));
    if (showVideo) player_->pause();
}
#endif

void Window::updateFileLink()
{
    // Keep frame coding and the sample clock fixed for the current file.
    // A complete channel revision is picked up at the next frame boundary.
    auto link=mediaRequest_.link;
    packetRadio_->configure(link);
    link.sampleSnrDb=packetSnr_->value();
    link.echoGain=packetEcho_->value();
    if (auto box=mediaRequest_.fileControls; box && mediaWatcher_.isRunning()) {
        const std::lock_guard lock(box->mutex);
        box->settings=link;
        ++box->revision;
        return;
    }
    link.sampleRate=fileRate_->currentData().toDouble();
    link.mode=static_cast<psk::PhysicalLink>(physicalLink_->currentIndex());
    medium_->setText((media_.frames ? QStringLiteral("下次发射  ·  ") : QString{})+describeMedium(link));
    if (media_.frames) return;
    const auto mapping=link.mode==psk::PhysicalLink::adaptiveOfdm
        ? QStringLiteral("36 路自适应 PSK/QAM + 4 路导频")
        : modulation_->currentText()+(link.mode==psk::PhysicalLink::singleCarrier
            ? QStringLiteral(" · RRC 成形") : QStringLiteral(" · 36 路数据 + 4 路导频"));
    airStatus_->setText(QStringLiteral("分帧 + CRC → %1%2 → %3 → 接收判决与校验")
        .arg(fec_->isChecked()?QStringLiteral("Hamming(7,4) → "):QString{},mapping,
             link.mode==psk::PhysicalLink::singleCarrier ? QStringLiteral("每码元 2 点") : QStringLiteral("64 点 IFFT + 16 点前缀")));
}

void Window::showAirProgress(const FileProgress& p)
{
    if (!p.frames) return;
    airSnapshot_=p;
    const QSignalBlocker blocked(frameSample_);
    frameSample_->setRange(0,int(p.lastFrameSamples)-1);
    frameSample_->setPageStep(psk::locateFrameSample(p.lastFrame,p.lastLink.mode,0).length);
    showFrameSample();
    const auto& link=p.lastLink;
    const auto& a=p.air;
    const bool single=link.mode==psk::PhysicalLink::singleCarrier;
    const bool adaptive=link.mode==psk::PhysicalLink::adaptiveOfdm;
    medium_->setText(describeMedium(link));
    const auto unit=adaptive ? QStringLiteral("自适应 OFDM · 编码位")
        : single ? QStringLiteral("单载波 · 数据码元") : QStringLiteral("固定 OFDM · 数据块");
    progress_->setFormat(QStringLiteral("已发射  %1   %2 / %3   ·   %4%").arg(unit)
        .arg(adaptive?p.bits:a.dataIntervals).arg(adaptive?p.plannedWireBits:p.plannedIntervals)
        .arg(p.permille()/10.,0,'f',1));
    if (p.dropped && progress_->styleSheet().isEmpty())
        progress_->setStyleSheet(QStringLiteral("QProgressBar::chunk { background: #895020; border-radius: 5px; }"));
    progress_->setValue(p.permille());
    const QString symbols=single ? QStringLiteral("训练 %1 · 导频 %2 · 保护 %3 T").arg(a.training).arg(a.pilots).arg(a.guards)
        : QStringLiteral("数据块 %1 · 映射码元 %2 · 训练块 %3 · 反馈 %4 bit")
            .arg(a.dataIntervals).arg(a.mappedSymbols).arg(a.training).arg(a.feedbackBits);
    airStatus_->setText(QStringLiteral("物理帧 %1 / %2   ·   %3   ·   空口 %4 ms   ·   接收通过 %5   ·   拒收 %6")
        .arg(p.frames).arg(p.plannedFrames).arg(symbols).arg(p.airSeconds()*1000,0,'f',3)
        .arg(p.frames-p.dropped).arg(p.dropped));
}

void Window::showFrameSample()
{
    const auto& p=airSnapshot_;
    if (!p.lastFrameSamples) {
        frameReadout_->setText(QStringLiteral("等待首个物理帧"));
        return;
    }
    const auto n=frameSample_->value();
    const auto slot=psk::locateFrameSample(p.lastFrame,p.lastLink.mode,n);
    const bool single=p.lastLink.mode==psk::PhysicalLink::singleCarrier;
    using Part=psk::FrameSample::Part;
    QString part;
    switch (slot.part) {
    case Part::guard: part=QStringLiteral("保护间隔"); break;
    case Part::training: part=single ? QStringLiteral("训练码元") : QStringLiteral("训练块"); break;
    case Part::pilot: part=QStringLiteral("跟踪导频"); break;
    case Part::feedback: part=QStringLiteral("反向选阶反馈 · 等效 BPSK"); break;
    case Part::data: part=single ? QStringLiteral("数据码元") : QStringLiteral("数据块"); break;
    }
    part+=QStringLiteral(" #%1  ·  第 %2 / %3 点").arg(slot.index+1).arg(slot.offset+1).arg(slot.length);
    if (slot.cyclicPrefix) part+=QStringLiteral("  ·  循环前缀");
    else if (!single && slot.part==Part::data) part+=QStringLiteral("  ·  36 数据 + 4 导频并行");
    const double seconds=(p.samples-p.lastFrameSamples+n)/p.lastLink.sampleRate;
    frameReadout_->setText(QStringLiteral("第 %1 帧  ·  样点 %2 / %3  ·  空口时刻 %4 ms     %5")
        .arg(p.frames).arg(n+1).arg(p.lastFrameSamples).arg(seconds*1000,0,'f',6).arg(part));
}

void Window::startMedia()
{
    if (mediaWatcher_.isRunning()) return;
    MediaRequest request;
    request.instrument = instrument_;
    request.input = inputFile_->text().trimmed();
    request.output = outputFile_->text().trimmed();
    if (request.input.isEmpty() || request.output.isEmpty()) {
        transferStatus_->setText(QStringLiteral("请选择发送文件与接收文件路径。"));
        return;
    }
    if (QFileInfo::exists(request.output)) {
        const auto confirmed = QFileDialog::getSaveFileName(this, QStringLiteral("确认接收文件路径"), request.output,
            QStringLiteral("所有文件 (*)"), nullptr, QFileDialog::DontUseNativeDialog);
        if (confirmed.isEmpty()) return;
        request.output = confirmed;
        outputFile_->setText(confirmed);
    }
    const auto config = configuration();
    request.codec = static_cast<VideoCodec>(codec_->currentIndex());
    request.videoHeight = videoHeight_->currentData().toInt();
    request.videoFps = videoFps_->currentData().toInt();
    request.videoSeconds = videoSeconds_->value();
    request.link.mode = static_cast<psk::PhysicalLink>(physicalLink_->currentIndex());
    request.link.modulation = config.modulation;
    request.link.backend = config.backend;
    request.link.sampleRate=fileRate_->currentData().toDouble();
    packetRadio_->configure(request.link);
    request.link.sampleSnrDb = packetSnr_->value();
    request.link.echoGain = packetEcho_->value();
    request.link.fec = fec_->isChecked();
    request.fileControls=std::make_shared<FileLinkControls>();
    request.fileControls->settings=request.link;
    m8::Recorder::start(request,m8::options(this));
    mediaRequest_ = request;
    media_ = {};
    airSnapshot_={};
    frameSample_->setRange(0,0);
    showFrameSample();
    cancelMedia_ = false;
    transferButton_->setEnabled(false);
    physicalLink_->setEnabled(false);
    fileRate_->setEnabled(false);
    fec_->setEnabled(false);
    cancelButton_->setEnabled(true);
    play_->hide();
    openReceivedFolder_->hide();
#ifdef Q_OS_WIN
    if (pdfPreview_) pdfPreview_->setFile({});
#endif
    previews_->setCurrentIndex(0);
    preview_->setText(QStringLiteral("等待接收文件"));
#ifdef PSKLAB_QT_MULTIMEDIA
    mediaPlaybackControls_->hide();
    if (player_ != nullptr) {
        player_->stop();
        player_->setSource({});
    }
#endif
    progress_->setStyleSheet({});
    progress_->setValue(0);
    progress_->setFormat(QStringLiteral("等待发射"));
    updateFileLink();
    report_->setRowCount(0);
    transferStatus_->setText(QStringLiteral("正在打开文件…"));
    setStatus(QStringLiteral("正在运行复基带链路"));
    mediaWatcher_.setFuture(QtConcurrent::run([this, request] {
        return transferFile(request, [this,id=request.runId](const FileProgress& p, const QString& phase) {
            QMetaObject::invokeMethod(this, [this,id,p,phase] {
                if (mediaRequest_.runId!=id || transferButton_->isEnabled()) return;
                showAirProgress(p);
                if (!cancelMedia_) transferStatus_->setText(phase);
            }, Qt::QueuedConnection);
        }, [this] { return cancelMedia_.load(); });
    }));
}

void Window::showMedia()
{
    media_ = mediaWatcher_.result();
    transferButton_->setEnabled(true);
    fileRate_->setEnabled(true);
    physicalLink_->setEnabled(true);
    fec_->setEnabled(true);
    cancelButton_->setEnabled(false);
    if (closeWhenIdle_) {
        close();
        return;
    }
    transferStatus_->setText(media_.message);
    setStatus(media_.written ? QStringLiteral("已恢复接收文件  %1").arg(media_.output)
                             : media_.cancelled ? QStringLiteral("文件传输已取消") : QStringLiteral("文件传输未通过校验"));
    showAirProgress(media_);
    if (media_.cancelled && !media_.written) progress_->setFormat(QStringLiteral("已取消 · ")+progress_->format());

    report_->setRowCount(0);
    const auto show = [this](const QString& key, const QString& value) {
        const int row = report_->rowCount();
        report_->insertRow(row);
        report_->setItem(row, 0, new QTableWidgetItem(key));
        auto* item = new QTableWidgetItem(value);
        item->setToolTip(value);
        report_->setItem(row, 1, item);
    };
    const double time = media_.samples / mediaRequest_.link.sampleRate;
    const double kbps = time > 0 && media_.written ? media_.recoveredBytes * 8 / time / 1000 : 0;
    const double effectiveWidth = mediaRequest_.link.sampleRate * 0.625;
    show(QStringLiteral("通过校验 / 已发帧"), QStringLiteral("%1 / %2").arg(media_.frames - media_.dropped).arg(media_.frames));
    show(QStringLiteral("接收拒帧"), QString::number(media_.dropped));
    const auto& a=media_.air;
    const bool single=mediaRequest_.link.mode==psk::PhysicalLink::singleCarrier;
    show(QStringLiteral("传输媒介 · 末帧"),describeMedium(media_.lastLink));
    show(QStringLiteral("物理层 / 采样率"),QStringLiteral("%1  /  %2 MS/s")
        .arg(physicalLink_->itemText(int(mediaRequest_.link.mode))).arg(mediaRequest_.link.sampleRate/1e6));
    show(single?QStringLiteral("数据码元 / 训练码元"):QStringLiteral("数据块 / 训练块"),
        QStringLiteral("%1 / %2").arg(a.dataIntervals).arg(a.training));
    show(QStringLiteral("映射码元 / 导频码元"),QStringLiteral("%1 / %2").arg(a.mappedSymbols).arg(a.pilots));
    if (single) show(QStringLiteral("保护间隔"),QStringLiteral("%1 T").arg(a.guards));
    else {
        show(QStringLiteral("循环前缀样点 / 反向反馈"),QStringLiteral("%1 / %2 bit").arg(a.prefixSamples).arg(a.feedbackBits));
    }
    show(QStringLiteral("累计空口样点"),QString::number(media_.samples));
    show(QStringLiteral("纠错前 BER"), media_.bits ? QStringLiteral("%1  (%2/%3)")
        .arg(static_cast<double>(media_.errors) / media_.bits, 0, 'g', 4).arg(media_.errors).arg(media_.bits) : QStringLiteral("—"));
    show(QStringLiteral("Hamming 修正字数"), QString::number(media_.corrections));
    show(QStringLiteral("恢复负载"), QStringLiteral("%1 / %2 B").arg(media_.recoveredBytes).arg(media_.sourceBytes));
    show(QStringLiteral("仿真空口时间"), QStringLiteral("%1 ms").arg(time * 1000, 0, 'f', 2));
    show(QStringLiteral("仿真净吞吐"), QStringLiteral("%1 kbit/s").arg(kbps, 0, 'f', 2));
    show(QStringLiteral("净频谱效率"), QStringLiteral("%1 bit/s/Hz").arg(kbps * 1000 / effectiveWidth, 0, 'f', 3));
    show(QStringLiteral("链路实际耗时"), QStringLiteral("%1 ms").arg(media_.linkMs, 0, 'f', 2));
    if (media_.gpuBytes != 0) show(QStringLiteral("CUDA 设备缓冲峰值"), QStringLiteral("%1 KiB").arg(media_.gpuBytes / 1024.0, 0, 'f', 1));
    if (media_.encodedFrames > 0) {
        show(QStringLiteral("NVENC 编码"), QStringLiteral("%1 帧 / %2 ms").arg(media_.encodedFrames).arg(media_.encodeMs, 0, 'f', 2));
        show(QStringLiteral("NVDEC 解码"), QStringLiteral("%1 帧 / %2 ms").arg(media_.decodedFrames).arg(media_.decodeMs, 0, 'f', 2));
        const double total = media_.encodeMs + media_.linkMs + media_.decodeMs;
        if (total > 0) show(QStringLiteral("离线全链路帧率"), QStringLiteral("%1 fps").arg(1000 * media_.decodedFrames / total, 0, 'f', 2));
    }
    if (mediaRequest_.link.mode == psk::PhysicalLink::adaptiveOfdm) {
        const QStringList modes{QStringLiteral("BPSK"), QStringLiteral("QPSK"), QStringLiteral("8PSK"),
                                QStringLiteral("16QAM"), QStringLiteral("64QAM"), QStringLiteral("256QAM")};
        for (int i = 0; i < modes.size(); ++i) {
            show(QStringLiteral("%1 子载波累计").arg(modes.at(i)), QString::number(media_.tones[i]));
        }
    }
    if (!media_.written) {
        preview_->setText(QStringLiteral("没有通过完整性校验的接收文件"));
        return;
    }
    show(QStringLiteral("接收 SHA-256"), QString::fromLatin1(media_.sha256));
    openReceivedFolder_->show();
    const auto mime = QMimeDatabase().mimeTypeForFile(media_.output).name();
#ifdef Q_OS_WIN
    if (mime == QStringLiteral("application/pdf")) {
        if (!pdfPreview_) {
            pdfPreview_ = new PdfPreview(previews_);
            previews_->addWidget(pdfPreview_);
        }
        pdfPreview_->setFile(QFileInfo(media_.output).absoluteFilePath());
        previews_->setCurrentWidget(pdfPreview_);
        return;
    }
#endif
    if (mime.startsWith(QStringLiteral("image/"))) {
        QImageReader reader(media_.output);
        const auto dimensions = reader.size();
        if (dimensions.isValid()) reader.setScaledSize(dimensions.scaled(440, 320, Qt::KeepAspectRatio));
        const auto image = reader.read();
        if (!image.isNull()) preview_->setPixmap(QPixmap::fromImage(image));
        else preview_->setText(reader.errorString());
    } else if (mime.startsWith(QStringLiteral("text/"))) {
        QFile decodedText(media_.output);
        if (decodedText.open(QIODevice::ReadOnly)) preview_->setText(QString::fromUtf8(decodedText.read(1500)));
    } else {
        preview_->setText(QFileInfo(media_.output).fileName());
    }
#ifdef PSKLAB_QT_MULTIMEDIA
    if (mime.startsWith(QStringLiteral("audio/")) || mime.startsWith(QStringLiteral("video/")) || media_.decoded) {
        loadReceivedMedia(!mime.startsWith(QStringLiteral("audio/")));
    }
#endif
}

void Window::captureVideo()
{
#ifdef PSKLAB_QT_MULTIMEDIA
    if (mediaWatcher_.isRunning()) {
        setStatus(QStringLiteral("请等待当前文件传输完成。"));
        return;
    }
    const auto device = QMediaDevices::defaultVideoInput();
    if (device.isNull()) {
        setStatus(QStringLiteral("本机未发现可用摄像头。"));
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("摄像头采集"));
    dialog.resize(570, 420);
    auto* layout = new QVBoxLayout(&dialog);
    auto* picture = new QVideoWidget;
    layout->addWidget(picture, 1);
    auto* controls = new QHBoxLayout;
    auto* status = mediaLabel(device.description(), "muted");
    auto* record = action(QStringLiteral("开始录制"));
    auto* use = action(QStringLiteral("作为发送文件"));
    use->setEnabled(false);
    controls->addWidget(status, 1);
    controls->addWidget(record);
    controls->addWidget(use);
    layout->addLayout(controls);

    QCamera camera(device);
    QMediaRecorder recorder;
    QMediaCaptureSession capture;
    capture.setCamera(&camera);
    capture.setVideoOutput(picture);
    capture.setRecorder(&recorder);
    recorder.setMediaFormat(QMediaFormat(QMediaFormat::MPEG4));
    const auto target = QDir(outputRoot_).filePath(QStringLiteral("采集-%1.mp4").arg(
        QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-hhmmss-zzz"))));
    recorder.setOutputLocation(QUrl::fromLocalFile(target));
    connect(record, &QPushButton::clicked, &dialog, [&] {
        use->setEnabled(false);
        if (recorder.recorderState() == QMediaRecorder::RecordingState) recorder.stop();
        else recorder.record();
    });
    connect(use, &QPushButton::clicked, &dialog, &QDialog::accept);
    connect(&recorder, &QMediaRecorder::recorderStateChanged, &dialog, [&](QMediaRecorder::RecorderState state) {
        const bool recording = state == QMediaRecorder::RecordingState;
        record->setText(recording ? QStringLiteral("结束录制") : QStringLiteral("重新录制"));
        use->setEnabled(!recording && recorder.error() == QMediaRecorder::NoError && recorder.duration() > 0);
    });
    connect(&recorder, &QMediaRecorder::durationChanged, &dialog, [&](qint64 milliseconds) {
        status->setText(QStringLiteral("%1 s").arg(milliseconds / 1000.0, 0, 'f', 1));
    });
    connect(&recorder, &QMediaRecorder::errorOccurred, &dialog, [&](auto, const QString& reason) {
        diagnostics::failure("recorder", reason);
        status->setText(reason);
    });
    connect(&camera, &QCamera::errorOccurred, &dialog, [&](auto, const QString& reason) {
        diagnostics::failure("camera", reason);
        status->setText(reason);
    });
    camera.start();
    const int result = dialog.exec();
    const QString actual = recorder.actualLocation().toLocalFile();
    recorder.stop();
    camera.stop();
    if (result == QDialog::Accepted && QFileInfo(actual).isFile()) {
        inputFile_->setText(actual);
        outputFile_->setText(QDir(outputRoot_).filePath(QStringLiteral("接收-%1").arg(QFileInfo(actual).fileName())));
        transferStatus_->setText(QStringLiteral("摄像头片段已录制，可通过选定链路发送。"));
    }
#endif
}
