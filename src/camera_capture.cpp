#include "camera_capture.hpp"

#include <QJsonArray>
#include <QMediaDevices>
#include <QVideoFrame>

#include <algorithm>
#include <cmath>

QJsonObject cameraInventory()
{
    QJsonArray devices;
    for (const auto& device : QMediaDevices::videoInputs()) {
        QJsonArray formats;
        for (const auto& format : device.videoFormats()) {
            formats.append(QJsonObject{{"width", format.resolution().width()}, {"height", format.resolution().height()},
                {"min_fps", format.minFrameRate()}, {"max_fps", format.maxFrameRate()},
                {"pixel_format", QVideoFrameFormat::pixelFormatToString(format.pixelFormat())}});
        }
        devices.append(QJsonObject{{"name", device.description()}, {"default", device.isDefault()}, {"formats", formats}});
    }
    return {{"backend_override", qEnvironmentVariable("QT_MEDIA_BACKEND")}, {"devices", devices}};
}

CameraCapture::CameraCapture(const QCameraDevice& device, StreamRequest& request) : camera_(device)
{
    request.cameraInput = true;
    request.cameraName = device.description();
    request.media.input = request.cameraName;
    request.capture = std::make_shared<CaptureFrames>(request.media.videoFps);
    const auto formats = device.videoFormats();
    if (!formats.isEmpty()) {
        const auto score = [&](const QCameraFormat& candidate) {
            const auto size = candidate.resolution();
            const double fpsShortfall = std::max(0.0, request.media.videoFps - static_cast<double>(candidate.maxFrameRate()));
            const double highMinimum = std::max(0.0, static_cast<double>(candidate.minFrameRate()) - request.media.videoFps);
            const double heightDifference = std::abs(size.height() - request.media.videoHeight);
            return 300 * fpsShortfall + heightDifference + 2 * highMinimum;
        };
        const auto selected = std::min_element(formats.cbegin(), formats.cend(),
            [&](const auto& left, const auto& right) { return score(left) < score(right); });
        camera_.setCameraFormat(*selected);
        request.cameraFormatSize = selected->resolution();
        request.cameraFormatMinFps = selected->minFrameRate();
        request.cameraFormatMaxFps = selected->maxFrameRate();
    }
    session_.setCamera(&camera_);
    session_.setVideoSink(&sink_);
    QObject::connect(&sink_, &QVideoSink::videoFrameChanged, &sink_, [capture = request.capture](const QVideoFrame& frame) {
        if (frame.isValid()) capture->submit(frame.toImage());
    }, Qt::DirectConnection);
    QObject::connect(&camera_, &QCamera::errorOccurred, &camera_, [capture = request.capture](auto, const QString& error) {
        capture->fail(error);
    });
}

void CameraCapture::start() { camera_.start(); }
void CameraCapture::stop() { camera_.stop(); }
