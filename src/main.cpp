#include "window.hpp"
#include "continuous_page.hpp"
#include "services.hpp"
#include "diagnostics.hpp"
#include "experiment.hpp"
#include "live_page.hpp"
#include "native_preview.hpp"
#include "av_container.hpp"
#include "av_playback.hpp"
#include "bilibili_live.hpp"
#include "capture_cadence_fixture.hpp"
#include "signal_panel.hpp"
#include "vector_scope.hpp"
#include "signal_report.hpp"
#include "signal_ui_check.hpp"
#include "eye_plot.hpp"

#ifdef PSKLAB_QT_MULTIMEDIA
#include "camera_capture.hpp"
#include "microphone_capture_fixture.hpp"
#include <QMediaDevices>
int checkMicrophoneCapture();
#endif

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPalette>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScreen>
#include <QTimer>
#include <QTemporaryDir>
#include <QtConcurrentRun>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

QString optionValue(const QStringList& options, const QString& key)
{
    const auto prefix = key + QLatin1Char('=');
    for (const auto& option : options) {
        if (option.startsWith(prefix)) return option.sliced(prefix.size());
    }
    return {};
}

bool applyLinkOptions(psk::LinkConfig& link, const QStringList& options)
{
    auto& r = link.radio;
    const auto model = optionValue(options, "fading");
    if (model == "rayleigh") r.model = psk::Fading::rayleigh;
    else if (model == "rician") r.model = psk::Fading::rician;
    else if (!model.isEmpty() && model != "none") return false;
    const auto number = [&](const QString& key, double& value) {
        const auto text = optionValue(options,key);
        if (text.isEmpty()) return true;
        bool ok = false;
        value = text.toDouble(&ok);
        return ok;
    };
    if (!number("rf-mhz",r.carrierMHz) || !number("speed-kmh",r.speedKmh)
        || !number("k-db",r.kDb) || !r.valid() || link.sampleRate <= 2*r.dopplerHz()) return false;
    auto& c=link.carrier;
    const auto mode=optionValue(options,"sync");
    if(mode=="closed") c.mode=psk::SyncMode::closed;
    else if(mode=="open") c.mode=psk::SyncMode::open;
    else if(!mode.isEmpty() && mode!="ideal") return false;
    if(!number("cfo-hz",c.hz) || !number("phase-deg",c.phaseDeg) || !number("clock-ppm",c.clockPpm)
       || !number("phase-noise",c.noiseDeg) || !number("drift-hz-s",c.driftHzPerS)
       || !number("phase-step",c.jumpDeg) || !number("pll-kp",c.kp) || !number("pll-ki",c.ki)
       || !c.valid()) return false;
    const auto modulation = optionValue(options, QStringLiteral("psk"));
    if (!modulation.isEmpty()) {
        bool ok = false;
        const int order = modulation.toInt(&ok);
        if (!ok || (order != 2 && order != 4 && order != 8)) return false;
        link.modulation = static_cast<psk::Psk>(order);
    }
    if (options.contains(QStringLiteral("adaptive"))) link.mode = psk::PhysicalLink::adaptiveOfdm;
    if (options.contains(QStringLiteral("single"))) link.mode = psk::PhysicalLink::singleCarrier;
    if (options.contains(QStringLiteral("fixed"))) link.mode = psk::PhysicalLink::fixedOfdm;
    if (options.contains(QStringLiteral("cuda"))) link.backend = psk::Backend::cuda;
    if (options.contains(QStringLiteral("poor-channel"))) link.sampleSnrDb = -8;
    if (options.contains(QStringLiteral("echo"))) link.echoGain = 0.45;
    if (options.contains(QStringLiteral("mild-echo"))) link.echoGain = 0.2;
    return true;
}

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

bool applyVectorTrigger(m8::Options& settings,const QStringList& options)
{
    const auto value=optionValue(options,"vector-trigger");
    if(value.isEmpty()) return true;
    if(value=="wrong") settings.vectorTrigger=2;
    else if(value=="loss") settings.vectorTrigger=4;
    else if(value=="reject") settings.vectorTrigger=8;
    else {
        bool ok=false;
        settings.evmLimit=value.toDouble(&ok);
        if(!ok || !(settings.evmLimit>=.01 && settings.evmLimit<=10000)) return false;
        settings.vectorTrigger=15;
    }
    return true;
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
    const auto options = arguments.mid(8);
    if (!applyLinkOptions(request.link, options)) return 2;
    const auto instrumentFile = optionValue(options, QStringLiteral("instrument"));
    if (!instrumentFile.isEmpty()) {
        request.instrument = std::make_shared<psk::SignalMonitor>();
        request.instrument->setActive(true);
    }
    if (!checkOutputPaths({request.input}, {request.output, request.output + QStringLiteral(".json"), instrumentFile})) return 2;
    m8::Options settings{options.contains("experiment-full") ? m8::Mode::full : m8::Mode::standard};
    if(!applyVectorTrigger(settings,options)) return 2;
    if (options.contains("experiment") || options.contains("experiment-full"))
        m8::Recorder::start(request,settings);
    else if(settings.vectorTrigger) return 2;
    const auto result = transferFile(request);
    if (!writeMediaReport(request.output + QStringLiteral(".json"), request, result)) return 3;
    if (request.instrument) {
        const auto snapshot = request.instrument->latest();
        if(snapshot) {
            auto copy=*snapshot;
            copy.carrierHistory=result.carrierHistory;
            QJsonObject view;
            if (options.contains("eye") && copy.samplesPerSymbol) {
                psk::EyeWindow eye;
                eye.update(copy,psk::EyeStage::decision,false,true,false);
                view=exportEye(eye);
                view.insert("kind","eye");
                eye.update(copy,psk::EyeStage::timed,false,true,false);
                view.insert("before_carrier",exportEye(eye));
            }
            if(options.contains("vector")) {
                VectorScope scope(nullptr,false);
                scope.accept(snapshot);
                view.insert("vector",scope.report());
                if(!view.contains("kind")) view.insert("kind","vector");
            }
            if(!writeSignalSnapshot(instrumentFile,copy,0,view)) return 3;
        } else if(result.written) return 3;
    }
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
    const bool captureJitter = flag("capture-jitter");
    const bool captureCadence = flag("capture-cadence");
    const auto microphoneGapOption = optionValue(options, QStringLiteral("capture-mic-gap"));
    const int microphoneGapMs = microphoneGapOption.toInt();
    request.liveInput = flag("live-url") || isBilibiliLiveLink(request.media.input);
    request.audio = flag("audio");
    request.headlessAudio = flag("headless-audio");
    request.avTiming = flag("av-timing");
    request.carrierTrial = flag("carrier-trial");
    request.outputDeviceName = optionValue(options,"speaker");
    request.testOutputRestart = flag("test-reopen");
    if ((!request.outputDeviceName.isEmpty() && (!request.audio || request.headlessAudio))
        || (request.testOutputRestart && (!syntheticInput || !request.carrierTrial || request.headlessAudio))) return 2;
    const auto outageOption = optionValue(options,"outage-ms");
    const int outageMs = outageOption.isEmpty() ? 180 : outageOption.toInt();
    const bool liveTrial=request.carrierTrial && request.liveInput;
    if (request.carrierTrial && ((!cameraInput && !syntheticInput && !liveTrial) || !request.audio
        || (liveTrial && (request.headlessAudio || !flag("preview-native") || outageMs>180))
        || !flag("preview") || !flag("av-timing") || flag("metrics-only")
        || (cameraInput && (request.media.input=="default" || optionValue(options,"mic").isEmpty()))
        || !(request.media.videoSeconds>=15 && request.media.videoSeconds<=600)
        || outageMs<100 || outageMs>2000)) return 2;
    request.metricsOnly = flag("metrics-only") || request.carrierTrial;
    const bool experimentRequested = flag("experiment") || flag("experiment-full") || flag("experiment-sync");
    m8::Options settings{flag("experiment-full") ? m8::Mode::full : m8::Mode::standard};
    if (flag("experiment-sync")) settings={m8::Mode::synchronized,7,6144};
    if(!applyVectorTrigger(settings,options) || (settings.vectorTrigger && !experimentRequested)) return 2;
    if (!flag("preview") && (flag("resources") || flag("probe-gateway"))) return 2;
    request.resourceTracking = flag("preview") && (flag("resources") || flag("probe-gateway") || experimentRequested);
    if (experimentRequested && (request.metricsOnly ||
        ((cameraInput || request.liveInput) && !flag("record-private")))) return 2;
    if (flag("replay-frames") && (!flag("preview") || request.metricsOnly)) return 2;
    const auto instrumentFile = optionValue(options, QStringLiteral("instrument"));
    const auto paintTrace = optionValue(options, QStringLiteral("display-trace"));
    const auto nativeTrace = optionValue(options, QStringLiteral("native-trace"));
    const bool desktopStamp = flag("desktop-stamp");
    if (!nativeTrace.isEmpty()) request.previewDecodeTrace = nativeTrace + QStringLiteral(".decode.csv");
    const bool forceNative = flag("preview-native") || !nativeTrace.isEmpty();
    const bool economy = flag("preview-economy") || !paintTrace.isEmpty();
    const bool windows = QGuiApplication::platformName() == QStringLiteral("windows");
    const bool fullscreen = flag("preview-fullscreen");
    const auto viewSizeOption = optionValue(options, QStringLiteral("preview-size"));
    const auto captureOption = optionValue(options, QStringLiteral("preview-snapshot"));
    bool captureIndexOk = false;
    const qint64 captureIndex = captureOption.isEmpty() ? -1 : captureOption.toLongLong(&captureIndexOk);
    QSize viewSize(720, 405);
    if (!viewSizeOption.isEmpty()) {
        const auto size = QRegularExpression(QStringLiteral("^(\\d{2,4})x(\\d{2,4})$")).match(viewSizeOption);
        if (!size.hasMatch() || size.captured(1).toInt() < 64 || size.captured(2).toInt() < 64
            || size.captured(1).toInt() > 7680 || size.captured(2).toInt() > 4320) return 2;
        viewSize = QSize(size.captured(1).toInt(), size.captured(2).toInt());
    }
    request.previewMarkers = flag("preview-markers");
    if ((cameraInput && syntheticInput) || ((cameraInput || syntheticInput) && !flag("preview"))
        || (request.liveInput && (cameraInput || syntheticInput))
        || (captureJitter && (!syntheticInput || !request.audio))
        || (!microphoneGapOption.isEmpty() && (!syntheticInput || !request.audio || !request.headlessAudio
            || (microphoneGapMs != 605 && microphoneGapMs != 1094)))
        || (captureCadence && (!syntheticInput || !request.audio || captureJitter
            || request.media.videoFps != captureCadenceFixture::targetFps
            || request.media.videoSeconds != captureCadenceFixture::seconds))
        || (!instrumentFile.isEmpty() && !flag("preview"))
        || (!paintTrace.isEmpty() && (!flag("preview") || request.audio || request.liveInput || cameraInput || syntheticInput))
        || (forceNative && (economy || (request.metricsOnly && !request.carrierTrial)))
        || ((forceNative || economy || fullscreen || request.previewMarkers || !captureOption.isEmpty() || !viewSizeOption.isEmpty()) && !flag("preview"))
        || (fullscreen && (!windows || !viewSizeOption.isEmpty()))
        || (!captureOption.isEmpty() && (!captureIndexOk || captureIndex < 0 || cameraInput || request.metricsOnly))
        || (request.previewMarkers && !forceNative)
        || (desktopStamp && (!windows || !liveTrial || nativeTrace.isEmpty() || request.previewMarkers
            || request.media.videoSeconds * request.media.videoFps > 65535))
        || ((request.headlessAudio || request.avTiming) && (!request.audio || !flag("preview")))
        || (request.metricsOnly && ((!cameraInput && !syntheticInput && !liveTrial) || !request.audio || !instrumentFile.isEmpty()
            || (!request.carrierTrial && !(request.media.videoSeconds > 0 && request.media.videoSeconds <= 10))))) return 2;
#ifndef PSKLAB_QT_MULTIMEDIA
    if (microphoneGapMs) return 2;
#endif
    const auto& output = request.media.output;
    const bool fileInput = !cameraInput && !syntheticInput && !request.liveInput;
    if (!checkOutputPaths(fileInput ? QStringList{request.media.input} : QStringList{},
            {output, output + QStringLiteral(".json"), instrumentFile, paintTrace, nativeTrace, request.previewDecodeTrace,
             request.avTiming ? output + QStringLiteral(".av-timing.csv") : QString{},
             flag("preview") && !cameraInput && !request.metricsOnly ? output + QStringLiteral(".png") : QString{}})) return 2;
    request.hardwareInput = flag("gpu-input") && !cameraInput && !syntheticInput;
    request.repeatFile = flag("loop");
    if (syntheticInput) {
        if (request.media.videoSeconds <= 0) return 2;
        request.media.input = QStringLiteral("synthetic-camera-frames");
        request.capture = std::make_shared<CaptureFrames>(request.media.videoFps, request.audio,
            std::llround(request.media.videoSeconds * 1000000));
        if (request.audio) {
            request.captureAudioRate = playbackSampleRate;
            request.captureAudioChannels = 1;
#ifdef PSKLAB_QT_MULTIMEDIA
            if (microphoneGapMs) {
                const auto format = microphoneFixtureFormat(microphoneGapMs);
                request.captureAudioRate = format.sampleRate();
                request.captureAudioChannels = format.channelCount();
            }
#endif
        }
    }
    request.workers = flag("cuda") ? 1 : 3;
    request.media.link.sampleSnrDb = 37;
    request.media.link.mode = psk::PhysicalLink::adaptiveOfdm;
    if (!applyLinkOptions(request.media.link, options)) return 2;
    if (liveTrial && request.media.link.carrier.mode!=psk::SyncMode::closed) return 2;
    if (!instrumentFile.isEmpty()) request.media.instrument = std::make_shared<psk::SignalMonitor>();

    const auto save = [&](const StreamResult& result) {
        diagnostics::streamFinished(request, result);
        if (request.media.experiment) request.media.experiment->finish(result.media,&result);
        if (!writeStreamReport(request.media.output + QStringLiteral(".json"), request, result)) return 3;
        return result.recovered && result.decoderOk && result.audio.error.isEmpty() && result.previewError.isEmpty() ? 0 : 1;
    };
    if (cameraInput) request.cameraInput = true;
#ifdef PSKLAB_QT_MULTIMEDIA
    std::unique_ptr<CameraCapture> camera;
    std::unique_ptr<QThread> fixtureMicrophone;
    std::unique_ptr<QThread> fixtureCamera;
    const auto stopFixtureDevices = [&] {
        for (auto* thread : {fixtureCamera.get(), fixtureMicrophone.get()}) {
            if (!thread) continue;
            thread->requestInterruption();
            thread->wait();
        }
    };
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
        if (!device.isNull()) {
            QAudioDevice microphone;
            if (request.audio) {
                const auto prefix = QStringLiteral("mic=");
                const auto selected = std::find_if(options.cbegin(), options.cend(), [&](const auto& option) {
                    return option.startsWith(prefix) && option.size() > prefix.size();
                });
                if (selected != options.cend()) {
                    const auto name = selected->sliced(prefix.size());
                    for (const auto& candidate : QMediaDevices::audioInputs())
                        if (candidate.description() == name) { microphone = candidate; break; }
                }
            }
            camera = std::make_unique<CameraCapture>(device, request, microphone);
        }
    }
#endif
    if (cameraInput && !request.capture) {
        StreamResult result;
        result.audioEnabled = request.audio;
        result.previewEnabled = true;
#ifdef PSKLAB_QT_MULTIMEDIA
        result.capture.error = QStringLiteral("找不到所选摄像头：%1").arg(request.media.input);
#else
        result.capture.error = QStringLiteral("此构建未启用 Qt Multimedia。");
#endif
        result.media.message = result.capture.error;
        return save(result);
    }
    const auto recordExperiment = [&] {
        if (!experimentRequested) return;
        m8::Recorder::start(request.media,settings,&request);
    };
    if (!flag("preview")) { recordExperiment(); return save(streamVideo(request)); }

    // The capture source owns its exact device-time boundary. Install the
    // same parameter mailbox as the interactive page after device selection.
    if (request.carrierTrial) request.controls=std::make_shared<LiveStreamControls>(request.media.link);
    if (liveTrial) request.controls->endUs.store(qRound64(request.media.videoSeconds*1e6));
    StreamDisplay display;
    display.resize(viewSize);
    display.setWindowTitle(request.carrierTrial ? QStringLiteral("PSK Lab · 同步实测 · %1 · %2")
        .arg(request.cameraName,carrierModeLabel(request.media.link.carrier.mode)) : QStringLiteral("PSK Lab · 连续接收端"));
    const bool pacedPreview = !request.audio && !request.capture && !request.liveInput
        && (!paintTrace.isEmpty() || windows);
    display.reset(pacedPreview ? request.media.videoFps : 0, !paintTrace.isEmpty(), captureIndex);
    if (fullscreen) display.showFullScreen();
    else display.show();
    const bool autoNative = windows && !economy && !request.metricsOnly
        && (!request.capture || (cameraInput && !request.avTiming))
        && (!request.liveInput || isBilibiliLiveLink(request.media.input));
    if ((forceNative || autoNative) && display.configureNative(windows, viewSize, !nativeTrace.isEmpty(), std::max<qint64>(0, captureIndex)))
        request.nativePreview = display.nativePreview();
    if (forceNative && !request.nativePreview) {
        StreamResult result;
        result.previewEnabled = true;
        result.audioEnabled = request.audio;
        display.recordPlayback(result, 0);
        result.media.message = result.previewFallback;
        return save(result);
    }
    if (desktopStamp) request.nativePreview->enableDesktopStamp();
    std::unique_ptr<SignalPanel> instrument;
    if (request.media.instrument) {
        instrument = std::make_unique<SignalPanel>(request.media.instrument, QFileInfo(instrumentFile).absolutePath(), &display);
        instrument->findChild<QComboBox*>(QStringLiteral("signalView"))->setCurrentIndex(
            flag("vector") ? 9 : flag("eye") ? 2 : request.media.link.carrier.mode==psk::SyncMode::ideal ? 1 : 8);
        if (fullscreen) {
            const auto available = display.screen()->availableGeometry();
            instrument->move(available.right() - instrument->width() - 24, available.bottom() - instrument->height() - 24);
        }
        instrument->show();
    }
    auto playback = std::make_shared<PlaybackBuffer>(request.audio);
    recordExperiment();
    auto trace = request.resourceTracking ? std::make_unique<resources::Trace>() : nullptr;
    const bool probeGateway = flag("probe-gateway");
    display.attachHistory(request, flag("replay-frames"));
    std::unique_ptr<AvPlayback> av;
    if (request.audio) av = std::make_unique<AvPlayback>(request);
    // Open the endpoint before starting either sensor, as in LivePage.
    if (request.carrierTrial && !av->prepareOutput()) {
        StreamResult failure;
        failure.audioEnabled = true;
        av->record(failure.audio);
        failure.media.message = av->error();
        return save(failure);
    }
    QFutureWatcher<StreamResult> watcher;
    std::atomic_bool stop{false};
    app.setQuitOnLastWindowClosed(false);
    QObject::connect(&app, &QApplication::lastWindowClosed, &app, [&] {
        stop = true;
#ifdef PSKLAB_QT_MULTIMEDIA
        if (request.metricsOnly && camera) camera->stop();
#endif
    });
    QTimer timer;
    QTimer captureProbe;
    QElapsedTimer fixtureClock;
    int generated = 0;
    if (syntheticInput) {
        const auto submitFixtureFrame = [&] {
            qint64 frameUs = -1, pcmEndUs = -1;
            if (request.audio) {
                const auto state = request.capture->deviceState();
                if (state != CaptureFrames::DeviceState::running) {
                    request.capture->finishDevices(state);
                    return false;
                }
                if (captureCadence) {
                    frameUs = captureCadenceFixture::frameStartUs(generated);
                    pcmEndUs = captureCadenceFixture::frameStartUs(generated + 1);
                } else {
                    frameUs = static_cast<qint64>(generated) * 1000000 / request.media.videoFps;
                    pcmEndUs = (static_cast<qint64>(generated) + 1) * 1000000 / request.media.videoFps;
                }
                if (pcmEndUs > fixtureClock.nsecsElapsed() / 1000) return true;
            }
            QImage picture(640, 360, QImage::Format_ARGB32);
            picture.fill(QColor("#162a40"));
            QPainter painter(&picture);
            painter.fillRect((generated * 4) % 540, 128, 100, 102, QColor("#45d5c8"));
            if (request.audio) {
                const auto fps = request.media.videoFps;
                const qint64 start = captureCadence ? frameUs * playbackSampleRate / 1000000
                    : static_cast<qint64>(generated) * playbackSampleRate / fps;
                const qint64 end = captureCadence ? pcmEndUs * playbackSampleRate / 1000000
                    : (static_cast<qint64>(generated) + 1) * playbackSampleRate / fps;
                const auto isPulse = [](qint64 sample) {
                    const auto phase = sample % playbackSampleRate;
                    return phase >= playbackSampleRate / 4 && phase < playbackSampleRate * 3 / 8;
                };
                painter.fillRect(16, 16, 64, 64, isPulse(start) ? Qt::white : Qt::black);
                if (generated >= 2) {
                    painter.end();
                    const auto deviceUs = captureCadence ? captureCadenceFixture::deviceUs(generated)
                        : frameUs - (captureJitter && generated % 12 == 7 ? 18500 : 0);
                    const auto arrivedUs = captureCadence ? captureCadenceFixture::arrivalUs(generated) : frameUs;
                    request.capture->submit(std::move(picture), deviceUs, arrivedUs);
                }
                if (!microphoneGapMs) {
                    QByteArray pcm((end - start) * 2, Qt::Uninitialized);
                    auto* wave = reinterpret_cast<qint16*>(pcm.data());
                    for (qint64 sample = start; sample < end; ++sample)
                        wave[sample - start] = isPulse(sample) ? static_cast<qint16>(6000 * std::sin(sample * 0.1308996939)) : 0;
                    request.capture->submitAudio(std::move(pcm), playbackSampleRate, 1, pcmEndUs);
                }
            } else {
                painter.end();
                request.capture->submit(std::move(picture));
            }
            ++generated;
            return true;
        };
        request.capture->startDevices();
        fixtureClock.start();
#ifdef PSKLAB_QT_MULTIMEDIA
        if (microphoneGapMs) {
            fixtureMicrophone.reset(createMicrophoneFixture(request.capture, microphoneGapMs));
            // The synthetic camera has a producer of its own, as does the microphone.
            fixtureCamera.reset(QThread::create([submitFixtureFrame, capture = request.capture] {
                while (!QThread::currentThread()->isInterruptionRequested() && !capture->sealed() && submitFixtureFrame())
                    QThread::msleep(3);
            }));
            fixtureMicrophone->start();
            fixtureCamera->start();
        }
#endif
        if (!microphoneGapMs) {
            captureProbe.setTimerType(Qt::PreciseTimer);
            QObject::connect(&captureProbe, &QTimer::timeout, &display, [submitFixtureFrame, &captureProbe] {
                if (!submitFixtureFrame()) captureProbe.stop();
            });
            captureProbe.start(request.audio ? 4 : std::max(4, 1000 / std::max(1, request.media.videoFps)));
        }
    }
    timer.setTimerType(Qt::PreciseTimer);
    QElapsedTimer trialClock;
    QJsonArray observations;
    int stage=0;
    qint64 nextSample=0;
    qint64 nextProgress=0, faultAt=-1;
    quint64 rejectedBeforeFault=0;
    const auto observeTrial=[&](bool finished) {
        if (!request.carrierTrial || !display.presentedFrames()) return;
        if (!trialClock.isValid()) trialClock.start();
        const auto wire=request.controls->link();
        const auto t=trialClock.elapsed();
        const auto span=qRound64((request.media.videoSeconds-3)*1000);
        const auto start=span*3/5;
        // A wall clock is essential. Waiting for a decoded frame to end an
        // outage would strand the receiver precisely when all packets fail.
        const qint64 times[]{span/10,span*3/10,span*9/20,start,start+outageMs,span*17/20};
        const auto stats=playback->stats();
        const auto& h=stats.media.carrierHistory;
        bool change=stage<6 && t>=times[stage] && !finished;
        if (liveTrial && stage==4)
            change=!finished && t-faultAt>=outageMs && (h.rejected>rejectedBeforeFault || t-faultAt>=800);
        if (!change && !finished && t<nextSample) return;
        if (change) {
            auto link=wire.config;
            auto& c=link.carrier;
            const bool open=c.mode==psk::SyncMode::open;
            switch (++stage) {
            case 1: c.hz=open?1:12000; c.phaseDeg=open?0:35; break;
            case 2: c.jumpDeg=open?.2:65; break;
            case 3: c.hz=open?-1:-6500; c.jumpDeg=open?-.2:-65; break;
            case 4: c.hz=.75*link.sampleRate/80; c.jumpDeg=65; break;
            case 5: c.hz=open?0:12000; c.jumpDeg=0; break;
            case 6: c.hz=c.phaseDeg=c.jumpDeg=0; break;
            }
            if (liveTrial) {
                // Apply the same control mailbox as the interactive panel.
                // The outage ends on the wall clock, even if video stalls.
                constexpr double snr[]{37,32,34,37,-8,37,37};
                link.sampleSnrDb=snr[stage];
                if (stage==4) {
                    faultAt=t;
                    rejectedBeforeFault=h.rejected;
                }
            }
            request.controls->setLink(link);
        }
        if (liveTrial && (change || finished || t>=nextProgress)) {
            const auto current=request.controls->link().config;
            display.setWindowTitle(QStringLiteral("PSK Lab · %1 · %2 %3 km/h · %4 dB · %5 s · 拒收 %6 / 补回 %7")
                .arg(current.mode==psk::PhysicalLink::singleCarrier ? "BPSK" : "OFDM")
                .arg(current.radio.model==psk::Fading::rayleigh ? QStringLiteral("瑞利") :
                    current.radio.model==psk::Fading::rician ? QStringLiteral("莱斯") : QStringLiteral("无衰落"))
                .arg(current.radio.speedKmh).arg(current.sampleSnrDb).arg(t/1000)
                .arg(h.rejected).arg(stats.repairedPackets));
            std::fprintf(stderr,"trial ms=%lld stage=%d video=%lld pcm=%lld lost=%llu relocked=%llu rejected=%llu repaired=%llu\n",
                static_cast<long long>(t),stage,static_cast<long long>(display.presentedFrames()),
                static_cast<long long>(av->sinkFrames()),static_cast<unsigned long long>(h.losses),
                static_cast<unsigned long long>(h.relocks),static_cast<unsigned long long>(h.rejected),
                static_cast<unsigned long long>(stats.repairedPackets));
            std::fflush(stderr);
            nextProgress=t+5000;
        }
        observations.append(QJsonObject{{"ms",t},{"stage",stage},{"video",qint64(display.presentedFrames())},
            {"pcm",av->audioFrames()},{"processed",av->sinkFrames()},{"nonzero",av->signalFrames()},
            {"decoded",stats.media.decodedFrames},{"packets",qint64(h.packets)},{"lost",qint64(h.losses)},
            {"relocked",qint64(h.relocks)},{"rejected",qint64(h.rejected)}});
        nextSample=t+((t>=start-1000 && t<=start+outageMs+2500)?(liveTrial?10:40):500);
    };
    bool nativeClock = false;
    const auto pollPlayback = [&] {
        const bool finished = watcher.isFinished();
#ifdef PSKLAB_QT_MULTIMEDIA
        // Desktop trials have a real, prefilled playback tail. Closing the
        // camera here can block this GUI thread for hundreds of milliseconds.
        // Sealed inputs already reject new frames. Close after drain below.
        if (request.metricsOnly && !request.carrierTrial && camera
            && (finished || request.capture->sealed())) camera->stop();
#endif
        bool drained = false;
        if (av) {
            drained = av->poll(*playback, display, finished) && display.traceTailReady();
            if (av->failed()) stop = true;
        } else {
            display.displayPending(*playback, finished);
            drained = playback->empty() && display.traceTailReady();
        }
        if (!display.previewError().isEmpty()) stop = true;
        observeTrial(finished && drained);
        if (trace && !(finished && drained)) trace->poll(request,*playback,display,av.get(),probeGateway);
        if (finished && drained) {
            timer.stop();
            display.stopNativeClock();
            captureProbe.stop();
#ifdef PSKLAB_QT_MULTIMEDIA
            if (camera) camera->stop();
            stopFixtureDevices();
#endif
            auto result = watcher.result();
            result.carrierTrialSamples=std::move(observations);
#ifdef PSKLAB_QT_MULTIMEDIA
            if (camera || fixtureMicrophone) result.capture = request.capture->stats();
#endif
            display.recordPlayback(result, playback->dropped());
            if (trace) trace->poll(request,*playback,display,av.get(),probeGateway,&result);
            if (av) av->record(result.audio);
            const bool snapshotOk = result.presentedFrames == 0 || cameraInput || request.metricsOnly
                || display.snapshot().save(request.media.output + QStringLiteral(".png"));
            auto status = save(result);
            if (!snapshotOk && (request.nativePreview || captureIndex >= 0) && status == 0) status = 3;
            if (!paintTrace.isEmpty() && !display.writePaintTrace(paintTrace)) status = 3;
            if (!nativeTrace.isEmpty() && (!display.writeNativeTrace(nativeTrace)
                || !result.previewDecoder.value(QStringLiteral("trace_written")).toBool())) status = 3;
            if (instrument) {
                instrument->refresh();
                if (request.media.instrument->latest() && !instrument->exportSnapshot(instrumentFile)) status = 3;
                if (!request.media.instrument->latest() && status == 0) status = 3;
            }
            app.exit(status);
        } else if (pacedPreview && !nativeClock) {
            timer.start(display.nextPreviewPollMs());
        }
    };
    QObject::connect(&timer, &QTimer::timeout, &display, pollPlayback);
    nativeClock = display.startNativeClock(pollPlayback);
    timer.setSingleShot(pacedPreview);
    if (!nativeClock) timer.start(request.audio ? (request.nativePreview ? 2 : 4)
        : pacedPreview ? display.nextPreviewPollMs() : previewPollIntervalMs(request.media.videoFps));
    watcher.setFuture(QtConcurrent::run([request, playback, &stop] {
        return streamVideo(request, [playback](TimedCaptureFrame frame, const StreamResult& stats) {
            playback->update(std::move(frame), stats);
        }, [&stop] { return stop.load(); });
    }));
#ifdef PSKLAB_QT_MULTIMEDIA
    if (camera) QTimer::singleShot(0, &display, [&camera] { camera->start(); });
#endif
    const auto status = app.exec();
#ifdef PSKLAB_QT_MULTIMEDIA
    stopFixtureDevices();
#endif
    return status;
}

} // namespace

static int runLab(QApplication& app)
{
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
    if (arguments.value(1) == QStringLiteral("--test-av-timing")) return checkAvTiming();
    if (arguments.value(1) == "--test-services") return mux::checkServices(arguments.value(2),arguments.value(3));
    if (arguments.value(1) == QStringLiteral("--test-bilibili-live")) {
        if (arguments.size() == 2) return checkBilibiliLiveResolver();
        if (arguments.size() != 4) return 2;
        const auto resolved = resolveBilibiliLive(arguments.at(2));
        const QJsonObject info{{"room_id", resolved.roomId}, {"format", resolved.format},
                               {"resolved", !resolved.stream.isEmpty()}, {"error", resolved.error}};
        QSaveFile report(arguments.at(3));
        const auto data = QJsonDocument(info).toJson();
        if (!report.open(QIODevice::WriteOnly) || report.write(data) != data.size() || !report.commit()) return 3;
        return resolved.stream.isEmpty() ? 1 : 0;
    }
#ifdef PSKLAB_QT_MULTIMEDIA
    if (arguments.value(1) == QStringLiteral("--test-microphone-capture")) return checkMicrophoneCapture();
    if (arguments.value(1) == QStringLiteral("--test-camera-format")) return checkCameraFormatChoice();
#endif
    if (arguments.value(1) == QStringLiteral("--live")) return liveExperiment(app, arguments);
    if (arguments.value(1) == QStringLiteral("--quality") && arguments.size() == 5) {
        if (!checkOutputPaths({arguments.at(2), arguments.at(3)}, {arguments.at(4)})) return 2;
        const auto result = measureQuality(arguments.at(2), arguments.at(3), QFileInfo(arguments.at(4)).absolutePath());
        if (!result.error.isEmpty()) diagnostics::failure("quality", result.error);
        return writeQualityReport(arguments.at(4), result) && result.error.isEmpty() ? 0 : 1;
    }
    Window window;
    if (arguments.size()==1 || arguments.value(1)=="--test-continuous-ui") window.openEngineering();
    window.show();
    if (arguments.value(1)=="--test-continuous-ui") return checkContinuousPage(window,arguments.value(2));
    if (arguments.value(1)=="--test-passband-dsp") return checkPassbandDsp(window,arguments.value(2));
    if (arguments.value(1)=="--test-business-symbols")
        return checkBusinessSymbols(window,arguments.value(2),arguments.value(3),arguments.value(4));
    if (arguments.value(1) == "--test-channel-ui") return checkSharedChannel(window,arguments.value(2),arguments.value(3),arguments.value(4)=="adaptive");
    if (arguments.value(1) == "--test-symbol-ui") return checkFileSymbols(window,arguments.value(2),arguments.value(3),arguments.value(4)=="cuda");
    if (arguments.value(1) == "--test-resources-ui") return resources::check(window,arguments.value(2));
    if (arguments.value(1) == "--test-services-ui") return mux::checkUi(window,arguments.value(2));
    if (arguments.value(1) == "--experiment-capture-check" && arguments.size() == 5) {
        window.findChild<QComboBox*>("m8Recording")->setCurrentIndex(1);
        return checkReplayCapture(window,arguments.at(2),arguments.at(3),arguments.at(4).toInt());
    }
    if (arguments.value(1) == "--experiment-ui-check" && arguments.size() == 4)
        return m8::checkWorkspace(window,arguments.at(2),arguments.at(3));
    if (arguments.value(1) == "--experiment-eye-check" && arguments.size() == 3)
        return m8::checkWorkspace(window,arguments.at(2),{});
    if (arguments.value(1) == "--experiment-vector-check" && arguments.size() == 4)
        return m8::checkVectors(window,arguments.at(2),arguments.at(3));
    if (arguments.value(1) == "--experiment-sync-check" && (arguments.size() == 4 || arguments.size() == 5))
        return m8::checkSync(window,arguments.at(2),arguments.at(3),arguments.value(4));
    if (arguments.value(1) == "--experiment" && arguments.size() == 3) {
        window.selectPage(4);
        m8::open(window,arguments.at(2));
    }
    if (arguments.value(1) == QStringLiteral("--replay-log") && arguments.size() == 3)
        diagnostics::openReplay(window, arguments.at(2));
    if (arguments.value(1) == QStringLiteral("--replay-capture-check") && arguments.size() == 5)
        return checkReplayCapture(window, arguments.at(2), arguments.at(3), arguments.at(4).toInt());
    if (arguments.value(1) == QStringLiteral("--replay-ui-check") && arguments.size() == 4)
        return checkReplayImport(window, arguments.at(2), arguments.at(3));
    if (arguments.value(1) == QStringLiteral("--runtime-log-ui")) return checkRuntimeLog(window);
    if (arguments.value(1) == QStringLiteral("--instrument-ui")) {
        if (arguments.size()>2) return checkSignalPanel(window, arguments.at(2));
        QTemporaryDir dir(QCoreApplication::applicationDirPath()+"/instrument-test-XXXXXX");
        return dir.isValid() ? checkSignalPanel(window,dir.path()) : 2;
    }
    if (arguments.value(1) == "--carrier-ui" && arguments.size()==4)
        return checkCarrierControls(window,arguments.at(2),arguments.at(3));
    if (arguments.value(1) == "--live-gap-ui" && arguments.size()==4)
        return checkCarrierControls(window,arguments.at(2),arguments.at(3),true);
    if (arguments.value(1) == QStringLiteral("--spectrum-study-ui")) return checkSpectrumStudy(window, arguments.value(2));
    if (arguments.value(1) == QStringLiteral("--live-controls-ui") && arguments.size() == 4)
        return checkLiveControls(window, arguments.at(2), arguments.at(3));
    if (arguments.value(1) == QStringLiteral("--auto-bitrate-ui") && (arguments.size() == 4 || arguments.size() == 5)) {
        const auto duration = arguments.size() == 5 ? arguments.at(4).toInt() : 18;
        if (duration < 18 || duration > 600) return 2;
        return checkAutoBitrate(window, arguments.at(2), arguments.at(3), duration);
    }
    if (arguments.value(1) == QStringLiteral("--media-ui") && (arguments.size() == 6 || arguments.size() == 7)) {
        bool presetOk = false;
        const int preset = arguments.size() == 7 ? arguments.at(6).toInt(&presetOk) : -1;
        if (arguments.size() == 7 && (!presetOk || preset < 0 || preset > 4)) return 2;
        app.setQuitOnLastWindowClosed(false);
        QTimer::singleShot(0, &window, [&] {
            const int status = checkMediaUi(window, arguments.at(2), arguments.at(3), arguments.at(4), arguments.at(5), preset);
            window.close();
            QTimer::singleShot(0, &app, [&app, status] { app.exit(status); });
        });
        return app.exec();
    }
    if (arguments.value(1) == QStringLiteral("--pdf-preview-check") && arguments.size() == 4)
        return checkPdfPreview(window, arguments.at(2), arguments.at(3));
    if (arguments.value(1) == QStringLiteral("--comparison-check") && arguments.size() == 5)
        return checkComparison(window, arguments.at(2), arguments.at(3), arguments.at(4));
    if (arguments.value(1) == QStringLiteral("--received-video-check") && arguments.size() == 4)
        return checkReceivedVideo(window, arguments.at(2), arguments.at(3));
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
                } else if (page == QStringLiteral("instrument")) {
                    window.findChild<QPushButton*>(QStringLiteral("signalPanelButton"))->click();
                } else if (page == QStringLiteral("filters")) {
                    const auto buttons = window.findChildren<QPushButton*>();
                    for (auto* item : buttons) if (item->property("view").toString() == page) item->click();
                }
            }
            if (scanning && !window.findChild<QPushButton*>(QStringLiteral("sweepButton"))->isEnabled()) return;
            QWidget* target = &window;
            if (page == QStringLiteral("instrument")) target = window.findChild<QWidget*>(QStringLiteral("globalSignalPanel"));
            if (page == QStringLiteral("surface")) {
                const auto* surface = window.findChild<QWidget*>(QStringLiteral("berSurface"));
                if (!surface || !surface->isVisible() || surface->isWindow()) { app.exit(3); return; }
                if (++checks < 15) return;
            }
            app.exit(target && target->grab().save(arguments.at(2)) ? 0 : 1);
        });
        QTimer::singleShot(15000, &app, [&app] { app.exit(2); });
        ready.start();
        return app.exec();
    }
    return app.exec();
}

int main(int argc, char** argv)
{
    qputenv("CUDA_CACHE_DISABLE", "1");
    qputenv("QSG_RHI_SHADER_DISK_CACHE", "0");
    QApplication app(argc, argv);
    diagnostics::initialize();
    try {
        const int status = runLab(app);
        if (status) diagnostics::failure("application.exit", QStringLiteral("程序返回非零状态"),
            {{"exit_code", status}});
        return status;
    } catch (const std::exception& e) {
        diagnostics::failure("application.exception", QString::fromUtf8(e.what()));
        return 1;
    }
}
