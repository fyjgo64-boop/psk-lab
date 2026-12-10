#include "stream.hpp"

#include "psklab/resources.hpp"

#include <QCryptographicHash>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QPainter>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>
#include <QThreadPool>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <optional>
#include <utility>

namespace {

constexpr int previewWidth = 480;
constexpr int previewHeight = 270;
constexpr qsizetype previewBytes = previewWidth * previewHeight * 4;
constexpr qsizetype packetSize = static_cast<qsizetype>(psk::payloadBytes);
constexpr qsizetype packetSlots = 64;
constexpr qsizetype compressedLimit = 512 * 1024;
constexpr qsizetype decoderLimit = 128 * 1024;
constexpr qsizetype rawPreviewLimit = 64 * previewBytes;
constexpr std::size_t latencyBuckets = 4001;

class DeviceMemory {
public:
    DeviceMemory() : lib_(QLatin1String("nvml"))
    {
        init_ = reinterpret_cast<Init>(lib_.resolve("nvmlInit_v2"));
        shutdown_ = reinterpret_cast<Init>(lib_.resolve("nvmlShutdown"));
        const auto byIndex = reinterpret_cast<Handle>(lib_.resolve("nvmlDeviceGetHandleByIndex_v2"));
        get_ = reinterpret_cast<Get>(lib_.resolve("nvmlDeviceGetMemoryInfo"));
        ready_ = init_ && shutdown_ && byIndex && get_ && init_() == 0;
        if (ready_) byIndex(0, &device_);
    }
    ~DeviceMemory() { if (ready_) shutdown_(); }

    std::uint64_t used() const
    {
        Memory info{};
        return device_ && get_(device_, &info) == 0 ? info.used : 0;
    }

private:
    struct Memory { unsigned long long total, free, used; };
    using Init = int (*)();
    using Handle = int (*)(unsigned, void**);
    using Get = int (*)(void*, Memory*);

    QLibrary lib_;
    Init init_ = nullptr;
    Init shutdown_ = nullptr;
    Get get_ = nullptr;
    void* device_ = nullptr;
    bool ready_ = false;
};

struct ProcessLog {
    QByteArray tail;
    QByteArray pending;
    int frames = 0;

    void read(QProcess& process)
    {
        const auto data = process.readAllStandardError();
        if (data.isEmpty()) return;
        tail = (tail + data).right(8192);
        pending += data;
        qsizetype index = 0;
        while ((index = pending.indexOf('\n')) >= 0) {
            const auto line = pending.first(index).trimmed();
            if (line.startsWith("frame=")) frames = std::max(frames, line.sliced(6).trimmed().toInt());
            pending.remove(0, index + 1);
        }
        if (pending.size() > 4096) pending = pending.right(4096);
    }

    QString message() const
    {
        QStringList errors;
        for (const auto& line : tail.split('\n')) {
            if (!line.trimmed().isEmpty() && !line.contains('=')) errors.push_back(QString::fromLocal8Bit(line).trimmed());
        }
        return errors.mid(std::max<qsizetype>(0, errors.size() - 5)).join(u'\n');
    }
};

struct PacketResult {
    psk::Delivery frame;
    QString error;
};

struct Pending {
    QFuture<PacketResult> future;
    qint64 startedNs;
    bool last;
};

bool exitedSuccessfully(const QProcess& process)
{
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

QStringList logArguments()
{
    return {QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"),
            QStringLiteral("-stats_period"), QStringLiteral("0.25"), QStringLiteral("-progress"),
            QStringLiteral("pipe:2"), QStringLiteral("-nostats")};
}

QStringList encodeArguments(const StreamRequest& request, int width)
{
    const auto& media = request.media;
    const QString fps = QString::number(media.videoFps);
    const QString dimensions = QStringLiteral("%1x%2").arg(width).arg(media.videoHeight);
    QStringList arguments = logArguments();
    arguments << QStringLiteral("-init_hw_device") << QStringLiteral("cuda=psk:0");
    if (request.capture) {
        arguments << QStringLiteral("-f") << QStringLiteral("rawvideo") << QStringLiteral("-pixel_format")
                  << QStringLiteral("bgra") << QStringLiteral("-video_size") << dimensions
                  << QStringLiteral("-framerate") << fps << QStringLiteral("-i") << QStringLiteral("pipe:0");
    } else {
        if (request.repeatFile) arguments << QStringLiteral("-stream_loop") << QStringLiteral("-1");
        arguments << QStringLiteral("-re") << QStringLiteral("-readrate_initial_burst") << QStringLiteral("0.06")
                  << QStringLiteral("-probesize") << QStringLiteral("32768") << QStringLiteral("-analyzeduration")
                  << QStringLiteral("1") << QStringLiteral("-fpsprobesize") << QStringLiteral("0");
        if (request.hardwareInput) {
            arguments << QStringLiteral("-hwaccel") << QStringLiteral("cuda")
                      << QStringLiteral("-hwaccel_device") << QStringLiteral("psk")
                      << QStringLiteral("-hwaccel_output_format") << QStringLiteral("cuda")
                      << QStringLiteral("-threads") << QStringLiteral("1");
        }
        arguments << QStringLiteral("-i") << media.input;
        const QString resize = request.hardwareInput
            ? QStringLiteral("scale_cuda=%1:%2:format=nv12:force_original_aspect_ratio=decrease:force_divisible_by=2").arg(width).arg(media.videoHeight)
            : QStringLiteral("scale=%1:%2:force_original_aspect_ratio=decrease:force_divisible_by=2,format=nv12").arg(width).arg(media.videoHeight);
        arguments << QStringLiteral("-vf") << QStringLiteral("fps=%1,%2").arg(fps, resize);
    }
    if (!request.capture && media.videoSeconds > 0) arguments << QStringLiteral("-t") << QString::number(media.videoSeconds);
    const auto codec = media.codec == VideoCodec::av1 ? QStringLiteral("av1_nvenc") : QStringLiteral("hevc_nvenc");
    const QString bitrate = QStringLiteral("%1k").arg(request.bitrateKbps);
    arguments << QStringLiteral("-map") << QStringLiteral("0:v:0") << QStringLiteral("-an")
        << QStringLiteral("-c:v") << codec << QStringLiteral("-preset") << QStringLiteral("p1")
        << QStringLiteral("-tune") << QStringLiteral("ll") << QStringLiteral("-rc") << QStringLiteral("cbr")
        << QStringLiteral("-b:v") << bitrate << QStringLiteral("-maxrate") << bitrate
        << QStringLiteral("-bufsize") << QStringLiteral("%1k").arg(request.bitrateKbps / 2)
        << QStringLiteral("-g") << fps << QStringLiteral("-bf") << QStringLiteral("0")
        << QStringLiteral("-rc-lookahead") << QStringLiteral("0") << QStringLiteral("-zerolatency") << QStringLiteral("1")
        << QStringLiteral("-delay") << QStringLiteral("0") << QStringLiteral("-f") << QStringLiteral("matroska")
        << QStringLiteral("-cluster_size_limit") << QStringLiteral("8192")
        << QStringLiteral("-cluster_time_limit") << QStringLiteral("40") << QStringLiteral("-live") << QStringLiteral("1")
        << QStringLiteral("-flush_packets") << QStringLiteral("1") << QStringLiteral("pipe:1");
    return arguments;
}

QStringList decodeArguments()
{
    return logArguments() + QStringList{QStringLiteral("-init_hw_device"), QStringLiteral("cuda=psk:0"),
        QStringLiteral("-probesize"), QStringLiteral("32768"), QStringLiteral("-analyzeduration"), QStringLiteral("1"),
        QStringLiteral("-fpsprobesize"), QStringLiteral("0"), QStringLiteral("-threads"), QStringLiteral("1"),
        QStringLiteral("-flags"), QStringLiteral("low_delay"), QStringLiteral("-max_delay"), QStringLiteral("0"),
        QStringLiteral("-hwaccel"), QStringLiteral("cuda"), QStringLiteral("-hwaccel_device"), QStringLiteral("psk"),
        QStringLiteral("-hwaccel_output_format"), QStringLiteral("cuda"), QStringLiteral("-blocksize"), QStringLiteral("4096"),
        QStringLiteral("-f"), QStringLiteral("matroska"),
        QStringLiteral("-i"), QStringLiteral("pipe:0"), QStringLiteral("-map"), QStringLiteral("0:v:0"), QStringLiteral("-an"),
        QStringLiteral("-vf"), QStringLiteral("scale_cuda=%1:%2:format=nv12,hwdownload,format=nv12,format=bgra")
            .arg(previewWidth).arg(previewHeight), QStringLiteral("-pix_fmt"), QStringLiteral("bgra"),
        QStringLiteral("-c:v"), QStringLiteral("rawvideo"), QStringLiteral("-threads"), QStringLiteral("1"),
        QStringLiteral("-f"), QStringLiteral("rawvideo"), QStringLiteral("pipe:1")};
}

void configure(QProcess& process, const QString& directory)
{
    process.setWorkingDirectory(directory);
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("TEMP"), directory);
    environment.insert(QStringLiteral("TMP"), directory);
    const QString cache = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("results/.cuda-codec-cache"));
    const bool cached = QDir().mkpath(cache);
    environment.insert(QStringLiteral("CUDA_CACHE_DISABLE"), cached ? QStringLiteral("0") : QStringLiteral("1"));
    if (cached) {
        environment.insert(QStringLiteral("CUDA_CACHE_PATH"), cache);
        environment.insert(QStringLiteral("CUDA_CACHE_MAXSIZE"), QStringLiteral("134217728"));
    }
    process.setProcessEnvironment(environment);
}

void terminate(QProcess& process)
{
    if (process.state() != QProcess::NotRunning) {
        process.kill();
        process.waitForFinished(2000);
    }
}

double ms(qint64 ns) { return ns / 1e6; }

} // namespace

void CaptureFrames::submit(QImage image)
{
    if (image.isNull()) return;
    std::lock_guard<std::mutex> guard(mutex_);
    if (closed_) return;
    if (!clock_.isValid()) clock_.start();
    stats_.inputSize = image.size();
    ++stats_.received;
    const double elapsed = clock_.nsecsElapsed() / 1e9;
    if (elapsed > 0) stats_.inputFps = (stats_.received - 1) / elapsed;
    const auto slot = static_cast<qint64>(std::llround(elapsed * targetFps_));
    if (stats_.received > 6 && stats_.inputFps > 1.02 * targetFps_ && slot == lastSlot_) {
        ++stats_.rateLimited;
        return;
    }
    lastSlot_ = slot;
    constexpr qsizetype byteBudget = 64 * 1024 * 1024;
    constexpr std::size_t frameBudget = 8;
    const auto bytes = image.sizeInBytes();
    while (!frames_.empty() && (frames_.size() >= frameBudget || queuedBytes_ + bytes > byteBudget)) {
        queuedBytes_ -= frames_.front().sizeInBytes();
        frames_.pop_front();
        ++stats_.overwritten;
    }
    queuedBytes_ += bytes;
    frames_.push_back(std::move(image));
}

QImage CaptureFrames::take()
{
    std::lock_guard<std::mutex> guard(mutex_);
    if (frames_.empty()) return {};
    auto image = std::move(frames_.front());
    frames_.pop_front();
    queuedBytes_ -= image.sizeInBytes();
    return image;
}

void CaptureFrames::fail(QString error)
{
    std::lock_guard<std::mutex> guard(mutex_);
    if (!closed_) stats_.error = error.isEmpty() ? QStringLiteral("摄像头采集失败。") : std::move(error);
}

void CaptureFrames::close()
{
    std::lock_guard<std::mutex> guard(mutex_);
    closed_ = true;
    stats_.discardedAtClose += frames_.size();
    frames_.clear();
    queuedBytes_ = 0;
}

CaptureStats CaptureFrames::stats() const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return stats_;
}

double StreamResult::decodedFps() const
{
    return lastFrameMs > firstFrameMs && media.decodedFrames > 1
        ? (media.decodedFrames - 1) * 1000.0 / (lastFrameMs - firstFrameMs) : 0;
}

bool StreamResult::playbackKeptUp(int expectedFps) const
{
    return keptUp && presentedFrames == static_cast<std::uint64_t>(media.decodedFrames) && previewDroppedFrames == 0
        && presentationFps >= expectedFps * 0.97 && presentationFps <= expectedFps * 1.05;
}

StreamResult streamVideo(const StreamRequest& request, const StreamPreview& preview, const TransferCancelled& shouldStop)
{
    StreamResult result;
    auto& report = result.media;
    const auto& media = request.media;
    report.output = media.output;
    result.previewEnabled = static_cast<bool>(preview);
    if (request.capture) {
        result.capture = request.capture->stats();
        if (!result.capture.error.isEmpty()) {
            report.message = result.capture.error;
            return result;
        }
    }
    const QFileInfo target(media.output);
    const QFileInfo source(media.input);
    const QString directory = target.absolutePath();
    if (media.output.isEmpty() || (target.suffix().compare(QStringLiteral("mkv"), Qt::CaseInsensitive) != 0)
        || !QDir(directory).exists() || !std::isfinite(media.link.sampleRate) || media.link.sampleRate <= 0
        || media.codec == VideoCodec::passthrough || media.videoHeight < 360 || media.videoHeight > 2160
        || media.videoHeight % 2 || media.videoFps < 1 || media.videoFps > 120
        || !std::isfinite(media.videoSeconds) || media.videoSeconds < 0
        || media.videoSeconds >= std::numeric_limits<qint64>::max() / 1e9
        || request.bitrateKbps < 100 || request.bitrateKbps > 30000 || request.workers < 1 || request.workers > 8
        || (!request.capture && (!source.isFile() || source.canonicalFilePath().compare(target.canonicalFilePath(), Qt::CaseInsensitive) == 0))) {
        report.message = QStringLiteral("请选择有效的视频输入、MKV 接收路径和视频参数。");
        return result;
    }
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty()) {
        report.message = QStringLiteral("PATH 中未找到支持 NVENC/NVDEC 的 FFmpeg。");
        return result;
    }
    QSaveFile output(media.output);
    if (!output.open(QIODevice::WriteOnly)) {
        report.message = output.errorString();
        return result;
    }

    const int width = ((media.videoHeight * 16 + 9) / 18) * 2;
    const qsizetype captureBytes = static_cast<qsizetype>(width) * media.videoHeight * 4;
    const auto captureLimit = static_cast<std::uint64_t>(std::ceil(media.videoSeconds * media.videoFps));
    const auto captureDurationNs = static_cast<qint64>(media.videoSeconds * 1e9);
    QProcess encoder;
    QProcess decoder;
    configure(encoder, directory);
    configure(decoder, directory);
    DeviceMemory gpuMemory;
    result.gpuDesktopStartBytes = gpuMemory.used();
    QElapsedTimer timer;
    timer.start();
    decoder.start(ffmpeg, decodeArguments());
    if (!decoder.waitForStarted(5000)) {
        report.message = decoder.errorString();
        return result;
    }
    encoder.start(ffmpeg, encodeArguments(request, width));
    if (!encoder.waitForStarted(5000)) {
        report.message = encoder.errorString();
        terminate(decoder);
        return result;
    }

    QThreadPool pool;
    pool.setMaxThreadCount(request.workers);
    std::deque<Pending> pending;
    std::optional<PacketResult> delivered;
    QByteArray compressed;
    QByteArray rawPreview;
    QCryptographicHash sendHash(QCryptographicHash::Sha256);
    QCryptographicHash recvHash(QCryptographicHash::Sha256);
    ProcessLog txLog;
    ProcessLog rxLog;
    std::array<std::uint64_t, latencyBuckets> delays{};
    qint64 nextPreviewNs = 0, resourceSampleNs = 0, nextAirNs = 0, readyNs = 0;
    qint64 lastActivityNs = timer.nsecsElapsed(), earlyBytesNs = 0, stopNs = 0;
    qint64 firstCaptureNs = 0;
    std::uint64_t delayCount = 0;
    bool eofQueued = false, decoderClosed = false, encoderFinished = false, captureClosed = false;

    const auto addPacket = [&](const QByteArray& bytes, bool end, qint64 started) {
        const auto index = static_cast<std::uint32_t>(result.submittedPackets++);
        sendHash.addData(bytes);
        report.sourceBytes += bytes.size();
        pending.push_back({QtConcurrent::run(&pool, [link = media.link, bytes, index, end] {
            PacketResult packet;
            try {
                const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.constData());
                packet.frame = psk::transmit(link, {data, data + bytes.size()}, index, end);
            } catch (const std::exception& error) {
                packet.error = QString::fromUtf8(error.what());
            }
            return packet;
        }), started, end});
    };

    while (report.message.isEmpty()) {
        // Wait functions service both QProcess pipes in this worker, while modem batches run on the pool.
        QCoreApplication::processEvents();
        if (encoder.state() != QProcess::NotRunning) encoder.waitForReadyRead(0);
        if (decoder.state() != QProcess::NotRunning) decoder.waitForReadyRead(0);
        txLog.read(encoder);
        rxLog.read(decoder);
        const qint64 now = timer.nsecsElapsed();
        bool advanced = false;

        if (shouldStop && shouldStop() && stopNs == 0) {
            stopNs = now;
            result.stopped = true;
            if (!request.capture) encoder.write("q\n", 2);
        }
        if (request.capture && !captureClosed) {
            result.capture = request.capture->stats();
            if (!result.capture.error.isEmpty()) {
                report.message = QStringLiteral("摄像头采集失败\n%1").arg(result.capture.error);
                break;
            }
            const bool durationReached = captureLimit > 0 && (result.capturedFrames >= captureLimit
                || (firstCaptureNs > 0 && now - firstCaptureNs >= captureDurationNs));
            if (stopNs != 0 || durationReached) {
                request.capture->close();
                encoder.closeWriteChannel();
                captureClosed = true;
            } else if (encoder.state() != QProcess::NotRunning && encoder.bytesToWrite() < captureBytes) {
                auto frame = request.capture->take();
                if (!frame.isNull()) {
                    frame = frame.scaled(width, media.videoHeight, Qt::KeepAspectRatio, Qt::FastTransformation)
                                 .convertToFormat(QImage::Format_ARGB32);
                    if (frame.size() != QSize(width, media.videoHeight)) {
                        QImage padded(width, media.videoHeight, QImage::Format_ARGB32);
                        padded.fill(Qt::black);
                        QPainter painter(&padded);
                        painter.drawImage((width - frame.width()) / 2, (media.videoHeight - frame.height()) / 2, frame);
                        painter.end();
                        frame = std::move(padded);
                    }
                    if (encoder.write(reinterpret_cast<const char*>(frame.constBits()), captureBytes) != captureBytes) {
                        report.message = QStringLiteral("向编码器写入摄像头帧失败。");
                        break;
                    }
                    if (firstCaptureNs == 0) firstCaptureNs = now;
                    ++result.capturedFrames;
                    advanced = true;
                }
            }
        }
        if (encoder.bytesToWrite() > 0) encoder.waitForBytesWritten(0);

        if (encoder.bytesAvailable() + compressed.size() > compressedLimit) {
            report.message = QStringLiteral("发送压缩缓冲达到 512 KiB，链路处理速度低于输入速率。");
            break;
        }
        if (encoder.bytesAvailable() > 0) {
            if (result.firstCompressedMs == 0) result.firstCompressedMs = ms(now);
            if (compressed.isEmpty()) earlyBytesNs = now;
            compressed += encoder.readAllStandardOutput();
            advanced = true;
        }
        if (!encoderFinished && encoder.state() == QProcess::NotRunning) {
            encoderFinished = true;
            result.encoderOk = exitedSuccessfully(encoder);
            report.encodeMs = ms(now);
        }
        if (encoderFinished && !result.encoderOk) {
            report.message = QStringLiteral("NVENC 编码失败\n%1").arg(txLog.message());
            break;
        }
        while (static_cast<qsizetype>(pending.size()) < packetSlots && compressed.size() >= packetSize) {
            addPacket(compressed.first(packetSize), false, earlyBytesNs);
            compressed.remove(0, packetSize);
        }
        if (static_cast<qsizetype>(pending.size()) < packetSlots && !eofQueued
            && (encoderFinished || (!compressed.isEmpty() && now - earlyBytesNs > 15000000))) {
            addPacket(compressed, encoderFinished, compressed.isEmpty() ? now : earlyBytesNs);
            compressed.clear();
            eofQueued = encoderFinished;
        }
        result.inFlightBytesPeak = std::max(result.inFlightBytesPeak,
            static_cast<std::uint64_t>(encoder.bytesAvailable() + compressed.size() + pending.size() * packetSize));

        while (!pending.empty()) {
            auto& waiting = pending.front();
            if (!delivered) {
                if (!waiting.future.isFinished()) break;
                delivered = waiting.future.result();
                if (!delivered->error.isEmpty()) {
                    report.message = delivered->error;
                    break;
                }
                const auto onAir = static_cast<qint64>(delivered->frame.samples * 1e9 / media.link.sampleRate);
                readyNs = std::max(nextAirNs, waiting.startedNs) + onAir;
                nextAirNs = readyNs;
            }
            if (now < readyNs || decoder.bytesToWrite() >= decoderLimit) break;
            const auto& frame = delivered->frame;
            report.frames++;
            report.bits += frame.wireBits;
            report.errors += frame.bitErrors;
            report.corrections += frame.correctedWords;
            report.samples += frame.samples;
            report.linkMs += frame.milliseconds;
            report.gpuBytes = std::max(report.gpuBytes, frame.gpuBytes);
            for (std::size_t i = 0; i < frame.tones.size(); ++i) report.tones[i] += frame.tones[i];
            const double latency = ms(now - waiting.startedNs);
            result.packetDelayMaxMs = std::max(result.packetDelayMaxMs, latency);
            const auto bucket = static_cast<std::size_t>(std::clamp(std::ceil(latency), 0.0, static_cast<double>(delays.size() - 1)));
            ++delays[bucket];
            ++delayCount;
            if (frame.valid && frame.finalFrame == waiting.last) {
                const auto length = static_cast<qsizetype>(frame.payload.size());
                if (length) {
                    const auto* bytes = reinterpret_cast<const char*>(frame.payload.data());
                    if (output.write(bytes, length) != length || decoder.write(bytes, length) != length) {
                        report.message = QStringLiteral("写入恢复视频或向 NVDEC 送入数据失败。");
                        break;
                    }
                    recvHash.addData(QByteArrayView(bytes, length));
                    report.recoveredBytes += length;
                }
            } else {
                ++report.dropped;
            }
            delivered.reset();
            pending.pop_front();
            advanced = true;
        }

        result.decoderBytesPeak = std::max(result.decoderBytesPeak, static_cast<std::uint64_t>(decoder.bytesToWrite()));
        if (decoder.bytesToWrite() > 0) decoder.waitForBytesWritten(0);
        if (eofQueued && pending.empty() && !decoderClosed) {
            decoderClosed = true;
            decoder.closeWriteChannel();
        }
        if (decoder.bytesAvailable() > 0) {
            if (decoder.bytesAvailable() + rawPreview.size() > rawPreviewLimit) {
                report.message = QStringLiteral("解码预览缓冲达到上限。接收数据处理速度低于解码速度。");
                break;
            }
            rawPreview += decoder.readAllStandardOutput();
            const auto complete = rawPreview.size() / previewBytes;
            if (complete > 0) {
                if (report.decodedFrames == 0) result.firstFrameMs = ms(now);
                else result.decodeGapMaxMs = std::max(result.decodeGapMaxMs, ms(now) - result.lastFrameMs);
                result.lastFrameMs = ms(now);
                report.decodedFrames += static_cast<int>(complete);
                if (preview) {
                    for (qsizetype i = 0; i < complete; ++i) {
                        const auto* pixels = reinterpret_cast<const uchar*>(rawPreview.constData() + i * previewBytes);
                        preview(QImage(pixels, previewWidth, previewHeight, previewWidth * 4, QImage::Format_ARGB32).copy(), result);
                    }
                }
                rawPreview.remove(0, complete * previewBytes);
            }
            advanced = true;
        }

        if (now >= resourceSampleNs) {
            resourceSampleNs = now + 100000000;
            const auto ram = psk::workingSet().current
                + (encoder.processId() ? psk::workingSet(encoder.processId()).current : 0)
                + (decoder.processId() ? psk::workingSet(decoder.processId()).current : 0);
            result.peakWorkingSetBytes = std::max(result.peakWorkingSetBytes, ram);
            result.gpuDesktopPeakBytes = std::max(result.gpuDesktopPeakBytes, gpuMemory.used());
        }
        report.encodedFrames = txLog.frames;
        if (preview && now >= nextPreviewNs) {
            nextPreviewNs = now + 33000000;
            result.wallMs = ms(now);
            preview({}, result);
        }

        if (advanced) lastActivityNs = now;
        if (decoder.state() == QProcess::NotRunning) {
            result.decoderOk = decoderClosed && exitedSuccessfully(decoder) && report.decodedFrames > 0 && rawPreview.isEmpty();
            if (!result.decoderOk) report.message = QStringLiteral("NVDEC 解码中断\n%1").arg(rxLog.message());
            break;
        }
        if (now - lastActivityNs > 8000000000LL || (stopNs != 0 && now - stopNs > 8000000000LL)) {
            if (request.capture && result.capturedFrames == 0) {
                report.message = QStringLiteral("摄像头启动后 8 秒内未提供可编码的画面。");
                request.capture->fail(report.message);
            } else {
                report.message = QStringLiteral("连续链路等待数据超时。");
            }
            break;
        }
        if (!advanced) QThread::msleep(1);
    }

    result.wallMs = ms(timer.nsecsElapsed());
    report.decodeMs = result.lastFrameMs;
    report.decoded = result.decoderOk;
    if (request.capture) {
        request.capture->close();
        result.capture = request.capture->stats();
    }
    if (delayCount) {
        const auto count95 = (95 * delayCount + 99) / 100;
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i < delays.size(); ++i) {
            if ((seen += delays[i]) >= count95) { result.packetDelay95Ms = static_cast<double>(i); break; }
        }
    }
    const bool captureKeptUp = !request.capture || (result.capture.error.isEmpty() && result.capture.overwritten == 0
        && result.capture.inputFps >= media.videoFps * 0.97
        && result.capturedFrames == static_cast<std::uint64_t>(report.encodedFrames));
    result.keptUp = result.encoderOk && result.decoderOk && report.dropped == 0
        && report.encodedFrames == report.decodedFrames && report.decodedFrames >= 2 * media.videoFps
        && result.decodedFps() >= media.videoFps * 0.97 && result.decodedFps() <= media.videoFps * 1.05
        && result.packetDelay95Ms <= 250 && result.firstFrameMs - result.firstCompressedMs <= 2000
        && captureKeptUp;
    terminate(encoder);
    terminate(decoder);
    pool.waitForDone();

    if (report.sourceBytes > 0) result.txSha256 = sendHash.result().toHex();
    if (report.recoveredBytes > 0) result.rxSha256 = recvHash.result().toHex();
    if (!result.encoderOk || !result.decoderOk || report.dropped || report.frames != result.submittedPackets
        || report.recoveredBytes != report.sourceBytes || result.txSha256 != result.rxSha256 || !report.message.isEmpty()) {
        output.cancelWriting();
        if (report.message.isEmpty()) report.message = QStringLiteral("收到 %1 / %2 个通信帧，接收流未通过完整性校验。")
            .arg(report.frames - report.dropped).arg(report.frames);
        return result;
    }
    if (!output.commit()) {
        report.message = output.errorString();
        return result;
    }
    report.written = true;
    report.sha256 = result.rxSha256;
    report.message = QStringLiteral("连续流已从解调数据恢复，NVDEC 解码 %1 帧，CRC32 与 SHA-256 校验通过。")
        .arg(report.decodedFrames);
    return result;
}

bool writeStreamReport(const QString& filename, const StreamRequest& request, const StreamResult& result)
{
    const auto& media = request.media;
    const auto& stats = result.media;
    const double air = media.link.sampleRate > 0 ? stats.samples / media.link.sampleRate : 0;
    const auto frameCount = [](std::uint64_t value) { return static_cast<qint64>(value); };
    QJsonObject json{
        {"version", QCoreApplication::applicationVersion()},
        {"input", media.input}, {"output", media.output}, {"status", stats.message}, {"written", stats.written},
        {"codec", media.codec == VideoCodec::av1 ? "AV1" : "HEVC"}, {"requested_height", media.videoHeight},
        {"requested_fps", media.videoFps}, {"requested_seconds", media.videoSeconds},
        {"requested_video_kbps", request.bitrateKbps}, {"workers", request.workers}, {"loop_input", request.repeatFile},
        {"source_kind", request.cameraInput ? "qt-camera" : request.capture ? "synthetic-capture" : "file"},
        {"camera", request.cameraInput}, {"camera_name", request.cameraName},
        {"camera_format_width", std::max(0, request.cameraFormatSize.width())},
        {"camera_format_height", std::max(0, request.cameraFormatSize.height())},
        {"camera_format_min_fps", request.cameraFormatMinFps}, {"camera_format_max_fps", request.cameraFormatMaxFps},
        {"capture_input_width", std::max(0, result.capture.inputSize.width())},
        {"capture_input_height", std::max(0, result.capture.inputSize.height())}, {"capture_input_fps", result.capture.inputFps},
        {"capture_input_frames", frameCount(result.capture.received)}, {"capture_frames", frameCount(result.capturedFrames)},
        {"capture_rate_limited_frames", frameCount(result.capture.rateLimited)},
        {"capture_overwritten_frames", frameCount(result.capture.overwritten)}, {"capture_error", result.capture.error},
        {"capture_discarded_at_close_frames", frameCount(result.capture.discardedAtClose)},
        {"hardware_input", request.hardwareInput}, {"encoder_ok", result.encoderOk}, {"decoder_ok", result.decoderOk},
        {"kept_up", result.keptUp}, {"stopped", result.stopped}, {"wall_ms", result.wallMs},
        {"preview_requested", result.previewEnabled}, {"qt_platform", QGuiApplication::platformName()},
        {"playback_kept_up", result.playbackKeptUp(media.videoFps)},
        {"encoded_frames", stats.encodedFrames}, {"decoded_frames", stats.decodedFrames},
        {"video_lost_frames", std::max(0, stats.encodedFrames - stats.decodedFrames)}, {"decoded_fps_span", result.decodedFps()},
        {"presented_frames", frameCount(result.presentedFrames)}, {"presentation_fps", result.presentationFps},
        {"preview_dropped_frames", frameCount(result.previewDroppedFrames)},
        {"unpresented_frames", result.previewEnabled ? std::max<qint64>(0, stats.decodedFrames - frameCount(result.presentedFrames)) : 0},
        {"first_presented_ms", result.firstPresentedMs}, {"presentation_gap_max_ms", result.presentationGapMaxMs},
        {"decode_gap_max_ms", result.decodeGapMaxMs},
        {"encoder_elapsed_ms", stats.encodeMs}, {"modem_worker_ms_sum", stats.linkMs}, {"preview_first_ms", result.firstFrameMs},
        {"encoded_first_bytes_ms", result.firstCompressedMs},
        {"first_bytes_to_first_picture_ms", std::max(0.0, result.firstFrameMs - result.firstCompressedMs)},
        {"preview_last_ms", result.lastFrameMs}, {"packet_p95_ms", result.packetDelay95Ms}, {"packet_peak_ms", result.packetDelayMaxMs},
        {"tx_bytes", stats.sourceBytes}, {"rx_bytes", stats.recoveredBytes}, {"sha256", QString::fromLatin1(stats.sha256)},
        {"tx_sha256", QString::fromLatin1(result.txSha256)}, {"rx_sha256", QString::fromLatin1(result.rxSha256)},
        {"submitted_packet_frames", frameCount(result.submittedPackets)}, {"packet_frames", frameCount(stats.frames)},
        {"packet_errors", frameCount(stats.dropped)}, {"wire_bits", frameCount(stats.bits)}, {"wire_errors", frameCount(stats.errors)},
        {"ber_before_fec", stats.bits > 0 ? static_cast<double>(stats.errors) / stats.bits : 0},
        {"hamming_syndromes", frameCount(stats.corrections)},
        {"simulated_air_ms", air * 1000}, {"effective_air_bps", air > 0 ? stats.recoveredBytes * 8.0 / air : 0},
        {"effective_wall_bps", result.wallMs > 0 ? stats.recoveredBytes * 8000.0 / result.wallMs : 0},
        {"host_working_set_peak_bytes", static_cast<qint64>(result.peakWorkingSetBytes)},
        {"device_vram_baseline_bytes", static_cast<qint64>(result.gpuDesktopStartBytes)},
        {"device_vram_peak_bytes", static_cast<qint64>(result.gpuDesktopPeakBytes)},
        {"modem_cuda_buffers_peak_bytes", static_cast<qint64>(stats.gpuBytes)},
        {"compressed_in_flight_peak_bytes", static_cast<qint64>(result.inFlightBytesPeak)},
        {"pending_decoder_bytes_peak", static_cast<qint64>(result.decoderBytesPeak)},
        {"snr_db", media.link.sampleSnrDb}, {"sample_rate_hz", media.link.sampleRate},
        {"nominal_bandwidth_hz", psk::nominalLinkBandwidthFraction * media.link.sampleRate},
        {"psk_order", static_cast<int>(media.link.modulation)}, {"link", static_cast<int>(media.link.mode)},
        {"fec", media.link.fec}, {"seed", static_cast<qint64>(media.link.seed)}, {"echo_gain", media.link.echoGain},
        {"echo_samples", media.link.echoSamples}, {"fade_depth", media.link.fadeDepth},
        {"backend", media.link.backend == psk::Backend::cuda ? "CUDA" : "CPU"}
    };
    QSaveFile file(filename);
    const auto data = QJsonDocument(json).toJson();
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}
