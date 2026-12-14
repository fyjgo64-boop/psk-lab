#include "camera_capture.hpp"
#include "audio_capture.hpp"
#include "av_container.hpp"

#include <QAudioSource>
#include <QCoreApplication>
#include <QDebug>
#include <QJsonArray>
#include <QMediaDevices>
#include <QPermissions>
#include <QPointer>
#include <QTimer>
#include <QVideoFrame>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <tuple>

namespace {

auto formatRank(QSize size, double minFps, double maxFps, int height, int fps)
{
    const double shortfall = std::max(0.0, fps - maxFps);
    const double highMinimum = std::max(0.0, minFps - fps);
    const double sizeDifference = std::abs(size.height() - height) + std::abs(size.width() - size.height() * (16.0 / 9));
    // Keep the requested spatial detail when the sensor cannot supply both the size and frame rate.
    return std::tuple(sizeDifference, maxFps < fps * 0.97, shortfall + highMinimum, std::abs(maxFps - fps));
}

void limitCameraEncoding(MediaRequest& media, QSize resolution, double maxFps)
{
    if (resolution.isValid()) {
        const int height = resolution.height() - (resolution.height() % 2);
        media.videoHeight = std::min(media.videoHeight, std::max(360, height));
    }
    if (maxFps > 0) media.videoFps = std::min(media.videoFps, std::max(1, qRound(maxFps)));
}

// Copy valid pixels only. The Y and UV planes may have independent row pitches.
QByteArray packNv12(QVideoFrame frame, QSize expected)
{
    const auto format = frame.surfaceFormat();
    if (frame.pixelFormat() != QVideoFrameFormat::Format_NV12 || frame.size() != expected
        || expected.isEmpty() || expected.width() % 2 || expected.height() % 2
        || format.scanLineDirection() != QVideoFrameFormat::TopToBottom
        || format.viewport() != QRect(QPoint(), expected) || !frame.map(QVideoFrame::ReadOnly)) return {};
    const auto width = expected.width();
    QByteArray bytes(qsizetype(width) * expected.height() * 3 / 2, Qt::Uninitialized);
    auto* out = bytes.data();
    for (int plane = 0; plane < 2; ++plane) {
        const auto rows = plane ? expected.height() / 2 : expected.height();
        const auto pitch = frame.bytesPerLine(plane);
        const auto* in = frame.bits(plane);
        if (!in || pitch < width || frame.mappedBytes(plane) < qsizetype(rows - 1) * pitch + width) {
            bytes.clear();
            break;
        }
        for (int row = 0; row < rows; ++row, out += width)
            std::memcpy(out, in + qsizetype(row) * pitch, width);
    }
    frame.unmap();
    return bytes;
}

} // namespace

int checkCameraFormatChoice()
{
    const QSize size(66, 34);
    QVideoFrame frame(QVideoFrameFormat(size, QVideoFrameFormat::Format_NV12));
    if (!frame.map(QVideoFrame::WriteOnly)) return 4;
    for (int plane = 0; plane < 2; ++plane) {
        for (int y = 0; y < size.height() / (plane + 1); ++y)
            std::memset(frame.bits(plane) + y * frame.bytesPerLine(plane), 1 + 50 * plane + y, size.width());
    }
    frame.unmap();
    const auto packed = packNv12(frame, size);
    if (packed.size() != 66 * 51 || !packNv12(frame, QSize(64, 34)).isEmpty()) return 5;
    for (int i = 0; i < packed.size(); ++i) {
        const auto row = i / 66;
        if (packed[i] != (row < 34 ? 1 + row : 51 + row - 34)) return 6;
    }
    if (!(formatRank({1280, 720}, 30, 30, 720, 60) < formatRank({640, 480}, 60, 60, 720, 60))
        || !(formatRank({1280, 720}, 30, 30, 720, 60) < formatRank({1280, 720}, 10, 10, 720, 60))) return 1;
    MediaRequest media;
    media.videoHeight = 2160;
    media.videoFps = 120;
    limitCameraEncoding(media, {1280, 720}, 29.97);
    if (media.videoHeight != 720 || media.videoFps != 30) return 2;
    media.videoHeight = 360;
    media.videoFps = 30;
    limitCameraEncoding(media, {1920, 1080}, 60);
    return media.videoHeight == 360 && media.videoFps == 30 ? 0 : 3;
}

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
    : camera_(device)
{
    request.cameraInput = true;
    request.cameraName = device.description();
    request.media.input = request.cameraName;
    request.cameraPresetHeight = request.media.videoHeight;
    request.cameraPresetFps = request.media.videoFps;
    const auto formats = device.videoFormats();
    if (!formats.isEmpty()) {
        const auto score = [&](const QCameraFormat& format) {
            return formatRank(format.resolution(), format.minFrameRate(), format.maxFrameRate(),
                              request.media.videoHeight, request.media.videoFps);
        };
        const auto selected = std::min_element(formats.cbegin(), formats.cend(),
            [&](const auto& left, const auto& right) { return score(left) < score(right); });
        camera_.setCameraFormat(*selected);
        const auto negotiated = camera_.cameraFormat();
        request.cameraFormatSize = negotiated.resolution();
        request.cameraFormatMinFps = negotiated.minFrameRate();
        request.cameraFormatMaxFps = negotiated.maxFrameRate();
        request.cameraPixelFormat = QVideoFrameFormat::pixelFormatToString(negotiated.pixelFormat());
        limitCameraEncoding(request.media, request.cameraFormatSize, request.cameraFormatMaxFps);
        // Even a 30 fps 720p camera can exhaust the BGRA byte budget in
        // less than the device clock reserve. Keep the negotiated planes
        // when no resampling or letterboxing is needed.
        request.cameraNv12 = negotiated.pixelFormat() == QVideoFrameFormat::Format_NV12
            && request.cameraFormatSize == streamCanvasSize(request.media.videoHeight);
    }
    capture_ = std::make_shared<CaptureFrames>(request.media.videoFps, request.audio,
        request.controls ? 0 : std::llround(request.media.videoSeconds * 1000000));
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
    session_.setCamera(&camera_);
    session_.setVideoSink(&sink_);
    QObject::connect(&sink_, &QVideoSink::videoFrameChanged, &sink_,
                     [capture = request.capture, native = request.cameraNv12, size = request.cameraFormatSize](const QVideoFrame& frame) {
        if (!frame.isValid() || capture->sealed()) return;
        const auto arrivalUs = capture->arrivalUs();
        if (native) {
            auto pixels = packNv12(frame, size);
            if (pixels.isEmpty()) capture->fail(QStringLiteral("摄像头未交付协商的 NV12 画幅，无法读取完整亮度和色度平面。"));
            else capture->submitNv12(std::move(pixels), size, frame.startTime(), arrivalUs);
        } else {
            capture->submit(frame.toImage(), frame.startTime(), arrivalUs);
        }
    }, Qt::DirectConnection);
    startupRetry_.setSingleShot(true);
    startupRetry_.setInterval(400);
    QObject::connect(&startupRetry_, &QTimer::timeout, &camera_, [this] {
        const auto state = capture_->stats();
        if (!starting_ || capture_->sealed() || !state.error.isEmpty() || state.received || state.deviceVideoTime.count) return;
        camera_.stop();
        if (capture_->stats().error.isEmpty()) camera_.start();
    });
    QObject::connect(&camera_, &QCamera::errorOccurred, &camera_, [this](QCamera::Error code, const QString& error) {
        const auto state = capture_->stats();
        if (starting_ && code == QCamera::CameraError && !state.received && !state.deviceVideoTime.count) {
            if (startupRetry_.isActive()) return;
            if (!retriedStartup_) {
                retriedStartup_ = true;
                qWarning().noquote() << QStringLiteral("摄像头首次启动失败，正在重试。") << error;
                startupRetry_.start();
                return;
            }
        }
        capture_->fail(error);
    });
    devicePump_.setTimerType(Qt::PreciseTimer);
    devicePump_.setInterval(8);
    QObject::connect(&devicePump_, &QTimer::timeout, &camera_, [this] {
        if (!capture_->stats().error.isEmpty()) { stop(); return; }
        if (!capture_->sealed()) return;
        if (microphoneDevice_.isNull()) { stop(); return; }
        // The microphone thread has sealed both inputs. No more samples enter
        // the encoder. Closing the Windows camera can block the GUI for >300 ms,
        // so let the player present its buffered tail first. Bound the grace
        // period even when the decoder or the output device has stalled.
        devicePump_.stop();
        // A recovered stream may have more than the initial 650 ms queued.
        // The normal completion path stops the device immediately after
        // drain. This timer is only a guard for a stalled playback endpoint.
        QTimer::singleShot(3000,&camera_,[this]{ stop(); });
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
    }
    // Watch for the end of the capture window independently of the player.
    devicePump_.start();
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
    startupRetry_.stop();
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
