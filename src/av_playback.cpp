#include "av_playback.hpp"

#include "av_container.hpp"
#include "live_page.hpp"
#include <QUrl>

#ifdef PSKLAB_QT_MULTIMEDIA
#include <QAudioSink>
#include <QMediaDevices>
#endif

#include <algorithm>
#include <cmath>

namespace {

constexpr qint64 framesPerMs = playbackSampleRate / 1000;
constexpr qint64 fileSinkBufferFrames = 160 * framesPerMs;

int playbackPrefillMs(const StreamRequest& request, bool deviceClockCapture)
{
    if (deviceClockCapture) return 650;
    // Leave room for HTTP delivery gaps while bounding the high-rate texture queue.
    if (request.usesHttpLiveInput()) return request.media.videoFps > 60 ? 600 : 1000;
    // UDP probing can release ~500 ms of audio before the paced video catches up.
    // Start past that initial burst. Keep room in the 120-frame queue for jitter.
    if (request.liveInput && QUrl(request.media.input).scheme() == QStringLiteral("udp"))
        return request.media.videoFps > 60 ? 600 : 750;
    if (request.media.videoFps > 60) return 250;
    return !request.liveInput && !request.capture ? 400 : 200;
}

} // namespace

void PlaybackStarvation::empty(qint64 atUs)
{
    if (emptySinceUs < 0) emptySinceUs = atUs;
}

void PlaybackStarvation::refilled(qint64 atUs)
{
    // Startup and the final drain are expected. A refill after an empty
    // playing sink is the evidence that the empty interval interrupted playback.
    if (emptySinceUs < 0) return;
    ++episodes;
    longestUs = std::max(longestUs, atUs - emptySinceUs);
    emptySinceUs = -1;
}

AvPlayback::AvPlayback(const StreamRequest& request)
    : headless_(request.headlessAudio), carrierTrial_(request.carrierTrial),
      muteCaptureTrial_(request.carrierTrial && !request.liveInput),
      requestedOutput_(request.outputDeviceName), testOutputRestart_(request.testOutputRestart), controls_(request.controls),
      deviceClockCapture_(request.capture && request.capture->usesDeviceClock()),
      filePlayback_(!request.liveInput && !request.capture),
      prefillMs_(playbackPrefillMs(request, deviceClockCapture_)),
      framePeriodMs_((1000 + std::max(1, request.media.videoFps) - 1) / std::max(1, request.media.videoFps)),
      // Keep enough of the recovered HTTP prefill in the sink itself. A busy
      // render thread can miss more than one 160 ms refill interval.
      sinkBufferFrames_(deviceClockCapture_ ? 500 * framesPerMs :
                        request.usesHttpLiveInput() ? 650 * framesPerMs : fileSinkBufferFrames)
{
    wall_.start();
    if (controls_) controls_->consumedVideo.store(0, std::memory_order_relaxed);
    if (request.avTiming) {
        timing_.setFileName(request.media.output + QStringLiteral(".av-timing.csv"));
        const auto header = request.nativePreview
            ? "video_pts_ms,submit_elapsed_us,audio_clock_us,abs_skew_us,marker_lightness\n"
            : "video_pts_ms,paint_elapsed_us,audio_clock_us,abs_skew_us,marker_lightness\n";
        if (!timing_.open(QIODevice::WriteOnly) || timing_.write(header) < 0)
            error_ = QStringLiteral("无法写入音画时序记录。");
    }
}

AvPlayback::~AvPlayback() = default;

void AvPlayback::selectOutput(const QString& name)
{
    requestedOutput_ = name;
#ifdef PSKLAB_QT_MULTIMEDIA
    const auto target = name.isEmpty() ? QMediaDevices::defaultAudioOutput().description() : name;
    changeOutput_ = sink_ && target != currentOutput_;
#endif
}

bool AvPlayback::prepareOutput()
{
    if (failed()) return false;
    if (!headless_) {
#ifdef PSKLAB_QT_MULTIMEDIA
        if (device_) return true;
        QAudioFormat format;
        format.setSampleRate(playbackSampleRate);
        format.setChannelCount(playbackChannels);
        format.setSampleFormat(QAudioFormat::Int16);
        QAudioDevice output;
        if (requestedOutput_.isEmpty()) output = QMediaDevices::defaultAudioOutput();
        else {
            for (const auto& candidate : QMediaDevices::audioOutputs()) {
                if (candidate.description() == requestedOutput_) { output = candidate; break; }
            }
        }
        if (output.isNull() || !output.isFormatSupported(format)) {
            error_ = QStringLiteral("选用的音频输出不可用，或不支持 48 kHz 双声道 PCM。");
            return false;
        }
        currentOutput_ = output.description();
        sink_ = std::make_unique<QAudioSink>(output, format);
        // Use the actual device clock without feeding a live microphone back
        // to the room. Never change the system or another session's volume.
        if (muteCaptureTrial_) sink_->setVolume(0.0f);
        sink_->setBufferFrameCount(sinkBufferFrames_);
        QObject::connect(sink_.get(), &QAudioSink::stateChanged, sink_.get(), [this](QtAudio::State state) {
            if (state == QtAudio::ActiveState) {
                starvation_.refilled(elapsedUs());
                sinkWasActive_ = true;
            } else if (state == QtAudio::IdleState && sinkWasActive_) {
                starvation_.empty(elapsedUs());
                sinkWasActive_ = false;
            }
        });
        device_ = sink_->start();
        if (!device_ || sink_->error() != QtAudio::NoError) {
            error_ = QStringLiteral("启动音频输出失败。");
            return false;
        }
        if (sink_->bufferFrameCount() > 0) sinkBufferFrames_ = sink_->bufferFrameCount();
#else
        error_ = QStringLiteral("此构建未启用 Qt Multimedia 音频输出。");
        return false;
#endif
    }
    return true;
}

bool AvPlayback::start(qint64 originMs)
{
    originMs_ = originMs;
    if (!prepareOutput()) return false;
    headlessAnchorUs_ = startUs_ = elapsedUs();
    return true;
}

qint64 AvPlayback::processedFrames() const
{
    if (headless_) {
        return std::min(writtenFrames_, headlessAnchorFrames_
            + (elapsedUs() - headlessAnchorUs_) * playbackSampleRate / 1000000);
    }
#ifdef PSKLAB_QT_MULTIMEDIA
    if (sink_ && sink_->error() == QtAudio::NoError) {
        const auto reported = sinkOriginFrames_ + (sink_->processedUSecs() * playbackSampleRate + 500000) / 1000000;
        const auto submitted = writtenFrames_ - resubmitBytes_ / playbackFrameBytes;
        processedHighWater_ = std::max(processedHighWater_, std::min<qint64>(submitted, reported));
    }
    return processedHighWater_;
#endif
    return 0;
}

qint64 AvPlayback::availableFrames() const
{
    const auto room = std::max<qint64>(0, sinkBufferFrames_ - (writtenFrames_ - processedFrames()));
    if (headless_) return room;
#ifdef PSKLAB_QT_MULTIMEDIA
    if (sink_) return std::min(room, static_cast<qint64>(sink_->bytesFree() / playbackFrameBytes));
#endif
    return 0;
}

qint64 AvPlayback::write(QByteArrayView data)
{
    qint64 bytes = data.size();
    if (headless_) {
        const auto now = elapsedUs();
        const auto emptyAt = headlessAnchorUs_ + (writtenFrames_ - headlessAnchorFrames_) * 1000000 / playbackSampleRate;
        if (now >= emptyAt) {
            if (writtenFrames_ && now > emptyAt) {
                starvation_.empty(emptyAt);
                starvation_.refilled(now);
            }
            headlessAnchorUs_ = now;
            headlessAnchorFrames_ = writtenFrames_;
        }
    }
#ifdef PSKLAB_QT_MULTIMEDIA
    else {
        bytes = device_->write(data.data(), data.size());
        if (bytes > 0) {
            // Only retain unconfirmed audio in RAM, at most the sink reserve.
            // Nothing here is logged or written to the experiment archive.
            const auto keep = (writtenFrames_ - processedFrames()) * playbackFrameBytes;
            pendingAudio_.remove(0, std::max<qsizetype>(0, pendingAudio_.size() - keep));
            pendingAudio_.append(data.data(), bytes);
        }
        if (bytes < 0 && sink_->error() != QtAudio::NoError) return 0;
    }
#endif
    if (bytes < 0 || bytes % playbackFrameBytes) {
        error_ = QStringLiteral("音频输出写入失败。");
        return 0;
    }
    const auto frames = bytes / playbackFrameBytes;
    writtenFrames_ += frames;
    return frames;
}

void AvPlayback::fillAudio(PlaybackBuffer& buffer, qint64 lastVideoMs, bool endOfStream)
{
    static const QByteArray silence(fileSinkBufferFrames * playbackFrameBytes, '\0');
    qint64 room = availableFrames();
    while (room > 0) {
        if (offset_ == packet_.pcm.size()) {
            packet_ = buffer.takeAudio();
            offset_ = 0;
            packetSample_ = (packet_.ptsMs - originMs_) * framesPerMs;
            // Matroska timestamps are rounded to milliseconds. Keep contiguous PCM within that rounding.
            if (std::abs(packetSample_ - writtenFrames_) <= framesPerMs) packetSample_ = writtenFrames_;
            if (!packet_.pcm.isEmpty() && packetSample_ < writtenFrames_) {
                const auto overlap = std::min(packet_.pcm.size() / playbackFrameBytes, writtenFrames_ - packetSample_);
                offset_ = overlap * playbackFrameBytes;
                droppedFrames_ += overlap;
                if (offset_ == packet_.pcm.size()) continue;
            }
        }
        const auto gap = packet_.pcm.isEmpty()
            ? (lastVideoMs - originMs_ - (endOfStream ? -1 : 220)) * framesPerMs - writtenFrames_
            : packetSample_ - writtenFrames_;
        if (gap > 0) {
            if (deviceClockCapture_) {
                // Device tracks share a capture window. Wait for incoming PCM or report a real gap.
                if (!packet_.pcm.isEmpty()) error_ = QStringLiteral("摄像头恢复音轨存在采样时间缺口。");
                break;
            }
            const auto frames = write(QByteArrayView(silence).first(std::min({room, gap, fileSinkBufferFrames}) * playbackFrameBytes));
            if (frames == 0) break;
            room -= frames;
            silenceFrames_ += frames;
            continue;
        }
        if (packet_.pcm.isEmpty()) break;
        const auto bytes = QByteArrayView(packet_.pcm).sliced(offset_, std::min(room * playbackFrameBytes, packet_.pcm.size() - offset_));
        const auto frames = write(bytes);
        if (frames == 0) break;
        pcmHash_.addData(bytes.first(frames * playbackFrameBytes));
        if (carrierTrial_) {
            for (qint64 i=0; i<frames; ++i) {
                const auto* p=bytes.data()+i*playbackFrameBytes;
                if (p[0] || p[1] || p[2] || p[3]) ++signalFrames_;
            }
        }
        offset_ += frames * playbackFrameBytes;
        realFrames_ += frames;
        room -= frames;
    }
}

#ifdef PSKLAB_QT_MULTIMEDIA
bool AvPlayback::serviceOutput()
{
    if (headless_) return true;
    const auto now = elapsedUs();
    const bool simulateLoss = testOutputRestart_ && processedFrames() >= 2 * playbackSampleRate;
    if (sink_ && (sink_->error() != QtAudio::NoError || simulateLoss || changeOutput_)) {
        changeOutput_ = false;
        testOutputRestart_ = false;
        // An invalidated endpoint can reset processedUSecs() to zero. Keep
        // video on the last confirmed clock and restore only outstanding PCM.
        sinkOriginFrames_ = processedHighWater_;
        resubmitBytes_ = (writtenFrames_ - sinkOriginFrames_) * playbackFrameBytes;
        if (resubmitBytes_ > pendingAudio_.size()) {
            error_ = QStringLiteral("重开音频设备时未确认的 PCM 超过保留范围。");
            return false;
        }
        device_ = nullptr;
        sinkWasActive_ = false;
        sink_.reset();
        starvation_.empty(now);
        if (retrySinceUs_ < 0) retrySinceUs_ = now;
    }
    if (retrySinceUs_ >= 0 && now - retrySinceUs_ > 2000000) {
        error_ = QStringLiteral("音频输出失效，2 秒内未能恢复播放。");
        return false;
    }
    if (!sink_) {
        if (now < nextRetryUs_) return false;
        nextRetryUs_ = now + 100000;
        if (!prepareOutput()) {
            device_ = nullptr;
            sink_.reset();
            error_.clear();
            return false;
        }
        ++outputRestarts_;
    }
    if (resubmitBytes_) {
        const auto size = std::min<qsizetype>(resubmitBytes_, sink_->bytesFree() / playbackFrameBytes * playbackFrameBytes);
        if (size <= 0) return true; // The replacement sink may already be playing.
        const auto n = device_->write(pendingAudio_.constData() + pendingAudio_.size() - resubmitBytes_, size);
        if (n < 0 || n % playbackFrameBytes) {
            error_ = QStringLiteral("音频设备重开后补交 PCM 失败。");
            return false;
        }
        resubmitBytes_ -= n;
        resubmittedFrames_ += n / playbackFrameBytes;
    }
    if (!resubmitBytes_) retrySinceUs_ = -1;
    return true;
}
#endif

bool AvPlayback::poll(PlaybackBuffer& buffer, StreamDisplay& display, bool endOfStream)
{
    const auto queued = buffer.queueState();
    queuePeakSamples_ = queued.audioPeakSamples;
    queueDroppedSamples_ = queued.audioDroppedSamples;
    firstQueueOverflowPtsMs_ = queued.firstAudioOverflowPtsMs;
    if (failed()) return true;
    if (queueDroppedSamples_) {
        error_ = QStringLiteral("接收 PCM 队列溢出。");
        return true;
    }
    if (startUs_ < 0) {
        if (!queued.hasVideo && !queued.hasAudio) return endOfStream;
        const auto audioSpan = deviceClockCapture_ ? queued.audioSampleFrames / framesPerMs
            : queued.hasAudio ? queued.audioEndMs - queued.firstAudioMs : 0;
        const auto videoSpan = queued.hasVideo ? queued.lastVideoMs - queued.firstVideoMs + framePeriodMs_ : 0;
        // A file mux can deliver ~380 ms of Opus before its first video frame.
        // Require both tracks to cover the reserve. EOF still drains short clips.
        if (!endOfStream && (!queued.hasVideo || audioSpan < prefillMs_
            || ((deviceClockCapture_ || filePlayback_) && videoSpan < prefillMs_))) return false;
        const auto origin = !queued.hasAudio ? queued.firstVideoMs : !queued.hasVideo ? queued.firstAudioMs
            : std::min(queued.firstVideoMs, queued.firstAudioMs);
        if (!start(origin)) return true;
        startupReserveSamples_ = queued.audioSampleFrames;
        startupVideoMs_ = videoSpan;
    }
#ifdef PSKLAB_QT_MULTIMEDIA
    if (!serviceOutput()) return failed();
#endif
    const auto nowUs = elapsedUs();
    if (lastRefillUs_ >= 0) maxRefillIntervalUs_ = std::max(maxRefillIntervalUs_, nowUs - lastRefillUs_);
    lastRefillUs_ = nowUs;
    if (writtenFrames_ > 0 && !endOfStream) {
        const auto reserve = std::max<qint64>(0, sinkBufferFrames_ - availableFrames());
        minimumRefillReserveSamples_ = minimumRefillReserveSamples_ < 0 ? reserve
            : std::min(minimumRefillReserveSamples_, reserve);
    }
#ifdef PSKLAB_QT_MULTIMEDIA
    if (!resubmitBytes_)
#endif
        fillAudio(buffer, queued.lastVideoMs, endOfStream);

    for (int count = 0; count < 10 && display.canSubmit(); ++count) {
        auto frame = buffer.take(originMs_ + processedFrames() / framesPerMs);
        if (!frame.hasVideo()) break;
        const auto marker = timing_.isOpen() ? StreamDisplay::markerLightness(frame) : 0;
        const auto pts = frame.ptsMs;
        if (controls_) controls_->consumedVideo.store(frame.videoIndex + 1, std::memory_order_relaxed);
        if (!display.submit(std::move(frame))) continue;
        const auto audioUs = originMs_ * 1000 + processedFrames() * 1000000 / playbackSampleRate;
        const auto absoluteUs = std::abs(audioUs - pts * 1000);
        maxSkewMs_ = std::max(maxSkewMs_, absoluteUs / 1000.0);
        ++syncSamples_;
        ++skew_[static_cast<std::size_t>(std::min<qint64>((absoluteUs + 999) / 1000, skew_.size() - 1))];
        if (timing_.isOpen()) {
            const QByteArray row = QByteArray::number(pts) + ',' + QByteArray::number(elapsedUs()) + ','
                + QByteArray::number(audioUs) + ',' + QByteArray::number(absoluteUs) + ',' + QByteArray::number(marker) + '\n';
            if (timing_.write(row) != row.size()) error_ = QStringLiteral("音画时序记录写入失败。");
        }
    }
    if (!endOfStream) return failed();
    if (finishUs_ < 0) finishUs_ = elapsedUs();
    if (offset_ == packet_.pcm.size() && processedFrames() >= writtenFrames_) {
        if (buffer.empty()) return true;
        if (deviceClockCapture_ && !buffer.queueState().hasAudio && queued.lastVideoMs > originMs_ + writtenFrames_ / framesPerMs) {
            error_ = QStringLiteral("摄像头尾部画面超出实际恢复的 PCM 时间。");
            return true;
        }
    }
    if (elapsedUs() - finishUs_ > 5000000) {
        error_ = QStringLiteral("接收端播放队列未在 5 秒内排空。");
        return true;
    }
    return failed();
}

void AvPlayback::record(StreamAudioResult& result) const
{
    result.sink = headless_ ? QStringLiteral("paced-null") : QStringLiteral("qt-audio-output");
    result.outputDevice = currentOutput_;
    result.outputRestarts = outputRestarts_;
    result.resubmittedSamples = resubmittedFrames_;
    result.error = error_;
    result.playedSamples = realFrames_;
    result.silenceSamples = silenceFrames_;
    result.droppedSamples = droppedFrames_ + queueDroppedSamples_;
    result.underruns = starvation_.episodes;
    result.processedSamples = processedFrames();
    result.sinkBufferFrames = sinkBufferFrames_;
    result.startupReserveSamples = startupReserveSamples_;
    result.startupVideoMs = startupVideoMs_;
    result.queuePeakSamples = queuePeakSamples_;
    result.firstQueueOverflowPtsMs = firstQueueOverflowPtsMs_;
    result.minimumRefillReserveSamples = std::max<qint64>(0, minimumRefillReserveSamples_);
    result.maxRefillIntervalMs = maxRefillIntervalUs_ / 1000.0;
    result.maxUnderrunMs = starvation_.longestUs / 1000.0;
    result.syncSamples = syncSamples_;
    result.syncMaxMs = maxSkewMs_;
    result.firstAtSinkMs = startUs_ >= 0 ? startUs_ / 1000.0 : 0;
    if (realFrames_) result.playedSha256 = pcmHash_.result().toHex();
    int cumulative = 0;
    for (std::size_t ms = 0; syncSamples_ > 0 && ms < skew_.size(); ++ms) {
        cumulative += skew_[ms];
        if (cumulative >= (95LL * syncSamples_ + 99) / 100) {
            result.syncP95Ms = static_cast<double>(ms);
            break;
        }
    }
}
