#pragma once

#include "audio_capture.hpp"

class QThread;

// Synthetic input kept behind test-capture. Retains the oldest data on a full ring,
// like the QAudioSource QIODevice path, and counts every rejected source frame.
class MicrophoneDeviceModel final : public QIODevice {
public:
    MicrophoneDeviceModel(const QAudioFormat& format, qint64 bufferFrames);
    void advance(qint64 throughUs);
    qint64 bytesAvailable() const override;
    bool isSequential() const override { return true; }
    qint64 producedUs() const;
    qint64 lostFrames() const { return lostFrames_; }

protected:
    qint64 readData(char* data, qint64 size) override;
    qint64 writeData(const char*, qint64) override { return -1; }

private:
    const QAudioFormat format_;
    const qint64 capacity_;
    QByteArray ring_;
    qint64 periodEndMs_ = 0;
    qint64 producedFrames_ = 0;
    qint64 lostFrames_ = 0;
    unsigned period_ = 0;
};

QAudioFormat microphoneFixtureFormat(int gapMs);
QThread* createMicrophoneFixture(const std::shared_ptr<CaptureFrames>& capture, int gapMs);
bool microphoneFixturePulse(qint64 frame, int rate);
