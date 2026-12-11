#include "microphone_capture_fixture.hpp"
#include "av_container.hpp"

#include <QThread>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace {

// Native periods vary and are independent of camera cadence and of the reader.
constexpr std::array periodsMs{7, 13, 10, 21, 10, 29, 9, 16, 45, 10};

void storeSample(char* target, QAudioFormat::SampleFormat format, double value)
{
    if (format == QAudioFormat::Int16) {
        const auto sample = static_cast<qint16>(value * 32767);
        std::memcpy(target, &sample, sizeof(sample));
    } else if (format == QAudioFormat::Float) {
        const auto sample = static_cast<float>(value);
        std::memcpy(target, &sample, sizeof(sample));
    } else if (format == QAudioFormat::Int32) {
        const auto sample = static_cast<qint32>(value * 2147483647);
        std::memcpy(target, &sample, sizeof(sample));
    } else {
        *target = static_cast<char>(128 + value * 127);
    }
}

} // namespace

MicrophoneDeviceModel::MicrophoneDeviceModel(const QAudioFormat& format, qint64 bufferFrames)
    : format_(format), capacity_(bufferFrames)
{
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
}

void MicrophoneDeviceModel::advance(qint64 throughUs)
{
    const auto rate = format_.sampleRate();
    const auto frameBytes = format_.bytesPerFrame();
    const auto sampleBytes = format_.bytesPerSample();
    for (;;) {
        const auto nextMs = periodEndMs_ + periodsMs[period_ % periodsMs.size()];
        if (nextMs * 1000 > throughUs) return;
        periodEndMs_ = nextMs;
        ++period_;
        const auto end = periodEndMs_ * rate / 1000;
        const auto frames = std::min<qint64>(end - producedFrames_, capacity_ - ring_.size() / frameBytes);
        const auto offset = ring_.size();
        ring_.resize(offset + frames * frameBytes);
        auto* output = ring_.data() + offset;
        for (qint64 i = producedFrames_; i < producedFrames_ + frames; ++i) {
            const auto tone = microphoneFixturePulse(i, rate) ? 0.18 * std::sin(i * 6283.185307179586 / rate) : 0.0;
            for (int channel = 0; channel < format_.channelCount(); ++channel) {
                storeSample(output, format_.sampleFormat(), tone / (channel + 1));
                output += sampleBytes;
            }
        }
        lostFrames_ += end - producedFrames_ - frames;
        producedFrames_ = end;
    }
}

qint64 MicrophoneDeviceModel::bytesAvailable() const
{
    return ring_.size() + QIODevice::bytesAvailable();
}

qint64 MicrophoneDeviceModel::readData(char* output, qint64 size)
{
    const auto count = std::min<qint64>(size, ring_.size());
    std::memcpy(output, ring_.constData(), count);
    ring_.remove(0, count);
    return count;
}

qint64 MicrophoneDeviceModel::producedUs() const
{
    return producedFrames_ * 1000000 / format_.sampleRate();
}

bool microphoneFixturePulse(qint64 frame, int rate)
{
    const auto phase = frame % rate;
    return phase >= rate / 4 && phase < rate * 3 / 8;
}

QAudioFormat microphoneFixtureFormat(int gapMs)
{
    QAudioFormat format;
    format.setSampleRate(playbackSampleRate);
    format.setChannelCount(gapMs == 605 ? 1 : 2);
    format.setSampleFormat(gapMs == 605 ? QAudioFormat::Int16 : QAudioFormat::Float);
    return format;
}

QThread* createMicrophoneFixture(const std::shared_ptr<CaptureFrames>& capture, int gapMs)
{
    return QThread::create([capture, gapMs] {
        const auto format = microphoneFixtureFormat(gapMs);
        const auto capacity = format.sampleRate() * CaptureFrames::audioBufferMs / 1000;
        MicrophoneDeviceModel device(format, capacity);
        AudioCaptureInput input(capture, format, QStringLiteral("synthetic-microphone-device"));
        input.setBuffer(capacity, 0);
        // Begin after both tracks have supplied startup data and before playback prefill.
        constexpr qint64 pauseUs = 550000;
        const auto gapUs = gapMs == 605 ? 605411 : 1093938;
        while (!QThread::currentThread()->isInterruptionRequested() && !capture->sealed()) {
            const auto nowUs = capture->arrivalUs();
            device.advance(nowUs);
            if (device.lostFrames()) {
                input.overrun(device.lostFrames());
                break;
            }
            if ((nowUs < pauseUs || nowUs >= pauseUs + gapUs) && device.bytesAvailable() > 0) {
                input.readyRead(nowUs);
                input.drain(device, nowUs, device.producedUs(), device.producedUs());
            }
            QThread::msleep(3);
        }
        input.finish();
    });
}
