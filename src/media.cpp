#include "media.hpp"
#include "experiment.hpp"
#include "diagnostics.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeDatabase>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <stdexcept>

bool checkOutputPaths(const QStringList& inputs, const QStringList& outputs)
{
    const auto key = [](const QFileInfo& file) {
        const auto canonical = file.canonicalFilePath();
        if (!canonical.isEmpty()) return canonical;
        // Also resolve junctions for files that have not yet been created.
        const auto parent = file.dir().canonicalPath();
        return parent.isEmpty() ? QDir::cleanPath(file.absoluteFilePath()) : QDir(parent).filePath(file.fileName());
    };
    auto protectedPaths = inputs;
    for (const auto& path : outputs) {
        if (path.isEmpty()) continue;
        const QFileInfo target(path);
        const auto name = key(target);
        for (const auto& previous : protectedPaths) {
            if (previous.isEmpty()) continue;
            const QFileInfo other(previous);
            std::error_code ec;
            if (name.compare(key(other), Qt::CaseInsensitive) == 0
                || (target.exists() && other.exists()
                    && std::filesystem::equivalent(target.filesystemFilePath(), other.filesystemFilePath(), ec))) {
                qWarning("Refusing conflicting input, output or diagnostic paths.");
                return false;
            }
        }
        protectedPaths.append(path);
    }
    return true;
}

namespace {

struct CodecRun {
    QString error;
    double milliseconds = 0;
    int frames = 0;
    bool cancelled = false;
};

psk::SignalSource fileSignalSource(const QFileInfo& input, bool encodedVideo)
{
    using psk::SignalSource;
    if (encodedVideo) return SignalSource::videoFile;
    const auto mime = QMimeDatabase().mimeTypeForFile(input).name();
    if (mime.startsWith(QStringLiteral("text/"))) return SignalSource::textFile;
    if (mime.startsWith(QStringLiteral("image/"))) return SignalSource::imageFile;
    if (mime.startsWith(QStringLiteral("audio/"))) return SignalSource::audioFile;
    if (mime.startsWith(QStringLiteral("video/"))) return SignalSource::videoFile;
    return SignalSource::binaryFile;
}

CodecRun ffmpeg(const QStringList& arguments, const QString& directory, const TransferCancelled& cancelled)
{
    const QString executable = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (executable.isEmpty()) {
        return {QStringLiteral("PATH 中未找到 FFmpeg，硬件编码与解码需要本机 FFmpeg。")};
    }
    QProcess process;
    process.setWorkingDirectory(directory);
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("TEMP"), directory);
    environment.insert(QStringLiteral("TMP"), directory);
    environment.insert(QStringLiteral("CUDA_CACHE_DISABLE"), QStringLiteral("1"));
    process.setProcessEnvironment(environment);
    const QStringList prefix{QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"),
        QStringLiteral("-nostdin"), QStringLiteral("-nostats"), QStringLiteral("-progress"), QStringLiteral("pipe:1")};
    QElapsedTimer timer;
    timer.start();
    process.start(executable, prefix + arguments, QIODevice::ReadOnly);
    if (!process.waitForStarted(5000)) {
        return {process.errorString()};
    }
    CodecRun run;
    QByteArray pending;
    QByteArray diagnostic;
    for (;;) {
        if (cancelled && cancelled()) {
            process.kill();
            process.waitForFinished(3000);
            run.cancelled = true;
            run.error = QStringLiteral("已取消");
            break;
        }
        if (process.state() != QProcess::NotRunning) process.waitForReadyRead(1000);
        pending += process.readAllStandardOutput();
        diagnostic += process.readAllStandardError();
        diagnostic = diagnostic.right(4096);
        qsizetype lineEnd = 0;
        while ((lineEnd = pending.indexOf('\n')) >= 0) {
            const auto line = pending.first(lineEnd).trimmed();
            if (line.startsWith("frame=")) {
                run.frames = std::max(run.frames, line.sliced(6).trimmed().toInt());
            }
            pending.remove(0, lineEnd + 1);
        }
        if (process.state() == QProcess::NotRunning) break;
    }
    diagnostic += process.readAllStandardError();
    run.milliseconds = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    if (!run.cancelled && (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)) {
        run.error = QString::fromLocal8Bit(diagnostic.right(4096)).trimmed();
        if (run.error.isEmpty()) {
            run.error = QStringLiteral("FFmpeg 退出码 %1").arg(process.exitCode());
        }
    }
    return run;
}

} // namespace

static std::array<char,16> frameDigest(const QByteArray& packet)
{
    const auto hash=QCryptographicHash::hash(packet,QCryptographicHash::Sha256);
    std::array<char,16> digest{};
    std::copy_n(hash.constData(),digest.size(),digest.begin());
    return digest;
}

void FileTraceBook::open(const QString& input, const QString& output)
{
    const std::lock_guard lock(mutex_);
    input_=input;
    output_=output;
    entries_.clear();
    settings_.clear();
    latest_={};
    firstError_=-1;
    firstErrorBytes_.clear();
}

void FileTraceBook::record(const psk::LinkConfig& link,quint64 revision,quint64 start,const QByteArray& bytes,
                           bool last,const psk::Delivery& result,std::shared_ptr<const psk::SymbolTrace> trace)
{
    const auto digest=frameDigest(bytes);
    const std::lock_guard lock(mutex_);
    if (settings_.empty() || settings_.back().first!=revision) settings_.emplace_back(revision,link);
    const bool accepted=result.valid && result.finalFrame==last;
    if (firstError_<0 && (result.bitErrors || !accepted)) {
        firstError_=int(entries_.size());
        // A rejected transcoded file has no committed output to re-read.
        firstErrorBytes_=bytes;
    }
    entries_.push_back({start,link.radio.startSeconds,digest,quint32(settings_.size()-1),quint16(bytes.size()),quint16(result.bitErrors),
                        quint16(result.correctedWords),quint16(result.samples),last,accepted});
    if(trace) latest_={std::move(trace),start,revision};
}

FileTraceFrame FileTraceBook::latest() const
{
    const std::lock_guard lock(mutex_);
    return latest_;
}

int FileTraceBook::firstErrorFrame() const
{
    const std::lock_guard lock(mutex_);
    return firstError_;
}

FileTraceFrame FileTraceBook::read(quint32 sequence) const
{
    Entry entry{};
    psk::LinkConfig link;
    FileTraceFrame out;
    QStringList paths;
    QByteArray fault;
    {
        const std::lock_guard lock(mutex_);
        if (latest_.trace && latest_.trace->sequence==sequence) return latest_;
        if (sequence>=entries_.size()) {
            out.error=QStringLiteral("该帧尚未发射");
            return out;
        }
        entry=entries_[sequence];
        out.startSample=entry.start;
        out.revision=settings_[entry.settings].first;
        link=settings_[entry.settings].second;
        // Restore the simulation clock, not the wall time of the GUI.
        link.radio.startSeconds=entry.startSeconds;
        paths={input_,output_};
        if (int(sequence)==firstError_) {
            fault=firstErrorBytes_;
            paths.prepend(QString{});
        }
    }
    for (const auto& path:paths) {
        auto packet=fault;
        if (!path.isEmpty()) {
            QFile source(path);
            if (!source.open(QIODevice::ReadOnly) || !source.seek(qint64(sequence)*psk::payloadBytes)) continue;
            packet=source.read(entry.length);
        }
        if (packet.size()!=entry.length || frameDigest(packet)!=entry.digest) continue;
        auto tap=std::make_shared<psk::SymbolTrace>();
        psk::PacketObservation observation;
        observation.trace=tap.get();
        try {
            const auto* begin=reinterpret_cast<const std::uint8_t*>(packet.constData());
            psk::transmit(link,{begin,begin+packet.size()},sequence,entry.last,observation);
            if (tap->samples!=entry.samples || tap->errors!=entry.errors ||
                tap->corrected!=entry.corrections || tap->accepted!=entry.accepted) {
                out.error=QStringLiteral("复算与原帧的计数或校验不一致，已停止显示");
            } else {
                out.trace=std::move(tap);
                out.replay=true;
            }
        } catch (const std::exception& e) {
            out.error=QString::fromUtf8(e.what());
        }
        return out;
    }
    out.error=QStringLiteral("原帧数据已改变或不可读，无法复算");
    return out;
}

int FileProgress::permille() const
{
    const auto n=plannedIntervals ? air.dataIntervals : bits;
    const auto total=plannedIntervals ? plannedIntervals : plannedWireBits;
    return total ? int(std::min<quint64>(1000,n*1000/total)) : 0;
}

QString describeMedium(const psk::LinkConfig& link)
{
    QStringList terms{QStringLiteral("仿真无线空口")};
    const auto& radio=link.radio;
    if (radio.model==psk::Fading::none)
        terms << (link.echoGain>0 ? QStringLiteral("静态双径") : QStringLiteral("静态直达"));
    else {
        terms << (radio.model==psk::Fading::rayleigh ? QStringLiteral("瑞利 · 无直射")
            : QStringLiteral("莱斯 K=%1 dB").arg(radio.kDb));
        terms << QStringLiteral("%1 MHz / %2 km/h / 最大多普勒 %3 Hz")
            .arg(radio.carrierMHz).arg(radio.speedKmh).arg(radio.dopplerHz(),0,'f',1);
    }
    if (link.echoGain>0)
        terms << QStringLiteral("回波 %1 / %2 μs").arg(link.echoGain).arg(link.echoSamples*1e6/link.sampleRate,0,'f',3);
    if (link.fadeDepth>0) terms << QStringLiteral("周期衰落 %1").arg(link.fadeDepth);
    terms << (link.noise ? QStringLiteral("AWGN %1 dB").arg(link.sampleSnrDb) : QStringLiteral("无加性噪声"));
    return terms.join(QStringLiteral("  ·  "));
}

static MediaResult runTransfer(const MediaRequest& request, const TransferProgress& progress,
                               const TransferCancelled& cancelled)
{
    MediaResult result;
    result.output = request.output;
    result.lastLink=request.link;
    const bool video = request.codec != VideoCodec::passthrough;
    const QFileInfo source(request.input);
    const QFileInfo destination(request.output);
    if (!source.isFile() || !source.isReadable() || request.output.isEmpty() || destination.isDir()) {
        result.message = QStringLiteral("请选择可读取的发送文件与接收文件路径。");
        return result;
    }
    if (!checkOutputPaths({request.input}, {request.output})) {
        result.message = QStringLiteral("请为接收文件选择另一个路径。");
        return result;
    }
    const QString directory = destination.absolutePath();
    if (!QDir(directory).exists()) {
        result.message = QStringLiteral("接收文件所在目录不存在。");
        return result;
    }

    QString inputPath = source.absoluteFilePath();
    std::optional<QTemporaryDir> scratch;
    if (video) {
        scratch.emplace(QDir(directory).filePath(QStringLiteral(".psklab-media-XXXXXX")));
        if (!scratch->isValid()) {
            result.message = scratch->errorString();
            return result;
        }
        if (progress) progress(result, QStringLiteral("正在使用 NVENC 编码，尚未发射"));
        inputPath = scratch->filePath(QStringLiteral("encoded.mp4"));
        const QString codec = request.codec == VideoCodec::hevc ? QStringLiteral("hevc_nvenc") : QStringLiteral("av1_nvenc");
        QStringList arguments{QStringLiteral("-y"), QStringLiteral("-i"), source.absoluteFilePath(),
            QStringLiteral("-map"), QStringLiteral("0:v:0"), QStringLiteral("-map"), QStringLiteral("0:a?"),
            QStringLiteral("-c:v"), codec, QStringLiteral("-preset"), QStringLiteral("p4"),
            QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"), QStringLiteral("-c:a"), QStringLiteral("aac")};
        QStringList filters;
        if (request.videoHeight > 0) filters << QStringLiteral("scale=-2:%1").arg(request.videoHeight);
        if (request.videoFps > 0) filters << QStringLiteral("fps=%1").arg(request.videoFps);
        if (!filters.isEmpty()) arguments << QStringLiteral("-vf") << filters.join(',');
        if (request.videoSeconds > 0) arguments << QStringLiteral("-t") << QString::number(request.videoSeconds);
        arguments << inputPath;
        const auto encode = ffmpeg(arguments, scratch->path(), cancelled);
        result.encodeMs = encode.milliseconds;
        result.encodedFrames = encode.frames;
        if (encode.cancelled) {
            result.cancelled = true;
            result.message = QStringLiteral("已取消视频编码。");
            return result;
        }
        if (!encode.error.isEmpty()) {
            result.message = QStringLiteral("NVENC 编码失败\n%1").arg(encode.error);
            return result;
        }
    }

    QFile input(inputPath);
    QSaveFile output(destination.absoluteFilePath());
    if (!input.open(QIODevice::ReadOnly) || !output.open(QIODevice::WriteOnly)) {
        result.message = !input.isOpen() ? input.errorString() : output.errorString();
        return result;
    }
    result.sourceBytes = input.size();
    if (request.traces) request.traces->open(input.fileName(),destination.absoluteFilePath());
    result.plannedFrames=std::max<quint64>(1,(quint64(result.sourceBytes)+psk::payloadBytes-1)/psk::payloadBytes);
    if (result.plannedFrames>quint64(UINT32_MAX)+1) {
        result.message=QStringLiteral("文件超出物理帧序号范围。");
        return result;
    }
    QCryptographicHash txHash(QCryptographicHash::Sha256);
    QCryptographicHash rxHash(QCryptographicHash::Sha256);
    QElapsedTimer timer;
    timer.start();
    qint64 nextUpdate=0;
    psk::PacketObservation observation;
    if (request.instrument) observation = {request.instrument.get(), fileSignalSource(source, video)};
    bool instrumentStarted=false;
    do {
        if (cancelled && cancelled()) {
            output.cancelWriting();
            result.cancelled = true;
            result.linkMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;
            result.message = QStringLiteral("已取消文件传输。");
            return result;
        }
        const auto bytes = input.read(static_cast<qint64>(psk::payloadBytes));
        if (input.error() != QFileDevice::NoError || result.frames > UINT32_MAX) {
            result.message = QStringLiteral("读取文件或生成帧序号失败。");
            return result;
        }
        const auto raw = reinterpret_cast<const std::uint8_t*>(bytes.constData());
        const std::vector<std::uint8_t> payload(raw, raw + bytes.size());
        txHash.addData(bytes);
        const bool last = input.atEnd();
        psk::Delivery frame;
        auto link = request.link;
        quint64 revision=0;
        if(request.fileControls) {
            const std::lock_guard lock(request.fileControls->mutex);
            link=request.fileControls->settings;
            revision=request.fileControls->revision;
        }
        link.radio.startSeconds += result.samples / link.sampleRate;
        const bool refresh=!result.frames || last || timer.elapsed()>=nextUpdate;
        try {
            auto tap = observation;
            if(!instrumentStarted && tap.monitor && tap.monitor->active()) {
                tap.monitor->clear(tap.source);
                instrumentStarted=true;
            }
            auto iq = request.experiment ? request.experiment->taps() : nullptr;
            tap.iq = iq.get();
            const auto seq = static_cast<std::uint32_t>(result.frames);
            std::shared_ptr<psk::SymbolTrace> capture;
            if (request.traces && refresh) {
                capture=std::make_shared<psk::SymbolTrace>();
                tap.trace=capture.get();
            }
            frame = psk::transmit(link, payload, seq, last, tap);
            if (request.traces)
                request.traces->record(link,revision,result.samples,bytes,last,frame,std::move(capture));
            const bool valid=frame.valid && frame.finalFrame==last;
            result.carrierHistory.append(seq,frame.carrier,valid);
            if(instrumentStarted) request.instrument->recordCarrier(observation.source,seq,frame.carrier,valid);
            if (request.experiment) request.experiment->packet(link,revision,seq,last,bytes,frame,iq,frame.milliseconds);
        } catch (const std::exception& error) {
            result.message = QString::fromUtf8(error.what());
            return result;
        }
        if (!result.frames) {
            result.plannedWireBits=frame.wireBits*result.plannedFrames;
            if (link.mode!=psk::PhysicalLink::adaptiveOfdm)
                result.plannedIntervals=frame.air.dataIntervals*result.plannedFrames;
        }
        result.lastLink=link;
        result.revision=revision;
        result.air+=frame.air;
        result.lastFrame=frame.air;
        result.lastFrameSamples=frame.samples;
        ++result.frames;
        result.bits += frame.wireBits;
        result.errors += frame.bitErrors;
        result.corrections += frame.correctedWords;
        result.samples += frame.samples;
        result.gpuBytes = std::max(result.gpuBytes, frame.gpuBytes);
        for (std::size_t i = 0; i < result.tones.size(); ++i) result.tones[i] += frame.tones[i];
        if (frame.valid && frame.finalFrame == last) {
            const auto length = static_cast<qsizetype>(frame.payload.size());
            if (length > 0) {
                const auto* data = reinterpret_cast<const char*>(frame.payload.data());
                rxHash.addData(QByteArrayView(data, length));
                if (output.write(data, length) != length) {
                    result.message = output.errorString();
                    return result;
                }
            }
            result.recoveredBytes += length;
        } else {
            ++result.dropped;
            diagnostics::packetRejected(request, nullptr, link, revision, static_cast<quint32>(result.frames - 1),
                                        last, bytes, frame, result.dropped, input.pos(), result.sourceBytes);
        }
        if (refresh) {
            nextUpdate=timer.elapsed()+33;
            if (progress) progress(result,last ? QStringLiteral("已发完，正在校验接收文件")
                                 : QStringLiteral("正在发射与解调"));
        }
    } while (!input.atEnd());
    result.linkMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    if (result.dropped || result.frames!=result.plannedFrames || result.recoveredBytes != result.sourceBytes || rxHash.result() != txHash.result()) {
        output.cancelWriting();
        result.message = QStringLiteral("收到 %1 / %2 帧，文件完整性校验失败。").arg(result.frames - result.dropped).arg(result.frames);
        return result;
    }
    if (!output.commit()) {
        result.message = output.errorString();
        return result;
    }
    result.sha256 = rxHash.result().toHex();
    result.written = true;
    result.message = QStringLiteral("接收文件已通过 CRC32 和 SHA-256 完整性验证。");
    if (video) {
        if (progress) progress(result, QStringLiteral("文件校验通过，正在用 NVDEC 校验接收视频"));
        const auto decode = ffmpeg({QStringLiteral("-hwaccel"), QStringLiteral("cuda"),
            QStringLiteral("-hwaccel_output_format"), QStringLiteral("cuda"), QStringLiteral("-i"),
            destination.absoluteFilePath(), QStringLiteral("-map"), QStringLiteral("0:v:0"),
            QStringLiteral("-an"), QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-")}, scratch->path(), cancelled);
        result.decodeMs = decode.milliseconds;
        result.decodedFrames = decode.frames;
        result.decoded = decode.error.isEmpty() && result.decodedFrames > 0;
        result.cancelled = decode.cancelled;
        if (decode.cancelled) {
            result.message += QStringLiteral(" 已取消 NVDEC 校验。");
        } else if (result.decoded) {
            result.message += QStringLiteral(" NVDEC 已解码 %1 帧。").arg(result.decodedFrames);
        } else {
            result.message += QStringLiteral("\nNVDEC 验证失败\n%1").arg(decode.error);
        }
    }
    return result;
}

MediaResult transferFile(const MediaRequest& request, const TransferProgress& progress,
                         const TransferCancelled& cancelled)
{
    auto result = runTransfer(request, progress, cancelled);
    if (request.experiment) request.experiment->finish(result);
    diagnostics::fileFinished(request, result);
    return result;
}

bool writeMediaReport(const QString& filename, const MediaRequest& request, const MediaResult& result)
{
    if (!checkOutputPaths({request.input, request.output}, {filename})) return false;
    const auto& cfg = request.link;
    const double airSeconds = result.samples / cfg.sampleRate;
    const double netBits = result.written ? result.recoveredBytes * 8.0 : 0.0;
    const double netRate = airSeconds > 0 ? netBits / airSeconds : 0.0;
    QJsonArray allocation;
    for (const auto count : result.tones) allocation.append(static_cast<qint64>(count));
    const auto& air=result.air;
    const QJsonObject transmission{
        {"medium","simulated_wireless"},{"description",describeMedium(result.lastLink)},
        {"interval_unit",cfg.mode==psk::PhysicalLink::singleCarrier ? "psk_symbol" : "ofdm_block"},
        {"planned_frames",qint64(result.plannedFrames)},{"planned_wire_bits",qint64(result.plannedWireBits)},
        {"planned_data_intervals",result.plannedIntervals ? QJsonValue(qint64(result.plannedIntervals)) : QJsonValue::Null},
        {"sent_data_intervals",qint64(air.dataIntervals)},{"mapped_symbols",qint64(air.mappedSymbols)},
        {"training_intervals",qint64(air.training)},{"pilot_symbols",qint64(air.pilots)},
        {"guard_intervals",qint64(air.guards)},{"feedback_bpsk_bits",qint64(air.feedbackBits)},
        {"cyclic_prefix_samples",qint64(air.prefixSamples)},{"tx_permille",result.permille()},
        {"last_frame_samples",qint64(result.lastFrameSamples)},
        {"last_revision",qint64(result.revision)},{"last_link",m8::configJson(result.lastLink)}};
    const QJsonObject metrics{
        {"transmission",transmission},{"initial_link",m8::configJson(cfg)},
        {"version", QCoreApplication::applicationVersion()}, {"run_id", request.runId},
        {"experiment",request.experiment ? QFileInfo(request.experiment->path()).fileName() : QString{}},
        {"input", request.input}, {"output", result.output}, {"written", result.written}, {"message", result.message},
        {"cancelled", result.cancelled},
        {"sha256", QString::fromLatin1(result.sha256)}, {"payload_bytes", result.sourceBytes}, {"recovered_bytes", result.recoveredBytes},
        {"packet_frames", static_cast<qint64>(result.frames)}, {"crc_failed_frames", static_cast<qint64>(result.dropped)},
        {"wire_bits", static_cast<qint64>(result.bits)}, {"wire_bit_errors", static_cast<qint64>(result.errors)},
        {"ber_before_fec", result.bits > 0 ? static_cast<double>(result.errors) / result.bits : 0.0},
        {"hamming_syndromes", static_cast<qint64>(result.corrections)}, {"simulated_samples", static_cast<qint64>(result.samples)},
        {"simulated_seconds", airSeconds}, {"net_bits_per_second", netRate},
        {"net_bits_per_second_hz", netRate / (psk::nominalLinkBandwidthFraction * cfg.sampleRate)},
        {"link_ms", result.linkMs}, {"encode_ms", result.encodeMs}, {"decode_ms", result.decodeMs},
        {"gpu_buffer_peak_bytes", static_cast<qint64>(result.gpuBytes)}, {"nvdec_ok", result.decoded},
        {"encoded_frames", result.encodedFrames}, {"decoded_frames", result.decodedFrames}, {"tone_counts", allocation},
        {"link_mode", static_cast<int>(cfg.mode)}, {"psk_order", static_cast<int>(cfg.modulation)}, {"fec", cfg.fec},
        {"seed", static_cast<qint64>(cfg.seed)}, {"sample_snr_db", cfg.sampleSnrDb}, {"sample_rate_hz", cfg.sampleRate},
        {"echo_gain", cfg.echoGain}, {"echo_samples", cfg.echoSamples}, {"fade_depth", cfg.fadeDepth},
        {"radio",m8::radioJson(cfg.radio)},
        {"carrier",carrierJson(cfg.carrier)},{"carrier_history",carrierSummary(result.carrierHistory)},
        {"backend", cfg.backend == psk::Backend::cuda ? "CUDA" : "CPU"},
        {"codec", static_cast<int>(request.codec)}, {"video_height", request.videoHeight}, {"video_fps", request.videoFps}
    };
    const auto json = QJsonDocument(metrics).toJson();
    QSaveFile file(filename);
    return file.open(QIODevice::WriteOnly) && file.write(json) == json.size() && file.commit();
}
