#include "camera_capture.hpp"
#include "audio_capture.hpp"
#include "av_container.hpp"

#include <QAudioSource>
#include <QCoreApplication>
#include <QJsonArray>
#include <QMediaDevices>
#include <QPermissions>
#include <QPointer>
#include <QTimer>
#include <QVideoFrame>

#include <algorithm>
#include <cmath>
#include <tuple>

class CameraMicrophone final : public QObject {
public:
    CameraMicrophone(const QAudioDevice& device, const QAudioFormat& format, std::shared_ptr<CaptureFrames> capture)
        : device_(device), format_(format), capture_(std::move(capture)),
          input_(capture_, format, QStringLiteral("qt-audio-source")) {}

    void start()
    {
        if (capture_->sealed()) return;
        source_ = new QAudioSource(device_, format_, this);
        source_->setBufferFrameCount(static_cast<qint64>(format_.sampleRate()) * CaptureFrames::audioBufferMs / 1000);
        connect(source_, &QAudioSource::stateChanged, this, [this](QtAudio::State state) {
            if (stopping_) return;
            if (state == QtAudio::ActiveState) active_ = true;
            if (state == QtAudio::IdleState && active_) input_.overrun();
            if (started_ && state == QtAudio::StoppedState && source_->error() != QtAudio::NoError)
                input_.sourceError(source_->error(), QStringLiteral("source_stopped"), QStringLiteral("麦克风采集已中断。"));
        });
        reader_ = source_->start();
        if (!reader_ || source_->error() != QtAudio::NoError) {
            input_.sourceError(source_->error(), QStringLiteral("source_open"), QStringLiteral("无法打开所选麦克风。"));
            return;
        }
        started_ = true;
        input_.setBuffer(source_->bufferFrameCount(), source_->nativePeriodFrameCount());
        active_ = active_ || source_->state() == QtAudio::ActiveState;
        connect(reader_, &QIODevice::readyRead, this, [this] {
            const auto nowUs = capture_->arrivalUs();
            input_.readyRead(nowUs);
            drain(nowUs);
        });
        // Both notification and fallback polling run on the source's owning thread.
        pump_ = new QTimer(this);
        pump_->setTimerType(Qt::PreciseTimer);
        connect(pump_, &QTimer::timeout, this, [this] {
            drain(capture_->arrivalUs());
            const auto state = capture_->deviceState();
            if (state != CaptureFrames::DeviceState::running || capture_->sealed() || !capture_->stats().error.isEmpty())
                finish(state);
        });
        pump_->start(8);
        drain(capture_->arrivalUs());
    }

    void stop()
    {
        finish(CaptureFrames::DeviceState::running);
    }

private:
    void finish(CaptureFrames::DeviceState state)
    {
        if (stopping_) return;
        if (pump_) pump_->stop();
        if (!capture_->sealed()) drain(capture_->arrivalUs());
        input_.finish();
        capture_->finishDevices(state);
        stopping_ = true;
        if (source_) source_->stop();
    }

    void drain(qint64 nowUs)
    {
        if (reader_ && !capture_->sealed()) input_.drain(*reader_, nowUs, source_->processedUSecs());
    }

    const QAudioDevice device_;
    const QAudioFormat format_;
    const std::shared_ptr<CaptureFrames> capture_;
    AudioCaptureInput input_;
    QAudioSource* source_ = nullptr;
    QPointer<QIODevice> reader_;
    QTimer* pump_ = nullptr;
    bool active_ = false;
    bool started_ = false;
    bool stopping_ = false;
};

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
    QJsonArray microphones;
    for (const auto& microphone : QMediaDevices::audioInputs())
        microphones.append(QJsonObject{{"name", microphone.description()}, {"default", microphone.isDefault()}});
    QJsonArray speakers;
    for (const auto& output : QMediaDevices::audioOutputs())
        speakers.append(QJsonObject{{"name", output.description()}, {"default", output.isDefault()}});
    const auto permissionName = [](Qt::PermissionStatus status) {
        if (status == Qt::PermissionStatus::Granted) return "granted";
        if (status == Qt::PermissionStatus::Denied) return "denied";
        return "undetermined";
    };
    auto* app = QCoreApplication::instance();
    return {{"backend_override", qEnvironmentVariable("QT_MEDIA_BACKEND")}, {"devices", devices},
        {"microphones", microphones}, {"audio_outputs", speakers},
        {"camera_permission", permissionName(app->checkPermission(QCameraPermission{}))},
        {"microphone_permission", permissionName(app->checkPermission(QMicrophonePermission{}))}};
}

CameraCapture::CameraCapture(const QCameraDevice& device, StreamRequest& request, const QAudioDevice& microphone)
    : camera_(device), capture_(std::make_shared<CaptureFrames>(request.media.videoFps, request.audio,
          std::llround(request.media.videoSeconds * 1000000)))
{
    request.cameraInput = true;
    request.cameraName = device.description();
    request.media.input = request.cameraName;
    request.capture = capture_;
    if (request.audio) {
        if (microphone.isNull()) {
            capture_->fail(QStringLiteral("音视频摄像头模式需要主动选择麦克风。"));
        } else {
            request.microphoneName = microphone.description();
            microphoneFormat_ = microphone.preferredFormat();
            QAudioFormat pcm48k;
            pcm48k.setSampleRate(playbackSampleRate);
            pcm48k.setSampleFormat(QAudioFormat::Int16);
            pcm48k.setChannelCount(std::clamp(microphoneFormat_.channelCount(), 1, playbackChannels));
            if (microphone.isFormatSupported(pcm48k)) microphoneFormat_ = pcm48k;
            if (!microphoneFormat_.isValid()) {
                capture_->fail(QStringLiteral("所选麦克风没有可用的 PCM 格式。"));
            } else {
                request.captureAudioRate = microphoneFormat_.sampleRate();
                request.captureAudioChannels = microphoneFormat_.channelCount();
                microphoneDevice_ = microphone;
            }
        }
    }
    const auto formats = device.videoFormats();
    if (!formats.isEmpty()) {
        const auto score = [&](const QCameraFormat& candidate) {
            const auto size = candidate.resolution();
            const double fpsShortfall = std::max(0.0, request.media.videoFps - static_cast<double>(candidate.maxFrameRate()));
            const double highMinimum = std::max(0.0, static_cast<double>(candidate.minFrameRate()) - request.media.videoFps);
            const double heightDifference = std::abs(size.height() - request.media.videoHeight);
            const double aspectDifference = std::abs(size.width() - size.height() * (16.0 / 9));
            const bool tooSlow = candidate.maxFrameRate() < request.media.videoFps * 0.97;
            return std::tuple(tooSlow, tooSlow ? fpsShortfall : 0.0, heightDifference + aspectDifference,
                              fpsShortfall + highMinimum, std::abs(candidate.maxFrameRate() - request.media.videoFps));
        };
        const auto selected = std::min_element(formats.cbegin(), formats.cend(),
            [&](const auto& left, const auto& right) { return score(left) < score(right); });
        camera_.setCameraFormat(*selected);
        const auto negotiated = camera_.cameraFormat();
        request.cameraFormatSize = negotiated.resolution();
        request.cameraFormatMinFps = negotiated.minFrameRate();
        request.cameraFormatMaxFps = negotiated.maxFrameRate();
        request.cameraPixelFormat = QVideoFrameFormat::pixelFormatToString(negotiated.pixelFormat());
    }
    session_.setCamera(&camera_);
    session_.setVideoSink(&sink_);
    QObject::connect(&sink_, &QVideoSink::videoFrameChanged, &sink_, [capture = request.capture](const QVideoFrame& frame) {
        if (!frame.isValid()) return;
        const auto arrivalUs = capture->arrivalUs();
        capture->submit(frame.toImage(), frame.startTime(), arrivalUs);
    }, Qt::DirectConnection);
    QObject::connect(&camera_, &QCamera::errorOccurred, &camera_, [capture = request.capture](auto, const QString& error) {
        capture->fail(error);
    });
    devicePump_.setTimerType(Qt::PreciseTimer);
    devicePump_.setInterval(8);
    QObject::connect(&devicePump_, &QTimer::timeout, &camera_, [this] {
        if (capture_->sealed() || !capture_->stats().error.isEmpty()) stop();
    });
}

CameraCapture::~CameraCapture()
{
    stop();
}

void CameraCapture::startDevices()
{
    if (!starting_) return;
    capture_->startDevices();
    if (!microphoneDevice_.isNull()) {
        microphone_ = new CameraMicrophone(microphoneDevice_, microphoneFormat_, capture_);
        microphone_->moveToThread(&microphoneThread_);
        QObject::connect(&microphoneThread_, &QThread::started, microphone_, &CameraMicrophone::start);
        QObject::connect(&microphoneThread_, &QThread::finished, microphone_, &QObject::deleteLater);
        microphoneThread_.setObjectName(QStringLiteral("PSK Lab microphone input"));
        microphoneThread_.start();
        devicePump_.start();
    }
    camera_.start();
}

void CameraCapture::start()
{
    if (!capture_->stats().error.isEmpty()) return;
    starting_ = true;
    auto* app = QCoreApplication::instance();
    const auto allowMicrophone = [this, app] {
        if (!starting_) return;
        const QMicrophonePermission permission;
        const auto status = microphoneDevice_.isNull() ? Qt::PermissionStatus::Granted : app->checkPermission(permission);
        if (status == Qt::PermissionStatus::Granted) {
            startDevices();
        } else if (status == Qt::PermissionStatus::Undetermined) {
            app->requestPermission(permission, &camera_, [this](const QPermission& reply) {
                if (reply.status() == Qt::PermissionStatus::Granted) startDevices();
                else capture_->fail(QStringLiteral("Windows 未允许此应用使用麦克风。"));
            });
        } else {
            capture_->fail(QStringLiteral("Windows 未允许此应用使用麦克风。"));
        }
    };
    const QCameraPermission permission;
    switch (app->checkPermission(permission)) {
    case Qt::PermissionStatus::Granted:
        allowMicrophone();
        break;
    case Qt::PermissionStatus::Undetermined:
        app->requestPermission(permission, &camera_, [this, allowMicrophone](const QPermission& reply) {
            if (reply.status() == Qt::PermissionStatus::Granted) allowMicrophone();
            else capture_->fail(QStringLiteral("Windows 未允许此应用使用摄像头。"));
        });
        break;
    case Qt::PermissionStatus::Denied:
        capture_->fail(QStringLiteral("Windows 未允许此应用使用摄像头。"));
        break;
    }
}

void CameraCapture::stop()
{
    if (!starting_) return;
    starting_ = false;
    devicePump_.stop();
    if (microphone_) {
        QMetaObject::invokeMethod(microphone_, &CameraMicrophone::stop, Qt::BlockingQueuedConnection);
        microphoneThread_.quit();
        microphoneThread_.wait();
        microphone_ = nullptr;
    }
    capture_->seal();
    camera_.stop();
}
