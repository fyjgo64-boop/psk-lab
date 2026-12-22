#include "diagnostics.hpp"
#include "experiment.hpp"
#include "replay.hpp"
#include "stream.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QTimer>
#include <QTabWidget>
#include <QUuid>
#include <QUrl>
#include <QVBoxLayout>

#include <cstdio>
#include <mutex>

#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace diagnostics {
namespace {

struct Journal {
    std::mutex mutex;
    QString path;
    QStringList recent;
    int count = 0;
    int unsaved = 0;
    int qtWarnings = 0;
    QtMessageHandler previous = nullptr;
};

Journal& journal()
{
    static Journal j;
    return j;
}

// Only accept a short diagnostic, never an FFmpeg stderr dump, command line or signed URL.
QString brief(const QString& message)
{
    static const QRegularExpression sensitive(
        QStringLiteral(R"((?:[a-z][a-z0-9+.-]*://|[A-Z]:[\\/]|\\\\|www\.|b23\.tv|bilibili\.com|cookie|authorization|bearer|token|password|signature|[?&]\w+=))"),
        QRegularExpression::CaseInsensitiveOption);
    const auto first = message.section(u'\n', 0, 0).simplified();
    if (sensitive.match(first).hasMatch()) return QStringLiteral("诊断信息含路径、地址或凭据，详情已隐藏。");
    return first.left(320);
}

void print(const QByteArray& line)
{
#ifdef Q_OS_WIN
    const auto handle = GetStdHandle(STD_ERROR_HANDLE);
    DWORD mode = 0, written = 0;
    if (handle && handle != INVALID_HANDLE_VALUE) {
        if (GetConsoleMode(handle, &mode)) {
            const auto wide = QString::fromUtf8(line);
            WriteConsoleW(handle, wide.utf16(), static_cast<DWORD>(wide.size()), &written, nullptr);
        } else {
            WriteFile(handle, line.constData(), static_cast<DWORD>(line.size()), &written, nullptr);
        }
    } else {
        OutputDebugStringW(QString::fromUtf8(line).toStdWString().c_str());
    }
#else
    std::fwrite(line.constData(), 1, line.size(), stderr);
    std::fflush(stderr);
#endif
}

thread_local bool writing = false;

void record(const char* level, const char* stage, const QString& message, QJsonObject details = {},
            const QJsonArray& pictures = {})
{
    const QScopedValueRollback guardWriting(writing, true);
    auto& j = journal();
    const auto text = brief(message);
    const auto time = QDateTime::currentDateTimeUtc();
    const std::lock_guard guard(j.mutex);
    const int id = ++j.count;
    QJsonObject event{{"version", PSKLAB_VERSION}, {"utc", time.toString(Qt::ISODateWithMs)},
                      {"event", id}, {"level", level}, {"stage", stage}, {"message", text},
                      {"details", details}};
    // Embedded receiver images belong only to the local log. Never print their data to the console.
    const auto console = QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n';
    if (!pictures.isEmpty()) event.insert("receiver_frames", pictures);
    const auto line = pictures.isEmpty() ? console : QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n';
    // Each event is visible to a reader immediately, even if a later operation stalls.
    QFile file(j.path);
    const auto dir = QFileInfo(file).absolutePath();
    const bool saved = !j.path.isEmpty() && QDir().mkpath(dir)
        && file.open(QIODevice::WriteOnly | (id == 1 ? QIODevice::NewOnly : QIODevice::Append))
        && file.write(line) == line.size() && file.flush();
    if (!saved) {
        ++j.unsaved;
        print("[PSK Lab] Cannot save diagnostic event. Check D: log directory and free space.\n");
    } else if (id == 1) {
        print("[PSK Lab] " + j.path.toUtf8() + '\n');
    }
    print(console);
    j.recent.prepend(QStringLiteral("%1  %2  %3  %4\n%5").arg(time.toLocalTime().toString(QStringLiteral("HH:mm:ss.zzz")),
        QString::fromLatin1(level), QString::fromLatin1(stage), text,
        QString::fromUtf8(QJsonDocument(details).toJson(QJsonDocument::Indented))));
    if (j.recent.size() > 100) j.recent.removeLast();
}

void qtMessage(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if (writing) return; // QFile itself can warn while reporting a failed write.
    auto& j = journal();
    if (type == QtWarningMsg || type == QtCriticalMsg || type == QtFatalMsg) {
        // Some multimedia drivers repeat a warning on every frame. Keep application errors independent.
        if (type == QtWarningMsg) {
            const std::lock_guard guard(j.mutex);
            if (++j.qtWarnings > 100) return;
        }
        record(type == QtWarningMsg ? "warning" : "error", "qt", message,
               {{"category", QString::fromLatin1(context.category)}, {"line", context.line}});
    } else if (j.previous) {
        j.previous(type, context, message);
    }
}

QJsonObject linkFields(const psk::LinkConfig& link)
{
    return {{"link", static_cast<int>(link.mode)}, {"psk_order", static_cast<int>(link.modulation)},
            {"snr_db", link.sampleSnrDb}, {"sample_rate_hz", link.sampleRate}, {"fec", link.fec},
            {"seed", QString::number(link.seed)}, {"echo_gain", link.echoGain}, {"echo_samples", link.echoSamples},
            {"awgn",link.noise},{"timing_t",link.delaySymbols},{"frame_offset_t",link.frameDelaySymbols},
            {"fade_depth", link.fadeDepth}, {"radio", m8::radioJson(link.radio)}, {"carrier",carrierJson(link.carrier)},
            {"backend", link.backend == psk::Backend::cuda ? "CUDA" : "CPU"}};
}

QJsonObject context(const MediaRequest& media, const StreamRequest* stream = nullptr)
{
    QJsonObject data{{"run_id", media.runId}, {"initial_link", linkFields(media.link)},
                     {"source", media.multiplex ? "multiplex" : !stream ? "file" : stream->cameraInput ? "camera" : stream->liveInput ? "live"
                           : stream->capture ? "fixture" : "recording"},
                     {"codec", media.codec == VideoCodec::passthrough ? "raw" : media.codec == VideoCodec::hevc ? "HEVC" : "AV1"},
                     {"height", media.videoHeight}, {"fps", media.videoFps}, {"seconds", media.videoSeconds}};
    if (media.experiment) data.insert("experiment",QFileInfo(media.experiment->path()).fileName());
    if (stream) {
        data.insert("bitrate_kbps", stream->bitrateKbps);
        data.insert("auto_limit_kbps", stream->autoBitrateLimitKbps);
        data.insert("media_start_us", stream->mediaStartUs);
        data.insert("audio", stream->audio);
        data.insert("gpu_input", stream->hardwareInput);
        data.insert("native_preview", bool(stream->nativePreview));
        data.insert("workers", stream->workers);
    }
    return data;
}

QJsonObject decision(const psk::Delivery& frame, bool last)
{
    const char* reason = frame.finalFrame != last ? "final_flag" : "ok";
    switch (frame.failure) {
    case psk::FrameFailure::header: reason = "header"; break;
    case psk::FrameFailure::sequence: reason = "sequence"; break;
    case psk::FrameFailure::crc: reason = "crc32"; break;
    case psk::FrameFailure::length: reason = "length"; break;
    case psk::FrameFailure::none: break;
    }
    QJsonArray tones;
    for (const auto count : frame.tones) tones.append(static_cast<qint64>(count));
    return {{"accepted", frame.valid && frame.finalFrame == last},
            {"reason", reason},
            {"wire_bits", static_cast<qint64>(frame.wireBits)}, {"bit_errors", static_cast<qint64>(frame.bitErrors)},
            {"syndromes", static_cast<qint64>(frame.correctedWords)}, {"samples", static_cast<qint64>(frame.samples)},
            {"mobile_margin_db",frame.mobileMarginDb},{"tone_counts", tones}};
}

} // namespace

void initialize()
{
    auto& j = journal();
    auto dir = qEnvironmentVariable("PSKLAB_LOG_DIR", QCoreApplication::applicationDirPath() + "/results/diagnostics");
    dir = QDir::cleanPath(QDir::fromNativeSeparators(dir));
#ifdef Q_OS_WIN
    auto handle = GetStdHandle(STD_ERROR_HANDLE);
    if ((!handle || handle == INVALID_HANDLE_VALUE) && QCoreApplication::arguments().size() > 1)
        AttachConsole(ATTACH_PARENT_PROCESS);
    if (!dir.startsWith(QStringLiteral("D:/"), Qt::CaseInsensitive)) dir.clear();
#endif
    if (QDir::isAbsolutePath(dir)) {
        j.path = QDir(dir).filePath(QStringLiteral("psklab-%1-%2.jsonl")
            .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")),
                 QUuid::createUuid().toString(QUuid::Id128)));
    }
    j.previous = qInstallMessageHandler(qtMessage);
}

QString currentLogPath() { return journal().path; }

void failure(const char* stage, const QString& message, QJsonObject details)
{
    record("error", stage, message, std::move(details));
}

void simulationFailure(const char* stage, const QString& message, const psk::Configuration& cfg, int bits, bool allRates)
{
    const auto& c = cfg.channel;
    failure(stage, message, {{"psk_order", static_cast<int>(cfg.modulation)}, {"sample_rate_hz", cfg.sampleRate},
        {"backend", cfg.backend == psk::Backend::cuda ? "CUDA" : "CPU"}, {"filter_order", cfg.filterOrder},
        {"filter_method", static_cast<int>(cfg.filterMethod)}, {"bandwidth", cfg.bandwidth}, {"sync", cfg.recoverSync},
        {"fir_path",int(cfg.firPath)},{"fir_block_size",int(cfg.blockSize)},
        {"eb_n0_db", c.ebN0Db}, {"noise", c.noise}, {"seed", QString::number(c.seed)}, {"phase_deg", c.phaseDegrees},
        {"offset_hz", c.frequencyHz}, {"delay_symbols", c.delaySymbols}, {"frame_delay_symbols", c.frameDelaySymbols},
        {"radio",m8::radioJson(c.radio)}, {"clock_ppm", c.clockPpm}, {"echo_gain", c.echoGain}, {"echo_samples", c.echoSamples}, {"fade_depth", c.fadeDepth},
        {"carrier",carrierJson(cfg.carrier)}, {"bits_per_point", bits}, {"all_rates", allRates}});
}

void fileFinished(const MediaRequest& request, const MediaResult& result)
{
    if (result.cancelled || (result.written && (request.codec == VideoCodec::passthrough || result.decoded))) return;
    auto details = context(request);
    details.insert("frames", static_cast<qint64>(result.frames));
    details.insert("rejected", static_cast<qint64>(result.dropped));
    details.insert("bit_errors", static_cast<qint64>(result.errors));
    failure("transfer", result.message, details);
}

void servicesFinished(const MediaRequest& request, const MediaResult& result, qint64 queueDrops, const QString& error)
{
    auto details = context(request);
    details.insert("frames",qint64(result.frames));
    details.insert("rejected",qint64(result.dropped));
    details.insert("queue_drops",queueDrops);
    if (!error.isEmpty()) failure("multiplex",error,details);
    else if (request.experiment || queueDrops || result.dropped)
        record("info","multiplex",QStringLiteral("无线多业务已结束，发送 %1 包，信道拒收 %2 包，队列丢弃 %3 包。")
            .arg(result.frames).arg(result.dropped).arg(queueDrops),details);
}

void streamStartFailed(const StreamRequest& request, const QString& error)
{
    failure("stream.start", error, context(request.media, &request));
}

void streamFinished(const StreamRequest& request, const StreamResult& result)
{
    const bool failed = !result.recovered || !result.audio.error.isEmpty()
        || !result.previewError.isEmpty() || !result.capture.error.isEmpty();
    const bool timely = result.previewEnabled ? result.playbackKeptUp(request.media.videoFps) : result.keptUp;
    auto data = context(request.media, &request);
    const auto& resources = result.resourceReport;
    if (!resources.isEmpty()) {
        // Bound light logs even for a session lasting hours. Full history is in M8.
        auto summary = resources;
        summary.remove("recent");
        data.insert("system_resources",summary);
    }
    if (result.retryAttempts || !result.repairFailure.isEmpty()) {
        data.insert("retry_attempts", static_cast<qint64>(result.retryAttempts));
        data.insert("repaired_packets", static_cast<qint64>(result.repairedPackets));
        data.insert("repaired_rejections", static_cast<qint64>(result.repairedRejections));
        data.insert("max_recovery_ms", result.recoveryMaxMs);
        data.insert("recovery_queue_peak_bytes", result.recoveryQueuePeakBytes);
        data.insert("repair_failure",result.repairFailure);
    }
    if (!failed && timely && result.previewFallback.isEmpty()) {
        // A clean run must also be reachable from its JSONL, without logging any media.
        if (resources.value("incident_windows").toInt()>0)
            record("warning","stream",QStringLiteral("收发完成，系统资源诊断记录了异常时段。"),data);
        else if (result.repairedPackets)
            record("info","stream",QStringLiteral("重传补回 %1 个分组，接收流已通过完整性校验。").arg(result.repairedPackets),data);
        else if (request.media.experiment)
            record("info","stream",QStringLiteral("收发完成，可打开关联的 M8 实验。"),data);
        return;
    }
    const auto& media = result.media;
    const auto pictures = request.replay ? request.replay->capture(data, true) : QJsonArray{};
    data.insert("frames", static_cast<qint64>(media.frames));
    data.insert("rejected", static_cast<qint64>(media.dropped));
    data.insert("encoded", media.encodedFrames);
    data.insert("decoded", media.decodedFrames);
    data.insert("presented", static_cast<qint64>(result.presentedFrames));
    data.insert("preview_drops", static_cast<qint64>(result.previewDroppedFrames));
    data.insert("presentation_gap_max_ms", result.presentationGapMaxMs);
    data.insert("capture_overwrites", static_cast<qint64>(result.capture.overwritten));
    data.insert("queue_peak_bytes", static_cast<qint64>(result.compressedQueuePeakBytes));
    data.insert("audio_underruns", result.audio.underruns);
    data.insert("audio_dropped_samples", result.audio.droppedSamples);
    data.insert("packet_p95_ms", result.packetDelay95Ms);
    data.insert("realtime_failures", result.realtimeFailures);
    data.insert("wall_ms", result.wallMs);
    data.insert("last_link_change", result.linkChanges.isEmpty() ? QJsonValue() : result.linkChanges.last());
    data.insert("capture_error", brief(result.capture.error));
    data.insert("audio_error", brief(result.audio.error));
    data.insert("preview_error", brief(result.previewError));
    data.insert("preview_fallback", brief(result.previewFallback));
    for (const auto* key : {"encoder_exit_code", "decoder_exit_code", "decoder_pipe_error_code", "encoder_pipe_error_code"})
        if (result.codecFailure.contains(key)) data.insert(key, result.codecFailure.value(key));
    if (failed) {
        const auto why = !result.capture.error.isEmpty() ? result.capture.error : !result.audio.error.isEmpty()
            ? result.audio.error : !result.previewError.isEmpty() ? result.previewError : media.message;
        record("error", "stream", why, data, pictures);
    } else {
        record("warning", "stream", timely ? QStringLiteral("预览已降级") : QStringLiteral("未满足实时播放判据"), data, pictures);
    }
}

void packetRejected(const MediaRequest& media, const StreamRequest* stream, const psk::LinkConfig& link,
                    quint64 revision, quint32 sequence, bool last, const QByteArray& bytes,
                    const psk::Delivery& delivery, quint64 rejected, qint64 filePosition, qint64 totalBytes)
{
    // A poor channel can reject thousands of packets per second. Sample powers of two after the first.
    if ((rejected & (rejected - 1)) != 0) return;
    auto details = context(media, stream);
    QJsonArray pictures;
    if (stream && stream->replay) pictures = stream->replay->capture(details, rejected == 1);
    if (!stream && filePosition >= 0) {
        details.insert("file_position", filePosition);
        details.insert("total_bytes", totalBytes);
    }
    details.insert("link", linkFields(link));
    details.insert("revision", static_cast<qint64>(revision));
    details.insert("sequence", static_cast<qint64>(sequence));
    details.insert("last", last);
    details.insert("bytes", bytes.size());
    details.insert("rejected", static_cast<qint64>(rejected));
    const auto original = decision(delivery, last);
    details.insert("observed", original);
    record("error", "link.reject", QStringLiteral("通信帧 %1 未通过校验（%2），纠错前误码 %3 位，累计拒帧 %4")
        .arg(sequence).arg(original.value("reason").toString()).arg(delivery.bitErrors).arg(rejected), details, pictures);
    if (rejected != 1) return;

    // A single diagnostic pass, without instrument publication, output, or updating any transport counter.
    // Bytes are only available here and never leave memory. Do not retry delivery even if replay succeeds.
    try {
        const auto* p = reinterpret_cast<const std::uint8_t*>(bytes.constData());
        const auto replay = psk::transmit(link, {p, p + bytes.size()}, sequence, last);
        const auto observed = decision(replay, last);
        const bool same = original == observed;
        details.insert("replay", observed);
        details.insert("matched", same);
        record(same ? "info" : "warning", "link.replay", same ? QStringLiteral("通信帧 %1 的拒收原因和误码统计已复现").arg(sequence)
            : QStringLiteral("通信帧 %1 的复算结果与原判决不同").arg(sequence), details);
    } catch (const std::exception& e) {
        failure("link.replay", QString::fromUtf8(e.what()), details);
    }
}

bool openReplay(QWidget& window, const QString& path)
{
    auto* button = window.findChild<QPushButton*>("runtimeLogButton");
    auto* tabs = window.findChild<QTabWidget*>("runtimeLogTabs");
    auto* replay = window.findChild<QWidget*>("diagnosticReplay");
    if (!button || !tabs || !replay) return false;
    button->click();
    tabs->setCurrentWidget(replay);
    return importLog(replay, path);
}

QPushButton* logButton(QWidget* parent)
{
    auto* button = new QPushButton(QStringLiteral("运行日志"), parent);
    button->setObjectName(QStringLiteral("runtimeLogButton"));
    auto* dialog = new QDialog(parent);
    dialog->setObjectName(QStringLiteral("runtimeLogDialog"));
    dialog->setWindowTitle(QStringLiteral("运行日志 · 本机诊断"));
    dialog->resize(1020, 690);
    auto* layout = new QVBoxLayout(dialog);
    auto* view = new QPlainTextEdit;
    view->setObjectName(QStringLiteral("runtimeLogView"));
    view->setReadOnly(true);
    view->setPlaceholderText(QStringLiteral("本次启动尚无异常。首次拒帧会自动复算，结果仅供诊断。"));
    auto* label = new QLabel;
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* folder = new QPushButton(QStringLiteral("打开日志目录"));
    auto* tabs = new QTabWidget;
    tabs->setObjectName(QStringLiteral("runtimeLogTabs"));
    tabs->addTab(view, QStringLiteral("实时记录"));
    auto* replay = replayPanel(tabs);
    tabs->addTab(replay, QStringLiteral("故障回放"));
    auto* open = new QPushButton(QStringLiteral("导入日志回放…"));
    open->setObjectName(QStringLiteral("importLogButton"));
    open->setProperty("primary", true);
    auto* current = new QPushButton(QStringLiteral("回放本次日志"));
    current->setObjectName(QStringLiteral("replayCurrentButton"));
    auto* tools = new QHBoxLayout;
    tools->addWidget(open);
    tools->addWidget(current);
    tools->addStretch();
    tools->addWidget(folder);
    layout->addLayout(tools);
    layout->addWidget(label);
    layout->addWidget(tabs, 1);
    const auto path = journal().path;
    label->setText(path.isEmpty() ? QStringLiteral("日志目录必须位于 D 盘，当前仅在内存中显示。")
        : QStringLiteral("显示最近 100 条记录。完整日志在首次异常时创建。\n%1").arg(QDir::toNativeSeparators(path)));
    folder->setEnabled(!path.isEmpty());
    QObject::connect(tabs, &QTabWidget::currentChanged, label, [label](int index) { label->setVisible(index == 0); });
    const auto load = [tabs, replay](const QString& file) {
        tabs->setCurrentWidget(replay);
        importLog(replay, file);
    };
    QObject::connect(current, &QPushButton::clicked, dialog, [load, path] { load(path); });
    QObject::connect(open, &QPushButton::clicked, dialog, [load, path, dialog] {
        const auto file = QFileDialog::getOpenFileName(dialog, QStringLiteral("导入 PSK Lab 运行日志"),
            QFileInfo(path).absolutePath(), QStringLiteral("运行日志 (*.jsonl)"), nullptr, QFileDialog::DontUseNativeDialog);
        if (!file.isEmpty()) load(file);
    });
    QObject::connect(folder, &QPushButton::clicked, dialog, [path] {
        const auto directory = QFileInfo(path).absolutePath();
        if (!QDir().mkpath(directory) || !QDesktopServices::openUrl(QUrl::fromLocalFile(directory)))
            failure("journal", QStringLiteral("无法打开日志目录。"));
    });
    QObject::connect(button, &QPushButton::clicked, dialog, [dialog] {
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
    });
    auto* timer = new QTimer(button);
    QObject::connect(timer, &QTimer::timeout, button, [button, view, n = 0]() mutable {
        auto& j = journal();
        QStringList recent;
        int unsaved = 0;
        {
            const std::lock_guard guard(j.mutex);
            if (j.count == n) return;
            n = j.count;
            recent = j.recent;
            unsaved = j.unsaved;
        }
        button->setText(unsaved ? QStringLiteral("日志未写入 · %1").arg(unsaved) : QStringLiteral("运行日志 · %1").arg(n));
        view->setPlainText(recent.join(u'\n'));
        view->moveCursor(QTextCursor::Start);
    });
    timer->start(300);
    return button;
}

} // namespace diagnostics
