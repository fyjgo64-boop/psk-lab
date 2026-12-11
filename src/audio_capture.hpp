#pragma once

#include "stream.hpp"

#include <QAudioFormat>
#include <QIODevice>

// Owned by the input service thread. The consumer only sees complete signed 16-bit frames.
class AudioCaptureInput {
public:
    AudioCaptureInput(std::shared_ptr<CaptureFrames> capture, const QAudioFormat& format, QString source);
    void setBuffer(qint64 actualFrames, qint64 periodFrames);
    void readyRead(qint64 nowUs);
    void drain(QIODevice& device, qint64 readUs, qint64 sourceProcessedUs, qint64 sampleEndUs = -1);
    void overrun(qint64 lostFrames = -1);
    void sourceError(int code, QString reason, QString message);
    void finish();

private:
    const std::shared_ptr<CaptureFrames> capture_;
    const QAudioFormat format_;
    AudioCaptureInputStats stats_;
    QByteArray partial_;
};
