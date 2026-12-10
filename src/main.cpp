#include "window.hpp"
#include "live_page.hpp"

#ifdef PSKLAB_QT_MULTIMEDIA
#include "camera_capture.hpp"
#include <QMediaDevices>
#endif

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPalette>
#include <QPushButton>
#include <QSaveFile>
#include <QTimer>
#include <QtConcurrentRun>

namespace {

int listCameras(const QString& filename)
{
    if (filename.isEmpty()) return 2;
#ifdef PSKLAB_QT_MULTIMEDIA
    auto inventory = cameraInventory();
#else
    QJsonObject inventory{{"error", QStringLiteral("此构建未启用 Qt Multimedia。")}};
#endif
    inventory.insert(QStringLiteral("qt_platform"), QGuiApplication::platformName());
    inventory.insert(QStringLiteral("version"), QCoreApplication::applicationVersion());
    const auto data = QJsonDocument(inventory).toJson();
    QSaveFile file(filename);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit() ? 0 : 3;
}

int fileExperiment(const QStringList& arguments)
{
    if (arguments.size() < 5) return 2;
    MediaRequest request;
    request.input = arguments.at(2);
    request.output = arguments.at(3);
    const auto codec = arguments.at(4);
    if (codec == QStringLiteral("hevc")) request.codec = VideoCodec::hevc;
    else if (codec == QStringLiteral("av1")) request.codec = VideoCodec::av1;
    else if (codec != QStringLiteral("raw")) return 2;
    if (arguments.size() > 5) request.videoHeight = arguments.at(5).toInt();
    if (arguments.size() > 6) request.videoFps = arguments.at(6).toInt();
    if (arguments.size() > 7) request.videoSeconds = arguments.at(7).toDouble();
    const auto result = transferFile(request);
    if (!writeMediaReport(request.output + QStringLiteral(".json"), request, result)) return 3;
    return result.written && (request.codec == VideoCodec::passthrough || result.decoded) ? 0 : 1;
}

int liveExperiment(QApplication& app, const QStringList& arguments)
{
    if (arguments.size() < 10) return 2;
    StreamRequest request;
    request.media.input = arguments.at(2);
    request.media.output = arguments.at(3);
    const auto codec = arguments.at(4);
    if (codec != QStringLiteral("hevc") && codec != QStringLiteral("av1")) return 2;
    request.media.codec = codec == QStringLiteral("av1") ? VideoCodec::av1 : VideoCodec::hevc;
    request.media.videoHeight = arguments.at(5).toInt();
    request.media.videoFps = arguments.at(6).toInt();
    request.media.videoSeconds = arguments.at(7).toDouble();
    request.bitrateKbps = arguments.at(8).toInt();
    request.media.link.sampleRate = arguments.at(9).toDouble() * 1e6;
    const auto options = arguments.mid(10);
    const auto flag = [&](const char* option) { return options.contains(QString::fromLatin1(option)); };
    const bool cameraInput = flag("camera");
    const bool syntheticInput = flag("test-capture");
    if ((cameraInput && syntheticInput) || ((cameraInput || syntheticInput) && !flag("preview"))) return 2;
    request.hardwareInput = flag("gpu-input") && !cameraInput && !syntheticInput;
    request.repeatFile = flag("loop");
    if (syntheticInput) {
        if (request.media.videoSeconds <= 0) return 2;
        request.media.input = QStringLiteral("synthetic-camera-frames");
        request.capture = std::make_shared<CaptureFrames>(request.media.videoFps);
    }
    request.workers = flag("cuda") ? 1 : 3;
    request.media.link.sampleSnrDb = 37;
    request.media.link.mode = psk::PhysicalLink::adaptiveOfdm;
    if (flag("single")) request.media.link.mode = psk::PhysicalLink::singleCarrier;
    if (flag("fixed")) request.media.link.mode = psk::PhysicalLink::fixedOfdm;
    if (flag("cuda")) request.media.link.backend = psk::Backend::cuda;
    if (flag("poor-channel")) request.media.link.sampleSnrDb = -8;
    if (flag("echo")) request.media.link.echoGain = 0.45;
    if (flag("mild-echo")) request.media.link.echoGain = 0.2;

    const auto save = [&](const StreamResult& result) {
        if (!writeStreamReport(request.media.output + QStringLiteral(".json"), request, result)) return 3;
        return result.media.written && result.decoderOk ? 0 : 1;
    };
    if (cameraInput) request.cameraInput = true;
#ifdef PSKLAB_QT_MULTIMEDIA
    std::unique_ptr<CameraCapture> camera;
    if (cameraInput) {
        QCameraDevice device;
        if (request.media.input == QStringLiteral("default")) {
            device = QMediaDevices::defaultVideoInput();
        } else {
            const auto devices = QMediaDevices::videoInputs();
            for (const auto& candidate : devices) {
                if (candidate.description() == request.media.input) { device = candidate; break; }
            }
        }
        if (!device.isNull()) camera = std::make_unique<CameraCapture>(device, request);
    }
#endif
    if (cameraInput && !request.capture) {
        StreamResult result;
        result.previewEnabled = true;
#ifdef PSKLAB_QT_MULTIMEDIA
        result.capture.error = QStringLiteral("找不到所选摄像头：%1").arg(request.media.input);
#else
        result.capture.error = QStringLiteral("此构建未启用 Qt Multimedia。");
#endif
        result.media.message = result.capture.error;
        return save(result);
    }
    if (!flag("preview")) return save(streamVideo(request));

    StreamDisplay display;
    display.resize(720, 405);
    display.setWindowTitle(QStringLiteral("PSK Lab · 连续接收端"));
    display.reset();
    display.show();
    auto playback = std::make_shared<PlaybackBuffer>();
    QFutureWatcher<StreamResult> watcher;
    std::atomic_bool stop{false};
    app.setQuitOnLastWindowClosed(false);
    QObject::connect(&app, &QApplication::lastWindowClosed, &app, [&] { stop = true; });
    QTimer timer;
    QTimer captureProbe;
    int generated = 0;
    if (syntheticInput) {
        captureProbe.setTimerType(Qt::PreciseTimer);
        QObject::connect(&captureProbe, &QTimer::timeout, &display, [&] {
            QImage picture(640, 360, QImage::Format_ARGB32);
            picture.fill(QColor("#162a40"));
            QPainter painter(&picture);
            painter.fillRect((generated * 4) % 540, 128, 100, 102, QColor("#45d5c8"));
            painter.end();
            request.capture->submit(std::move(picture));
            ++generated;
        });
        captureProbe.start(std::max(4, 1000 / std::max(1, request.media.videoFps)));
    }
    timer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&timer, &QTimer::timeout, &display, [&] {
        display.displayPending(*playback, request.media.videoFps);
        if (watcher.isFinished() && playback->empty()) {
            captureProbe.stop();
#ifdef PSKLAB_QT_MULTIMEDIA
            if (camera) camera->stop();
#endif
            auto result = watcher.result();
            display.recordPlayback(result, playback->dropped());
            if (result.presentedFrames > 0 && !cameraInput) display.grab().save(request.media.output + QStringLiteral(".png"));
            app.exit(save(result));
        }
    });
    timer.start(previewPollIntervalMs(request.media.videoFps));
    watcher.setFuture(QtConcurrent::run([request, playback, &stop] {
        return streamVideo(request, [playback](QImage image, const StreamResult& stats) {
            playback->update(std::move(image), stats);
        }, [&stop] { return stop.load(); });
    }));
#ifdef PSKLAB_QT_MULTIMEDIA
    if (camera) QTimer::singleShot(0, &display, [&camera] { camera->start(); });
#endif
    return app.exec();
}

} // namespace

int main(int argc, char** argv)
{
    qputenv("CUDA_CACHE_DISABLE", "1");
    qputenv("QSG_RHI_SHADER_DISK_CACHE", "0");
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("PSK Lab"));
    app.setApplicationVersion(QStringLiteral(PSKLAB_VERSION));
    app.setStyle(QStringLiteral("Fusion"));
    app.setFont(QFont(QStringLiteral("Microsoft YaHei UI"), 10));
    QPalette palette;
    palette.setColor(QPalette::Window, QColor("#0b1625"));
    palette.setColor(QPalette::WindowText, QColor("#e5eefc"));
    palette.setColor(QPalette::Base, QColor("#0d1b2b"));
    palette.setColor(QPalette::AlternateBase, QColor("#15283e"));
    palette.setColor(QPalette::Text, QColor("#e5eefc"));
    palette.setColor(QPalette::Button, QColor("#192b42"));
    palette.setColor(QPalette::ButtonText, QColor("#e5eefc"));
    palette.setColor(QPalette::Highlight, QColor("#2c6668"));
    palette.setColor(QPalette::HighlightedText, QColor("#f0f7ff"));
    app.setPalette(palette);
    app.setStyleSheet(labStyle());

    const QStringList arguments = app.arguments();
    if (arguments.value(1) == QStringLiteral("--transfer")) return fileExperiment(arguments);
    if (arguments.value(1) == QStringLiteral("--list-cameras")) return listCameras(arguments.value(2));
    if (arguments.value(1) == QStringLiteral("--live")) return liveExperiment(app, arguments);
    if (arguments.value(1) == QStringLiteral("--quality") && arguments.size() == 5) {
        const auto result = measureQuality(arguments.at(2), arguments.at(3), QFileInfo(arguments.at(4)).absolutePath());
        return writeQualityReport(arguments.at(4), result) && result.error.isEmpty() ? 0 : 1;
    }
    Window window;
    window.show();
    if (arguments.value(1) == QStringLiteral("--snapshot") && arguments.size() >= 3) {
        QTimer ready;
        ready.setInterval(50);
        int checks = 0;
        const QString page = arguments.value(3);
        const bool scanning = page == QStringLiteral("ber") || page == QStringLiteral("surface");
        bool activated = false;
        QObject::connect(&ready, &QTimer::timeout, &window, [&] {
            if (!window.hasRun()) return;
            if (!activated) {
                activated = true;
                if (scanning) {
                    window.selectPage(1);
                    window.findChild<QPushButton*>(QStringLiteral("sweepButton"))->click();
                } else if (page == QStringLiteral("media")) {
                    window.selectPage(2);
                } else if (page == QStringLiteral("live")) {
                    window.selectPage(3);
                } else if (page == QStringLiteral("filters")) {
                    const auto buttons = window.findChildren<QPushButton*>();
                    for (auto* item : buttons) if (item->property("view").toString() == page) item->click();
                }
            }
            if (scanning && !window.findChild<QPushButton*>(QStringLiteral("sweepButton"))->isEnabled()) return;
            QWidget* target = &window;
            if (page == QStringLiteral("surface")) {
                auto* control = window.findChild<QPushButton*>(QStringLiteral("surfaceButton"));
                if (!control->isEnabled()) { app.exit(3); return; }
                if (++checks == 1) control->click();
                if (checks < 15) return;
                target = window.findChild<QWidget*>(QStringLiteral("berSurface"));
            }
            app.exit(target && target->grab().save(arguments.at(2)) ? 0 : 1);
        });
        QTimer::singleShot(15000, &app, [&app] { app.exit(2); });
        ready.start();
        return app.exec();
    }
    return app.exec();
}
