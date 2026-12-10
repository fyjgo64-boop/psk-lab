#pragma once

#include "media.hpp"

#include <QElapsedTimer>
#include <QImage>

#include <deque>
#include <memory>
#include <mutex>

struct CaptureStats {
    QSize inputSize;
    QString error;
    std::uint64_t received = 0;
    std::uint64_t rateLimited = 0;
    std::uint64_t overwritten = 0;
    std::uint64_t discardedAtClose = 0;
    double inputFps = 0;
};

class CaptureFrames {
public:
    explicit CaptureFrames(int targetFps) : targetFps_(targetFps) {}
    void submit(QImage image);
    QImage take();
    void fail(QString error);
    void close();
    CaptureStats stats() const;

private:
    const int targetFps_;
    mutable std::mutex mutex_;
    std::deque<QImage> frames_;
    qsizetype queuedBytes_ = 0;
    CaptureStats stats_;
    QElapsedTimer clock_;
    qint64 lastSlot_ = -1;
    bool closed_ = false;
};

struct StreamRequest {
    MediaRequest media;
    int bitrateKbps = 1800;
    int workers = 2;
    bool hardwareInput = false;
    bool repeatFile = false;
    bool cameraInput = false;
    QString cameraName;
    QSize cameraFormatSize;
    double cameraFormatMinFps = 0;
    double cameraFormatMaxFps = 0;
    std::shared_ptr<CaptureFrames> capture;
};

struct StreamResult {
    MediaResult media;
    double wallMs = 0;
    double firstFrameMs = 0;
    double lastFrameMs = 0;
    double decodeGapMaxMs = 0;
    double firstCompressedMs = 0;
    double packetDelay95Ms = 0;
    double packetDelayMaxMs = 0;
    std::uint64_t peakWorkingSetBytes = 0;
    std::uint64_t gpuDesktopStartBytes = 0;
    std::uint64_t gpuDesktopPeakBytes = 0;
    std::uint64_t inFlightBytesPeak = 0;
    std::uint64_t decoderBytesPeak = 0;
    std::uint64_t submittedPackets = 0;
    QByteArray txSha256;
    QByteArray rxSha256;
    CaptureStats capture;
    std::uint64_t capturedFrames = 0;
    std::uint64_t presentedFrames = 0;
    std::uint64_t previewDroppedFrames = 0;
    double presentationFps = 0;
    double firstPresentedMs = 0;
    double presentationGapMaxMs = 0;
    bool encoderOk = false;
    bool decoderOk = false;
    bool previewEnabled = false;
    bool stopped = false;
    bool keptUp = false;

    double decodedFps() const;
    bool playbackKeptUp(int expectedFps) const;
};

using StreamPreview = std::function<void(QImage, const StreamResult&)>;
StreamResult streamVideo(const StreamRequest& request, const StreamPreview& preview = {},
                         const TransferCancelled& shouldStop = {});
bool writeStreamReport(const QString& filename, const StreamRequest& request, const StreamResult& result);
