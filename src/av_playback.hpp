#pragma once

#include "stream.hpp"

#include <QCryptographicHash>
#include <QFile>

#include <array>

class PlaybackBuffer;
class StreamDisplay;
#ifdef PSKLAB_QT_MULTIMEDIA
class QAudioSink;
#endif

int checkAvTiming();

struct PlaybackStarvation {
    void empty(qint64 atUs);
    void refilled(qint64 atUs);

    qint64 emptySinceUs = -1;
    qint64 longestUs = 0;
    int episodes = 0;
};

class AvPlayback {
public:
    explicit AvPlayback(const StreamRequest& request);
    ~AvPlayback();

    bool prepareOutput();
    void selectOutput(const QString& name);
    QString error() const { return error_; }
    bool poll(PlaybackBuffer& buffer, StreamDisplay& display, bool endOfStream);
    bool failed() const { return !error_.isEmpty(); }
    void record(StreamAudioResult& result) const;
    qint64 sinkFrames() const { return processedFrames(); }
    qint64 audioFrames() const { return realFrames_; }
    qint64 signalFrames() const { return signalFrames_; }

private:
    bool start(qint64 originMs);
    qint64 elapsedUs() const { return wall_.nsecsElapsed() / 1000; }
    qint64 processedFrames() const;
    qint64 availableFrames() const;
    qint64 write(QByteArrayView data);
    void fillAudio(PlaybackBuffer& buffer, qint64 lastVideoMs, bool endOfStream);

    const bool headless_;
    const bool carrierTrial_;
    const bool muteCaptureTrial_;
    QString requestedOutput_;
    bool changeOutput_ = false;
    QString currentOutput_;
    bool testOutputRestart_;
    int outputRestarts_ = 0;
    qint64 resubmittedFrames_ = 0;
    const std::shared_ptr<LiveStreamControls> controls_;
    qint64 signalFrames_ = 0;
    const bool deviceClockCapture_;
    const bool filePlayback_;
    const int prefillMs_;
    const int framePeriodMs_;
    qint64 sinkBufferFrames_;
    QElapsedTimer wall_;
    qint64 originMs_ = 0;
    qint64 startUs_ = -1;
    qint64 finishUs_ = -1;
    qint64 writtenFrames_ = 0;
    qint64 realFrames_ = 0;
    qint64 silenceFrames_ = 0;
    qint64 droppedFrames_ = 0;
    qint64 headlessAnchorUs_ = 0;
    qint64 headlessAnchorFrames_ = 0;
    PlaybackStarvation starvation_;
    qint64 startupReserveSamples_ = 0;
    qint64 startupVideoMs_ = 0;
    qint64 queuePeakSamples_ = 0;
    qint64 queueDroppedSamples_ = 0;
    qint64 firstQueueOverflowPtsMs_ = -1;
    qint64 minimumRefillReserveSamples_ = -1;
    qint64 lastRefillUs_ = -1;
    qint64 maxRefillIntervalUs_ = 0;
    TimedCaptureFrame packet_;
    qsizetype offset_ = 0;
    qint64 packetSample_ = 0;
    QCryptographicHash pcmHash_{QCryptographicHash::Sha256};
    std::array<int, 4001> skew_{};
    int syncSamples_ = 0;
    double maxSkewMs_ = 0;
    QFile timing_;
    QString error_;
#ifdef PSKLAB_QT_MULTIMEDIA
    bool serviceOutput();
    qint64 retrySinceUs_ = -1, nextRetryUs_ = 0;
    qint64 sinkOriginFrames_ = 0;
    mutable qint64 processedHighWater_ = 0;
    QByteArray pendingAudio_;
    qsizetype resubmitBytes_ = 0;
    std::unique_ptr<QAudioSink> sink_;
    QIODevice* device_ = nullptr;
    bool sinkWasActive_ = false;
#endif
};
