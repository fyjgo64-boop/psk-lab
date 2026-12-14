#include "microphone_capture_fixture.hpp"

#include <QBuffer>
#include <QDebug>

#include <algorithm>

namespace {

struct CaptureRun {
    CaptureStats stats;
    QByteArray pcm;
};

CaptureRun replayAudio(const QAudioFormat& format, qint64 gapUs, int bufferMs = CaptureFrames::audioBufferMs)
{
    constexpr qint64 windowStartUs = 160000;
    constexpr qint64 windowUs = 2000000;
    constexpr qint64 pauseUs = 260000;
    constexpr qint64 endUs = windowStartUs + windowUs + 60000;
    auto capture = std::make_shared<CaptureFrames>(30, true, windowUs);
    capture->startDevices();
    const auto capacity = format.sampleRate() * bufferMs / 1000;
    MicrophoneDeviceModel device(format, capacity);
    AudioCaptureInput input(capture, format, QStringLiteral("synthetic-microphone-device"));
    input.setBuffer(capacity, 0);
    QByteArray pcm;
    const auto takePcm = [&] {
        for (auto sample = capture->take(true); !sample.pcm.isEmpty() || !sample.image.isNull(); sample = capture->take(true))
            pcm += sample.pcm;
    };
    const QImage picture(2, 2, QImage::Format_ARGB32);
    for (qint64 nowUs = 0; nowUs <= endUs; nowUs += 1000) {
        device.advance(nowUs);
        if (gapUs && nowUs >= pauseUs && nowUs < pauseUs + gapUs) continue;
        if (device.lostFrames()) {
            input.overrun(device.lostFrames());
            break;
        }
        if (device.bytesAvailable() > 0) {
            input.readyRead(nowUs);
            input.drain(device, nowUs, device.producedUs(), device.producedUs());
        }
        if (nowUs == 0 || nowUs == 40000 || nowUs == 80000 || nowUs == windowStartUs)
            capture->submit(picture, nowUs, nowUs);
        // Also stall the FIFO consumer while letting the audio input catch up.
        if (!gapUs || nowUs < pauseUs || nowUs >= pauseUs + 1200000) takePcm();
    }
    input.finish();
    capture->seal();
    takePcm();
    capture->close();
    return {capture->stats(), pcm};
}

bool checkPartialFrameAndFifo()
{
    QAudioFormat format = microphoneFixtureFormat(1094);
    format.setSampleFormat(QAudioFormat::Int16);
    auto capture = std::make_shared<CaptureFrames>(30);
    AudioCaptureInput input(capture, format, QStringLiteral("test"));
    const auto read = [&](QByteArray bytes) {
        QBuffer device(&bytes);
        device.open(QIODevice::ReadOnly);
        input.drain(device, 0, 0);
    };
    read(QByteArrayLiteral("abc"));
    if (capture->stats().audioInput.partialFrameBytes != 3 || !capture->take(true).pcm.isEmpty()) return false;
    read(QByteArrayLiteral("defgh"));
    if (capture->take(true).pcm != QByteArrayLiteral("abcdefgh") || capture->stats().audioInput.framesRead != 2) return false;
    read(QByteArrayLiteral("i"));
    input.finish();
    if (capture->stats().audioFailure != QStringLiteral("partial_pcm_frame")) return false;

    CaptureFrames fifo(30);
    constexpr auto cap = 48000 * CaptureFrames::audioBufferMs / 1000;
    fifo.submitAudio(QByteArray(cap * 2, 'a'), 48000, 1);
    fifo.submitAudio(QByteArray(2, 'b'), 48000, 1);
    const auto stats = fifo.stats();
    if (stats.audioSamples != cap || stats.audioQueuePeakSamples != cap || stats.audioQueueRejectedSamples != 1
        || stats.audioFailure != QStringLiteral("capture_fifo_overrun") || stats.audioInput.overrunEvents != 0) return false;
    fifo.close();
    return fifo.stats().audioDiscardedAtClose == cap;
}

bool checkLateCamera(qint64 gapUs)
{
    constexpr qint64 startUs = 160000;
    constexpr int pictures = 60;
    constexpr int gapAt = 6;
    CaptureFrames capture(30, true, 2000000);
    capture.startDevices();
    const QImage picture(2, 2, QImage::Format_ARGB32);
    for (qint64 us : {0, 40000, 80000}) capture.submit(picture, us, us);
    capture.submitAudio(QByteArray(5760 * 2, 'a'), 48000, 1, 120000);
    int painted = 0;
    const auto takeVideo = [&] {
        for (auto frame = capture.take(false); !frame.image.isNull(); frame = capture.take(false)) {
            if (frame.ptsMs != (painted * 1000000LL / 30 + 500) / 1000) return false;
            ++painted;
        }
        return true;
    };
    const auto resumeUs = startUs + (gapAt - 1) * 1000000LL / 30 + gapUs;
    for (int i = 0; i <= pictures; ++i) {
        const auto relativeUs = i * 1000000LL / 30;
        const auto deviceUs = startUs + relativeUs;
        const auto arrivalUs = i < gapAt ? deviceUs : std::max(deviceUs, resumeUs);
        capture.submit(picture, deviceUs, arrivalUs);
        if (arrivalUs != resumeUs && !takeVideo()) return false;
    }
    const auto stats = capture.stats();
    return painted == pictures && stats.arrivalVideoTime.maxStepUs == gapUs && stats.mappedVideoPts.count == pictures
        && stats.videoLongGaps == 0 && stats.videoTimestampFallbacks == 0 && stats.videoBoundaryFrames == 1
        && stats.videoQueuePeak >= gapUs * 30 / 1000000 && stats.overwritten == 0 && stats.rateLimited == 0;
}

} // namespace

int checkMicrophoneCapture()
{
    for (const auto gapUs : {605411LL, 1093938LL}) {
        const auto format = microphoneFixtureFormat(gapUs < 1000000 ? 605 : 1094);
        const auto legacy = replayAudio(format, gapUs, 250).stats;
        if (legacy.audioFailure != QStringLiteral("source_ring_overrun") || !legacy.audioInput.overrunEvents
            || legacy.audioInput.knownLostFrames < (gapUs - 300000) * format.sampleRate() / 1000000
            || !checkLateCamera(gapUs)) {
            qCritical() << "Legacy input overrun or delayed camera timestamp reproduction failed" << gapUs;
            return 1;
        }
        qInfo() << "250 ms input ring, service gap" << gapUs << "us, rejected source frames" << legacy.audioInput.knownLostFrames;
    }
    // The same Windows service pause filled both physical Realtek rings.
    // Reproduce both observed gaps and check the exact stereo PCM bytes.
    auto stereo = microphoneFixtureFormat(1094);
    stereo.setSampleFormat(QAudioFormat::Int16);
    const auto reference = replayAudio(stereo, 0);
    for (const auto us : {1914014LL, 1915289LL}) {
        const auto old = replayAudio(stereo, us, 1500);
        const auto current = replayAudio(stereo, us);
        if (old.stats.audioFailure != QStringLiteral("source_ring_overrun")
            || old.stats.audioInput.knownLostFrames <= 0 || !current.stats.error.isEmpty()
            || current.stats.audioQueueRejectedSamples || current.stats.audioInput.overrunEvents
            || current.stats.audioInput.reads.maxStepUs < us || current.stats.audioSamples != 96000
            || current.pcm != reference.pcm || current.pcm.size() != 96000 * 4) {
            qCritical() << "Dual-camera microphone discontinuity" << us << current.stats.error;
            return 1;
        }
        qInfo() << "Dual-camera service gap us" << us << "legacy lost frames"
                << old.stats.audioInput.knownLostFrames << "recovered stereo frames" << current.stats.audioSamples;
    }
    for (const auto sampleFormat : {QAudioFormat::Int16, QAudioFormat::Float, QAudioFormat::UInt8, QAudioFormat::Int32}) {
        auto format = microphoneFixtureFormat(sampleFormat == QAudioFormat::Int16 ? 605 : 1094);
        format.setSampleFormat(sampleFormat);
        if (sampleFormat == QAudioFormat::UInt8 || sampleFormat == QAudioFormat::Int32) format.setSampleRate(44100);
        const auto baseline = replayAudio(format, 0);
        for (const auto gapUs : {605411LL, 1093938LL, 1914014LL, 1915289LL}) {
            const auto stressed = replayAudio(format, gapUs);
            const auto expected = 2 * format.sampleRate();
            const auto& stats = stressed.stats;
            if (!stats.error.isEmpty() || stats.audioSamples != static_cast<std::uint64_t>(expected)
                || stats.audioDequeuedSamples != expected || stats.audioQueuePeakSamples < format.sampleRate()
                || stats.audioQueuePeakSamples > stats.audioQueueLimitSamples || stats.audioInput.overrunEvents
                || stats.audioInput.partialFrameBytes || stats.audioInput.framesRead != stats.audioSubmittedSamples
                || stats.audioInput.reads.maxStepUs < gapUs || stats.audioDiscardedAtClose
                || stressed.pcm.size() != expected * format.channelCount() * 2 || stressed.pcm != baseline.pcm) {
                qCritical() << "Microphone sample continuity failed" << sampleFormat << format.sampleRate() << gapUs
                            << stats.error << stats.audioSamples << stats.audioQueuePeakSamples << stats.audioInput.reads.maxStepUs;
                return 1;
            }
            qInfo() << "Continuous PCM" << sampleFormat << format.sampleRate() << format.channelCount()
                    << "service gap us" << gapUs << "compared frames" << expected
                    << "input/FIFO peak" << stats.audioInput.peakAvailableFrames << stats.audioQueuePeakSamples;
        }
    }
    if (!checkPartialFrameAndFifo()) {
        qCritical("Partial frame assembly or FIFO overflow accounting failed");
        return 1;
    }
    return 0;
}
