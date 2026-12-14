#pragma once

#include <QByteArray>
#include <QSize>

#include <functional>

constexpr int playbackSampleRate = 48000;
constexpr int playbackChannels = 2;
constexpr int playbackFrameBytes = playbackChannels * 2;

enum class AvTrack { video = 1, audio = 2 };

// Stream the two raw capture tracks to FFmpeg over its one stdin pipe.
QByteArray rawAvHeader(QSize size, int fps, int sampleRate, int channels, bool nv12 = false);
QByteArray rawAvBlock(AvTrack track, qint64 ptsMs, QByteArrayView payload);
void appendRawAvBlock(QByteArray& bytes, AvTrack track, qint64 ptsMs, QByteArrayView payload);

// Reads the app's streamed Matroska blocks, including codec metadata when needed
// by the native video decoder. The public input file or URL is opened by FFmpeg.
class RawAvReader {
public:
    using Block = std::function<bool(AvTrack, qint64, QByteArrayView)>;
    using VideoConfiguration = std::function<bool(QByteArrayView codec, QByteArrayView privateData)>;
    bool read(QByteArray bytes, const Block& block, const VideoConfiguration& configuration = {});
    bool complete() const { return buffer_.isEmpty() && clusterRemaining_ <= 0; }
    qsizetype buffered() const { return buffer_.size(); }
    // Absolute half-open Matroska block boundaries, valid inside the callback.
    qint64 blockBegin() const { return begin_; }
    qint64 blockEnd() const { return end_; }

private:
    QByteArray buffer_;
    qint64 consumed_ = 0, begin_ = 0, end_ = 0;
    qint64 clusterRemaining_ = -2;
    qint64 timestampMs_ = -1;
};
