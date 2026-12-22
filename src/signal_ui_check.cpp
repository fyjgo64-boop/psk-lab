#include "signal_ui_check.hpp"
#include "fir_inspector.hpp"
#include "diagnostics.hpp"
#include "replay.hpp"
#include "live_page.hpp"
#include "window.hpp"
#include "file_symbols.hpp"
#include "live_symbols.hpp"
#include <QTableWidget>
#include "signal_panel.hpp"
#include "vector_scope.hpp"
#include "bilibili_live.hpp"
#include "experiment.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QDoubleSpinBox>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSlider>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QWheelEvent>

#ifdef PSKLAB_QT_MULTIMEDIA
#include "video_compare.hpp"
#include <QAudioOutput>
#include <QMediaPlayer>
#include <QVideoFrame>
#include <QVideoSink>
#endif

#include <cstdio>

namespace {

template <typename Predicate> bool waitFor(Predicate ready, int timeout = 10000)
{
    if (ready()) return true;
    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] { if (ready()) loop.quit(); });
    QTimer::singleShot(timeout, &loop, &QEventLoop::quit);
    poll.start(20);
    loop.exec();
    return ready();
}

template <typename Widget> Widget* control(QWidget& parent, const char* name)
{
    return parent.findChild<Widget*>(QString::fromLatin1(name));
}

#ifdef PSKLAB_QT_MULTIMEDIA
bool checkComparisonEnd(VideoCompare& comparison)
{
    auto* original = comparison.findChild<QMediaPlayer*>(QStringLiteral("comparisonOriginalPlayer"));
    auto* received = comparison.findChild<QMediaPlayer*>(QStringLiteral("comparisonReceivedPlayer"));
    auto* play = control<QPushButton>(comparison, "comparisonPlay");
    auto* timeline = control<QSlider>(comparison, "comparisonTimeline");
    original->audioOutput()->setMuted(true);
    if (!waitFor([&] { return original->isSeekable() && original->duration() > 3000
        && received->isSeekable() && received->duration() >= original->duration() - 1000; }, 25000)) return false;
    const auto nearEnd = original->duration() - 2500;
    timeline->setValue(qRound(double(nearEnd) / original->duration() * timeline->maximum()));
    play->click();
    if (!waitFor([&] {
        return original->videoSink()->videoFrame().startTime() / 1000 >= nearEnd - 100
            && received->videoSink()->videoFrame().startTime() / 1000 >= nearEnd - 100;
    }) || !waitFor([&] { return original->mediaStatus() == QMediaPlayer::EndOfMedia; })) return false;
    std::fprintf(stderr, "Comparison decoded the tail and reached end-of-media. Source %lld ms, recovered %lld ms.\n",
        static_cast<long long>(original->duration()), static_cast<long long>(received->duration()));
    return true;
}
#endif

} // namespace

int checkLiveControls(Window& window, const QString& directory, const QString& video)
{
    const QDir output(directory);
    const QUrl url(video);
    const bool loopback = url.scheme() == QStringLiteral("http") && url.host() == QStringLiteral("127.0.0.1");
    if ((!loopback && !QFileInfo(video).isFile()) || directory.isEmpty() || !QDir().mkpath(directory)
        || !waitFor([&] { return window.hasRun(); })) return 2;
    window.selectPage(3);
    auto* page = static_cast<LivePage*>(control<QWidget>(window, "livePage"));
    auto* input = control<QLineEdit>(*page, "liveInput");
    auto* destination = control<QLineEdit>(*page, "liveOutput");
    auto* start = control<QPushButton>(*page, "liveStart");
    auto* preset = control<QComboBox>(*page, "livePreset");
    auto* codec = control<QComboBox>(*page, "liveCodec");
    auto* sampleRate = control<QComboBox>(*page, "liveSampleRate");
    auto* link = control<QComboBox>(*page, "liveLink");
    auto* bitrate = control<QSpinBox>(*page, "liveBitrate");
    auto* autoBitrate = control<QCheckBox>(*page, "liveAutoBitrate");
    auto* seconds = control<QSpinBox>(*page, "liveSeconds");
    auto* snr = control<QDoubleSpinBox>(*page, "liveSnr");
    auto* echo = control<QDoubleSpinBox>(*page, "liveEcho");
    auto* fec = control<QCheckBox>(*page, "liveFec");
    auto* hardware = control<QCheckBox>(*page, "liveHardwareInput");
    auto* audio = control<QCheckBox>(*page, "liveAudio");
    auto* preview = control<QComboBox>(*page, "livePreviewMode");
    auto* display = static_cast<StreamDisplay*>(control<QWidget>(*page, "liveReceivedDisplay"));
    const auto target = output.absoluteFilePath(QStringLiteral("controls.mkv"));
    if (QFileInfo::exists(target)) return 2;
    if (loopback) {
        auto* source = control<QComboBox>(*page, "liveSource");
        source->setCurrentIndex(source->findData(QStringLiteral("live-url")));
        input->setText(video);
    } else {
        input->setText(QFileInfo(video).absoluteFilePath());
    }
    destination->setText(target);
    autoBitrate->setChecked(false);
    preset->setCurrentIndex(0);
    seconds->setValue(6);
    preview->setCurrentIndex(2);
    const auto report = [&] {
        QSaveFile file(output.filePath(QStringLiteral("live-controls.json")));
        const auto data = QJsonDocument(page->runReport()).toJson();
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
    };
    const auto fail = [&](int code) {
        std::fprintf(stderr, "Live controls failed at stage %d. %s\n", code,
            qPrintable(control<QLabel>(*page, "liveState")->text()));
        if (page->running()) page->requestStop();
        waitFor([&] { return !page->running(); }, 22000);
        report();
        return code;
    };
    start->click();
    if (!waitFor([&] { return display->presentedFrames() >= 30; }) || !page->running()) return fail(3);
    for (auto* widget : std::initializer_list<QWidget*>{preset, codec, sampleRate, link, bitrate, autoBitrate, seconds, snr, echo, fec, hardware, audio, preview}) {
        if (!widget->isEnabled()) return fail(4);
    }
    link->setCurrentIndex(1);
    sampleRate->setCurrentIndex(sampleRate->findData(8));
    snr->setValue(34);
    echo->setValue(0.05);
    fec->setChecked(false);
    seconds->setValue(0);
    if (!waitFor([&] { return display->presentedFrames() >= 85; }) || destination->text() != target) return fail(5);

    preset->setCurrentIndex(1);
    codec->setCurrentIndex(1);
    bitrate->setValue(1500);
    hardware->setChecked(true);
    audio->setChecked(true);
    preview->setCurrentIndex(1);
    const auto second = output.absoluteFilePath(QStringLiteral("controls-002.mkv"));
    if (!waitFor([&] { const auto size = display->previewFrameSize();
            return destination->text() == second && size.width() > 0 && size.height() > 0
            && size.width() <= 1280 && size.height() <= 720 && (size.width() == 1280 || size.height() == 720)
        && display->presentedFrames() >= 125; }, 20000)) return fail(6);

    audio->setChecked(false);
    preview->setCurrentIndex(2);
    const auto third = output.absoluteFilePath(QStringLiteral("controls-003.mkv"));
    if (!waitFor([&] { return destination->text() == third && display->previewFrameSize() == QSize(480, 270); }, 20000)) return fail(7);
    const auto completed = page->runReport().value("segments").toArray();
    if (completed.size() != 2) return fail(7);
    const auto previous = completed.last().toObject();
    const auto elapsedUs = previous.value("session_start_us").toInteger() + previous.value("media_duration_us").toInteger();
    const int targetSeconds = static_cast<int>(elapsedUs / 1000000) + 5;
    seconds->setValue(targetSeconds);
    if (!waitFor([&] { return !page->running(); }, 15000) || !report()) return fail(8);

    const auto segments = page->runReport().value("segments").toArray();
    if (segments.size() != 3) return fail(9);
    qint64 position = 0;
    for (const auto& entry : segments) {
        const auto segment = entry.toObject();
        if (!segment.value("written").toBool() || !segment.value("recovered").toBool()
            || segment.value("session_start_us").toInteger() != position
            || segment.value("tx_sha256") != segment.value("rx_sha256")) return fail(9);
        position += segment.value("media_duration_us").toInteger();
    }
    const auto firstPart = segments.at(0).toObject();
    const auto revisions = firstPart.value("link_changes").toArray();
    const auto updated = revisions.isEmpty() ? QJsonObject{} : revisions.last().toObject();
    const auto secondPart = segments.at(1).toObject();
    const auto thirdPart = segments.at(2).toObject();
    if (updated.value("first_packet").toInteger() <= 0 || updated.value("link").toInt() != 1
        || updated.value("sample_rate_hz").toDouble() != 8000000 || updated.value("snr_db").toDouble() != 34
        || updated.value("echo_gain").toDouble() != 0.05 || updated.value("fec").toBool(true)
        || secondPart.value("codec").toString() != QStringLiteral("AV1") || secondPart.value("requested_video_kbps").toInt() != 1500
        || !secondPart.value("hardware_input").toBool() || secondPart.value("preview_mode").toString() != QStringLiteral("native")
        || secondPart.value("audio").toObject().value("decoded_sample_frames").toInteger() <= 0
        || thirdPart.contains("audio") || thirdPart.value("preview_mode").toString() != QStringLiteral("economy")
        || !thirdPart.value("duration_reached").toBool() || position < targetSeconds * 1000000LL
        || position > targetSeconds * 1000000LL + 1000000) return fail(10);
#ifdef PSKLAB_QT_MULTIMEDIA
    if (!loopback) {
        control<QPushButton>(*page, "liveCompare")->click();
        auto* view = static_cast<VideoCompare*>(control<QDialog>(window, "videoCompare"));
        if (!view) return fail(11);
        auto* original = view->findChild<QMediaPlayer*>(QStringLiteral("comparisonOriginalPlayer"));
        auto* received = view->findChild<QMediaPlayer*>(QStringLiteral("comparisonReceivedPlayer"));
        auto* slider = control<QSlider>(*view, "comparisonTimeline");
        if (!waitFor([&] { return original->isSeekable() && original->duration() > 0 && received->isSeekable(); }, 15000))
            return fail(12);
        for (int i : {0, 2, 1, 0}) {
            const auto part = segments.at(i).toObject();
            const auto startMs = part.value("session_start_us").toInteger() / 1000;
            const auto middle = startMs + part.value("media_duration_us").toInteger() / 2000;
            slider->setValue(qRound(double(middle) / original->duration() * slider->maximum()));
            if (!waitFor([&] {
                return QFileInfo(view->activeSegmentPath()) == QFileInfo(part.value("output").toString()) && received->isSeekable()
                    && qAbs(received->position() - (middle - startMs)) < 150;
            }, 12000)) {
                std::fprintf(stderr, "Segment %d seek %lld ms, original %lld, local %lld (expected %lld), seekable %d, file %s\n",
                    i, middle, original->position(), received->position(), middle - startMs,
                    received->isSeekable(), qPrintable(view->activeSegmentPath()));
                return fail(13 + i);
            }
        }
        view->close();
        auto* quality = control<QPushButton>(*page, "liveQuality");
        quality->click();
        if (!waitFor([&] { return quality->isEnabled(); }, 45000) || !report()) return fail(16);
        const auto measured = page->runReport().value("quality").toObject();
        int frames = 0;
        for (const auto& segment : segments) frames += segment.toObject().value("decoded_frames").toInt();
        if (measured.value("segments").toArray().size() != 3 || measured.value("frames").toInt() != frames)
            return fail(17);
    }
#endif
    return 0;
}

int checkAutoBitrate(Window& window, const QString& directory, const QString& video, int durationSeconds)
{
    const QDir output(directory);
    const QUrl url(video);
    const bool loopback = url.scheme() == QStringLiteral("http") && url.host() == QStringLiteral("127.0.0.1");
    if ((!loopback && !QFileInfo(video).isFile()) || directory.isEmpty() || !QDir().mkpath(directory)
        || !waitFor([&] { return window.hasRun(); })) return 2;
    auto* modulation = control<QComboBox>(window, "courseModulation");
    modulation->setCurrentIndex(modulation->findData(static_cast<int>(psk::Psk::bpsk)));
    window.selectPage(3);
    auto* page = static_cast<LivePage*>(control<QWidget>(window, "livePage"));
    auto* input = control<QLineEdit>(*page, "liveInput");
    auto* destination = control<QLineEdit>(*page, "liveOutput");
    auto* start = control<QPushButton>(*page, "liveStart");
    auto* bitrate = control<QSpinBox>(*page, "liveBitrate");
    auto* autoBitrate = control<QCheckBox>(*page, "liveAutoBitrate");
    auto* sampleRate = control<QComboBox>(*page, "liveSampleRate");
    auto* display = static_cast<StreamDisplay*>(control<QWidget>(*page, "liveReceivedDisplay"));
    const auto segmentPath = [&](const QString& name) { return output.absoluteFilePath(name + QStringLiteral(".mkv")); };
    const auto segments = [&] {
        const auto report = page->runReport();
        if (report.contains("segments")) return report.value("segments").toArray();
        return report.value("written").toBool() ? QJsonArray{report} : QJsonArray{};
    };
    const auto save = [&] {
        QSaveFile report(output.filePath(QStringLiteral("auto-bitrate.json")));
        const auto data = QJsonDocument(page->runReport()).toJson();
        return report.open(QIODevice::WriteOnly) && report.write(data) == data.size() && report.commit();
    };
    const auto fail = [&](int code) {
        std::fprintf(stderr, "Automatic bitrate failed at stage %d. %s\n", code,
            qPrintable(control<QLabel>(*page, "liveState")->text()));
        if (page->running()) page->requestStop();
        waitFor([&] { return !page->running(); }, 22000);
        save();
        return code;
    };
    if (QFileInfo::exists(segmentPath(QStringLiteral("adaptive"))) || !autoBitrate->isChecked()) return 2;
    if (loopback) {
        auto* source = control<QComboBox>(*page, "liveSource");
        source->setCurrentIndex(source->findData(QStringLiteral("live-url")));
    }
    input->setText(loopback ? video : QFileInfo(video).absoluteFilePath());
    destination->setText(segmentPath(QStringLiteral("adaptive")));
    control<QComboBox>(*page, "livePreset")->setCurrentIndex(1);
    control<QComboBox>(*page, "liveLink")->setCurrentIndex(0);
    control<QComboBox>(*page, "livePreviewMode")->setCurrentIndex(2);
    control<QCheckBox>(*page, "liveAudio")->setChecked(true);
    control<QCheckBox>(*page, "liveHardwareInput")->setChecked(true);
    control<QSpinBox>(*page, "liveSeconds")->setValue(durationSeconds);
    sampleRate->setCurrentIndex(sampleRate->findData(24));
    bitrate->setValue(8000);
    start->click();
    const auto secondPath = segmentPath(QStringLiteral("adaptive-002"));
    if (!waitFor([&] { return !page->running() || (destination->text() == secondPath && display->presentedFrames() >= 45); }, 20000)
        || !page->running() || bitrate->value() != 8000 || !autoBitrate->isEnabled()) return fail(3);
    const auto first = segments().at(0).toObject();
    const auto reduction = first.value("video_bitrate_change").toObject();
    const auto lower = reduction.value("next_kbps").toInt();
    if (first.value("requested_video_kbps").toInt() != 8000 || lower < 100 || lower >= 8000) return fail(4);
    QElapsedTimer settled;
    settled.start();
    if (!waitFor([&] { return !page->running() || destination->text() != secondPath
            || settled.elapsed() >= (durationSeconds - 16) * 1000; }, durationSeconds * 1000 + 20000)
        || !page->running() || destination->text() != secondPath) return fail(5);
    sampleRate->setCurrentIndex(sampleRate->findData(32));
    if (!waitFor([&] { return !page->running() || (segments().size() == 2 && display->presentedFrames() >= 60); }, 23000)
        || !page->running()) return fail(6);
    const auto second = segments().at(1).toObject();
    const auto increase = second.value("video_bitrate_change").toObject();
    const auto higher = increase.value("next_kbps").toInt();
    if (second.value("requested_video_kbps").toInt() != lower || higher <= lower || higher > 8000
        || increase.value("reason").toString() != QStringLiteral("link_headroom")) return fail(7);
    autoBitrate->setChecked(false);
    bitrate->setValue(2200);
    if (!waitFor([&] { return !page->running(); }, 22000) || !save()) return fail(8);
    const auto completed = segments();
    if (completed.size() != 4 || completed.at(2).toObject().value("requested_video_kbps").toInt() != higher) return fail(9);
    qint64 position = 0;
    for (const auto& entry : completed) {
        const auto segment = entry.toObject();
        if (!segment.value("written").toBool() || !segment.value("recovered").toBool()
            || segment.value("session_start_us").toInteger() != position || segment.value("tx_sha256") != segment.value("rx_sha256")
            || segment.value("requested_height").toInt() != 720 || segment.value("requested_fps").toInt() != 60
            || segment.value("audio").toObject().value("decoded_sample_frames").toInteger() <= 0) return fail(10);
        position += segment.value("media_duration_us").toInteger();
    }
    const auto last = completed.last().toObject();
    if (!last.value("duration_reached").toBool() || position < durationSeconds * 1000000LL || last.contains("video_bitrate_change")
        || last.contains("auto_video_bitrate_limit_kbps") || last.value("requested_video_kbps").toInt() != 2200) return fail(11);
    return 0;
}

int checkPassbandDsp(Window& window,const QString& directory)
{
    QTemporaryDir scratch;
    if (!scratch.isValid()) return 1;
    const QDir output(directory.isEmpty()?scratch.path():directory);
    if (!output.mkpath(".")) return 2;
    const auto save=[&](QString name){
        QApplication::processEvents();
        return directory.isEmpty() || window.grab().save(output.filePath(name+".png"));
    };
    const auto select=[&](QPushButton* button,QString path){
        QTimer::singleShot(0,&window,[path]{
            if (auto* dialog=qobject_cast<QFileDialog*>(QApplication::activeModalWidget())) {
                dialog->selectFile(path);
                QMetaObject::invokeMethod(dialog,"accept",Qt::DirectConnection);
            }
        });
        button->click();
    };
    if (!waitFor([&]{return window.hasRun();})) return 3;
    auto* run=control<QPushButton>(window,"run");
    const auto done=[&]{return waitFor([&]{return run->isEnabled();});};
    control<QPushButton>(window,"courseFirInspector")->click();
    auto* stage=control<QComboBox>(window,"firStage");
    auto* axis=control<QComboBox>(window,"firAxis");
    auto* index=control<QSpinBox>(window,"firSample");
    auto* table=control<QTableWidget>(window,"firProducts");
    auto* sum=control<QLabel>(window,"firSum");
    auto* path=control<QComboBox>(window,"courseFirPath");
    if (!table->isVisible() || table->rowCount()!=129 || index->maximum()!=767 || !save("equal-length")) return 4;
    const auto exportNodes=[&](const QString& name) {
        if (directory.isEmpty()) return true;
        const auto target=output.absoluteFilePath(name+".csv");
        if (QFileInfo::exists(target)) return false;
        select(control<QPushButton>(window,"courseExportCsv"),target);
        return QFileInfo(target).size()>0;
    };
    if (!exportNodes("aligned")) return 20;
    control<QComboBox>(window,"courseFirOrder")->setCurrentIndex(4);
    path->setCurrentIndex(2);
    if (!done()) return 5;
    if (!exportNodes("blocked")) return 21;
    for (int s=0;s<3;++s) {
        stage->setCurrentIndex(s);
        const int length=640+127*s;
        if (table->rowCount()!=128 || index->maximum()!=length+126) return 6;
        index->setValue(0);
        control<QPushButton>(window,"firBlockEdge")->click();
        if (index->value()!=64 || !table->item(1,1)->text().contains("块1")) return 7;
        control<QPushButton>(window,"firTail")->click();
        if (index->value()!=length || !table->item(0,1)->text().contains("补零")) return 8;
        for (int n:{0,64,length-1,length,length+126}) {
            index->setValue(n);
            if (!sum->property("residual").isValid() || sum->property("residual").toDouble()>1.e-10) return 9;
        }
    }
    axis->setCurrentIndex(1);
    index->setValue(192);
    if (!save("blocked-fir") || !static_cast<FirInspector*>(stage->parentWidget())->save(output.filePath("products.csv"))) return 10;
    control<QComboBox>(window,"courseSyncMode")->setCurrentIndex(2);
    if (!done()) return 11;
    auto* source=control<QComboBox>(window,"courseSource");
    auto* message=control<QLineEdit>(window,"courseMessage");
    auto* delivered=control<QLineEdit>(window,"courseDelivery");
    message->setText("传感器 07 温度 25.6°C");
    source->setCurrentIndex(1);
    if (!done() || !delivered->text().endsWith(message->text()) || !save("message")) return 12;
    if (!exportNodes("telegram")) return 22;
    const auto wav=output.absoluteFilePath("capture.wav");
    if (QFileInfo::exists(wav)) return 13;
    select(control<QPushButton>(window,"courseWavSave"),wav);
    if (!QFileInfo::exists(wav)) return 14;
    message->setText("另一条完全不同的消息");
    run->click();
    if (!done() || !delivered->text().endsWith(message->text())) return 15;
    select(control<QPushButton>(window,"courseWavOpen"),wav);
    auto* readout=control<QLineEdit>(window,"courseRecording");
    if (!waitFor([&]{return readout->text().endsWith("传感器 07 温度 25.6°C");}) || !save("independent-rx")) return 16;
    message->setText("00 FF 12 00 4D");
    source->setCurrentIndex(2);
    if (!done() || !delivered->text().endsWith("00 FF 12 00 4D")) return 17;
    control<QDoubleSpinBox>(window,"courseEbN0")->setValue(-30);
    run->click();
    if (!done() || delivered->text().contains("通过") || delivered->text().contains("00 FF")) return 18;
    control<QPushButton>(window,"courseSymbols")->click();
    if (!save("rejected")) return 19;
    source->setCurrentIndex(0);
    if (!done()) return 23;
    control<QComboBox>(window,"courseSampleRate")->setCurrentIndex(3);
    control<QComboBox>(window,"courseFirOrder")->setCurrentIndex(5);
    path->setCurrentIndex(0);
    if (!done()) return 24;
    QTimer::singleShot(0,&window,[]{
        if (auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
            control<QComboBox>(*dialog,"channelMode")->setCurrentIndex(1);
            control<QCheckBox>(*dialog,"channelNoise")->setChecked(false);
            control<QDoubleSpinBox>(*dialog,"channelPhase")->setValue(90);
            dialog->accept();
        }
    });
    control<QPushButton>(window,"channelSettings")->click();
    if (!done()) return 25;
    const auto contains=[&](const QString& value){
        for (auto* label:window.findChildren<QLabel*>())
            if (label->isVisible() && label->text()==value) return true;
        return false;
    };
    if (!contains("不可判决") || !contains("— / 0") || !save("course-null") || !exportNodes("null")) return 26;
    return 0;
}

int checkSpectrumStudy(Window& window, const QString& directory)
{
    const QDir output(directory);
    if ((!directory.isEmpty() && !QDir().mkpath(directory)) || !waitFor([&] { return window.hasRun(); })) return 2;
    window.selectPage(0);
    auto* view = control<QPushButton>(window, "courseSpectrumStudy");
    auto* models = control<QComboBox>(window, "courseSpectrumModel");
    auto* plot = static_cast<Plot*>(control<QWidget>(window, "courseSpectrumPlot"));
    auto* explanation = control<QLabel>(window, "courseSpectrumExplanation");
    auto* rate = control<QComboBox>(window, "courseSampleRate");
    auto* modulation = control<QComboBox>(window, "courseModulation");
    auto* run = control<QPushButton>(window, "run");
    auto* exportCsv = control<QPushButton>(window, "courseExportCsv");
    if (!view || !models || !plot || !explanation || !rate || !modulation || !run || !exportCsv || models->count() != 3) return 3;
    const auto save = [&](const QString& name) {
        return directory.isEmpty() || window.grab().save(output.filePath(name + QStringLiteral(".png")));
    };
    view->click();
    if (!plot->isVisible() || plot->visibleDomain().width() != 8000
        || !plot->accessibleDescription().contains(QStringLiteral("7.8125 Hz")) || !save(QStringLiteral("finite"))) return 4;
    models->setCurrentIndex(1);
    if (!plot->accessibleName().contains(QStringLiteral("谱线"))
        || !plot->accessibleDescription().contains(QStringLiteral("12.5000 Hz")) || !save(QStringLiteral("periodic"))) return 5;
    models->setCurrentIndex(2);
    if (!plot->accessibleName().contains(QStringLiteral("功率谱密度")) || !save(QStringLiteral("random-psd"))) return 6;
    const QTemporaryDir scratch;
    if (!scratch.isValid()) return 9;
    const auto csvPath = (directory.isEmpty() ? QDir(scratch.path()) : output).absoluteFilePath(QStringLiteral("spectrum-models.csv"));
    if (QFileInfo::exists(csvPath)) return 9;
    QTimer::singleShot(0, &window, [&] {
        if (auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget())) {
            dialog->selectFile(csvPath);
            QMetaObject::invokeMethod(dialog, "accept", Qt::DirectConnection);
        }
    });
    exportCsv->click();
    QFile csv(csvPath);
    if (!csv.open(QIODevice::ReadOnly)) return 9;
    const auto rows = csv.readAll();
    if (!rows.contains(",normalized_amplitude,8000,640,128,2")
        || !rows.contains(",fourier_coefficient_magnitude,8000,640,128,2")
        || !rows.contains(",normalized_power_per_hz,8000,640,128,2")) return 9;
    rate->setCurrentIndex(rate->findData(2000));
    modulation->setCurrentIndex(modulation->findData(static_cast<int>(psk::Psk::qpsk)));
    run->click();
    if (!waitFor([&] { return run->isEnabled() && plot->visibleDomain().width() == 2000; })
        || !plot->accessibleDescription().contains(QStringLiteral("2000 Hz"))
        || !explanation->text().contains(QStringLiteral("双边带折叠"))) return 7;
    models->setCurrentIndex(1);
    if (!plot->accessibleDescription().contains(QStringLiteral("25.0000 Hz"))
        || !explanation->text().contains(QStringLiteral("Q 分量")) || !save(QStringLiteral("changed-rate"))) return 8;
    return 0;
}

// Use the real live controls and a deliberate mid-stream channel change. A failed
// transmission is expected, but the independent reader must recover the display.
int checkReplayCapture(Window& window, const QString& video, const QString& output, int mode)
{
    if (!QFileInfo(video).isFile() || output.isEmpty() || QFileInfo::exists(output)
        || (mode != 1 && mode != 2) || !waitFor([&] { return window.hasRun(); })) return 2;
    window.selectPage(3);
    auto* page = static_cast<LivePage*>(control<QWidget>(window, "livePage"));
    auto* display = static_cast<StreamDisplay*>(control<QWidget>(*page, "liveReceivedDisplay"));
    auto* snr = control<QDoubleSpinBox>(*page, "liveSnr");
    control<QLineEdit>(*page, "liveInput")->setText(QFileInfo(video).absoluteFilePath());
    control<QLineEdit>(*page, "liveOutput")->setText(output);
    control<QCheckBox>(*page, "liveAutoBitrate")->setChecked(false);
    control<QCheckBox>(*page, "liveAudio")->setChecked(false);
    control<QComboBox>(*page, "livePreset")->setCurrentIndex(1);
    control<QComboBox>(*page, "livePreviewMode")->setCurrentIndex(mode);
    control<QSpinBox>(*page, "liveSeconds")->setValue(7);
    if (!control<QCheckBox>(*page, "recordReplayFrames")->isChecked()) return 3;
    snr->setValue(37);
    control<QPushButton>(*page, "liveStart")->click();
    const bool ready = waitFor([&] { return display->presentedFrames() >= 180 || !page->running(); }, 20000)
        && page->running();
    if (ready) snr->setValue(-8);
    if (!ready || !waitFor([&] { return !page->running(); }, 30000)) {
        if (page->running()) page->requestStop();
        waitFor([&] { return !page->running(); }, 22000);
        return 4;
    }
    return !QFileInfo::exists(output) && QFileInfo::exists(diagnostics::currentLogPath()) ? 0 : 5;
}

int checkReplayImport(Window& window, const QString& path, const QString& screenshot)
{
    if (screenshot.isEmpty() || QFileInfo::exists(screenshot) || !waitFor([&] { return window.hasRun(); })
        || !diagnostics::openReplay(window, path)) return 2;
    auto* play = control<QPushButton>(window, "replayPlay");
    auto* seek = control<QSlider>(window, "replaySeek");
    auto* position = control<QLabel>(window, "replayPosition");
    auto* picture = control<QWidget>(window, "replayPicture");
    if (!play->isEnabled() || seek->maximum() < 2 || !picture->isVisible()
        || !control<QComboBox>(window, "replayEvents")->currentText().contains("link.reject")) return 3;
    const auto last = position->text();
    const auto end = picture->grab().toImage();
    play->click();
    if (seek->value() != 0 || last == position->text() || picture->grab().toImage() == end) return 4;
    if (!waitFor([&] { return seek->value() > 0; }, 4000)) return 5;
    play->click();
    seek->setValue(seek->maximum());
    if (last != position->text()) return 6;
    auto* events = control<QComboBox>(window, "replayEvents");
    const int initial = events->currentIndex();
    control<QPushButton>(window, "replayOutcome")->click();
    if (!events->currentText().contains("stream") || !play->isEnabled()) return 8;
    events->setCurrentIndex(initial);
    QApplication::processEvents();
    QFile file(screenshot);
    return file.open(QIODevice::WriteOnly | QIODevice::NewOnly)
        && control<QDialog>(window, "runtimeLogDialog")->grab().save(&file, "PNG") ? 0 : 7;
}

int checkRuntimeLog(Window& window)
{
    if (!waitFor([&] { return window.hasRun(); })) return 2;
    QTemporaryDir work;
    if (!work.isValid()) return 3;
    QFile input(work.filePath(QStringLiteral("private-input.bin")));
    if (!input.open(QIODevice::NewOnly | QIODevice::WriteOnly) || input.write("PRIVATE_PAYLOAD") != 15) return 4;
    input.close();
    window.selectPage(2);
    auto* button = control<QPushButton>(window, "runtimeLogButton");
    auto* view = control<QPlainTextEdit>(window, "runtimeLogView");
    if (!button || !view || !button->isVisible()) return 5;
    button->click();
    qWarning("Test signed URL https://example.invalid/?token=PRIVATE_TOKEN");
    control<QLineEdit>(window, "transferInput")->setText(input.fileName());
    const auto output = work.filePath(QStringLiteral("rejected.bin"));
    control<QLineEdit>(window, "transferOutput")->setText(output);
    control<QDoubleSpinBox>(window, "transferSnr")->setValue(-8);
    control<QPushButton>(window, "transferStart")->click();
    if (!waitFor([&] { return view->isVisible() && view->toPlainText().contains(QStringLiteral("link.replay"))
            && control<QPushButton>(window, "transferStart")->isEnabled(); })) return 6;
    const auto text = view->toPlainText();
    if (text.contains(QStringLiteral("PRIVATE_")) || QFileInfo::exists(output)) return 7;

    auto* play = control<QPushButton>(window, "replayPlay");
    auto* seek = control<QSlider>(window, "replaySeek");
    auto* events = control<QComboBox>(window, "replayEvents");
    auto* position = control<QLabel>(window, "replayPosition");
    control<QPushButton>(window, "replayCurrentButton")->click();
    if (!events->currentText().contains("link.reject") || play->isEnabled() || seek->isEnabled()) return 9;
    diagnostics::ReplayHistory history(true);
    QImage picture(64, 36, QImage::Format_RGB32);
    picture.fill(Qt::red);
    history.submitted(0, 0, 1, picture);
    picture.fill(Qt::blue);
    history.submitted(15, 250, 16, picture);
    QJsonObject details;
    const auto shots = history.capture(details, true);
    if (shots.size() != 2 || !history.capture(details, false).isEmpty()) return 10;
    QJsonObject event{{"stage", "link.reject"}, {"message", "sample"}, {"details", details},
                      {"receiver_frames", shots}};
    QFile fixture(work.filePath(QStringLiteral("sample.jsonl")));
    if (!fixture.open(QIODevice::NewOnly | QIODevice::WriteOnly)) return 11;
    fixture.write(QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n');
    fixture.write(R"({"stage":"qt","details":{},"message":"<img src='file:///never'>"}
{"stage":"stream","details":{},"message":"broken","receiver_frames":[{"jpeg":"invalid"}]}
{"stage":)");
    fixture.close();
    if (!diagnostics::openReplay(window, fixture.fileName()) || events->count() != 3
        || !play->isEnabled() || seek->value() != 1 || !position->text().contains("#15")) return 12;
    auto* surface = control<QWidget>(window, "replayPicture");
    const auto center = [&] { const auto image = surface->grab().toImage(); return image.pixelColor(image.rect().center()); };
    if (center().blue() < 240) return 13;
    seek->setValue(0);
    if (!position->text().contains("#0") || center().red() < 240) return 14;
    events->setCurrentIndex(1);
    if (!position->text().isEmpty() || play->isEnabled() || seek->isEnabled() || center().red() > 240) return 15;
    events->setCurrentIndex(2);
    if (play->isEnabled() || center().red() > 240) return 16;
    if (diagnostics::openReplay(window, input.fileName()) || events->count() != 0) return 17;

    // Force a real CRC failure beyond the cyclic prefix. Change the live controls before logging it.
    StreamRequest request;
    request.media.codec = VideoCodec::hevc;
    auto& initial = request.media.link;
    initial.mode = psk::PhysicalLink::adaptiveOfdm;
    initial.sampleSnrDb = 37;
    initial.sampleRate = 16e6;
    initial.echoSamples = 24;
    request.controls = std::make_shared<LiveStreamControls>(initial);
    auto reflected = initial;
    reflected.echoGain = 0.6;
    request.controls->setLink(reflected);
    const auto sent = request.controls->link();
    request.controls->setLink(initial);
    std::vector<std::uint8_t> bytes(16);
    for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(73 * i + 19);
    for (quint32 seq = 0; seq < 64; ++seq) {
        const auto packet = psk::transmit(sent.config, bytes, seq, false);
        if (packet.failure != psk::FrameFailure::crc) continue;
        diagnostics::packetRejected(request.media, &request, sent.config, sent.revision, seq, false,
            QByteArray(reinterpret_cast<const char*>(bytes.data()), bytes.size()), packet, 1);
        return 0;
    }
    return 8;
}

int checkCarrierControls(Window& window,const QString& directory,const QString& video,bool testGap)
{
    const QDir out(directory);
    if (testGap && (QUrl(video).scheme()!="http" || QUrl(video).host()!="127.0.0.1")) return 2;
    const bool remote=testGap || isBilibiliLiveLink(video);
    if((!remote && !QFileInfo(video).isFile()) || directory.isEmpty() || out.exists()
       || !QDir().mkpath(directory) || !waitFor([&]{return window.hasRun();})) return 2;
    window.selectPage(3);
    auto* page=static_cast<LivePage*>(control<QWidget>(window,"livePage"));
    auto* display=static_cast<StreamDisplay*>(control<QWidget>(*page,"liveReceivedDisplay"));
    auto* source=control<QComboBox>(*page,"liveSource");
    source->setCurrentIndex(remote?source->findData(QStringLiteral("live-url")):0);
    control<QLineEdit>(*page,"liveInput")->setText(remote?video:QFileInfo(video).absoluteFilePath());
    control<QLineEdit>(*page,"liveOutput")->setText(out.absoluteFilePath("rx.mkv"));
    control<QComboBox>(*page,"livePreset")->setCurrentIndex(0);
    auto* rate=control<QComboBox>(*page,"liveSampleRate");
    rate->setCurrentIndex(rate->findData(8));
    control<QSpinBox>(*page,"liveSeconds")->setValue(15);
    control<QCheckBox>(*page,"liveAutoBitrate")->setChecked(false);
    control<QCheckBox>(*page,"liveAudio")->setChecked(false);
    control<QCheckBox>(*page,"liveHardwareInput")->setChecked(!testGap);
    if (testGap) control<QComboBox>(*page,"livePreviewMode")->setCurrentIndex(2);
    auto* mode=control<QComboBox>(*page,"carrierMode");
    auto* jump=control<QDoubleSpinBox>(*page,"carrierJump");
    auto* hz=control<QDoubleSpinBox>(*page,"carrierHz");
    control<QPushButton>(window,"pllButton")->click();
    auto* instrument=static_cast<SignalPanel*>(control<QDialog>(window,"globalSignalPanel"));
    if(!instrument->isVisible() || control<QComboBox>(*instrument,"signalView")->currentIndex()!=8) return 3;
    const auto report=[&] {
        QSaveFile f(out.filePath("session.json"));
        const auto data=QJsonDocument(page->runReport()).toJson();
        return f.open(QIODevice::WriteOnly) && f.write(data)==data.size() && f.commit();
    };
    const auto fail=[&](int code) {
        std::fprintf(stderr,"Carrier control stage %d failed: %s\n",code,
            qPrintable(control<QLabel>(*page,"liveState")->text()));
        if(page->running()) page->requestStop();
        waitFor([&]{return !page->running();},20000);
        report();
        return code;
    };
    const auto advance=[&](int count){
        const auto before=display->presentedFrames();
        return waitFor([&]{return !page->running() || display->presentedFrames()>=before+count;},25000)
            && page->running();
    };
    control<QPushButton>(*page,"liveStart")->click();
    if(!advance(45) || !mode->isEnabled() || hz->isEnabled()) return fail(3);
    if (testGap) {
        // Fail after a working picture. Restore the channel as soon as
        // the new URL segment starts, without pressing Stop or Start.
        auto* snr=control<QDoubleSpinBox>(*page,"liveSnr");
        snr->setValue(-8);
        if (!waitFor([&]{return page->runReport().value("live_restart_after_gap").toBool();},10000))
            return fail(21);
        snr->setValue(37);
        if (!advance(45) || !waitFor([&]{return !page->running();},30000) || !report()) return fail(22);
        const auto parts=page->runReport().value("segments").toArray();
        if (parts.size()!=2) return fail(23);
        const auto first=parts.at(0).toObject(), second=parts.at(1).toObject();
        if (first.value("written").toBool() || QFileInfo::exists(first.value("output").toString())
            || first.value("carrier_recovery").toObject().value("failure")!="retry_limit"
            || !second.value("written").toBool() || !second.value("recovered").toBool()
            || second.value("tx_sha256")!=second.value("rx_sha256")
            || second.value("presented_frames").toInt()<45) return fail(23);
        return 0;
    }
    // Keep this open-loop baseline at zero offset for uninterrupted playback.
    // A separate negative control applies the same impairments without recovery.
    mode->setCurrentIndex(1);
    if(!advance(36) || !hz->isEnabled()) return fail(4);
    mode->setCurrentIndex(2);
    hz->setValue(12000);
    control<QDoubleSpinBox>(*page,"carrierPhase")->setValue(35);
    if(!advance(45)) return fail(5);
    jump->setValue(65);
    if(!advance(50)) return fail(6);
    instrument->refresh();
    auto* freeze=control<QPushButton>(*instrument,"signalFreeze");
    freeze->click();
    auto* states=static_cast<Plot*>(control<QWidget>(*instrument,"pllStates"));
    auto* track=static_cast<Plot*>(control<QWidget>(*instrument,"signalPlot"));
    if(!states->isVisible() || states->visibleDomain().left()!=track->visibleDomain().left() ||
        states->visibleDomain().right()!=track->visibleDomain().right() ||
        !instrument->exportSnapshot(out.filePath("scope.json")) ||
        !instrument->grab().save(out.filePath("scope.png"))) return fail(7);
    auto* field=control<QComboBox>(*instrument,"signalNode");
    for(int i=1;i<field->count();++i) field->setCurrentIndex(i);
    field->setCurrentIndex(0);
    freeze->click();
    jump->setValue(0);
    hz->setValue(-6500);
    control<QPushButton>(*page,"carrierMore")->click();
    control<QDoubleSpinBox>(*page,"carrierKp")->setValue(.20);
    control<QDoubleSpinBox>(*page,"carrierKi")->setValue(.012);
    if(!advance(45)) return fail(8);
    mode->setCurrentIndex(0);
    if(!waitFor([&]{return !page->running();},30000) || !report()) return fail(9);
    const auto r=page->runReport();
    const auto history=r.value("carrier_history").toObject();
    const auto revisions=r.value("link_changes").toArray();
    bool open=false,positive=false,jumped=false,negative=false;
    for(const auto& change:revisions) {
        const auto c=change.toObject().value("carrier").toObject();
        open|=c.value("mode")=="open";
        if(c.value("mode")!="closed") continue;
        positive|=c.value("offset_hz").toDouble()==12000;
        negative|=c.value("offset_hz").toDouble()==-6500 && c.value("ki").toDouble()==.012;
        jumped|=c.value("step_deg").toDouble()==65;
    }
    if(!open || !positive || !jumped || !negative || history.value("state")!="ideal"
        || history.value("losses").toInteger()==0 || history.value("relocks")!=history.value("losses")
        || !r.value("recovered").toBool() || r.value("tx_sha256")!=r.value("rx_sha256")
        || r.contains("segments") || r.value("packet_errors").toInteger()!=0) return fail(10);
    return 0;
}

// Measure the rendered ink, not just the numeric range exported by the chart.
static bool checkIqGeometry()
{
    psk::SignalSnapshot s;
    s.modulationOrder = 4;
    s.evmReferenceGain = 1.;
    for (unsigned word=0;word<4;++word) {
        const auto z = psk::pskSymbol(word,psk::Psk::qpsk);
        s.decisions.push_back({word,0,0,z,z,{},word});
    }
    Plot chart;
    for (const auto size : {QSize(920,420), QSize(390,645)}) {
        chart.resize(size);
        drawRecordedSignal(chart,s,3,psk::SignalNode::decision,"QPSK",false);
        const auto domain = chart.visibleDomain();
        for (int zoom=0;zoom<2;++zoom) {
            const auto image = chart.grab().toImage().convertToFormat(QImage::Format_RGB32);
            const auto ratio = image.devicePixelRatio();
            QRect ink;
            int rings = 0;
            for (int y=qRound(68*ratio); y<image.height(); ++y) {
                const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
                for (int x=0; x<image.width(); ++x) {
                    if (line[x] == qRgb(74,221,205)) ink |= QRect(x,y,1,1);
                    if (qRed(line[x])>200 && qGreen(line[x])>135 && qBlue(line[x])<135) ++rings;
                }
            }
            if (ink.width()<100 || std::abs(ink.width()-ink.height())>2 || rings<16) return false;
            if (zoom) break;
            const auto center = QPointF(ink.center())/ratio;
            QWheelEvent event(center,chart.mapToGlobal(center),{},{0,120},Qt::NoButton,Qt::NoModifier,Qt::ScrollUpdate,false);
            QApplication::sendEvent(&chart,&event);
            if (chart.visibleDomain().width()>=domain.width()) return false;
        }
        chart.resetScale();
        if (chart.visibleDomain()!=domain) return false;
    }
    return true;
}

int checkSignalPanel(Window& window, const QString& directory)
{
    if (!checkIqGeometry()) return 15;
    psk::LinkConfig config;
    config.mode=psk::PhysicalLink::adaptiveOfdm;
    config.radio.model=psk::Fading::rayleigh;
    auto recorded=m8::configJson(config);
    if (!m8::parseConfig(recorded).mobileLoading) return 14;
    recorded.remove("mobile_loading");
    if (m8::parseConfig(recorded).mobileLoading) return 14;
    const QDir output(directory);
    if (directory.isEmpty() || !QDir().mkpath(directory) || !waitFor([&] { return window.hasRun(); })) return 2;
    auto* launch = control<QPushButton>(window, "signalPanelButton");
    auto* instrument = static_cast<SignalPanel*>(control<QDialog>(window, "globalSignalPanel"));
    for (int page = 0; page < 4; ++page) {
        window.selectPage(page);
        if (!launch->isVisible() || !launch->isEnabled()) return 3;
        launch->click();
        if (!instrument->isVisible() || !launch->isChecked()) return 3;
        instrument->close();
        if (launch->isChecked()) return 3;
    }
    launch->click();
    auto* source = control<QComboBox>(*instrument, "signalSource");
    auto* view = control<QComboBox>(*instrument, "signalView");
    auto* node = control<QComboBox>(*instrument, "signalNode");
    auto* freeze = control<QPushButton>(*instrument, "signalFreeze");
    auto* plot = static_cast<Plot*>(control<QWidget>(*instrument, "signalPlot"));
    auto selectSource = [&](psk::SignalSource value) { source->setCurrentIndex(source->findData(static_cast<int>(value))); };
    const auto save = [&](const QString& name) { return instrument->exportSnapshot(output.filePath(name + QStringLiteral(".json"))); };
    const auto checkVector=[&](QString name,bool ofdm){
        auto* scope=instrument->vectors();
        auto* mode=control<QComboBox>(*scope,"vectorMode");
        auto* position=control<QSpinBox>(*scope,"vectorIndex");
        auto* trigger=control<QComboBox>(*scope,"vectorTrigger");
        trigger->setCurrentIndex(1);
        control<QDoubleSpinBox>(*scope,"vectorLimit")->setValue(.01);
        view->setCurrentIndex(9);
        if(!scope->isVisible() || !scope->current() || !control<QPushButton>(*scope,"vectorLocate")->isEnabled()) return false;
        position->setValue(std::min(260,position->maximum()));
        for (int m=0;m<mode->count();++m) {
            mode->setCurrentIndex(m);
            QApplication::processEvents();
            if(!scope->report().value("available").toBool()) return false;
            if(m==2 || m==(ofdm?7:0) || m==8) {
                if(!instrument->grab().save(output.filePath(name+QString("-%1.png").arg(m)))) return false;
            }
            if(m==2 && !save(name)) return false;
        }
        control<QPushButton>(*scope,"vectorMargin")->click();
        control<QPushButton>(*scope,"vectorPeak")->click();
        const auto r=scope->report();
        if(r["linked"].toObject()["decision"].toInt(-1)!=r["peak_index"].toInt()) return false;
        mode->setCurrentIndex(0);
        control<QPushButton>(*scope,"vectorLocate")->click();
        return true;
    };

    selectSource(psk::SignalSource::basicPsk);
    view->setCurrentIndex(0);
    node->setCurrentIndex(node->findData(static_cast<int>(psk::SignalNode::transmitted)));
    if (!save(QStringLiteral("ui-psk-time"))) return 4;
    freeze->click();
    view->setCurrentIndex(1);
    const auto domain = plot->visibleDomain();
    const QPointF center(plot->rect().center());
    QWheelEvent zoom(center, plot->mapToGlobal(center), {}, {0, 120}, Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
    QApplication::sendEvent(plot, &zoom);
    if (source->isEnabled() || plot->visibleDomain().width() >= domain.width() || !save(QStringLiteral("ui-psk-spectrum"))) return 5;
    control<QPushButton>(*instrument, "signalResetScale")->click();
    if (plot->visibleDomain() != domain) return 5;
    view->setCurrentIndex(2);
    if (!save(QStringLiteral("ui-psk-eye"))) return 6;
    view->setCurrentIndex(9);
    instrument->vectors()->selectDecision(3);
    if(!save("ui-vector-basic")) return 22;
    view->setCurrentIndex(2);

    auto* modulation = control<QComboBox>(window, "courseModulation");
    modulation->setCurrentIndex(modulation->findData(4));
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        control<QComboBox>(*dialog, "channelMode")->setCurrentIndex(2);
        control<QDoubleSpinBox>(*dialog, "channelPhase")->setValue(40);
        dialog->accept();
    });
    control<QPushButton>(window, "channelSettings")->click();
    auto* run = control<QPushButton>(window, "run");
    run->click();
    if (!waitFor([&] { return run->isEnabled(); }) || !save(QStringLiteral("ui-psk-held"))) return 7;
    freeze->click();
    selectSource(psk::SignalSource::professionalPsk);
    if (control<QPushButton>(*instrument, "signalExport")->isEnabled()) return 7;
    run->click();
    if (!waitFor([&] { return run->isEnabled(); })) return 7;
    instrument->refresh();
    view->setCurrentIndex(3);
    if (!save(QStringLiteral("ui-professional"))) return 7;
    view->setCurrentIndex(9);
    instrument->vectors()->selectDecision(3);
    if(!save("ui-vector-pro")) return 22;
    view->setCurrentIndex(7);
    if (!save(QStringLiteral("ui-professional-evm"))) return 7;
    view->setCurrentIndex(8);
    node->setCurrentIndex(node->findData(105));
    QApplication::processEvents();
    auto* events=control<QLabel>(*instrument,"pllEvents");
    if (node->currentText()!=QStringLiteral("相对幅度") || !events->isVisible()
        || events->height()<2*events->fontMetrics().lineSpacing() || !events->text().contains(QStringLiteral("低幅度符号 0 / 8"))
        || !save("ui-pll-amplitude")
        || !instrument->grab().save(output.filePath("pll-amplitude.png"))) return 14;
    // The actual panel and the course page must report the same receiver
    // samples, even when a 90 degree offset nearly erases the raw I eye.
    view->setCurrentIndex(2);
    auto* axis = control<QComboBox>(*instrument, "eyeAxis");
    axis->setCurrentIndex(1);
    if (!save("ui-professional-q")) return 11;
    axis->setCurrentIndex(0);
    modulation->setCurrentIndex(modulation->findData(2));
    control<QCheckBox>(window,"courseNoise")->setChecked(false);
    control<QPushButton>(window,"courseSyncView")->click();
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        control<QDoubleSpinBox>(*dialog,"channelPhase")->setValue(90);
        dialog->accept();
    });
    control<QPushButton>(window,"channelSettings")->click();
    if (!waitFor([&] { return run->isEnabled(); })) return 11;
    instrument->refresh();
    const auto readEye = [&](const QString& name) {
        if (!save(name)) return QJsonObject{};
        QFile file(output.filePath(name + ".json"));
        if (!file.open(QIODevice::ReadOnly)) return QJsonObject{};
        return QJsonDocument::fromJson(file.readAll()).object()["view"].toObject();
    };
    const auto rotated = readEye("ui-eye-90");
    const auto height = [](const QJsonObject& eye) { return eye["measurements"].toObject()["height"].toDouble(-10); };
    if (std::abs(height(rotated["before_carrier"].toObject()))>.05 || std::abs(height(rotated)-2.00762)>.001
        || !control<QWidget>(window,"courseEye")->toolTip().contains("2.008")
        || !instrument->grab().save(output.filePath("eye-90.png"))) return 11;
    view->setCurrentIndex(3);
    const auto iqShot = [&](QString name) {
        QApplication::processEvents();
        return save("ui-"+name) && instrument->grab().save(output.filePath(name+".png"));
    };
    auto* stage = control<QComboBox>(window,"courseEyeStage");
    auto* constellation = control<QWidget>(window,"courseConstellation");
    if (node->currentData().toInt()!=int(psk::SignalNode::decision)) return 16;
    const auto tap = [&](psk::EyeStage eye,psk::SignalNode iq,const QString& name) {
        stage->setCurrentIndex(int(eye));
        node->setCurrentIndex(node->findData(int(iq)));
        return node->currentData().toInt()==int(iq) && iqShot(name)
            && !plot->accessibleDescription().isEmpty()
            && constellation->accessibleDescription()==plot->accessibleDescription();
    };
    if (!tap(psk::EyeStage::decision,psk::SignalNode::decision,"iq-90-after")
        || !tap(psk::EyeStage::timed,psk::SignalNode::timedBeforeCarrier,"iq-90-before")
        || !tap(psk::EyeStage::input,psk::SignalNode::rxNominal,"iq-90-rx")
        || !tap(psk::EyeStage::transmit,psk::SignalNode::txNominal,"iq-90-tx")) return 16;
    stage->setCurrentIndex(0);
    view->setCurrentIndex(2);
    node->setCurrentIndex(3);
    if (readEye("ui-eye-tx")["stage"]!="transmit") return 11;
    node->setCurrentIndex(0);
    auto* random = control<QCheckBox>(window,"courseRandomEye");
    control<QCheckBox>(window,"courseNoise")->setChecked(true);
    random->setChecked(true);
    if (!waitFor([&] { return plot->property("eyeCenters").toInt()>=144; },5000)) return 12;
    freeze->click();
    const auto live = readEye("ui-eye-live");
    if (live["centers"].toArray().size()<144 || !window.grab().save(output.filePath("eye-course.png"))
        || !instrument->grab().save(output.filePath("eye-live.png"))) return 12;
    random->setChecked(false);
    if (!waitFor([&] { return run->isEnabled(); }) || readEye("ui-eye-frozen")["traces"]!=live["traces"]) return 12;
    control<QPushButton>(*instrument,"eyeClear")->click();
    if (readEye("ui-eye-cleared")["centers"].toArray().size()!=48) return 12;
    freeze->click();
    view->setCurrentIndex(3);

    QTemporaryDir media(output.filePath(QStringLiteral("instrument-ui-XXXXXX")));
    QFile payload(media.filePath(QStringLiteral("input.txt")));
    QByteArray text;
    text.reserve(896);
    const auto bits = psk::randomBits(896 * 6, 3199);
    for (std::size_t i = 0; i < bits.size(); i += 6) {
        unsigned word = 0;
        for (std::size_t j = 0; j < 6; ++j) word = (word << 1) | bits[i + j];
        text.append(static_cast<char>('!' + word));
    }
    if (!media.isValid() || !payload.open(QIODevice::WriteOnly) || payload.write(text) != text.size()) return 8;
    payload.close();
    window.selectPage(2);
    auto* start = control<QPushButton>(window, "transferStart");
    control<QLineEdit>(window, "transferInput")->setText(payload.fileName());
    control<QComboBox>(window, "transferLink")->setCurrentIndex(static_cast<int>(psk::PhysicalLink::adaptiveOfdm));
    auto transfer = [&](const QString& name) {
        const auto recovered = media.filePath(name);
        control<QLineEdit>(window, "transferOutput")->setText(recovered);
        start->click();
        return waitFor([&] { return start->isEnabled(); }) && QFileInfo::exists(recovered);
    };
    auto* link=control<QComboBox>(window,"transferLink");
    link->setCurrentIndex(static_cast<int>(psk::PhysicalLink::singleCarrier));
    if (!transfer("single.txt")) return 13;
    selectSource(psk::SignalSource::textFile);
    view->setCurrentIndex(2);
    const auto expanded=readEye("ui-eye-single");
    if (expanded["points_per_symbol"].toInt()!=32 || expanded["traces"].toArray().size()<=32
        || !instrument->grab().save(output.filePath("eye-single.png"))) return 13;
    control<QCheckBox>(*instrument,"eyeReconstruct")->setChecked(false);
    if (readEye("ui-eye-native")["points_per_symbol"].toInt()!=2) return 13;
    view->setCurrentIndex(3);
    node->setCurrentIndex(node->findData(int(psk::SignalNode::timedBeforeCarrier)));
    if (!save("ui-iq-single-before")) return 16;
    node->setCurrentIndex(node->findData(int(psk::SignalNode::decision)));
    if (!save("ui-iq-single-after")) return 16;
    if (!checkVector("ui-vector-single",false)) return 18;
    control<QComboBox>(*instrument,"vectorTrigger")->setCurrentIndex(0);
    view->setCurrentIndex(3);
    freeze->setChecked(false);
    link->setCurrentIndex(static_cast<int>(psk::PhysicalLink::adaptiveOfdm));
    if (!transfer(QStringLiteral("received.txt"))) return 8;
    instrument->refresh();
    node->setCurrentIndex(node->findData(static_cast<int>(psk::SignalNode::fftBefore)));
    if (!save(QStringLiteral("ui-ofdm-before"))) return 9;
    node->setCurrentIndex(node->findData(static_cast<int>(psk::SignalNode::fftAfter)));
    if (!save(QStringLiteral("ui-ofdm-after")) || !instrument->grab().save(output.filePath(QStringLiteral("instrument.png")))) return 9;
    auto* order = control<QComboBox>(*instrument,"constellationOrder");
    if (!order->isVisible()) return 17;
    freeze->click();
    for (int m : {8,16,256}) {
        order->setCurrentIndex(order->findData(m));
        if (!iqShot(QStringLiteral("iq-order-%1").arg(m))) return 17;
    }
    order->setCurrentIndex(0);
    const auto result = readEye("ui-iq-all");
    const auto traces = result["traces"].toArray();
    if (traces.isEmpty() || traces.first().toObject()["xy"].toArray().isEmpty()) return 17;
    const auto xy = traces.first().toObject()["xy"].toArray().first().toArray();
    if (xy.size()!=2) return 17;
    const auto rect = QRectF(plot->rect()).adjusted(69,72,-25,-48);
    const double scale = std::min(rect.width(),rect.height())/plot->visibleDomain().width();
    const auto loc = rect.center()+scale*QPointF(xy[0].toDouble(),-xy[1].toDouble());
    QMouseEvent hover(QEvent::MouseMove,loc,plot->mapToGlobal(loc),Qt::NoButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(plot,&hover);
    if (!instrument->grab().save(output.filePath("iq-probe.png"))) return 17;
    QMouseEvent pick(QEvent::MouseButtonPress,loc,plot->mapToGlobal(loc),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(plot,&pick);
    if(view->currentIndex()!=9 || !freeze->isChecked()) return 21;
    freeze->click();
    view->setCurrentIndex(2);
    if (!node->currentText().isEmpty() || !save(QStringLiteral("ui-ofdm-eye"))) return 9;
    view->setCurrentIndex(4);
    if (!save(QStringLiteral("ui-ofdm-snr"))) return 9;
    view->setCurrentIndex(5);
    if (!save(QStringLiteral("ui-ofdm-evm"))) return 9;
    view->setCurrentIndex(6);
    if (!save(QStringLiteral("ui-ofdm-modulation"))) return 9;
    view->setCurrentIndex(7);
    if (!save(QStringLiteral("ui-ofdm-decision-evm"))) return 9;

    instrument->close();
    if (!transfer(QStringLiteral("received-while-closed.txt"))) return 10;
    launch->click();
    if(!save(QStringLiteral("ui-ofdm-reopened"))) return 10;
    instrument->vectors()->clear();
    control<QPushButton>(*instrument,"vectorArm")->click();
    if (!checkVector("ui-vector-ofdm",true)) return 19;
    control<QComboBox>(*instrument,"vectorMode")->setCurrentIndex(2);
    control<QComboBox>(*instrument,"vectorTap")->setCurrentIndex(1);
    const auto original=instrument->vectors()->report();
    control<QPushButton>(*instrument,"vectorReplay")->click();
    QApplication::processEvents();
    auto* replay=static_cast<VectorScope*>(control<QWidget>(window,"m8ClipScope"));
    if(!replay->isVisible() || replay->report()["linked"]!=original["linked"]
        || !window.grab().save(output.filePath("vector-m8.png"))) return 20;
    // Eight actual, consecutive packet simulations. Arm before the only
    // impaired packet and verify both edges and the marked frame in M8.
    auto* sourceScope=instrument->vectors();
    sourceScope->clear();
    control<QComboBox>(*sourceScope,"vectorTrigger")->setCurrentIndex(5);
    control<QCheckBox>(*sourceScope,"vectorPersistence")->setChecked(true);
    const std::vector<std::uint8_t> clipPayload(250,0x75);
    config={};
    config.mode=psk::PhysicalLink::singleCarrier;
    config.modulation=psk::Psk::qpsk;
    config.carrier.mode=psk::SyncMode::closed;
    for(unsigned i=0;i<8;++i) {
        auto frame=std::make_shared<psk::SignalSnapshot>();
        frame->source=psk::SignalSource::binaryFile;
        frame->captureId=i+1;
        config.sampleSnrDb=i==4?-8:37;
        psk::PacketObservation observe;
        observe.replay=frame.get();
        const auto delivered=psk::transmit(config,clipPayload,i,i==7,observe);
        if(delivered.valid==(i==4)) return 23;
        sourceScope->accept(frame);
        if(i==3 && sourceScope->report()["persistence"].toArray().size()!=4) return 24;
        if(i==4 && sourceScope->report()["persistence"].toArray().size()!=1) return 24;
    }
    control<QPushButton>(*sourceScope,"vectorReplay")->click();
    auto* seek=control<QSlider>(window,"m8ClipSeek");
    if(seek->maximum()!=7 || seek->value()!=4 || replay->current()->frameValid.value_or(true)) return 25;
    for(int i:{0,7,4}) {
        seek->setValue(i);
        if(replay->current()->sequence!=unsigned(i)) return 25;
    }
    return 0;
}

int checkMediaUi(Window& window, const QString& directory, const QString& video,
                 const QString& fullRecovery, const QString& pdf, int onlyPreset)
{
#if defined(PSKLAB_QT_MULTIMEDIA) && defined(Q_OS_WIN)
    const QDir output(directory);
    if (directory.isEmpty() || !QDir().mkpath(directory) || !waitFor([&] { return window.hasRun(); })) return 20;
    window.selectPage(3);
    control<QLineEdit>(window, "liveInput")->setText(video);
    auto* start = control<QPushButton>(window, "liveStart");
    auto* stop = control<QPushButton>(window, "liveStop");
    auto* compare = control<QPushButton>(window, "liveCompare");
    auto* preset = control<QComboBox>(window, "livePreset");
    auto* launch = control<QPushButton>(window, "signalPanelButton");
    auto* display = static_cast<StreamDisplay*>(control<QWidget>(window, "liveReceivedDisplay"));
    auto* panel = static_cast<SignalPanel*>(control<QDialog>(window, "globalSignalPanel"));
    auto* signalExport = control<QPushButton>(*panel, "signalExport");
    auto* details = control<QLabel>(*panel, "signalDetails");
    auto* view = control<QComboBox>(*panel, "signalView");
    control<QCheckBox>(window, "liveHardwareInput")->setChecked(true);
    control<QComboBox>(window, "livePreviewMode")->setCurrentIndex(1);
    control<QComboBox>(window, "liveLink")->setCurrentIndex(static_cast<int>(psk::PhysicalLink::adaptiveOfdm));
    control<QSpinBox>(window, "liveSeconds")->setValue(12);

    for (int index = 0; index < preset->count(); ++index) {
        if (onlyPreset >= 0 && index != onlyPreset) continue;
        preset->setCurrentIndex(index);
        const auto name = preset->currentText();
        const auto fps = preset->currentData().toPoint().y();
        const auto recovered = output.filePath(name + QStringLiteral(".mkv"));
        control<QLineEdit>(window, "liveOutput")->setText(recovered);
        start->click();
        const auto running = [&] { return !start->isEnabled() && stop->isEnabled(); };
        const auto fail = [&](int code) {
            if (launch->isChecked()) launch->click();
            if (running()) stop->click();
            waitFor([&] { return start->isEnabled(); });
            std::fprintf(stderr, "Live preset %s failed at step %d: %s\n", qPrintable(name), code,
                qPrintable(control<QLabel>(window, "liveState")->text()));
            return code;
        };
        if (!running() || launch->isChecked() || !waitFor([&] { return display->presentedFrames() >= fps; }, 13000))
            return fail(21 + index);
        launch->click();
        const auto first = output.filePath(name + QStringLiteral("-first.json"));
        const auto last = output.filePath(name + QStringLiteral("-resumed.json"));
        view->setCurrentIndex(1);
        if (!waitFor([&] { return signalExport->isEnabled(); }) || !panel->exportSnapshot(first) || !running())
            return fail(26 + index);
        const auto observed = details->text();
        const auto resumeAt = display->presentedFrames() + fps;
        launch->click();
        if (panel->isVisible() || launch->isChecked() || !waitFor([&] { return display->presentedFrames() >= resumeAt; }, 6000)
            || !running()) return fail(31 + index);
        launch->click();
        if (!waitFor([&] { return signalExport->isEnabled() && details->text() != observed; }, 6000)
            || !panel->exportSnapshot(last) || !running()) return fail(36 + index);

        if (!waitFor([&] { return start->isEnabled(); }, 30000) || !QFileInfo(recovered).isFile())
            return fail(41 + index);
        launch->click();
        QTimer::singleShot(0, &window, [] {
            if (auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget())) {
                QMetaObject::invokeMethod(dialog, "accept", Qt::DirectConnection);
            }
        });
        control<QPushButton>(window, "liveExport")->click();
        if (!QFileInfo(recovered + QStringLiteral(".json")).isFile()) return 46 + index;
        std::fprintf(stderr, "Live preset %s recovered %llu displayed frames and passed the instrument toggle.\n",
            qPrintable(name), static_cast<unsigned long long>(display->presentedFrames()));
    }

    compare->click();
    auto* comparison = static_cast<VideoCompare*>(control<QDialog>(window, "videoCompare"));
    if (!comparison || !comparison->isVisible()) return 51;
    auto* original = comparison->findChild<QMediaPlayer*>(QStringLiteral("comparisonOriginalPlayer"));
    auto* received = comparison->findChild<QMediaPlayer*>(QStringLiteral("comparisonReceivedPlayer"));
    original->audioOutput()->setMuted(true);
    auto* play = control<QPushButton>(*comparison, "comparisonPlay");
    auto* timeline = control<QSlider>(*comparison, "comparisonTimeline");
    if (!waitFor([&] { return original->isSeekable() && received->isSeekable() && received->duration() > 0; }, 20000))
        return 52;
    timeline->setValue(qRound(2000.0 / original->duration() * timeline->maximum()));
    play->click();
    if (!waitFor([&] { return original->position() >= 2500 && received->position() >= 2350
        && qAbs(received->position() - original->position()) < 220; })) return 53;
    play->click();
    comparison->setRecovered(fullRecovery);
    if (!checkComparisonEnd(*comparison)) return 55;
    comparison->close();
    QCoreApplication::sendPostedEvents(comparison, QEvent::DeferredDelete);
    return checkPdfPreview(window, directory, pdf);
#else
    return 2;
#endif
}

int checkPdfPreview(Window& window, const QString& directory, const QString& pdf)
{
#ifdef Q_OS_WIN
    const QDir output(directory);
    if (!QDir().mkpath(directory) || !waitFor([&] { return window.hasRun(); })) return 2;
    window.selectPage(2);
    control<QLineEdit>(window, "transferInput")->setText(pdf);
    control<QLineEdit>(window, "transferOutput")->setText(output.filePath(QStringLiteral("received.pdf")));
    control<QComboBox>(window, "transferLink")->setCurrentIndex(1);
    control<QPushButton>(window, "transferStart")->click();
    QLabel* pdfPage = nullptr;
    if (!waitFor([&] {
        pdfPage = control<QLabel>(window, "receivedPdfPage");
        return pdfPage && pdfPage->isVisible() && !pdfPage->pixmap().isNull();
    })) return 56;
    if (!pdfPage->grab().save(output.filePath(QStringLiteral("received-pdf-preview.png")))) return 57;
    std::fprintf(stderr, "Recovered PDF rendered in the file transfer page.\n");
    return 0;
#else
    return 2;
#endif
}

int checkComparison(Window& window, const QString& directory, const QString& video, const QString& recovery)
{
#ifdef PSKLAB_QT_MULTIMEDIA
    if (!QDir().mkpath(directory) || !waitFor([&] { return window.hasRun(); })) return 2;
    VideoCompare comparison(directory, &window);
    comparison.setOriginal(video);
    comparison.setRecovered(recovery);
    comparison.show();
    return checkComparisonEnd(comparison) ? 0 : 3;
#else
    return 2;
#endif
}

int checkReceivedVideo(Window& window, const QString& directory, const QString& video)
{
#ifdef PSKLAB_QT_MULTIMEDIA
    if (!QDir().mkpath(directory) || !waitFor([&] { return window.hasRun(); })) return 2;
    window.selectPage(2);
    const auto recovered = QDir(directory).filePath(QStringLiteral("received.mp4"));
    control<QLineEdit>(window, "transferInput")->setText(video);
    control<QLineEdit>(window, "transferOutput")->setText(recovered);
    control<QComboBox>(window, "transferLink")->setCurrentIndex(1);
    control<QPushButton>(window, "transferStart")->click();
    auto* timeline = control<QSlider>(window, "receivedMediaTimeline");
    QMediaPlayer* media = nullptr;
    if (!waitFor([&] {
        media = window.findChild<QMediaPlayer*>(QStringLiteral("receivedMediaPlayer"));
        return media && timeline->isVisible() && timeline->isEnabled() && media->duration() >= 2000;
    })) return 3;
    media->audioOutput()->setMuted(true);
    const qint64 target = media->duration() * 7 / 10;
    timeline->setSliderDown(true);
    timeline->setSliderPosition(timeline->maximum() * 7 / 10);
    timeline->setSliderDown(false);
    if (!waitFor([&] {
        const auto preview = media->videoSink()->videoFrame();
        return preview.isValid() && qAbs(media->position() - target) < 80
            && qAbs(preview.startTime() / 1000 - target) < 180;
    })) return 4;
    std::fprintf(stderr, "Recovered video slider reached %lld ms and decoded the matching preview frame.\n",
        static_cast<long long>(media->position()));
    return 0;
#else
    return 2;
#endif
}

int checkFileSymbols(Window& window,const QString& directory,const QString& path,bool cuda)
{
    QTemporaryDir work(QCoreApplication::applicationDirPath()+"/symbol-ui-XXXXXX");
    if (!work.isValid() || !waitFor([&]{return window.hasRun();})) return 1;
    window.selectPage(2);
    control<QComboBox>(window,"m8Recording")->setCurrentIndex(0);
    if (cuda) {
        auto* backend=control<QComboBox>(window,"courseBackend");
        if (backend->count()<2) return 2;
        backend->setCurrentIndex(1);
    }
    auto source=path;
    if (path.isEmpty()) {
        source=work.filePath("symbols.bin");
        QFile test(source);
        QByteArray bytes(1024*9+7,0);
        for(int i=0;i<bytes.size();++i) bytes[i]=char(i*137+i/211);
        if (!test.open(QIODevice::WriteOnly) || test.write(bytes)!=bytes.size()) return 3;
    }
    const auto save=[&](QString name) {
        if(directory.isEmpty()) return true;
        const auto file=QDir(directory).absoluteFilePath(name+".png");
        return QDir().mkpath(directory) && !QFileInfo::exists(file) && window.grab().save(file);
    };
    auto* canvas=control<QWidget>(window,"symbolDiagram");
    auto* view=static_cast<FileSymbolView*>(canvas->parentWidget());
    auto* run=control<QPushButton>(window,"transferStart");
    auto* cursor=control<QSlider>(window,"frameSample");
    auto* radio=control<QWidget>(window,"fileRadio");
    auto* history=control<QSpinBox>(window,"symbolFrame");
    auto* play=control<QPushButton>(window,"symbolPlay");
    auto* follow=control<QComboBox>(window,"symbolMode");
    auto* mode=control<QComboBox>(window,"transferLink");
    // Optional teaching clip. Advance the same UI control once per
    // captured interval, without interpolating a single waveform sample.
    const bool record=!directory.isEmpty() && QCoreApplication::arguments().contains("--capture-symbols");
    int imageIndex=0;
    const auto capture=[&] {
        if (!record) return true;
        const auto frames=QDir(directory).absoluteFilePath("frames");
        if (!QDir().mkpath(frames)) return false;
        for(int step=0;step<25;++step) {
            const auto file=QDir(frames).absoluteFilePath(QString("step-%1.png").arg(imageIndex++,3,10,QChar('0')));
            if (QFileInfo::exists(file) || !view->grab().save(file)) return false;
            if (step!=24) control<QPushButton>(window,"symbolNext")->click();
        }
        return true;
    };
    control<QLineEdit>(window,"transferInput")->setText(source);
    control<QComboBox>(window,"courseModulation")->setCurrentIndex(1);
    control<QComboBox>(*radio,"radioModel")->setCurrentIndex(2);
    control<QDoubleSpinBox>(*radio,"radioK")->setValue(18);
    control<QDoubleSpinBox>(*radio,"radioSpeed")->setValue(3);
    control<QComboBox>(*radio,"carrierMode")->setCurrentIndex(2);
    control<QDoubleSpinBox>(*radio,"carrierHz")->setValue(5);
    control<QDoubleSpinBox>(window,"transferEcho")->setValue(.12);
    const QStringList labels={"single","fixed","adaptive","rejected"};
    for(int i=0;i<4;++i) {
        mode->setCurrentIndex(i%3);
        control<QDoubleSpinBox>(window,"transferSnr")->setValue(i==3?-15:32);
        const auto dest=work.filePath(labels[i]+".bin");
        control<QLineEdit>(window,"transferOutput")->setText(dest);
        run->click();
        if (record && !i) {
            if (!waitFor([&]{return view->current().trace || run->isEnabled();})
                || run->isEnabled() || !view->following() || view->current().replay || !save("running")) return 22;
        }
        if(!waitFor([&]{return run->isEnabled();},20000)) return 4;
        if (!i && (view->mode()!=SymbolMode::cycle || !play->isChecked())) return 23;
        follow->setCurrentIndex(int(SymbolMode::track));
        const auto latest=view->current().trace;
        if (!latest || !canvas->isVisible() || latest->sequence<2 || !view->tracking()
            || latest->link.backend!=(cuda?psk::Backend::cuda:psk::Backend::cpu)
            || int(latest->link.mode)!=i%3 || latest->link.radio.model!=psk::Fading::rician) return 5;
        if (i==3) {
            if (latest->accepted || QFileInfo::exists(dest)) return 6;
            control<QPushButton>(window,"symbolError")->click();
            if (!waitFor([&]{return view->current().trace && view->current().trace->sequence==0;})) return 7;
            const auto failed=view->current().trace;
            if (!failed->firstError() || !view->selected()
                || view->selected()->firstBit+control<QSpinBox>(window,"symbolBit")->value()-1!=*failed->firstError()
                || !save(labels[i]) || !capture()) return 8;
            continue;
        }
        QFile left(source),right(dest);
        if (!latest->accepted || !left.open(QIODevice::ReadOnly) || !right.open(QIODevice::ReadOnly)
            || left.readAll()!=right.readAll()) return 9;
        history->setValue(2);
        if (!waitFor([&]{return view->current().trace && view->current().trace->sequence==1;})) return 10;
        const auto selected=view->current().trace;
        if (!view->current().replay || view->following() || !selected->accepted
            || selected->link.radio.startSeconds!=view->current().startSample/selected->link.sampleRate) return 11;
        control<QPushButton>(window,"symbolPayload")->click();
        if (!view->selected() || view->selected()->width==0 || !save(labels[i]) || !capture()) return 12;
        const int payloadSample=cursor->value();
        play->click();
        if (!waitFor([&]{return cursor->value()!=payloadSample;},1200)) return 13;
        play->click();
        if (i==2) {
            cursor->setValue(320);
            if (view->selected() || !save("feedback")) return 14;
            cursor->setValue(536);
            if (!view->selected() || cursor->value()!=536) return 15;
        } else if (!i) {
            cursor->setValue(132);
            if (!view->selected() || view->selected()->width) return 16;
        }
        cursor->setValue(cursor->maximum());
        if (view->current().trace!=selected || !view->selected()) return 17;
        control<QPushButton>(window,"symbolNext")->click();
        if (!waitFor([&]{return view->current().trace && view->current().trace->sequence==2;})
            || cursor->value()!=0 || view->current().startSample==0) return 19;
        control<QPushButton>(window,"symbolPrev")->click();
        if (!waitFor([&]{return view->current().trace && view->current().trace->sequence==1;})
            || cursor->value()!=cursor->maximum() || view->current().trace->tx!=selected->tx
            || view->current().trace->channel!=selected->channel) return 20;
        control<QPushButton>(window,"symbolRestart")->click();
        if (!waitFor([&]{return view->current().trace && view->current().trace->sequence==0;})
            || !play->isChecked()) return 21;
        follow->setCurrentIndex(int(SymbolMode::track));
        if (view->current().trace!=latest || view->current().replay) return 18;
        std::fprintf(stderr,"mode=%d frames=%u samples=%zu file-bytes=%lld verified with frame lookup and playback\n",
                     i,latest->sequence+1,latest->samples,static_cast<long long>(left.size()));
    }
    std::fprintf(stderr,"All three file symbol paths, references, history and first error verified.\n");
    return 0;
}

// Exercise every tick of the actual widget clock without sleeping for the
// entire demonstration. Real wall-clock playback is checked with a source.
static bool checkPacketCycles()
{
    for (int mode=0;mode<3;++mode) {
        FileSymbolView view(nullptr,"test");
        view.setAttribute(Qt::WA_DontShowOnScreen);
        view.show();
        auto* timer=control<QTimer>(view,"test_symbolClock");
        auto* selector=control<QComboBox>(view,"test_symbolMode");
        auto* cursor=control<QSlider>(view,"test_frameSample");
        const auto failure=[&](int line){
            qWarning()<<"Incomplete symbol sweep at line"<<line<<"link"<<mode<<"sample"<<cursor->value()
                      <<"maximum"<<cursor->maximum()<<"cycles"<<view.completedCycles();
            return false;
        };
        const auto tick=[&]{QMetaObject::invokeMethod(timer,"timeout",Qt::DirectConnection);};
        const auto packet=[mode](quint32 seq,quint64 revision){
            psk::LinkConfig link;
            link.mode=psk::PhysicalLink(mode);
            link.sampleSnrDb=revision?35:37;
            auto trace=std::make_shared<psk::SymbolTrace>();
            psk::PacketObservation taps;
            taps.trace=trace.get();
            psk::transmit(link,std::vector<std::uint8_t>(1024,0x39),seq,false,taps);
            return FileTraceFrame{trace,0,revision,false,{},0,"测试",733};
        };
        auto first=packet(1,0),second=packet(2,0),changed=packet(3,1);
        view.receive(first);
        if (!timer || !timer->isActive() || view.mode()!=SymbolMode::cycle || cursor->value()!=0) return failure(__LINE__);
        bool training=false,dataSeen=false,feedback=false,guard=false;
        for (int i=0;i<200 && view.completedCycles()==0;++i) {
            const int before=cursor->value();
            const auto& f=*first.trace;
            const auto slot=psk::locateFrameSample(f.air,f.link.mode,before);
            using Part=psk::FrameSample::Part;
            training|=slot.part==Part::training;
            dataSeen|=slot.part==Part::data;
            feedback|=slot.part==Part::feedback;
            guard|=slot.part==Part::guard;
            view.receive(second);
            if (view.current().trace!=first.trace || cursor->value()!=before) return failure(__LINE__);
            tick();
            if (view.completedCycles()==0 && cursor->value()<before) return failure(__LINE__);
            if (view.completedCycles() && (before!=int(f.samples)-1 || cursor->value()!=0)) return failure(__LINE__);
        }
        if (!training || !dataSeen || guard!=(mode==0) || feedback!=(mode==2)
            || view.completedCycles()!=1 || view.current().trace!=second.trace) return failure(__LINE__);
        for (int i=0;i<50;++i) tick();
        if (cursor->value()<=0) return failure(__LINE__);
        view.receive(changed);
        if (view.current().trace!=changed.trace || cursor->value()!=0) return failure(__LINE__);
        selector->setCurrentIndex(int(SymbolMode::track));
        if (view.selectedPayloadByte()!=733 || timer->isActive()) return failure(__LINE__);
        changed.focusPayloadByte=1023;
        view.receive(changed);
        if (view.selectedPayloadByte()!=1023) return failure(__LINE__);
        cursor->setValue(13);
        view.receive(first);
        tick();
        if (view.current().trace!=changed.trace || cursor->value()!=13 || view.following()) return failure(__LINE__);
        selector->setCurrentIndex(int(SymbolMode::cycle));
        if (view.current().trace!=first.trace || cursor->value()!=0 || !timer->isActive()) return failure(__LINE__);
    }
    return true;
}

// Break a media block across packets, lose its tail and deliver it on a
// different RF revision. The rejected bytes must never enter the media index.
static bool checkSymbolPackets()
{
    for (int mode=0;mode<3;++mode) {
        auto feed=std::make_shared<StreamSymbolFeed>();
        psk::LinkConfig link;
        link.mode=psk::PhysicalLink(mode);
        link.fec=mode!=0;
        link.sampleSnrDb=37;
        auto stream=rawAvHeader({16,16},30,48000,2);
        appendRawAvBlock(stream,AvTrack::audio,20,QByteArray(64,'a'));
        appendRawAvBlock(stream,AvTrack::video,40,QByteArray(768,'v'));
        const auto split=stream.size()-100;
        const auto tail=stream.mid(split);
        if (split<=0 || split>int(psk::payloadBytes)) return false;
        const auto deliver=[&](quint32 seq,const QByteArray& data,bool tap) {
            const auto* b=reinterpret_cast<const std::uint8_t*>(data.constData());
            auto trace=tap?std::make_shared<psk::SymbolTrace>():nullptr;
            psk::PacketObservation observation;
            observation.trace=trace.get();
            const auto frame=psk::transmit(link,{b,b+data.size()},seq,false,observation);
            feed->deliver(link,seq,seq,false,data,frame,seq*.1,trace);
            return frame.valid;
        };
        if (!deliver(0,stream.left(split),true) || feed->select(0,40,0).mapped
            || !feed->select(0,40,2).mapped) return false;
        link.sampleSnrDb=-5;
        if (deliver(1,tail,false) || feed->select(0,40,0).mapped) return false;
        LiveSymbols widget;
        widget.begin(feed,true);
        control<QComboBox>(widget,"live_symbolMode")->setCurrentIndex(int(SymbolMode::track));
        widget.sample(0,40,true);
        if (!control<QLabel>(widget,"live_frameReadout")->text().contains("拒收包")) return false;
        link.sampleSnrDb=35;
        if (!deliver(2,tail,true) || feed->select(0,41,0).mapped || feed->select(0,40,2).mapped) return false;
        const auto selected=feed->select(0,40,0);
        if (!selected.mapped || selected.media.sequence!=2 || selected.media.video!=0
            || selected.media.end!=stream.size() || selected.media.packetStart!=split
            || !feed->select(0,-1,0).mapped || feed->select(0,40,1).mapped) return false;
        widget.sample(0,40,true);
        const auto report=widget.evidence();
        if (report.value("mismatches").toInt() || report.value("matched").toInt()!=1
            || report.value("last_match").toObject().value("selected_byte").toInteger()!=stream.size()-1) return false;
    }
    return true;
}

int checkBusinessSymbols(Window& window,const QString& directory,const QString& source,const QString& mode)
{
    if (!waitFor([&]{return window.hasRun();})) return 1;
    const QDir folder(directory);
    if (!directory.isEmpty() && !QDir().mkpath(directory)) return 2;
    const auto save=[&](const QString& name){
        const auto path=folder.filePath(name+".png");
        return directory.isEmpty() || (!QFileInfo::exists(path) && window.grab().save(path));
    };
    if (source.isEmpty()) {
        if (!checkPacketCycles()) return 33;
        if (!checkSymbolPackets()) return 26;
        window.selectPage(0);
        control<QPushButton>(window,"courseSymbols")->click();
        auto* cursor=control<QSlider>(window,"courseSymbolCursor");
        if (!cursor->isVisible() || cursor->maximum()<2) return 3;
        auto* courseMode=control<QComboBox>(window,"courseSymbolMode");
        if (courseMode->currentIndex()!=0 || !waitFor([&]{return cursor->value()>0;},1500)) return 34;
        courseMode->setCurrentIndex(int(SymbolMode::track));
        if (cursor->value()!=cursor->maximum()) return 35;
        cursor->setValue(2);
        if (courseMode->currentIndex()!=int(SymbolMode::frozen)) return 36;
        if (!save("course-symbols")) return 4;
        window.selectPage(1);
        control<QPushButton>(window,"berSymbols")->click();
        auto* sweep=control<QPushButton>(window,"sweepButton");
        sweep->click();
        if (!waitFor([&]{return sweep->isEnabled();},35000)) return 5;
        auto* points=control<QTableWidget>(window,"berPoints");
        auto* sample=control<QSlider>(window,"berSymbolCursor");
        if (points->rowCount()!=28 || !sample->isVisible() || sample->maximum()!=8191) return 6;
        for (int i=0;i<points->rowCount();++i) {
            points->setCurrentCell(i,0);
            if (!waitFor([&]{return !control<QLabel>(window,"berSymbolInfo")->text().startsWith("正在");})
                || !sample->isEnabled() || sample->maximum()!=8191) return 32;
            if (control<QWidget>(window,"berSymbolDiagram")->grab().isNull()) return 7;
        }
        auto* berMode=control<QComboBox>(window,"berSymbolMode");
        if (berMode->currentIndex()!=0 || !waitFor([&]{return sample->value()>0;},1500)) return 37;
        berMode->setCurrentIndex(int(SymbolMode::track));
        if (sample->value()!=sample->maximum()) return 38;
        berMode->setCurrentIndex(int(SymbolMode::cycle));
        return sample->value()==0 && save("ber-symbols")?0:8;
    }
    QTemporaryDir temp(QCoreApplication::applicationDirPath()+"/symbols-XXXXXX");
    if (directory.isEmpty() || !temp.isValid()) return 9;
    qputenv("PSKLAB_EXPERIMENT_DIR",temp.path().toUtf8());
    window.selectPage(3);
    auto* page=static_cast<LivePage*>(control<QWidget>(window,"livePage"));
    auto* input=control<QComboBox>(*page,"liveSource");
    if (mode=="cuda") {
        auto* backend=control<QComboBox>(window,"courseBackend");
        if (backend->count()<2) return 27;
        backend->setCurrentIndex(1);
    }
    const bool camera=source.startsWith("camera:");
    const bool url=source.startsWith("https://") || source.startsWith("http://");
    const bool audio=mode=="audio";
    if (camera) {
        auto* devices=control<QComboBox>(*page,"liveCamera");
        if (!devices) return 10;
        input->setCurrentIndex(1);
        const int selected=devices->findText(source.mid(7),Qt::MatchContains);
        if (selected<0) return 11;
        devices->setCurrentIndex(selected);
    } else {
        if (url) input->setCurrentIndex(input->findData("live-url"));
        control<QLineEdit>(*page,"liveInput")->setText(source);
    }
    control<QComboBox>(window,"m8Recording")->setCurrentIndex(0);
    control<QLineEdit>(*page,"liveOutput")->setText(temp.filePath("rx.mkv"));
    control<QCheckBox>(*page,"liveAudio")->setChecked(audio);
    control<QComboBox>(*page,"livePreset")->setCurrentIndex(1);
    control<QComboBox>(*page,"livePreviewMode")->setCurrentIndex(mode=="economy"?2:1);
    control<QComboBox>(*page,"liveLink")->setCurrentIndex(2);
    control<QComboBox>(*page,"liveSampleRate")->setCurrentIndex(4);
    control<QSpinBox>(*page,"liveSeconds")->setValue(13);
    auto* snr=control<QDoubleSpinBox>(*page,"liveSnr");
    snr->setValue(37);
    auto* display=static_cast<StreamDisplay*>(control<QWidget>(*page,"liveReceivedDisplay"));
    auto* symbols=static_cast<LiveSymbols*>(control<QWidget>(*page,"liveSymbols"));
    auto* follow=control<QComboBox>(*page,"live_symbolMode");
    auto* cursor=control<QSlider>(*page,"live_frameSample");
    auto* choice=control<QComboBox>(*page,"liveSymbolSource");
    const auto match=[&]{return symbols->evidence().value("last_match").toObject();};
    QPixmap midFrame,tailFrame,tracked;
    const auto snapshot=[&](QPixmap& target){
        if (!camera && !url) target=window.grab();
    };
    const auto finish=[&](int code){
        if (page->running()) page->requestStop();
        if (!waitFor([&]{return !page->running();},20000)) return 23;
        const auto report=page->runReport();
        QSaveFile file(folder.filePath("session.json"));
        const auto data=QJsonDocument(report).toJson();
        if (QFileInfo::exists(file.fileName()) || !file.open(QIODevice::WriteOnly)
            || file.write(data)!=data.size() || !file.commit()) return 24;
        const auto write=[&](const QPixmap& image,const QString& name){
            const auto path=folder.filePath(name+".png");
            return !image.isNull() && !QFileInfo::exists(path) && image.save(path);
        };
        if (!code && !camera && !url && (!write(midFrame,"cycle") || !write(tailFrame,"cycle-tail")
            || !write(tracked,"live-symbols"))) return 29;
        if (!code && (!report.value("recovered").toBool() || !report.value("written").toBool()
            || report.value("tx_sha256")!=report.value("rx_sha256") || symbols->evidence().value("mismatches").toInt())) code=25;
        if (!code && (report.value("preview_dropped_frames").toInteger()
            || report.value("presented_frames").toInteger()!=report.value("decoded_frames").toInteger())) code=40;
        if (code) qWarning()<<"Symbol test"<<code<<control<QLabel>(*page,"liveState")->text()
            <<control<QLabel>(*page,"liveSymbolStatus")->text();
        return code;
    };
    control<QPushButton>(*page,"liveStart")->click();
    if (!waitFor([&]{return !page->running() || (display->presentedFrames()>15 && cursor->maximum()>0);},30000)
        || !page->running() || !display->isVisible() || !symbols->isVisible()) return finish(12);
    const auto first=symbols->evidence();
    if (first.value("mode")!="cycle" || !waitFor([&]{return cursor->value()>cursor->maximum()/2;},5500)
        || first.value("observed_packet")!=symbols->evidence().value("observed_packet")) return finish(28);
    snapshot(midFrame);
    if (!waitFor([&]{return cursor->value()==cursor->maximum();},4500)
        || first.value("observed_packet")!=symbols->evidence().value("observed_packet")) return finish(17);
    snapshot(tailFrame);
    if (!waitFor([&]{return symbols->evidence().value("cycles_completed").toInt()>0 && cursor->value()<cursor->maximum()/4;})
        || first.value("observed_packet")==symbols->evidence().value("observed_packet")) return finish(30);
    if (!waitFor([&]{return symbols->evidence().value("cycles_completed").toInt()>=2;},6000)) return finish(39);
    const int count=symbols->evidence().value("direct_air_updates").toInt();
    snr->setValue(35);
    control<QDoubleSpinBox>(*page,"liveEcho")->setValue(.06);
    if (!waitFor([&]{return symbols->evidence().value("direct_air_updates").toInt()>count
         && symbols->evidence().value("observed_revision").toInteger()>first.value("observed_revision").toInteger()
         && cursor->value()<cursor->maximum()/4
         && control<QLabel>(*page,"liveSymbolStatus")->text().contains("35 dB");},4000)) return finish(14);
    follow->setCurrentIndex(int(SymbolMode::frozen));
    const auto at=display->presentedFrames();
    const auto frozen=cursor->value();
    const auto packet=symbols->evidence().value("observed_packet");
    if (!waitFor([&]{return display->presentedFrames()>at+8;}) || cursor->value()!=frozen
        || packet!=symbols->evidence().value("observed_packet")) return finish(13);
    follow->setCurrentIndex(int(SymbolMode::track));
    if (!waitFor([&]{return match().value("snr_db")==35;},4000)) return finish(31);
    if (audio) {
        choice->setCurrentIndex(2);
        if (!waitFor([&]{return match().value("track")=="audio";},4000)) return finish(15);
    }
    choice->setCurrentIndex(0);
    if (!waitFor([&]{return match().value("track")=="video" && match().value("snr_db")==35
        && match().value("revision").toInteger()>first.value("observed_revision").toInteger()
        && match().value("block_end").toInteger()>match().value("start_byte").toInteger()
        && match().value("block_end").toInteger()<=match().value("end_byte").toInteger();},5000)) return finish(16);
    snapshot(tracked);
    if (!waitFor([&]{return !page->running();},24000)) return finish(18);
    const auto info=symbols->evidence();
    if (info.value("displayed_video_index")!=match().value("video")
        || match().value("selected_byte").toInteger()+1!=match().value("block_end").toInteger()
        || (info.value("displayed_pts_ms").toInteger()>=0 && info.value("displayed_pts_ms")!=match().value("pts_ms"))
        || (audio && !info.value("audio_matches").toInt())) return finish(19);
    return finish(0);
}

int checkSharedChannel(Window& window,const QString& directory,const QString& video,bool adaptive)
{
    if (!waitFor([&]{return window.hasRun();})) return 1;
    QTemporaryDir work(QCoreApplication::applicationDirPath()+"/channel-XXXXXX");
    if (!work.isValid()) return 2;
    qputenv("PSKLAB_EXPERIMENT_DIR",work.path().toUtf8());
    const auto save=[&](QWidget& widget,const QString& name) {
        if (directory.isEmpty()) return true;
        const auto file=QDir(directory).absoluteFilePath(name+".png");
        return QDir().mkpath(directory) && !QFileInfo::exists(file) && widget.grab().save(file);
    };
    // One byte across the frame boundary must take two full physical bursts.
    MediaRequest r;
    r.input=work.filePath("input.bin");
    QFile input(r.input);
    const QByteArray bytes(1025,'K');
    if (!input.open(QIODevice::WriteOnly) || input.write(bytes)!=bytes.size()) return 3;
    input.close();
    for (int mode=0;mode<3;++mode) {
        r.link.mode=psk::PhysicalLink(mode);
        r.link.sampleSnrDb=37;
        r.output=work.filePath(QString::number(mode)+".bin");
        QVector<FileProgress> sent;
        const auto result=transferFile(r,[&](const FileProgress& p,const QString&){sent.append(p);});
        if (!result.written || sent.size()!=2 || sent.first().permille()!=500 || result.permille()!=1000
            || sent.last().bits!=29120 || result.plannedFrames!=2 || result.recoveredBytes!=1025
            || (mode==2)!=(result.plannedIntervals==0) || !result.air.dataIntervals) return 4;
        if (mode==0 && (result.air.dataIntervals!=14560 || result.samples!=29392)) return 5;
        if (mode==1 && (result.air.dataIntervals!=406 || result.samples!=32640)) return 6;
        if (mode==2 && (result.air.feedbackBits!=216 || result.air.mappedSymbols!=36*result.air.dataIntervals)) return 7;
    }
    MediaRequest empty;
    empty.input=work.filePath("empty.bin");
    empty.output=work.filePath("empty-received.bin");
    QFile zero(empty.input);
    if (!zero.open(QIODevice::WriteOnly)) return 27;
    zero.close();
    empty.link.noise=false;
    empty.link.sampleSnrDb=-30;
    empty.link.fec=false;
    const auto eof=transferFile(empty);
    if (!eof.written || eof.frames!=1 || eof.bits!=8320 || eof.permille()!=1000
        || eof.recoveredBytes!=0 || !eof.samples || m8::parseConfig(m8::configJson(empty.link)).noise) return 28;
    r.output=work.filePath("cancel.bin");
    bool stop=false;
    const auto cancelled=transferFile(r,[&](const FileProgress&,const QString&){stop=true;},[&]{return stop;});
    if (!cancelled.cancelled || cancelled.permille()!=500 || QFileInfo::exists(r.output)) return 8;
    r.fileControls=std::make_shared<FileLinkControls>();
    r.traces=std::make_shared<FileTraceBook>();
    r.fileControls->settings=r.link;
    const auto rejected=transferFile(r,[&](const FileProgress& p,const QString&){
        if (p.frames==1) {
            const std::lock_guard lock(r.fileControls->mutex);
            r.fileControls->settings.sampleSnrDb=-25;
            ++r.fileControls->revision;
        }
    });
    if (rejected.written || rejected.revision!=1 || rejected.dropped!=1 || rejected.permille()!=1000
        || rejected.recoveredBytes!=1024 || QFileInfo::exists(r.output)) return 9;
    const auto firstCapture=r.traces->read(0),lastCapture=r.traces->latest();
    if (!firstCapture.trace || !lastCapture.trace || !firstCapture.trace->accepted || lastCapture.trace->accepted
        || firstCapture.trace->link.sampleSnrDb!=37 || lastCapture.trace->link.sampleSnrDb!=-25
        || r.traces->firstErrorFrame()!=1 || lastCapture.revision!=1) return 41;

    window.selectPage(5);
    auto* mux=control<QWidget>(window,"wirelessPage");
    auto* live=static_cast<LivePage*>(control<QWidget>(window,"livePage"));
    auto* start=control<QPushButton>(window,"transferStart");
    bool saved=false;
    const auto apply=[&](bool commit,double snr,bool fromMux=false) {
        QTimer::singleShot(0,&window,[&,commit,snr] {
            auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget());
            control<QComboBox>(*d,"channelMode")->setCurrentIndex(2);
            control<QComboBox>(*d,"radioModel")->setCurrentIndex(2);
            control<QDoubleSpinBox>(*d,"radioK")->setValue(18);
            control<QDoubleSpinBox>(*d,"channelPacketSnr")->setValue(snr);
            control<QDoubleSpinBox>(*d,"channelEcho")->setValue(.07);
            control<QSpinBox>(*d,"channelTaps")->setValue(5);
            control<QDoubleSpinBox>(*d,"channelFade")->setValue(.04);
            control<QDoubleSpinBox>(*d,"channelTiming")->setValue(.25);
            control<QSpinBox>(*d,"channelFrameDelay")->setValue(2);
            control<QDoubleSpinBox>(*d,"channelHz")->setValue(5);
            control<QDoubleSpinBox>(*d,"channelPhase")->setValue(15);
            control<QSpinBox>(*d,"channelSeed")->setValue(1123);
            if (commit && !saved) saved=save(*d,"shared-channel");
            commit ? d->accept() : d->reject();
        });
        control<QPushButton>(window,fromMux?"serviceChannelSettings":"channelSettings")->click();
    };
    apply(true,38.25,true);
    apply(false,-10,true);
    if (!saved || control<QDoubleSpinBox>(window,"transferSnr")->value()!=38.25
        || control<QDoubleSpinBox>(*mux,"serviceSnr")->value()!=38.25
        || control<QSpinBox>(*mux,"serviceDelay")->value()!=5
        || control<QDoubleSpinBox>(*live,"liveSnr")->value()!=38.25
        || control<QDoubleSpinBox>(*live,"liveEcho")->value()!=.07
        || control<QComboBox>(window,"courseSyncMode")->currentIndex()!=2) return 10;
    for (auto* page:{mux,static_cast<QWidget*>(live)})
        if (control<QComboBox>(*page,"radioModel")->currentIndex()!=2
            || control<QComboBox>(*page,"carrierMode")->currentIndex()!=2
            || control<QDoubleSpinBox>(*page,"carrierHz")->value()!=5) return 11;
    window.selectPage(2);
    control<QComboBox>(window,"m8Recording")->setCurrentIndex(1);
    control<QLineEdit>(window,"transferInput")->setText(r.input);
    const auto path=work.filePath("received.bin");
    control<QLineEdit>(window,"transferOutput")->setText(path);
    control<QComboBox>(window,"transferLink")->setCurrentIndex(1);
    control<QComboBox>(window,"transferSampleRate")->setCurrentIndex(1);
    start->click();
    if (!waitFor([&]{return start->isEnabled();})) return 12;
    auto* canvas=control<QWidget>(window,"symbolDiagram");
    if (!canvas || !canvas->isVisible()) return 33;
    auto* view=static_cast<FileSymbolView*>(canvas->parentWidget());
    QFile output(path);
    auto* follow=control<QComboBox>(window,"symbolMode");
    follow->setCurrentIndex(int(SymbolMode::track));
    auto* history=control<QSpinBox>(window,"symbolFrame");
    auto* tone=control<QComboBox>(window,"symbolTone");
    auto* cursor=control<QSlider>(window,"frameSample");
    auto* desc=control<QLabel>(window,"frameReadout");
    cursor->setValue(0);
    if (cursor->maximum()!=32719 || !desc->text().contains(QStringLiteral("循环前缀"))) return 25;
    cursor->setValue(4*80+16);
    if (!desc->text().contains(QStringLiteral("数据块 #1")) || !desc->text().contains(QStringLiteral("导频并行"))) return 26;
    if (!view->current().trace || view->current().trace->sequence!=1 || !view->current().trace->accepted
        || view->current().trace->air.dataIntervals!=405 || view->current().startSample!=32720
        || !control<QLabel>(window,"transferMedium")->text().contains(QStringLiteral("莱斯"))
        || !output.open(QIODevice::ReadOnly) || output.readAll()!=bytes || !save(window,"file-air")) return 13;
    tone->setCurrentIndex(3);
    if (!view->selected() || view->selected()->tone!=-17 || view->selected()->width) return 34;
    tone->setCurrentIndex(39);
    if (!view->selected() || view->selected()->tone!=20 || view->selected()->firstBit!=35) return 35;
    cursor->setValue(cursor->maximum());
    if (!view->selected() || view->selected()->firstBit!=14579) return 36;
    history->setValue(1);
    if (!waitFor([&]{return view->current().trace && view->current().trace->sequence==0;})
        || !view->current().replay || view->current().trace->payloadSize!=1024 || view->following()) return 37;
    control<QPushButton>(window,"symbolPayload")->click();
    if (!view->selected() || view->selected()->firstBit!=24) return 38;
    control<QPushButton>(window,"symbolNext")->click();
    if (!view->selected() || view->selected()->firstBit!=60) return 39;
    follow->setCurrentIndex(int(SymbolMode::track));
    if (!view->current().trace || view->current().trace->sequence!=1 || view->current().replay) return 40;
    const auto archive=m8::Archive::read(m8::latest());
    if (!archive || !archive->error.isEmpty() || archive->packets.size()!=2) return 14;
    const auto link=m8::parseConfig(archive->load(archive->packets[1],false).fields.value("link").toObject());
    if (link.echoGain!=.07 || link.echoSamples!=5 || link.fadeDepth!=.04 || link.seed!=1123
        || link.sampleRate!=4e6 || link.sampleSnrDb!=38.25 || link.radio.model!=psk::Fading::rician
        || link.radio.kDb!=18 || link.carrier.hz!=5 || link.delaySymbols!=.25 || link.frameDelaySymbols!=2
        || link.radio.startSeconds<=0) return 15;
    if (m8::checkWorkspace(window,archive->path,{})) return 16;
    apply(true,-20);
    if (!control<QLabel>(window,"m8Status")->text().contains(QStringLiteral("改参对照"))) return 17;
    control<QPushButton>(window,"m8Original")->click();
    if (control<QDoubleSpinBox>(window,"m8Snr")->value()!=38.25) return 18;

    window.selectPage(5);
    apply(true,39,true);
    control<QSpinBox>(*mux,"serviceSeconds")->setValue(2);
    auto* serviceStart=control<QPushButton>(*mux,"serviceStart");
    serviceStart->click();
    QTimer adjust;
    adjust.setSingleShot(true);
    QObject::connect(&adjust,&QTimer::timeout,&window,[&]{apply(true,37,true);});
    adjust.start(700);
    if (!waitFor([&]{return serviceStart->isEnabled();})) return 29;
    const auto services=m8::Archive::read(m8::latest());
    if (!services || !services->error.isEmpty() || services->packets.size()<2
        || services->header.value("payload_format")!="m9-mux-1") return 30;
    const auto first=m8::parseConfig(services->load(services->packets.first(),false).fields.value("link").toObject());
    const auto last=m8::parseConfig(services->load(services->packets.last(),false).fields.value("link").toObject());
    if (first.sampleSnrDb!=39 || last.sampleSnrDb!=37 || last.radio.model!=psk::Fading::rician
        || last.fadeDepth!=.04 || last.frameDelaySymbols!=2 || last.echoSamples!=5) return 31;

    if (!video.isEmpty()) {
        window.selectPage(3);
        apply(true,39);
        control<QComboBox>(window,"m8Recording")->setCurrentIndex(0);
        control<QLineEdit>(*live,"liveInput")->setText(QFileInfo(video).absoluteFilePath());
        control<QLineEdit>(*live,"liveOutput")->setText(work.filePath("movie.mkv"));
        control<QComboBox>(*live,"livePreset")->setCurrentIndex(0);
        control<QComboBox>(*live,"liveLink")->setCurrentIndex(adaptive?2:1);
        control<QComboBox>(*live,"livePreviewMode")->setCurrentIndex(2);
        control<QSpinBox>(*live,"liveSeconds")->setValue(6);
        control<QCheckBox>(*live,"liveAudio")->setChecked(false);
        control<QPushButton>(*live,"liveStart")->click();
        auto* display=static_cast<StreamDisplay*>(control<QWidget>(*live,"liveReceivedDisplay"));
        if (!waitFor([&]{return display->presentedFrames()>=12;},20000)) return 19;
        control<QComboBox>(*live,"live_symbolMode")->setCurrentIndex(int(SymbolMode::track));
        apply(true,37);
        if (!waitFor([&]{
            const auto chain=live->runReport().value("symbol_sync").toObject();
            const auto packet=chain.value("last_match").toObject();
            return packet.value("snr_db").toDouble()==37 && packet.value("revision").toInteger()>0
                && packet.value("selected_byte").toInteger()+1==packet.value("block_end").toInteger()
                && packet.value("block_end").toInteger()>packet.value("start_byte").toInteger()
                && packet.value("block_end").toInteger()<=packet.value("end_byte").toInteger()
                && chain.value("mismatches").toInt()==0;
        },9000) || !save(window,"live-symbols")) return 32;
        if (!waitFor([&]{return !live->running();},25000)) return 20;
        const auto report=live->runReport();
        QSaveFile file(QDir(directory).absoluteFilePath("session.json"));
        const auto data=QJsonDocument(report).toJson();
        if (directory.isEmpty() || QFileInfo::exists(file.fileName()) || !file.open(QIODevice::WriteOnly)
            || file.write(data)!=data.size() || !file.commit()) return 21;
        auto segments=report.value("segments").toArray();
        if (segments.isEmpty()) segments.append(report);
        bool changed=false;
        for (const auto& segment:segments) {
            const auto s=segment.toObject();
            if (!s.value("written").toBool() || !s.value("recovered").toBool()
                || s.value("tx_sha256")!=s.value("rx_sha256") || s.value("packet_errors").toInt(-1)!=0) return 22;
            for (const auto& entry:s.value("link_changes").toArray()) {
                const auto update=entry.toObject();
                const auto active=m8::parseConfig(update.value("channel").toObject());
                if (active.sampleSnrDb==37 && update.value("first_packet").toInteger()>0) changed=true;
                if (active.sampleSnrDb!=(changed?37:39) || active.frameDelaySymbols!=2 || active.delaySymbols!=.25
                    || active.radio.model!=psk::Fading::rician || active.echoSamples!=5 || active.echoGain!=.07) return 23;
            }
        }
        if (!changed) return 24;
    }
    window.selectPage(0);
    if (!waitFor([&]{return control<QPushButton>(window,"run")->isEnabled();})) return 32;
    std::fprintf(stderr,"Shared channel, frame clock, cancellation, rejection, M8 replay and UI verified.\n");
    return 0;
}
