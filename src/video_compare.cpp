#include "video_compare.hpp"
#include "diagnostics.hpp"

#include <QAudioOutput>
#include <QDir>
#include <QHBoxLayout>
#include <QLabel>
#include <QMediaPlayer>
#include <QProcess>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QVideoWidget>

#include <cmath>
#include <algorithm>
#include <utility>

namespace {

constexpr int timelineSteps = 10000;

QString clockText(qint64 milliseconds)
{
    const qint64 seconds = qMax<qint64>(0, milliseconds / 1000);
    return QStringLiteral("%1:%2").arg(seconds / 60, 2, 10, u'0').arg(seconds % 60, 2, 10, u'0');
}

QWidget* makePane(QMediaPlayer* player, const QString& title, QLabel* status)
{
    auto* pane = new QWidget;
    auto* layout = new QVBoxLayout(pane);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* heading = new QLabel(title);
    heading->setObjectName(QStringLiteral("section"));
    layout->addWidget(heading);
    auto* video = new QVideoWidget;
    video->setMinimumSize(280, 180);
    layout->addWidget(video, 1);
    layout->addWidget(status);
    player->setVideoOutput(video);
    return pane;
}

} // namespace

VideoCompare::VideoCompare(QString scratchRoot, QWidget* parent)
    : QDialog(parent), scratchRoot_(std::move(scratchRoot)), original_(new QMediaPlayer(this)),
      recovered_(new QMediaPlayer(this)), indexer_(new QProcess(this)),
      originalStatus_(new QLabel), recoveredStatus_(new QLabel), position_(new QLabel),
      play_(new QPushButton(QStringLiteral("播放"))), timeline_(new QSlider(Qt::Horizontal))
{
    setObjectName(QStringLiteral("videoCompare"));
    setWindowTitle(QStringLiteral("原片与接收片"));
    resize(1240, 530);
    original_->setObjectName(QStringLiteral("comparisonOriginalPlayer"));
    recovered_->setObjectName(QStringLiteral("comparisonReceivedPlayer"));
    play_->setObjectName(QStringLiteral("comparisonPlay"));
    timeline_->setObjectName(QStringLiteral("comparisonTimeline"));
    timeline_->setAccessibleName(QStringLiteral("原片播放位置"));
    timeline_->setRange(0, timelineSteps);
    auto* sound = new QAudioOutput(original_);
    sound->setVolume(0.55f);
    original_->setAudioOutput(sound);

    auto* layout = new QVBoxLayout(this);
    auto* panes = new QHBoxLayout;
    panes->addWidget(makePane(original_, QStringLiteral("原片"), originalStatus_), 1);
    recoveredPane_ = makePane(recovered_, QStringLiteral("仿真接收片"), recoveredStatus_);
    panes->addWidget(recoveredPane_, 1);
    recoveredPane_->hide();
    layout->addLayout(panes, 1);
    auto* controls = new QHBoxLayout;
    controls->addWidget(play_);
    controls->addWidget(timeline_, 1);
    controls->addWidget(position_);
    layout->addLayout(controls);

    connect(play_, &QPushButton::clicked, this, [this] {
        if (original_->playbackState() == QMediaPlayer::PlayingState) original_->pause();
        else original_->play();
    });
    connect(timeline_, &QSlider::sliderReleased, this, &VideoCompare::seek);
    connect(timeline_, &QSlider::valueChanged, this, [this] { if (!timeline_->isSliderDown()) seek(); });
    connect(original_, &QMediaPlayer::positionChanged, this, &VideoCompare::updatePosition);
    connect(original_, &QMediaPlayer::durationChanged, this, [this] {
        originalStatus_->setText(QStringLiteral("原片时长 %1").arg(clockText(original_->duration())));
        updatePosition(original_->position());
    });
    connect(original_, &QMediaPlayer::seekableChanged, this, [this](bool seekable) {
        if (seekable && !segments_.isEmpty() && original_->position() < segments_.first().startUs / 1000)
            original_->setPosition(segments_.first().startUs / 1000);
        updatePosition(original_->position());
    });
    connect(original_, &QMediaPlayer::playbackStateChanged, this, [this](auto state) {
        play_->setText(state == QMediaPlayer::PlayingState ? QStringLiteral("暂停") : QStringLiteral("播放"));
        alignRecovered(original_->position(), true);
    });
    connect(recovered_, &QMediaPlayer::mediaStatusChanged, this, [this](QMediaPlayer::MediaStatus status) {
        // FFmpeg may reset the initial position after emitting durationChanged.
        // Seek once its newly indexed file is loaded, even when the master is paused.
        if (status != QMediaPlayer::LoadedMedia) return;
        QTimer::singleShot(0, this, [this] { alignRecovered(original_->position(), true); });
    });
    connect(original_, &QMediaPlayer::errorOccurred, this, [this](auto, const QString& message) {
        diagnostics::failure("comparison.source", message);
        originalStatus_->setText(QStringLiteral("原片无法播放：%1").arg(message));
    });
    connect(recovered_, &QMediaPlayer::errorOccurred, this, [this](auto, const QString& message) {
        diagnostics::failure("comparison.received", message);
        recoveredStatus_->setText(QStringLiteral("接收片无法播放：%1").arg(message));
    });
    connect(indexer_, &QProcess::finished, this, [this](int status, QProcess::ExitStatus exit) {
        if (status == 0 && exit == QProcess::NormalExit) recovered_->setSource(QUrl::fromLocalFile(indexedPath_));
        else recoveredStatus_->setText(QStringLiteral("接收片索引生成失败：%1")
            .arg(QString::fromUtf8(indexer_->readAllStandardError()).trimmed()));
    });
    connect(indexer_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) recoveredStatus_->setText(indexer_->errorString());
    });
    updatePosition(0);
}

VideoCompare::~VideoCompare()
{
    const QSignalBlocker originalSignals(original_);
    const QSignalBlocker recoveredSignals(recovered_);
    original_->setVideoOutput(nullptr);
    recovered_->setVideoOutput(nullptr);
    original_->setSource({});
    clearIndex();
}

void VideoCompare::hideEvent(QHideEvent* event)
{
    original_->pause();
    recovered_->pause();
    QDialog::hideEvent(event);
}

void VideoCompare::setOriginal(const QString& path)
{
    const auto url = QUrl::fromLocalFile(path);
    if (original_->source() != url) {
        originalStatus_->setText(QStringLiteral("正在打开原片…"));
        original_->setSource(url);
        updatePosition(0);
    }
}

void VideoCompare::clearIndex()
{
    recovered_->setSource({});
    if (indexer_->state() != QProcess::NotRunning) {
        const QSignalBlocker blocked(indexer_);
        indexer_->kill();
        indexer_->waitForFinished(1000);
    }
    scratch_.reset();
    lastAlignment_.invalidate();
}

void VideoCompare::setRecovered(const QString& path, qint64 sourceOffsetMs)
{
    setSegments(path.isEmpty() ? QList<ReceivedSegment>{}
                              : QList<ReceivedSegment>{{path, sourceOffsetMs * 1000}});
}

void VideoCompare::setSegments(const QList<ReceivedSegment>& segments)
{
    segments_ = segments;
    currentSegment_ = -1;
    if (segments_.isEmpty()) {
        clearIndex();
        recoveryPath_.clear();
        recoveryStartMs_ = 0;
        recoveredPane_->hide();
        return;
    }
    recoveredPane_->show();
    const auto first = segments_.first().startUs / 1000;
    if (original_->isSeekable() && original_->position() < first) original_->setPosition(first);
    alignRecovered(original_->position(), true);
}

void VideoCompare::loadSegment(int index)
{
    // Switching the received copy must never seek the original master clock.
    currentSegment_ = index;
    const auto& segment = segments_.at(index);
    const auto& path = segment.path;
    recoveryPath_ = path;
    recoveryStartMs_ = segment.startUs / 1000;
    clearIndex();
    scratch_ = std::make_unique<QTemporaryDir>(QDir(scratchRoot_).filePath(QStringLiteral("comparison-XXXXXX")));
    const auto ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty() || !scratch_->isValid()) {
        recoveredStatus_->setText(QStringLiteral("为接收片建立索引需要 FFmpeg 和可写的结果目录。"));
        return;
    }
    // Transport MKV keeps its verified bytes. Only the temporary player copy receives a seek index.
    indexedPath_ = scratch_->filePath(QStringLiteral("received.mkv"));
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("TEMP"), scratch_->path());
    environment.insert(QStringLiteral("TMP"), scratch_->path());
    indexer_->setProcessEnvironment(environment);
    indexer_->setWorkingDirectory(scratch_->path());
    recoveredStatus_->setText(QStringLiteral("正在为接收片建立播放索引…"));
    indexer_->start(ffmpeg, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-nostdin"),
        QStringLiteral("-i"), path, QStringLiteral("-map"), QStringLiteral("0"), QStringLiteral("-c"),
        QStringLiteral("copy"), indexedPath_}, QIODevice::ReadOnly);
}

void VideoCompare::updatePosition(qint64 position)
{
    const auto duration = original_->duration();
    if (!timeline_->isSliderDown()) {
        const QSignalBlocker blocked(timeline_);
        timeline_->setValue(duration > 0 ? qRound(double(position) * timelineSteps / duration) : 0);
    }
    timeline_->setEnabled(original_->isSeekable() && duration > 0);
    play_->setEnabled(!original_->source().isEmpty() && original_->error() == QMediaPlayer::NoError);
    position_->setText(QStringLiteral("%1 / %2").arg(clockText(position), clockText(duration)));
    alignRecovered(position, false);
}

void VideoCompare::seek()
{
    const qint64 position = qRound64(double(timeline_->value()) * original_->duration() / timelineSteps);
    original_->setPosition(position);
    alignRecovered(position, true);
}

void VideoCompare::alignRecovered(qint64 position, bool force)
{
    if (segments_.isEmpty()) return;
    // Sorted session offsets are independent of the different segment frame rates.
    const auto next = std::upper_bound(segments_.cbegin(), segments_.cend(), position,
        [](qint64 ms, const ReceivedSegment& part) { return ms < part.startUs / 1000; });
    const int index = std::max(0, int(next - segments_.cbegin()) - 1);
    if (index != currentSegment_) {
        loadSegment(index);
        return;
    }
    const qint64 duration = recovered_->duration();
    if (duration <= 0 || !recovered_->isSeekable() || recovered_->mediaStatus() == QMediaPlayer::LoadingMedia) return;
    if (position < recoveryStartMs_) {
        if (recovered_->playbackState() == QMediaPlayer::PlayingState) recovered_->pause();
        if (recovered_->position() > 0) recovered_->setPosition(0);
        recoveredStatus_->setText(QStringLiteral("接收片段从原片 %1 开始").arg(clockText(recoveryStartMs_)));
        return;
    }
    position -= recoveryStartMs_;
    if (position >= duration) {
        if (recovered_->playbackState() == QMediaPlayer::PlayingState) recovered_->pause();
        recoveredStatus_->setText(QStringLiteral("接收片已结束（%1）").arg(clockText(duration)));
        return;
    }
    recoveredStatus_->setText(QStringLiteral("接收片 %1 / %2 · 本段时长 %3")
        .arg(index + 1).arg(segments_.size()).arg(clockText(duration)));
    if (original_->playbackState() != QMediaPlayer::PlayingState
        && recovered_->playbackState() != QMediaPlayer::PausedState) recovered_->pause();
    if (force || (qAbs(recovered_->position() - position) > 160
        && (!lastAlignment_.isValid() || lastAlignment_.hasExpired(900)))) {
        recovered_->setPosition(position);
        lastAlignment_.start();
    }
    if (original_->playbackState() == QMediaPlayer::PlayingState) {
        if (recovered_->playbackState() != QMediaPlayer::PlayingState) recovered_->play();
    }
}
