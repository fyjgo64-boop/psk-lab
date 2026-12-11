#pragma once

#include "stream.hpp"

#include <QAudioDevice>
#include <QCamera>
#include <QJsonObject>
#include <QMediaCaptureSession>
#include <QThread>
#include <QTimer>
#include <QVideoSink>

QJsonObject cameraInventory();
int checkCameraFormatChoice();
class CameraMicrophone;

class CameraCapture {
public:
    CameraCapture(const QCameraDevice& device, StreamRequest& request, const QAudioDevice& microphone = {});
    ~CameraCapture();
    void start();
    void stop();

private:
    void startDevices();

    QCamera camera_;
    QVideoSink sink_;
    QMediaCaptureSession session_;
    std::shared_ptr<CaptureFrames> capture_;
    QAudioDevice microphoneDevice_;
    QAudioFormat microphoneFormat_;
    QThread microphoneThread_;
    CameraMicrophone* microphone_ = nullptr;
    QTimer devicePump_;
    QTimer startupRetry_;
    bool starting_ = false;
    bool retriedStartup_ = false;
};
