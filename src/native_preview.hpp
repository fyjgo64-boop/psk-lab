#pragma once

#include "media.hpp"

#include <QImage>
#include <QJsonObject>
#include <QSize>

#include <memory>

struct GpuVideoFrame;

class NativePreview {
public:
    // With an HWND, resize the swap chain to GetClientRect. With a null HWND,
    // render on the same GPU into an explicitly sized offscreen target.
    NativePreview(quintptr window, QSize offscreenSize, bool trace, qint64 captureIndex);
    ~NativePreview();
    bool ready() const;
    // Diagnostic overlay for the desktop probe. Enable before the first submission.
    void enableDesktopStamp();
    bool canSubmit();
    bool startPolling(QObject* receiver, std::function<void()> poll);
    void stopPolling();
    QString error() const;
    bool submit(const GpuVideoFrame& frame, qint64 index, qint64 ptsMs, QImage* sample = nullptr);
    QJsonObject report();
    QImage snapshot();
    bool writeTrace(const QString& filename);
    static QSize frameSize(const GpuVideoFrame& frame);
    static int markerLightness(const GpuVideoFrame& frame);

private:
    friend class NativeVideoDecoder;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class NativeVideoDecoder {
public:
    using Picture = std::function<void(qint64, std::shared_ptr<const GpuVideoFrame>)>;
    NativeVideoDecoder(NativePreview& preview, VideoCodec codec, bool flash, bool markers, bool trace, Picture picture);
    ~NativeVideoDecoder();
    bool ready() const;
    bool configuration(QByteArrayView codecId, QByteArrayView codecPrivate);
    bool packet(qint64 ptsMs, QByteArrayView bytes);
    bool finish();
    bool writeTrace(const QString& filename) const;
    QString error() const;
    QJsonObject report() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
