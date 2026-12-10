#pragma once

#include "stream.hpp"

#include <QCamera>
#include <QJsonObject>
#include <QMediaCaptureSession>
#include <QVideoSink>

QJsonObject cameraInventory();

class CameraCapture {
public:
    CameraCapture(const QCameraDevice& device, StreamRequest& request);
    void start();
    void stop();

private:
    QCamera camera_;
    QVideoSink sink_;
    QMediaCaptureSession session_;
};
