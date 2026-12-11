#include "audio_capture.hpp"

#include <algorithm>
#include <cmath>

namespace {

QString sampleFormatName(QAudioFormat::SampleFormat format)
{
    switch (format) {
    case QAudioFormat::UInt8: return QStringLiteral("uint8");
    case QAudioFormat::Int16: return QStringLiteral("int16");
    case QAudioFormat::Int32: return QStringLiteral("int32");
    case QAudioFormat::Float: return QStringLiteral("float32");
    default: return QStringLiteral("unknown");
    }
}

} // namespace

AudioCaptureInput::AudioCaptureInput(std::shared_ptr<CaptureFrames> capture, const QAudioFormat& format, QString source)
    : capture_(std::move(capture)), format_(format)
{
    stats_.source = std::move(source);
    stats_.format = sampleFormatName(format.sampleFormat());
    stats_.requestedBufferFrames = static_cast<qint64>(format.sampleRate()) * CaptureFrames::audioBufferMs / 1000;
    capture_->recordAudioInput(stats_);
}

void AudioCaptureInput::setBuffer(qint64 actualFrames, qint64 periodFrames)
{
    stats_.bufferFrames = actualFrames;
    stats_.nativePeriodFrames = periodFrames;
    capture_->recordAudioInput(stats_);
}

void AudioCaptureInput::readyRead(qint64 nowUs)
{
    stats_.readyRead.observe(nowUs);
}

void AudioCaptureInput::drain(QIODevice& device, qint64 readUs, qint64 sourceProcessedUs, qint64 sampleEndUs)
{
    const auto frameBytes = format_.bytesPerFrame();
    if (!format_.isValid() || frameBytes <= 0) {
        sourceError(0, QStringLiteral("input_format"), QStringLiteral("无法读取麦克风 PCM 格式。"));
        return;
    }
    stats_.sourceProcessedUs = sourceProcessedUs;
    const auto available = device.bytesAvailable();
    if (available <= 0) {
        capture_->recordAudioInput(stats_);
        return;
    }
    stats_.peakAvailableFrames = std::max(stats_.peakAvailableFrames, available / frameBytes);
    auto input = std::move(partial_);
    const auto prefix = input.size();
    input.resize(prefix + available);
    qint64 bytes = 0;
    while (bytes < available) {
        const auto n = device.read(input.data() + prefix + bytes, available - bytes);
        if (n < 0) {
            stats_.bytesRead += bytes;
            sourceError(0, QStringLiteral("source_read"), QStringLiteral("读取麦克风输入缓冲失败。"));
            return;
        }
        if (!n) break;
        bytes += n;
    }
    stats_.bytesRead += bytes;
    input.resize(prefix + bytes);
    const auto complete = input.size() - input.size() % frameBytes;
    partial_ = input.sliced(complete);
    stats_.partialFrameBytes = partial_.size();
    const auto frames = complete / frameBytes;
    if (!frames) {
        capture_->recordAudioInput(stats_);
        return;
    }
    stats_.reads.observe(readUs);
    stats_.framesRead += frames;
    stats_.maxReadFrames = std::max(stats_.maxReadFrames, frames);
    capture_->recordAudioInput(stats_);
    input.truncate(complete);
    if (format_.sampleFormat() != QAudioFormat::Int16) {
        const auto bytesPerSample = format_.bytesPerSample();
        const auto samples = complete / bytesPerSample;
        QByteArray converted(samples * 2, Qt::Uninitialized);
        auto* output = reinterpret_cast<qint16*>(converted.data());
        for (qsizetype i = 0; i < samples; ++i) {
            const auto value = format_.normalizedSampleValue(input.constData() + i * bytesPerSample);
            if (!std::isfinite(value)) {
                sourceError(0, QStringLiteral("invalid_pcm"), QStringLiteral("麦克风提供了无效 PCM 采样。"));
                return;
            }
            output[i] = static_cast<qint16>(std::clamp(value, -1.0f, 1.0f) * 32767);
        }
        input = std::move(converted);
    }
    // Timestamp the snapshot before reading or converting it. If it was only partly read,
    // the final sample in this block predates the last sample in that snapshot.
    const auto unreadUs = (available - bytes) / frameBytes * 1000000 / format_.sampleRate();
    const auto endUs = sampleEndUs >= 0 ? sampleEndUs : std::max<qint64>(0, readUs - unreadUs);
    capture_->submitAudio(std::move(input), format_.sampleRate(), format_.channelCount(), endUs);
}

void AudioCaptureInput::overrun(qint64 lostFrames)
{
    ++stats_.overrunEvents;
    if (lostFrames < 0) stats_.knownLostFrames = -1;
    else if (stats_.knownLostFrames >= 0) stats_.knownLostFrames += lostFrames;
    capture_->recordAudioInput(stats_);
    capture_->failAudio(QStringLiteral("source_ring_overrun"), QStringLiteral("麦克风输入环形缓冲溢出，采样连续性受损。"));
}

void AudioCaptureInput::sourceError(int code, QString reason, QString message)
{
    stats_.sourceError = code;
    capture_->recordAudioInput(stats_);
    capture_->failAudio(std::move(reason), std::move(message));
}

void AudioCaptureInput::finish()
{
    if (!partial_.isEmpty())
        sourceError(0, QStringLiteral("partial_pcm_frame"), QStringLiteral("麦克风输入在一个 PCM 采样帧中途结束。"));
    else
        capture_->recordAudioInput(stats_);
}
