#include "av_container.hpp"
#include "av_playback.hpp"
#include "capture_cadence_fixture.hpp"
#include "live_page.hpp"

#include <QDebug>

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

bool checkCameraCadence(const QImage& frame)
{
    using namespace captureCadenceFixture;
    constexpr qint64 durationUs = seconds * 1000000LL;
    CaptureFrames capture(targetFps, true, durationUs);
    capture.startDevices();
    capture.submitAudio(QByteArray(5760 * 2, 'a'), playbackSampleRate, 1, 120000);

    int next = firstFrame;
    constexpr int boundary = firstFrame + intervals + 1;
    for (int i = 2; i <= boundary; ++i) {
        QImage picture = frame;
        picture.fill(qRgb(i, 0, 0));
        capture.submit(std::move(picture), deviceUs(i), arrivalUs(i));
        if (i % 3 != 0 && i != boundary) continue;
        for (auto sample = capture.take(false); !sample.image.isNull(); sample = capture.take(false)) {
            if (next >= boundary || qRed(sample.image.pixel(0, 0)) != next) return false;
            const auto mappedUs = deviceUs(next) - deviceUs(firstFrame);
            if (sample.ptsMs != std::min((mappedUs + 500) / 1000, (durationUs - 1) / 1000)) return false;
            ++next;
        }
    }
    capture.seal();
    const auto stats = capture.stats();
    return next == boundary && stats.error.isEmpty() && stats.received == intervals + 1
        && std::abs(stats.inputFps - 30.3337) < 0.001 && stats.timestampFps > 30.1 && stats.timestampFps < 30.2
        && stats.rateLimited == 0 && stats.overwritten == 0 && !stats.sustainedOverrate
        && stats.videoQueuePeak == 3 && stats.videoTimestampFallbacks == 0 && stats.videoBoundaryFrames == 1
        && stats.videoBoundaryRoundedFrames == 1 && stats.mappedVideoPts.lastUs == 7999000
        && stats.mappedVideoPts.duplicates == 0 && stats.mappedVideoPts.backwards == 0;
}

bool checkSustainedCameraRate(const QImage& frame)
{
    CaptureFrames capture(30, true);
    capture.startDevices();
    for (qint64 us : {0, 40000, 80000}) capture.submit(frame, us, us);
    capture.submitAudio(QByteArray(5760 * 2, 'a'), playbackSampleRate, 1, 120000);
    qint64 startUs = 150000;
    capture.submit(frame, startUs, startUs);
    if (capture.take(false).image.isNull()) return false;

    const auto submitSecond = [&](int fps) {
        for (int i = 1; i <= fps; ++i) {
            const auto us = startUs + i * 1000000LL / fps;
            capture.submit(frame, us, us);
            const auto sample = capture.take(false);
            if (sample.image.isNull() || sample.ptsMs != (us - 150000 + 500) / 1000) return false;
        }
        startUs += 1000000;
        return true;
    };
    if (!submitSecond(60) || capture.stats().sustainedOverrate || !submitSecond(30)
        || !submitSecond(60) || capture.stats().sustainedOverrate || !submitSecond(60)) return false;

    const auto stats = capture.stats();
    return stats.error.isEmpty() && stats.sustainedOverrate && stats.peakRateWindowFps == 60
        && stats.received == 211 && stats.rateLimited == 0 && stats.overwritten == 0;
}

} // namespace

int checkAvTiming()
{
    CaptureFrames capture(30, true, 100000);
    capture.startDevices();
    const QImage frame(2, 2, QImage::Format_ARGB32);
    capture.submit(frame, 850000, 0);
    capture.submit(frame, 890000, 40000);
    capture.submit(frame, 930000, 80000);
    capture.submitAudio(QByteArray(5760 * 2, 'a'), playbackSampleRate, 1, 120000);
    capture.submit(frame, 1000000, 150000);
    capture.submit(frame, 1015000, 165000);
    capture.submit(frame, 1015000, 200000);
    capture.submit(frame, 1014000, 217000);
    capture.submit(frame, 1099600, 249600);
    capture.submit(frame, -1, 250000);
    capture.submit(frame, 1100040, 250040);
    capture.submitAudio(QByteArray(7680 * 2, 'b'), playbackSampleRate, 1, 280000);
    capture.seal();

    QByteArray mux = rawAvHeader(frame.size(), 30, playbackSampleRate, 1);
    for (;;) {
        const auto sample = capture.take(true);
        if (!sample.pcm.isEmpty()) appendRawAvBlock(mux, AvTrack::audio, sample.ptsMs, sample.pcm);
        else if (!sample.image.isNull()) appendRawAvBlock(mux, AvTrack::video, sample.ptsMs, QByteArray(16, 'v'));
        else break;
    }
    RawAvReader reader;
    std::vector<qint64> pts;
    qsizetype pcmBytes = 0;
    for (qsizetype i = 0; i < mux.size(); i += 71) {
        if (!reader.read(mux.mid(i, 71), [&](AvTrack track, qint64 ms, QByteArrayView data) {
            if (track == AvTrack::video) {
                pts.push_back(ms);
                return data.size() == 16;
            }
            pcmBytes += data.size();
            return ms == 0;
        })) {
            qCritical("Capture Matroska block validation failed");
            return 1;
        }
    }
    const auto stats = capture.stats();
    if (!reader.complete() || pts != std::vector<qint64>{0, 15, 50, 67, 99} || pcmBytes != 4800 * 2
        || stats.videoTimestampFallbacks != 3 || stats.deviceVideoTime.duplicates != 1 || stats.deviceVideoTime.backwards != 1
        || stats.deviceVideoTime.missing != 1 || stats.videoBoundaryFrames != 1 || stats.videoBoundaryRoundedFrames != 1
        || stats.mappedVideoPts.count != 5 || stats.audioHeadTrimSamples != 1440 || stats.audioTailTrimSamples != 1440) {
        qCritical("Capture clock mapping, window boundaries or PCM trimming failed");
        return 1;
    }

    CaptureFrames delayedPicture(30, true, 20000);
    delayedPicture.startDevices();
    delayedPicture.submit(frame, 850000, 0);
    delayedPicture.submit(frame, 890000, 40000);
    delayedPicture.submit(frame, 930000, 80000);
    delayedPicture.submitAudio(QByteArray(5760 * 2, 'a'), playbackSampleRate, 1, 120000);
    // The audio callback finished after the camera callback arrived but before
    // it could admit the first converted video frame to the capture window.
    delayedPicture.submitAudio(QByteArray(1680 * 2, 'b'), playbackSampleRate, 1, 155000);
    delayedPicture.submit(frame, 1000000, 150000);
    delayedPicture.submitAudio(QByteArray(720 * 2, 'c'), playbackSampleRate, 1, 170000);
    const auto firstPcm = delayedPicture.take(true);
    if (firstPcm.ptsMs != 0 || firstPcm.pcm != QByteArray(240 * 2, 'b') + QByteArray(720 * 2, 'c')
        || delayedPicture.stats().audioPrerollFrames != 240) {
        qCritical("Capture window dropped PCM received while the first camera frame was converting");
        return 1;
    }

    CaptureFrames switching(30, true);
    switching.startDevices();
    switching.submit(frame, 850000, 0);
    switching.submit(frame, 890000, 40000);
    switching.submit(frame, 930000, 80000);
    switching.submitAudio(QByteArray(5760 * 2, 'a'), playbackSampleRate, 1, 120000);
    switching.submit(frame, 1000000, 150000);
    switching.submitAudio(QByteArray(1920 * 2, 'b'), playbackSampleRate, 1, 160000);
    const auto admittedBeforeSwitch = switching.stats().audioSamples;
    if (!switching.beginDeviceDrain(playbackSampleRate)) return 1;
    const auto endSamples = switching.stats().audioTargetSamples;
    const auto afterBoundaryUs = 150000 + (endSamples + 1) * 1000000 / playbackSampleRate + 2000;
    switching.submit(frame, 1000000 + afterBoundaryUs - 150000, afterBoundaryUs);
    switching.submitAudio(QByteArray(4800 * 2, 'c'), playbackSampleRate, 1, 260000);
    const auto switched = switching.stats();
    if (endSamples <= static_cast<qint64>(admittedBeforeSwitch) || switched.videoBoundaryFrames != 1
        || switched.audioSamples != static_cast<std::uint64_t>(endSamples) || switched.audioTailTrimSamples == 0) {
        qCritical("Changing capture settings did not drain both tracks to the same boundary");
        return 1;
    }

    CaptureFrames burst(30, true);
    burst.startDevices();
    burst.submit(frame, 0, 0);
    burst.submit(frame, 40000, 40000);
    burst.submit(frame, 80000, 80000);
    burst.submitAudio(QByteArray(5760 * 2, 'a'), playbackSampleRate, 1, 120000);
    constexpr int videoQueueLimit = 30 * CaptureFrames::videoBufferMs / 1000 + 2;
    for (int i = 0; i <= videoQueueLimit; ++i) {
        const auto us = 150000 + i * 1000000LL / 30;
        burst.submit(frame, us, us);
    }
    const auto burstStats = burst.stats();
    if (burstStats.received != videoQueueLimit + 1 || burstStats.videoQueueLimit != videoQueueLimit
        || burstStats.videoQueuePeak != videoQueueLimit
        || burstStats.overwritten != 1 || burst.take(false).ptsMs != 33) {
        qCritical("Device picture queue did not preserve its bounded reserve or report an overwrite");
        return 1;
    }

    // One shared backing store exercises actual NV12 byte accounting
    // without allocating a large camera buffer in the unit test.
    CaptureFrames highRate(120, true);
    highRate.startDevices();
    const QSize fullHd(1920,1080);
    const QByteArray pixels(1920 * 1080 * 3 / 2, 'p');
    for (auto us : {0,40000,80000}) highRate.submitNv12(pixels, fullHd, us, us);
    highRate.submitAudio(QByteArray(5760 * 2, 'a'), playbackSampleRate, 1, 120000);
    for (int i = 0; i < 210; ++i) {
        const auto us = 150000 + i * 1000000LL / 120;
        highRate.submitNv12(pixels, fullHd, us, us);
    }
    if (highRate.stats().overwritten || highRate.stats().videoQueuePeak != 210) {
        qCritical("120 fps camera backlog lost pending NV12 pictures");
        return 1;
    }
    for (int i = 0; i < 210; ++i) {
        const auto picture = highRate.take(false);
        if (picture.nv12 != pixels || picture.ptsMs != (i * 1000000LL / 120 + 500) / 1000) return 1;
    }
    if (!checkCameraCadence(frame)) {
        qCritical("The 30.33 fps camera fixture lost, reordered or mistimed an in-window picture");
        return 1;
    }
    if (!checkSustainedCameraRate(frame)) {
        qCritical("A brief camera burst or sustained 60 fps source was handled incorrectly at 30 fps");
        return 1;
    }
    qInfo("Camera cadence: 242 ordered pictures including the last millisecond; sustained 60 fps reported without slot drops");

    {
        StreamRequest file;
        file.audio = file.headlessAudio = true;
        file.media.videoFps = 30;
        StreamDisplay surface;
        surface.reset();
        PlaybackBuffer queue(true);
        AvPlayback sink(file);
        QImage picture(16,16,QImage::Format_RGB32);
        picture.fill(Qt::black);
        queue.update({picture,{},0,0},{});
        queue.update({{},QByteArray(480 * playbackSampleRate / 1000 * playbackFrameBytes,'x'),0},{});
        sink.poll(queue,surface,false);
        StreamAudioResult before, after;
        sink.record(before);
        if (before.playedSamples || before.startupReserveSamples || !queue.queueState().hasVideo) return 1;
        for (int i=1;i<12;++i) queue.update({picture,{},qRound(i*1000.0/30),i},{});
        sink.poll(queue,surface,false);
        sink.record(after);
        if (after.startupVideoMs<400 || !after.playedSamples) return 1;
        PlaybackBuffer shortQueue(true);
        shortQueue.update({picture,{},0,0},{});
        shortQueue.update({{},QByteArray(960*playbackFrameBytes,'x'),0},{});
        AvPlayback shortClip(file);
        shortClip.poll(shortQueue,surface,true);
        shortClip.record(after);
        if (after.playedSamples!=960) return 1;
    }

    PlaybackStarvation starvation;
    starvation.refilled(1000);
    starvation.empty(200000);
    starvation.empty(210000);
    starvation.refilled(290000);
    starvation.refilled(300000);
    starvation.empty(400000);
    if (starvation.episodes != 1 || starvation.longestUs != 90000) {
        qCritical("A resumed audio shortage must be reported once and the final drain must remain uncounted");
        return 1;
    }
    PreviewCadence cadence;
    cadence.reset(60);
    if (cadence.ready(1000000, 9, false) || !cadence.ready(1000000, 10, false) || !cadence.ready(1000000, 1, true)) return 1;
    cadence.painted(1000000);
    if (cadence.ready(12000000, 30, false) || !cadence.ready(20000000, 30, false) || cadence.nextPollMs(9000000) != 9) return 1;
    cadence.painted(57000000);
    if (cadence.ready(60500000, 30, false) || !cadence.ready(71000000, 30, false)) {
        qCritical("Delayed preview bunched two recovered frames");
        return 1;
    }
    cadence.painted(71000000);
    if (!cadence.ready(85000000, 30, false)) {
        qCritical("A late draw permanently shifted the preview cadence");
        return 1;
    }
    cadence.reset(60);
    cadence.painted(1000000, 24);
    if (cadence.ready(15000000, 24, false)) return 1; // never ahead of media time
    cadence.painted(57000000, 24);
    if (cadence.ready(65000000, 24, false) || !cadence.ready(68000000, 24, false)) return 1;
    cadence.painted(68000000, 11);
    if (cadence.ready(79000000, 11, false)) return 1;
    return 0;
}
