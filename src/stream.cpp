#include "stream.hpp"
#include "live_symbols.hpp"
#include "diagnostics.hpp"
#include "replay.hpp"
#include "experiment.hpp"
#include "av_container.hpp"
#include "bilibili_live.hpp"
#include "native_preview.hpp"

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
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>
#include <QThreadPool>
#include <QUrl>
#include <QUuid>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <optional>
#include <utility>

#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace {

constexpr int previewWidth = 480;
constexpr int previewHeight = 270;
constexpr qsizetype previewBytes = previewWidth * previewHeight * 4;
constexpr qsizetype packetSize = static_cast<qsizetype>(psk::payloadBytes);
constexpr qsizetype packetSlots = 64;
constexpr unsigned liveRetryLimit = 3;
constexpr qint64 liveRepairMs = 250;
constexpr qsizetype compressedLimit = 512 * 1024;
constexpr qsizetype fileReadLimit = 128 * 1024;
constexpr qsizetype decoderLimit = 128 * 1024;
constexpr qsizetype rawPreviewLimit = 64 * previewBytes;
constexpr std::size_t latencyBuckets = 4001;
constexpr int minimumVideoKbps = 100;
constexpr qint64 bitrateSampleNs = 500000000;

// When the presenter uses a DXGI waitable clock, no Qt precise timer
// necessarily shortens Sleep(1). A 15.6 ms wait per sequential RF job can
// starve both decoders. Use a private one-shot timer, never global timeBeginPeriod.
class ModemWait {
public:
    ModemWait() = default;
    ModemWait(const ModemWait&) = delete;
    ModemWait& operator=(const ModemWait&) = delete;
    ~ModemWait() {
#ifdef Q_OS_WIN
        if (timer_) CloseHandle(timer_);
#endif
    }
    void pause(bool pending) const {
#ifdef Q_OS_WIN
        LARGE_INTEGER due{};
        due.QuadPart = pending ? -5000 : -10000;
        if (timer_ && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)
            && WaitForSingleObject(timer_, 10) == WAIT_OBJECT_0) return;
#endif
        QThread::msleep(1);
    }
private:
#ifdef Q_OS_WIN
    HANDLE timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                           SYNCHRONIZE | TIMER_MODIFY_STATE);
#endif
};

class EncoderOutput {
public:
    explicit EncoderOutput(QProcess& encoder) : encoder_(encoder) {}
    ~EncoderOutput()
    {
#ifdef Q_OS_WIN
        closeParentWriter();
        if (reader_) CloseHandle(reader_);
#endif
    }

    bool enableBackpressure()
    {
#ifdef Q_OS_WIN
        SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        if (!CreatePipe(&reader_, &writer_, &attributes, 16 * 1024)
            || !SetHandleInformation(reader_, HANDLE_FLAG_INHERIT, 0)) return false;
        encoder_.setCreateProcessArgumentsModifier([writer = writer_, setup = encoder_.createProcessArgumentsModifier()]
                                                  (QProcess::CreateProcessArguments* args) {
            if (setup) setup(args);
            args->startupInfo->hStdOutput = writer;
            args->startupInfo->dwFlags |= STARTF_USESTDHANDLES;
            args->inheritHandles = true;
        });
#endif
        return true;
    }

    void closeParentWriter()
    {
#ifdef Q_OS_WIN
        if (writer_) CloseHandle(std::exchange(writer_, nullptr));
#endif
    }

    bool backpressured() const
    {
#ifdef Q_OS_WIN
        return reader_ != nullptr;
#else
        return false;
#endif
    }

    qint64 available() const
    {
#ifdef Q_OS_WIN
        if (reader_) {
            DWORD bytes = 0;
            if (PeekNamedPipe(reader_, nullptr, 0, nullptr, &bytes, nullptr)) return bytes;
            return GetLastError() == ERROR_BROKEN_PIPE ? 0 : -1;
        }
#endif
        return encoder_.bytesAvailable();
    }

    QByteArray read(qint64 size)
    {
#ifdef Q_OS_WIN
        if (reader_) {
            QByteArray data(size, Qt::Uninitialized);
            DWORD bytes = 0;
            if (!ReadFile(reader_, data.data(), static_cast<DWORD>(size), &bytes, nullptr)) return {};
            data.truncate(bytes);
            return data;
        }
#endif
        return encoder_.read(size);
    }

private:
    QProcess& encoder_;
#ifdef Q_OS_WIN
    HANDLE reader_ = nullptr;
    HANDLE writer_ = nullptr;
#endif
};

class ProcessInput {
public:
    explicit ProcessInput(QProcess& process) : process_(process)
    {
        writeConnection_ = QObject::connect(&process_, &QProcess::bytesWritten, &process_,
            [this](qint64 bytes) { writtenBytes_ += bytes; });
    }

    ~ProcessInput()
    {
#ifdef Q_OS_WIN
        closeParentReader();
        if (writePending_) {
            CancelIoEx(writer_, &operation_);
            DWORD transferred = 0;
            GetOverlappedResult(writer_, &operation_, &transferred, TRUE);
        }
        closeWriter();
        if (operation_.hEvent) CloseHandle(operation_.hEvent);
#endif
        QObject::disconnect(writeConnection_);
    }

    bool prepare()
    {
#ifdef Q_OS_WIN
        // FFmpeg reads stdin with the CRT. Give it a synchronous handle and keep
        // the app's writer asynchronous so it can still drain codec output.
        const auto name = (QStringLiteral("\\\\.\\pipe\\PSKLab-") + QUuid::createUuid().toString(QUuid::WithoutBraces)).toStdWString();
        writer_ = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, decoderLimit, 0, 0, nullptr);
        if (writer_ == INVALID_HANDLE_VALUE) return fail(GetLastError());
        operation_.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!operation_.hEvent) return fail(GetLastError());
        SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        // Opening the client end in this process connects the single pipe instance.
        reader_ = CreateFileW(name.c_str(), GENERIC_READ, 0, &inherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (reader_ == INVALID_HANDLE_VALUE) return fail(GetLastError());
        process_.setCreateProcessArgumentsModifier([reader = reader_](QProcess::CreateProcessArguments* args) {
            args->startupInfo->hStdInput = reader;
            args->startupInfo->dwFlags |= STARTF_USESTDHANDLES;
            args->inheritHandles = true;
        });
#endif
        return true;
    }

    void closeParentReader()
    {
#ifdef Q_OS_WIN
        if (reader_ != INVALID_HANDLE_VALUE) CloseHandle(std::exchange(reader_, INVALID_HANDLE_VALUE));
#endif
    }

    qint64 bytesToWrite() const
    {
#ifdef Q_OS_WIN
        if (writer_ != INVALID_HANDLE_VALUE) return queued_.size() + writing_.size();
#endif
        return process_.bytesToWrite();
    }

    bool write(const char* data, qsizetype size)
    {
#ifdef Q_OS_WIN
        if (writer_ != INVALID_HANDLE_VALUE) {
            queued_.append(data, size);
            return true;
        }
#endif
        return process_.write(data, size) == size;
    }

    // Mux directly into the pending pipe buffer. Building a separate block
    // would copy another ~356 MiB/s at 1920x1080 NV12 and 120 fps.
    qsizetype writeBlock(AvTrack track, qint64 ptsMs, QByteArrayView payload)
    {
#ifdef Q_OS_WIN
        if (writer_ != INVALID_HANDLE_VALUE) {
            const auto before = queued_.size();
            appendRawAvBlock(queued_, track, ptsMs, payload);
            return queued_.size() - before;
        }
#endif
        const auto block = rawAvBlock(track, ptsMs, payload);
        return write(block.constData(), block.size()) ? block.size() : -1;
    }

    bool pump()
    {
#ifdef Q_OS_WIN
        if (writer_ == INVALID_HANDLE_VALUE) {
            if (process_.bytesToWrite() > 0) process_.waitForBytesWritten(0);
            return true;
        }
        DWORD transferred = 0;
        if (writePending_) {
            if (!GetOverlappedResult(writer_, &operation_, &transferred, FALSE)) {
                const auto error = GetLastError();
                if (error == ERROR_IO_INCOMPLETE) return true;
                writePending_ = false;
                return fail(error);
            }
            writePending_ = false;
            writtenBytes_ += transferred;
            writing_.remove(0, transferred);
        }
        if (writing_.isEmpty()) writing_.swap(queued_);
        if (writing_.isEmpty()) return true;
        if (WriteFile(writer_, writing_.constData(), static_cast<DWORD>(writing_.size()), nullptr, &operation_)) {
            if (!GetOverlappedResult(writer_, &operation_, &transferred, FALSE)) return fail(GetLastError());
            writtenBytes_ += transferred;
            writing_.remove(0, transferred);
            return true;
        }
        const auto error = GetLastError();
        if (error != ERROR_IO_PENDING) return fail(error);
        writePending_ = true;
#else
        if (process_.bytesToWrite() > 0) process_.waitForBytesWritten(0);
#endif
        return true;
    }

    void close()
    {
#ifdef Q_OS_WIN
        if (writer_ != INVALID_HANDLE_VALUE) {
            closeWriter();
            return;
        }
#endif
        process_.closeWriteChannel();
    }

    qint64 writtenBytes() const { return writtenBytes_; }
    unsigned long errorCode() const { return errorCode_; }

private:
    QProcess& process_;
    QMetaObject::Connection writeConnection_;
    qint64 writtenBytes_ = 0;
    unsigned long errorCode_ = 0;
#ifdef Q_OS_WIN
    bool fail(DWORD error)
    {
        errorCode_ = error;
        return false;
    }

    void closeWriter()
    {
        if (writer_ != INVALID_HANDLE_VALUE) CloseHandle(std::exchange(writer_, INVALID_HANDLE_VALUE));
    }

    HANDLE writer_ = INVALID_HANDLE_VALUE;
    HANDLE reader_ = INVALID_HANDLE_VALUE;
    OVERLAPPED operation_{};
    QByteArray queued_;
    QByteArray writing_;
    bool writePending_ = false;
#endif
};

class DeviceMemory {
public:
    DeviceMemory() : lib_(QLatin1String("nvml"))
    {
        init_ = reinterpret_cast<Init>(lib_.resolve("nvmlInit_v2"));
        shutdown_ = reinterpret_cast<Init>(lib_.resolve("nvmlShutdown"));
        const auto byIndex = reinterpret_cast<Handle>(lib_.resolve("nvmlDeviceGetHandleByIndex_v2"));
        get_ = reinterpret_cast<Get>(lib_.resolve("nvmlDeviceGetMemoryInfo"));
        utilization_ = reinterpret_cast<Utilization>(lib_.resolve("nvmlDeviceGetUtilizationRates"));
        encoder_ = reinterpret_cast<Engine>(lib_.resolve("nvmlDeviceGetEncoderUtilization"));
        decoder_ = reinterpret_cast<Engine>(lib_.resolve("nvmlDeviceGetDecoderUtilization"));
        ready_ = init_ && shutdown_ && byIndex && get_ && init_() == 0;
        if (ready_) byIndex(0, &device_);
    }
    ~DeviceMemory() { if (ready_) shutdown_(); }

    std::uint64_t used() const
    {
        Memory info{};
        return device_ && get_(device_, &info) == 0 ? info.used : 0;
    }

    QJsonObject utilization() const
    {
        QJsonObject readings;
        if (!device_) return readings;
        UtilizationRates rates{};
        if (utilization_ && utilization_(device_, &rates) == 0) {
            readings.insert(QStringLiteral("gpu_active_percent"), static_cast<int>(rates.gpu));
            readings.insert(QStringLiteral("memory_active_percent"), static_cast<int>(rates.memory));
        }
        unsigned percent = 0, period = 0;
        if (encoder_ && encoder_(device_, &percent, &period) == 0)
            readings.insert(QStringLiteral("nvenc_percent"), static_cast<int>(percent));
        if (decoder_ && decoder_(device_, &percent, &period) == 0)
            readings.insert(QStringLiteral("nvdec_percent"), static_cast<int>(percent));
        return readings;
    }

private:
    struct Memory { unsigned long long total, free, used; };
    struct UtilizationRates { unsigned gpu, memory; };
    using Init = int (*)();
    using Handle = int (*)(unsigned, void**);
    using Get = int (*)(void*, Memory*);
    using Utilization = int (*)(void*, UtilizationRates*);
    using Engine = int (*)(void*, unsigned*, unsigned*);

    QLibrary lib_;
    Init init_ = nullptr;
    Init shutdown_ = nullptr;
    Get get_ = nullptr;
    Utilization utilization_ = nullptr;
    Engine encoder_ = nullptr;
    Engine decoder_ = nullptr;
    void* device_ = nullptr;
    bool ready_ = false;
};

struct ProcessLog {
    VideoPacketTimestamps* videoTimestamps = nullptr;
    bool redactUrls = false;
    QByteArray tail;
    QByteArray pending;
    int frames = 0;

    void read(QProcess& process)
    {
        if (!process.isOpen()) return;
        const auto data = process.readAllStandardError();
        if (data.isEmpty()) return;
        tail = (tail + data).right(8192);
        pending += data;
        qsizetype index = 0;
        while ((index = pending.indexOf('\n')) >= 0) {
            const auto line = pending.first(index).trimmed();
            if (!videoTimestamps && line.startsWith("frame=")) frames = std::max(frames, line.sliced(6).trimmed().toInt());
            if (videoTimestamps && line.startsWith("psk-video-ts ")) {
                ++frames;
                const auto fields = line.split(' ');
                bool ptsOk = false, dtsOk = false;
                if (fields.size() != 4 || fields[1] != "1/1000") {
                    ++videoTimestamps->invalidRecords;
                } else {
                    const auto pts = fields[2].toLongLong(&ptsOk);
                    const auto dts = fields[3].toLongLong(&dtsOk);
                    if (ptsOk && std::abs(static_cast<double>(pts)) < 1e12) videoTimestamps->pts.observe(pts * 1000);
                    else ++videoTimestamps->pts.missing;
                    if (dtsOk && std::abs(static_cast<double>(dts)) < 1e12) videoTimestamps->dts.observe(dts * 1000);
                    else ++videoTimestamps->dts.missing;
                }
            }
            pending.remove(0, index + 1);
        }
        if (pending.size() > 4096) pending = pending.right(4096);
    }

    QString message() const
    {
        QStringList errors;
        for (const auto& line : tail.split('\n')) {
            if (!line.trimmed().isEmpty() && !line.contains('=') && !line.startsWith("psk-video-ts "))
                errors.push_back(QString::fromLocal8Bit(line).trimmed());
        }
        auto diagnostic = errors.mid(std::max<qsizetype>(0, errors.size() - 5)).join(u'\n');
        if (redactUrls) {
            static const QRegularExpression address(QStringLiteral(R"(https?://[^\s"'<>]+)"));
            diagnostic.replace(address, QStringLiteral("[B 站直播流]"));
        }
        return diagnostic;
    }
};

struct PacketResult {
    psk::Delivery frame;
    std::shared_ptr<psk::SymbolTrace> trace;
    std::shared_ptr<psk::PacketIq> iq;
    std::unique_ptr<psk::SignalMonitor::Capture> capture;
    QString error;
};

struct DeferredPayload {
    QByteArray bytes;
    bool last;
    qint64 startedNs;
};

struct Pending {
    QFuture<PacketResult> future;
    qint64 startedNs;
    bool last;
    psk::LinkConfig link;
    std::uint64_t linkRevision;
    quint32 sequence;
    QByteArray payload; // Shared with the worker. Keep until the original verdict, even across UI changes.
    qint64 sentUs = -1;
    qint64 retryNs = 0;
};

struct VideoRateMeter {
    void observe(std::uint64_t currentRevision, qint64 now, qsizetype bytes, double airtime, bool fullPacket)
    {
        if (!windowSince || revision != currentRevision) {
            *this = {};
            revision = currentRevision;
            revisionSince = windowSince = now;
        }
        windowBytes += bytes;
        // A short packet uses a full physical frame. Sample the capacity with full packets so quiet video does not look like a weaker link.
        if (fullPacket) {
            fullPacketBytes += bytes;
            windowAirtime += airtime;
        }
        if (now - windowSince < bitrateSampleNs || windowAirtime < 0.025) return;
        airKbps = fullPacketBytes * 0.008 / windowAirtime;
        drainKbps = windowBytes * 8000000.0 / (now - windowSince);
        sampleSince = windowSince;
        windowSince = now;
        windowBytes = 0;
        fullPacketBytes = 0;
        windowAirtime = 0;
    }

    double pressureEstimate() const
    {
        if (airKbps > 0) return airKbps;
        return windowAirtime >= 0.05 ? fullPacketBytes * 0.008 / windowAirtime : 0;
    }

    std::uint64_t revision = 0;
    qint64 revisionSince = 0;
    qint64 sampleSince = 0;
    double airKbps = 0;
    double drainKbps = 0;

private:
    qint64 windowSince = 0;
    qsizetype windowBytes = 0;
    qsizetype fullPacketBytes = 0;
    double windowAirtime = 0;
};

int videoBitrateBudget(double payloadKbps, bool audio)
{
    // Allow headroom for encoder bursts and the mux, and reserve room for the 96 kbit/s Opus track.
    const double budget = payloadKbps * 0.80 - (audio ? 120 : 0);
    return std::max(minimumVideoKbps, static_cast<int>(budget / 100) * 100);
}

struct BufferedRead {
    qsizetype bytes;
    qint64 enteredNs;
};

struct SenderSample {
    qint64 elapsedNs;
    qint64 queuedBytes;
    qint64 pendingFrames;
    qint64 submittedFrames;
    qint64 deliveredFrames;
    qint64 decoderQueuedBytes;
    qint64 nextAirNs;
    bool firstPendingReady;
};

bool exitedSuccessfully(const QProcess& process)
{
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

QStringList logArguments(bool videoPacketTimestamps, bool adjustableDuration = false)
{
    QStringList arguments{QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-nostats")};
    // Camera packet timestamps also count the muxed pictures. Keep progress writes off their stderr pipe.
    if (!videoPacketTimestamps) {
        arguments << QStringLiteral("-stats_period") << (adjustableDuration ? QStringLiteral("0.05") : QStringLiteral("0.25"))
                  << QStringLiteral("-progress") << QStringLiteral("pipe:2");
    }
    return arguments;
}

void addVideoTimestampLog(QStringList& arguments)
{
    arguments << QStringLiteral("-stats_mux_pre:v") << QStringLiteral("pipe:2")
              << QStringLiteral("-stats_mux_pre_fmt:v") << QStringLiteral("psk-video-ts {tb} {pts} {dts}");
}

// File and HTTP A/V share one Matroska clock. Pacing each FFmpeg input track before
// encoding can accumulate scheduling delays. A bounded pipe lets us instead
// regulate the one outgoing byte stream by its actual video timestamps.
bool paceMuxedFile(const StreamRequest& request)
{
#ifdef Q_OS_WIN
    return !request.capture && (!request.liveInput || request.usesHttpLiveInput()) && request.audio;
#else
    Q_UNUSED(request);
    return false;
#endif
}

QStringList encodeArguments(const StreamRequest& request, int width, bool deviceClockCapture,
                            const BilibiliLiveSource& bilibili)
{
    const auto& media = request.media;
    const QString fps = QString::number(media.videoFps);
    const QString dimensions = QStringLiteral("%1x%2").arg(width).arg(media.videoHeight);
    const bool fileInput = !request.capture && !request.liveInput;
    const bool highRateFile = fileInput && media.videoFps > 60;
    const bool httpInput = request.usesHttpLiveInput();
    // A buffered HTTP stream can deliver several seconds immediately after opening.
    // Feed both tracks at their media rate before encoding and filling the playback queues.
    const bool pacedInput = (fileInput && (request.audio || highRateFile || request.controls)) || httpInput;
    QStringList arguments = logArguments(deviceClockCapture, static_cast<bool>(request.controls));
    arguments << QStringLiteral("-init_hw_device") << QStringLiteral("cuda=psk:0");
    if (request.capture) {
        // stdin carries media bytes only. Never accept a truncated capture as a clean EOF.
        arguments << QStringLiteral("-nostdin") << QStringLiteral("-xerror");
        if (request.audio) {
            arguments << QStringLiteral("-probesize") << QStringLiteral("65536") << QStringLiteral("-analyzeduration")
                      << QStringLiteral("1") << QStringLiteral("-f") << QStringLiteral("matroska")
                      << QStringLiteral("-i") << QStringLiteral("pipe:0");
            if (deviceClockCapture) {
                arguments << QStringLiteral("-vf") << QStringLiteral("format=nv12")
                          << QStringLiteral("-fps_mode") << QStringLiteral("passthrough")
                          << QStringLiteral("-enc_time_base:v") << QStringLiteral("1/1000");
            } else {
                arguments << QStringLiteral("-vf") << QStringLiteral("fps=%1,format=nv12").arg(fps);
            }
        } else {
            arguments << QStringLiteral("-f") << QStringLiteral("rawvideo") << QStringLiteral("-pixel_format")
                      << (request.cameraNv12 ? QStringLiteral("nv12") : QStringLiteral("bgra"))
                      << QStringLiteral("-video_size") << dimensions
                      << QStringLiteral("-framerate") << fps << QStringLiteral("-i") << QStringLiteral("pipe:0");
        }
    } else {
        if (request.repeatFile) arguments << QStringLiteral("-stream_loop") << QStringLiteral("-1");
        if (fileInput && request.mediaStartUs > 0)
            arguments << QStringLiteral("-ss") << QString::number(request.mediaStartUs / 1e6, 'f', 6);
        if (pacedInput && !paceMuxedFile(request)) {
            arguments << QStringLiteral("-re") << QStringLiteral("-readrate_initial_burst") << QStringLiteral("0.06")
                      << QStringLiteral("-readrate_catchup") << (httpInput ? QStringLiteral("1.25") : QStringLiteral("1"));
        }
        if (request.liveInput) {
            arguments << QStringLiteral("-rw_timeout") << QStringLiteral("5000000");
            if (!bilibili.stream.isEmpty()) {
                arguments << QStringLiteral("-referer") << (QStringLiteral("https://live.bilibili.com/") + bilibili.roomId);
            }
            if (QUrl(media.input).scheme().compare(QStringLiteral("rtsp"), Qt::CaseInsensitive) == 0)
                arguments << QStringLiteral("-rtsp_transport") << QStringLiteral("tcp") << QStringLiteral("-timeout") << QStringLiteral("5000000");
        }
        arguments << QStringLiteral("-probesize") << (request.liveInput ? QStringLiteral("262144") : QStringLiteral("32768"))
                  << QStringLiteral("-analyzeduration") << (request.liveInput ? QStringLiteral("500000") : QStringLiteral("1"))
                  << QStringLiteral("-fpsprobesize") << QStringLiteral("0");
        if (request.hardwareInput) {
            arguments << QStringLiteral("-hwaccel") << QStringLiteral("cuda")
                      << QStringLiteral("-hwaccel_device") << QStringLiteral("psk")
                      << QStringLiteral("-hwaccel_output_format") << QStringLiteral("cuda")
                      << QStringLiteral("-threads") << QStringLiteral("1");
        }
        const auto input = !bilibili.stream.isEmpty() ? QString::fromUtf8(bilibili.stream.toEncoded())
            : request.liveInput ? media.input : QFileInfo(media.input).absoluteFilePath();
        arguments << QStringLiteral("-i") << input;
        const QString resize = request.hardwareInput
            ? QStringLiteral("scale_cuda=%1:%2:format=nv12:force_original_aspect_ratio=decrease:force_divisible_by=2").arg(width).arg(media.videoHeight)
            : QStringLiteral("scale=%1:%2:force_original_aspect_ratio=decrease:force_divisible_by=2,format=nv12").arg(width).arg(media.videoHeight);
        QString filters = QStringLiteral("fps=%1,%2").arg(fps, resize);
        const bool udpAvInput = request.liveInput && request.audio
            && QUrl(media.input).scheme().compare(QStringLiteral("udp"), Qt::CaseInsensitive) == 0;
        // UDP probing buffers the first packets. Release that backlog at the picture clock's rate.
        if ((fileInput && !pacedInput) || udpAvInput) filters += QStringLiteral(",realtime");
        arguments << QStringLiteral("-vf") << filters;
    }
    if (!request.capture && (!request.controls || request.carrierTrial) && media.videoSeconds > 0)
        arguments << QStringLiteral("-t") << QString::number(media.videoSeconds);
    const auto codec = media.codec == VideoCodec::av1 ? QStringLiteral("av1_nvenc") : QStringLiteral("hevc_nvenc");
    const QString bitrate = QStringLiteral("%1k").arg(request.bitrateKbps);
    arguments << QStringLiteral("-map") << QStringLiteral("0:v:0");
    if (request.audio) {
        arguments << QStringLiteral("-map") << QStringLiteral("0:a:0") << QStringLiteral("-c:a") << QStringLiteral("libopus")
                  << QStringLiteral("-application") << QStringLiteral("lowdelay") << QStringLiteral("-frame_duration")
                  << QStringLiteral("20") << QStringLiteral("-vbr") << QStringLiteral("constrained")
                  << QStringLiteral("-b:a") << QStringLiteral("96k") << QStringLiteral("-ar")
                  << QString::number(playbackSampleRate) << QStringLiteral("-ac") << QString::number(playbackChannels)
                  // Segmented HTTP sources can deliver the first audio packets behind the video.
                  << QStringLiteral("-max_interleave_delta") << (httpInput ? QStringLiteral("300000") : QStringLiteral("40000"));
    } else {
        arguments << QStringLiteral("-an");
    }
    if (httpInput && request.audio) {
        // HTTP-FLV AAC timestamps are in milliseconds. Opus pre-skip adds a
        // half-millisecond rounding offset. Keep the audio start time, absorb
        // sub-2 ms jitter and slew longer drift before forming 20 ms packets.
        // The independent source remux retains the input timestamps unchanged.
        arguments << QStringLiteral("-af")
                  << QStringLiteral("aresample=48000:async=100:min_comp=0.002:min_hard_comp=0.1");
        // Keep the same offset on both tracks when audio preroll starts before video.
        arguments << QStringLiteral("-avoid_negative_ts") << QStringLiteral("make_non_negative");
    }
    arguments << QStringLiteral("-c:v") << codec << QStringLiteral("-preset") << QStringLiteral("p1")
        << QStringLiteral("-tune") << QStringLiteral("ll") << QStringLiteral("-rc") << QStringLiteral("cbr")
        << QStringLiteral("-b:v") << bitrate << QStringLiteral("-maxrate") << bitrate
        // A half-second of VBV at the target bitrate can occupy most of a
        // narrow BPSK link's backlog at each keyframe, even at 30 fps.
        << QStringLiteral("-bufsize") << QStringLiteral("%1k").arg(request.bitrateKbps
            / (request.audio || highRateFile || (fileInput && request.controls) ? 8 : 2))
        << QStringLiteral("-g") << fps << QStringLiteral("-bf") << QStringLiteral("0")
        << QStringLiteral("-rc-lookahead") << QStringLiteral("0") << QStringLiteral("-zerolatency") << QStringLiteral("1")
        << QStringLiteral("-delay") << QStringLiteral("0") << QStringLiteral("-f") << QStringLiteral("matroska")
        << QStringLiteral("-cluster_size_limit") << QStringLiteral("8192")
        << QStringLiteral("-cluster_time_limit") << QStringLiteral("40") << QStringLiteral("-live") << QStringLiteral("1")
        << QStringLiteral("-flush_packets") << QStringLiteral("1");
    if (deviceClockCapture) addVideoTimestampLog(arguments);
    arguments << QStringLiteral("pipe:1");
    if (media.experiment && !media.experiment->liveCopy().isEmpty()) {
        // The second output remuxes the input packets without decoding them again.
        arguments << "-map" << "0:v:0";
        if (request.audio) arguments << "-map" << "0:a:0?";
        if (!request.controls && media.videoSeconds > 0)
            arguments << "-t" << QString::number(media.videoSeconds);
        arguments << "-map_metadata" << "-1" << "-c" << "copy" << "-fs" << QString::number(media.experiment->liveCopyLimit())
                  << "-f" << "matroska" << media.experiment->liveCopy();
    }
    return arguments;
}

QStringList decodeArguments(const StreamRequest& request, bool deviceClockCapture)
{
    if (request.nativePreview) {
        // The validated Matroska bytes also feed NVDEC in-process. This pipe
        // keeps FFmpeg's existing Opus trimming, timestamps and PCM conversion.
        return logArguments(false) + QStringList{QStringLiteral("-probesize"), QStringLiteral("32768"),
            QStringLiteral("-analyzeduration"), QStringLiteral("1"), QStringLiteral("-blocksize"), QStringLiteral("4096"),
            QStringLiteral("-f"), QStringLiteral("matroska"), QStringLiteral("-i"), QStringLiteral("pipe:0"),
            QStringLiteral("-map"), QStringLiteral("0:a:0"), QStringLiteral("-vn"), QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"),
            QStringLiteral("-ar"), QString::number(playbackSampleRate), QStringLiteral("-ac"), QString::number(playbackChannels),
            QStringLiteral("-f"), QStringLiteral("matroska"), QStringLiteral("-live"), QStringLiteral("1"),
            QStringLiteral("-cluster_time_limit"), QStringLiteral("20"), QStringLiteral("-cluster_size_limit"), QStringLiteral("8192"),
            QStringLiteral("-write_crc32"), QStringLiteral("0"), QStringLiteral("-flush_packets"), QStringLiteral("1"), QStringLiteral("pipe:1")};
    }
    auto args = logArguments(deviceClockCapture) + QStringList{QStringLiteral("-init_hw_device"), QStringLiteral("cuda=psk:0"),
        QStringLiteral("-probesize"), QStringLiteral("32768"), QStringLiteral("-analyzeduration"), QStringLiteral("1"),
        QStringLiteral("-fpsprobesize"), QStringLiteral("0"), QStringLiteral("-threads"), QStringLiteral("1"),
        QStringLiteral("-flags"), QStringLiteral("low_delay"), QStringLiteral("-max_delay"), QStringLiteral("0"),
        QStringLiteral("-hwaccel"), QStringLiteral("cuda"), QStringLiteral("-hwaccel_device"), QStringLiteral("psk"),
        QStringLiteral("-hwaccel_output_format"), QStringLiteral("cuda"), QStringLiteral("-blocksize"), QStringLiteral("4096")};
    // Resize in NVDEC. A cold scale_cuda kernel can hold up several seconds of decoded video
    // and release it faster than the bounded playback queue can present.
    args << QStringLiteral("-c:v")
         << (request.media.codec == VideoCodec::av1 ? QStringLiteral("av1_cuvid") : QStringLiteral("hevc_cuvid"))
         << QStringLiteral("-resize") << QStringLiteral("%1x%2").arg(previewWidth).arg(previewHeight);
    args << QStringLiteral("-f") << QStringLiteral("matroska") << QStringLiteral("-i") << QStringLiteral("pipe:0")
         << QStringLiteral("-map") << QStringLiteral("0:v:0") << QStringLiteral("-vf")
         << QStringLiteral("hwdownload,format=nv12,format=bgra")
         << QStringLiteral("-pix_fmt") << QStringLiteral("bgra") << QStringLiteral("-c:v") << QStringLiteral("rawvideo")
         << QStringLiteral("-threads") << QStringLiteral("1");
    if (request.audio) {
        args << QStringLiteral("-map") << QStringLiteral("0:a:0") << QStringLiteral("-c:a") << QStringLiteral("pcm_s16le")
             << QStringLiteral("-ar") << QString::number(playbackSampleRate) << QStringLiteral("-ac")
             << QString::number(playbackChannels) << QStringLiteral("-fps_mode") << QStringLiteral("passthrough")
             << QStringLiteral("-max_interleave_delta") << QStringLiteral("40000") << QStringLiteral("-f") << QStringLiteral("matroska")
             << QStringLiteral("-allow_raw_vfw") << QStringLiteral("1") << QStringLiteral("-live") << QStringLiteral("1")
             << QStringLiteral("-cluster_time_limit") << QStringLiteral("20") << QStringLiteral("-cluster_size_limit") << QStringLiteral("8192")
             << QStringLiteral("-write_crc32") << QStringLiteral("0") << QStringLiteral("-flush_packets") << QStringLiteral("1");
        if (deviceClockCapture) {
            // The default rawvideo encoder time base is 1/fps, even in passthrough mode.
            // Keep the Matroska clock so adjacent device times don't collapse onto a frame tick.
            args << QStringLiteral("-enc_time_base:v") << QStringLiteral("1/1000");
            addVideoTimestampLog(args);
        }
    } else {
        args << QStringLiteral("-an") << QStringLiteral("-f") << QStringLiteral("rawvideo");
    }
    return args << QStringLiteral("pipe:1");
}

bool validLiveSource(const QString& input)
{
    const QUrl url(input, QUrl::StrictMode);
    const QStringList schemes{QStringLiteral("http"), QStringLiteral("https"), QStringLiteral("rtsp"),
        QStringLiteral("rtmp"), QStringLiteral("srt"), QStringLiteral("udp")};
    return url.isValid() && !url.host().isEmpty() && schemes.contains(url.scheme().toLower());
}

void configure(QProcess& process, const QString& directory, bool metricsOnly)
{
    process.setWorkingDirectory(directory);
    auto environment = QProcessEnvironment::systemEnvironment();
    if (metricsOnly) environment.remove(QStringLiteral("FFREPORT"));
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

namespace {

constexpr qint64 deviceWarmupUs = 120000;
constexpr qint64 deviceStartupLimitUs = 2500000;
// A capture callback can arrive after the last video period (including on
// cold USB startup). Keep the original sample target and wait up to the FIFO
// duration for real input. No silence is manufactured on timeout.
constexpr qint64 deviceDrainUs = CaptureFrames::audioBufferMs * 1000LL;
constexpr qint64 videoRateWindowUs = 1000000;
constexpr int sustainedRateWindows = 2;
constexpr double realtimeFpsUpperRatio = 1.05;

} // namespace

void TimestampStats::observe(qint64 us)
{
    if (count == 0) firstUs = us;
    else {
        const auto step = us - lastUs;
        if (step == 0) ++duplicates;
        else if (step < 0) ++backwards;
        maxStepUs = std::max(maxStepUs, step);
    }
    ++count;
    lastUs = us;
}

QJsonObject TimestampStats::json() const
{
    return {{"count", count}, {"missing", missing}, {"duplicates", duplicates}, {"backwards", backwards},
        {"first_us", count ? QJsonValue(firstUs) : QJsonValue()}, {"last_us", count ? QJsonValue(lastUs) : QJsonValue()},
        {"max_step_us", maxStepUs}};
}

CaptureFrames::CaptureFrames(int targetFps, bool synchronizeDevices, qint64 durationUs)
    : targetFps_(targetFps), synchronizeDevices_(synchronizeDevices), durationUs_(durationUs)
{
    // A cold encoder can take longer than eight 30 fps frames to read its first input.
    // The raw input queue is also bounded by the pixel format's byte limit.
    constexpr int rawStartupMs = 500;
    const int reserveMs = synchronizeDevices_ ? (targetFps_ > 60 ? 2000 : videoBufferMs) : rawStartupMs;
    stats_.videoQueueLimit = std::max(8, targetFps_ * reserveMs / 1000 + 2);
    session_.start();
}

void CaptureFrames::startDevices()
{
    std::lock_guard<std::mutex> guard(mutex_);
    session_.restart();
    devicesStarted_ = true;
}

qint64 CaptureFrames::arrivalUs() const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return session_.nsecsElapsed() / 1000;
}

CaptureFrames::DeviceState CaptureFrames::deviceState() const
{
    std::lock_guard<std::mutex> guard(mutex_);
    if (!synchronizeDevices_ || !devicesStarted_ || closed_) return DeviceState::running;
    const auto nowUs = session_.nsecsElapsed() / 1000;
    if (deviceWindowStartUs_ < 0)
        return nowUs >= deviceStartupLimitUs ? DeviceState::warmupTimedOut : DeviceState::running;
    if (durationUs_ <= 0 || nowUs - deviceWindowStartUs_ < durationUs_) return DeviceState::running;
    const bool drained = videoBoundarySeen_ && stats_.audioTargetSamples > 0 && stats_.audioSamples >=
        static_cast<std::uint64_t>(stats_.audioTargetSamples);
    if (drained) return DeviceState::readyToStop;
    return nowUs - deviceWindowStartUs_ >= durationUs_ + deviceDrainUs
        ? DeviceState::drainTimedOut : DeviceState::running;
}

bool CaptureFrames::beginDeviceDrain(int audioRate)
{
    std::lock_guard<std::mutex> guard(mutex_);
    if (!synchronizeDevices_ || closed_ || deviceWindowStartUs_ < 0 || durationUs_ > 0 || audioRate <= 0) return false;
    const auto elapsedUs = session_.nsecsElapsed() / 1000 - deviceWindowStartUs_;
    const auto lastPictureEndUs = lastVideoUs_ + (1000000 + targetFps_ - 1) / targetFps_;
    const auto audioEndUs = std::max<qint64>(0, audioFirstMs_) * 1000
        + (static_cast<qint64>(stats_.audioSamples) * 1000000 + audioRate - 1) / audioRate;
    // Let both devices reach a common boundary beyond the media already admitted.
    durationUs_ = std::max({elapsedUs, lastPictureEndUs, audioEndUs});
    if (audioFirstMs_ >= 0) stats_.audioTargetSamples = (durationUs_ - audioFirstMs_ * 1000) * audioRate / 1000000;
    return true;
}

qint64 CaptureFrames::videoTime(qint64 deviceUs, qint64 arrivalUs)
{
    if (deviceWindowStartUs_ < 0) {
        if (firstWarmupVideoUs_ < 0) firstWarmupVideoUs_ = arrivalUs;
        if (!microphoneWarmed_ || arrivalUs - firstWarmupVideoUs_ < deviceWarmupUs || stats_.warmupVideoFrames < 3) {
            ++stats_.warmupVideoFrames;
            return -1;
        }
        if (arrivalUs >= deviceStartupLimitUs) return -1;
        deviceWindowStartUs_ = arrivalUs;
        stats_.deviceWarmupUs = arrivalUs;
    }

    const auto elapsedUs = arrivalUs - deviceWindowStartUs_;
    const auto& source = stats_.deviceVideoTime;
    const bool advancing = source.count == 0 || deviceUs > source.lastUs;
    if (deviceUs >= 0) {
        stats_.deviceVideoTime.observe(deviceUs);
        if (cameraFirstUs_ < 0) {
            cameraFirstUs_ = deviceUs;
            cameraOffsetUs_ = elapsedUs;
        }
    } else {
        ++stats_.deviceVideoTime.missing;
    }
    stats_.arrivalVideoTime.observe(elapsedUs);
    const auto earliestUs = lastVideoUs_ < 0 ? 0 : lastVideoUs_ + 1000;
    const auto fromCameraUs = cameraOffsetUs_ + deviceUs - cameraFirstUs_;
    // A late callback can deliver an on-time picture. Reject a clock ahead of its callback,
    // while preserving advancing device timestamps through delayed delivery and bursts.
    if (deviceUs >= 0 && advancing && fromCameraUs >= earliestUs && fromCameraUs - elapsedUs <= 120000)
        return fromCameraUs;
    ++stats_.videoTimestampFallbacks;
    return std::max(earliestUs, elapsedUs);
}

void CaptureFrames::observeDeviceVideoRate()
{
    if (lastVideoUs_ > 0) stats_.timestampFps = (stats_.received - 1) * 1e6 / lastVideoUs_;
    const auto spanUs = lastVideoUs_ - rateWindowStartUs_;
    if (spanUs < videoRateWindowUs) return;

    // Measure over complete spans of mapped device time, before rounding to milliseconds.
    const double fps = (stats_.received - rateWindowStartCount_) * 1e6 / spanUs;
    stats_.peakRateWindowFps = std::max(stats_.peakRateWindowFps, fps);
    if (fps <= targetFps_ * realtimeFpsUpperRatio) consecutiveFastWindows_ = 0;
    else if (!stats_.sustainedOverrate && ++consecutiveFastWindows_ == sustainedRateWindows)
        stats_.sustainedOverrate = true;
    rateWindowStartUs_ = lastVideoUs_;
    rateWindowStartCount_ = stats_.received;
}

void CaptureFrames::submit(QImage image, qint64 deviceUs, qint64 arrivalUs)
{
    if (image.isNull()) return;
    const auto size = image.size();
    enqueueVideo({std::move(image)}, size, deviceUs, arrivalUs);
}

void CaptureFrames::submitNv12(QByteArray pixels, QSize size, qint64 deviceUs, qint64 arrivalUs)
{
    TimedCaptureFrame frame;
    frame.nv12 = std::move(pixels);
    enqueueVideo(std::move(frame), size, deviceUs, arrivalUs);
}

void CaptureFrames::enqueueVideo(TimedCaptureFrame frame, QSize size, qint64 deviceUs, qint64 arrivalUs)
{
    std::lock_guard<std::mutex> guard(mutex_);
    if (closed_ || !stats_.error.isEmpty() || (synchronizeDevices_ && !devicesStarted_)) return;
    const auto callbackUs = arrivalUs >= 0 ? arrivalUs : session_.nsecsElapsed() / 1000;
    if (previousCallbackUs_ >= 0) callbackGapUs_ = std::max(callbackGapUs_, callbackUs - previousCallbackUs_);
    previousCallbackUs_ = callbackUs;
    qint64 ptsMs = session_.elapsed();
    if (synchronizeDevices_) {
        if (videoBoundarySeen_) return;
        const auto ptsUs = videoTime(deviceUs, arrivalUs >= 0 ? arrivalUs : session_.nsecsElapsed() / 1000);
        if (ptsUs < 0) return;
        // Video belongs to [0, duration) on the mapped clock, before millisecond rounding.
        if (durationUs_ > 0 && ptsUs >= durationUs_) {
            videoBoundarySeen_ = true;
            ++stats_.videoBoundaryFrames;
            return;
        }
        ptsMs = (ptsUs + 500) / 1000;
        if (durationUs_ > 0 && ptsMs * 1000 >= durationUs_) {
            ptsMs = (durationUs_ - 1) / 1000;
            ++stats_.videoBoundaryRoundedFrames;
        }
        if (stats_.mappedVideoPts.count && ptsMs * 1000 <= stats_.mappedVideoPts.lastUs) {
            stats_.error = QStringLiteral("摄像头末帧时间无法以毫秒刻度无损写入采集窗口。");
            return;
        }
        stats_.mappedVideoPts.observe(ptsMs * 1000);
        if (lastVideoUs_ >= 0) {
            const auto gap = ptsUs - lastVideoUs_;
            stats_.maxVideoGapUs = std::max(stats_.maxVideoGapUs, gap);
            if (gap * targetFps_ > 1500000) ++stats_.videoLongGaps;
        }
        lastVideoUs_ = ptsUs;
    }
    if (!synchronizeDevices_ && !clock_.isValid()) clock_.start();
    stats_.inputSize = size;
    ++stats_.received;
    const double elapsed = synchronizeDevices_ ? stats_.arrivalVideoTime.lastUs / 1e6 : clock_.nsecsElapsed() / 1e9;
    if (elapsed > 0) stats_.inputFps = (stats_.received - 1) / elapsed;
    if (synchronizeDevices_) {
        // Preserve every in-window frame for VFR encoding. Arrival bursts do not decide admission.
        observeDeviceVideoRate();
    } else {
        const auto slot = static_cast<qint64>(std::llround(elapsed * targetFps_));
        if (stats_.received > 6 && stats_.inputFps > 1.02 * targetFps_ && slot == lastSlot_) {
            ++stats_.rateLimited;
            return;
        }
        lastSlot_ = slot;
    }
    // 384 MiB held only 129 full 1080p frames. At high frame rates allow
    // a two-second burst on demand, still bounded in both bytes and time.
    const int nv12MiB = targetFps_ > 60 ? 768 : 192;
    const qsizetype byteBudget = (synchronizeDevices_ && !frame.nv12.isEmpty() ? nv12MiB : 64) * 1024 * 1024;
    const auto bytes = frame.captureBytes();
    if (bytes > byteBudget) {
        stats_.error = QStringLiteral("单个摄像头帧超过采集队列字节上限。");
        return;
    }
    while (!frames_.empty() && (static_cast<qint64>(frames_.size()) >= stats_.videoQueueLimit || queuedBytes_ + bytes > byteBudget)) {
        queuedBytes_ -= frames_.front().captureBytes();
        frames_.pop_front();
        ++stats_.overwritten;
    }
    queuedBytes_ += bytes;
    frame.ptsMs = ptsMs;
    frames_.push_back(std::move(frame));
    stats_.videoQueuePeak = std::max(stats_.videoQueuePeak, static_cast<qint64>(frames_.size()));
}

void CaptureFrames::submitAudio(QByteArray pcm, int sampleRate, int channels, qint64 arrivalUs)
{
    std::lock_guard<std::mutex> guard(mutex_);
    const auto frameBytes = 2 * channels;
    if (closed_ || !stats_.error.isEmpty() || sampleRate <= 0 || frameBytes <= 0 || pcm.isEmpty()
        || pcm.size() % frameBytes || (synchronizeDevices_ && !devicesStarted_)) return;
    qint64 frames = pcm.size() / frameBytes;
    stats_.audioSubmittedSamples += frames;
    const qint64 capacityFrames = static_cast<qint64>(sampleRate) * audioBufferMs / 1000;
    stats_.audioQueueLimitSamples = capacityFrames;
    qint64 prerollFrames = 0;
    if (synchronizeDevices_) {
        const auto endUs = arrivalUs >= 0 ? arrivalUs : session_.nsecsElapsed() / 1000;
        auto firstFrame = deviceAudioFrames_;
        deviceAudioFrames_ += frames;
        // Anchor the continuous sample counter to the least delayed callback observed
        // through warmup and the first retained block.
        if (audioFirstMs_ < 0) {
            const auto origin = endUs - deviceAudioFrames_ * 1000000 / sampleRate;
            audioClockOriginUs_ = firstFrame == 0 ? origin : std::min(audioClockOriginUs_, origin);
        }
        if (deviceWindowStartUs_ < 0) {
            stats_.warmupAudioFrames += frames;
            const auto warmupFrames = sampleRate * deviceWarmupUs / 1000000;
            microphoneWarmed_ = stats_.warmupAudioFrames >= static_cast<std::uint64_t>(warmupFrames);
            // A microphone callback can finish while the first camera image is
            // being converted. Preserve enough PCM to trim at that image's arrival.
            const auto capacity = capacityFrames * frameBytes;
            warmupPcm_ += pcm;
            if (warmupPcm_.size() > capacity) warmupPcm_.remove(0, warmupPcm_.size() - capacity);
            return;
        }
        if (audioFirstMs_ < 0) {
            const auto warmupFrames = warmupPcm_.size() / frameBytes;
            firstFrame -= warmupFrames;
            frames += warmupFrames;
            pcm.prepend(warmupPcm_);
            warmupPcm_.clear();
            const auto startUs = audioClockOriginUs_ + firstFrame * 1000000 / sampleRate;
            const auto trim = std::clamp<qint64>(((deviceWindowStartUs_ - startUs) * sampleRate + 999999) / 1000000, 0, frames);
            stats_.audioHeadTrimSamples += std::max<qint64>(0, trim - warmupFrames);
            prerollFrames = std::max<qint64>(0, warmupFrames - trim);
            if (trim == frames) return;
            pcm.remove(0, trim * frameBytes);
            frames -= trim;
            stats_.firstAudioOffsetUs = std::max<qint64>(0, startUs + trim * 1000000 / sampleRate - deviceWindowStartUs_);
            audioFirstMs_ = (stats_.firstAudioOffsetUs + 500) / 1000;
            stats_.audioTargetSamples = std::max<qint64>(0, durationUs_ - audioFirstMs_ * 1000) * sampleRate / 1000000;
        }
        if (durationUs_ > 0) {
            const auto remaining = stats_.audioTargetSamples - static_cast<qint64>(stats_.audioSamples);
            const auto retained = std::min(frames, remaining);
            stats_.audioTailTrimSamples += frames - retained;
            frames = retained;
            if (frames == 0) return;
            pcm.truncate(frames * frameBytes);
        }
    }
    if (audioFirstMs_ < 0) audioFirstMs_ = std::max<qint64>(0, session_.elapsed() - 1000 * frames / sampleRate);
    if (queuedAudioSamples_ + frames > capacityFrames) {
        stats_.audioQueueRejectedSamples += frames;
        stats_.audioFailure = QStringLiteral("capture_fifo_overrun");
        stats_.audioFailureUs = session_.nsecsElapsed() / 1000;
        stats_.error = QStringLiteral("麦克风采集 FIFO 已满，无法连续送入编码器。");
        return;
    }
    const auto pts = audioFirstMs_ + (1000 * static_cast<qint64>(stats_.audioSamples) + sampleRate / 2) / sampleRate;
    stats_.audioPrerollFrames += std::min(frames, prerollFrames);
    stats_.audioSamples += frames;
    queuedAudioSamples_ += frames;
    stats_.audioQueuePeakSamples = std::max(stats_.audioQueuePeakSamples, queuedAudioSamples_);
    audio_.push_back({{}, std::move(pcm), pts, -1, frames});
}

TimedCaptureFrame CaptureFrames::take(bool withAudio)
{
    std::lock_guard<std::mutex> guard(mutex_);
    if (withAudio && !audio_.empty() && (frames_.empty() || audio_.front().ptsMs <= frames_.front().ptsMs)) {
        auto sample = std::move(audio_.front());
        audio_.pop_front();
        queuedAudioSamples_ -= sample.audioFrames;
        stats_.audioDequeuedSamples += sample.audioFrames;
        return sample;
    }
    if (frames_.empty()) return {};
    auto frame = std::move(frames_.front());
    frames_.pop_front();
    queuedBytes_ -= frame.captureBytes();
    return frame;
}

void CaptureFrames::fail(QString error)
{
    std::lock_guard<std::mutex> guard(mutex_);
    if (!closed_ && stats_.error.isEmpty())
        stats_.error = error.isEmpty() ? QStringLiteral("摄像头采集失败。") : std::move(error);
}

void CaptureFrames::recordAudioInput(const AudioCaptureInputStats& input)
{
    std::lock_guard<std::mutex> guard(mutex_);
    stats_.audioInput = input;
}

void CaptureFrames::failAudio(QString reason, QString error)
{
    std::lock_guard<std::mutex> guard(mutex_);
    if (closed_ || !stats_.error.isEmpty()) return;
    stats_.audioFailure = std::move(reason);
    stats_.audioFailureUs = session_.nsecsElapsed() / 1000;
    stats_.error = std::move(error);
}

void CaptureFrames::finishDevices(DeviceState state)
{
    if (state == DeviceState::warmupTimedOut) {
        fail(QStringLiteral("摄像头或麦克风在 2.5 秒内未完成暖机。"));
    } else if (state == DeviceState::drainTimedOut) {
        const auto capture = stats();
        if (capture.audioTargetSamples == 0 || capture.audioSamples < static_cast<std::uint64_t>(capture.audioTargetSamples))
            failAudio(QStringLiteral("capture_window_incomplete"), QStringLiteral("麦克风在采集窗口结束时未交付完整 PCM。"));
        else if (!capture.videoBoundaryFrames)
            fail(QStringLiteral("摄像头在采集窗口结束时未交付边界帧。"));
    }
    seal();
}

void CaptureFrames::seal()
{
    std::lock_guard<std::mutex> guard(mutex_);
    if (!closed_ && deviceWindowStartUs_ >= 0) stats_.deviceWindowUs = session_.nsecsElapsed() / 1000 - deviceWindowStartUs_;
    warmupPcm_.clear();
    closed_ = true;
}

bool CaptureFrames::sealed() const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return closed_;
}

void CaptureFrames::close()
{
    std::lock_guard<std::mutex> guard(mutex_);
    closed_ = true;
    stats_.discardedAtClose += frames_.size();
    stats_.audioDiscardedAtClose += queuedAudioSamples_;
    frames_.clear();
    audio_.clear();
    warmupPcm_.clear();
    queuedBytes_ = 0;
    queuedAudioSamples_ = 0;
}

qint64 CaptureFrames::takeCallbackGapUs()
{
    std::lock_guard<std::mutex> guard(mutex_);
    return std::exchange(callbackGapUs_, qint64(-1));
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
    return keptUp && previewError.isEmpty() && presentedFrames == static_cast<std::uint64_t>(media.decodedFrames) && previewDroppedFrames == 0
        && presentationFps >= expectedFps * 0.97 && presentationFps <= expectedFps * realtimeFpsUpperRatio
        && (!audioEnabled || (audio.error.isEmpty() && audio.decodedBlocks > 0 && audio.decodedSamples == audio.playedSamples
            && audio.processedSamples == audio.playedSamples + audio.silenceSamples
            && audio.decodedGapSamples == 0 && audio.decodedOverlapSamples == 0 && audio.underruns == 0
            && audio.droppedSamples == 0 && audio.decodedSha256 == audio.playedSha256
            && audio.syncSamples > 0 && audio.syncP95Ms <= 80));
}

psk::SignalSource streamSignalSource(const StreamRequest& request)
{
    using psk::SignalSource;
    if (request.cameraInput) return SignalSource::camera;
    if (request.capture) return SignalSource::captureFixture;
    if (request.liveInput) return SignalSource::liveUrl;
    return request.audio ? SignalSource::continuousAv : SignalSource::continuousVideo;
}

QSize streamCanvasSize(int videoHeight)
{
    return {((videoHeight * 16 + 9) / 18) * 2, videoHeight};
}

void LiveStreamControls::setLink(const psk::LinkConfig& link)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto& old = link_.config;
    if (old.mode == link.mode && old.fec == link.fec && old.sampleSnrDb == link.sampleSnrDb
        && old.echoGain == link.echoGain && old.sampleRate == link.sampleRate && old.radio.sameSettings(link.radio)
        && old.carrier == link.carrier && old.modulation==link.modulation && old.echoSamples==link.echoSamples
        && old.seed==link.seed && old.fadeDepth==link.fadeDepth && old.backend==link.backend
        && old.noise==link.noise && old.delaySymbols==link.delaySymbols && old.frameDelaySymbols==link.frameDelaySymbols
        && old.mobileLoading==link.mobileLoading) return;
    link_.config = link;
    ++link_.revision;
}

LiveStreamControls::LinkRevision LiveStreamControls::link() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return link_;
}

bool StreamRequest::usesHttpLiveInput() const
{
    if (!liveInput) return false;
    const auto scheme = QUrl(media.input).scheme();
    return scheme == QStringLiteral("http") || scheme == QStringLiteral("https") || isBilibiliLiveLink(media.input);
}

StreamResult streamVideo(const StreamRequest& request, const StreamPreview& preview, const TransferCancelled& shouldStop)
{
    StreamResult result;
    auto& report = result.media;
    const auto& media = request.media;
    const bool autoBitrate = request.autoBitrateLimitKbps > 0;
    const bool bilibiliInput = request.liveInput && isBilibiliLiveLink(media.input);
    report.output = media.output;
    result.previewEnabled = static_cast<bool>(preview);
    result.audioEnabled = request.audio;
    result.workers = request.workers;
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
        || request.bitrateKbps < minimumVideoKbps || request.bitrateKbps > 30000 || request.workers < 1 || request.workers > 8
        || (autoBitrate && (request.autoBitrateLimitKbps < request.bitrateKbps || request.autoBitrateLimitKbps > 30000))
        || (request.liveInput && (request.repeatFile || request.capture || (!bilibiliInput && !validLiveSource(media.input))))
        || (request.capture && request.audio && (request.captureAudioRate < 8000 || request.captureAudioChannels < 1))
        || (!request.capture && !request.liveInput
            && (!source.isFile() || !checkOutputPaths({media.input}, {media.output})))) {
        report.message = QStringLiteral("请选择有效的视频输入、MKV 接收路径和视频参数。");
        return result;
    }
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty()) {
        report.message = QStringLiteral("PATH 中未找到支持 NVENC/NVDEC 的 FFmpeg。");
        return result;
    }
    BilibiliLiveSource bilibili;
    if (bilibiliInput) {
        bilibili = resolveBilibiliLive(media.input, shouldStop);
        result.bilibiliRoomId = bilibili.roomId;
        result.bilibiliStreamFormat = bilibili.format;
        if (!bilibili.error.isEmpty()) {
            result.stopped = shouldStop && shouldStop();
            report.message = bilibili.error;
            return result;
        }
    }
    QSaveFile output(media.output);
    if (!request.metricsOnly && !output.open(QIODevice::WriteOnly)) {
        report.message = output.errorString();
        return result;
    }

    const int width = streamCanvasSize(media.videoHeight).width();
    const qsizetype capturePixels = static_cast<qsizetype>(width) * media.videoHeight;
    const qsizetype captureBytes = request.cameraNv12 ? capturePixels * 3 / 2 : capturePixels * 4;
    const auto captureLimit = request.controls ? 0 : static_cast<std::uint64_t>(std::ceil(media.videoSeconds * media.videoFps));
    const auto captureDurationNs = static_cast<qint64>(media.videoSeconds * 1e9);
    const bool avCapture = request.capture && request.audio;
    const bool deviceClockCapture = avCapture && request.capture->usesDeviceClock();
    const bool traceCodec = deviceClockCapture && (request.avTiming || request.metricsOnly);
    QString encoderIoError;
    QString decoderIoError;
    QJsonArray startupIo, recentIo;
    qint64 encoderInputBytes = 0, decoderOutputBytes = 0;
    qint64 nextIoSampleNs = 0, firstDecodedPcmNs = -1;
    QProcess encoder;
    QProcess decoder;
    EncoderOutput encoderOutput(encoder);
    ProcessInput encoderInput(encoder);
    ProcessInput decoderInput(decoder);
    configure(encoder, directory, request.metricsOnly || bilibiliInput);
    configure(decoder, directory, request.metricsOnly);
    DeviceMemory gpuMemory;
    result.gpuDesktopStartBytes = gpuMemory.used();
    QElapsedTimer timer;
    timer.start();
    auto recordPictures = [&](qsizetype count, qint64 now) {
        if (report.decodedFrames == 0) result.firstFrameMs = ms(now);
        else result.decodeGapMaxMs = std::max(result.decodeGapMaxMs, ms(now) - result.lastFrameMs);
        result.lastFrameMs = ms(now);
        report.decodedFrames += static_cast<int>(count);
    };
    auto recordVideoPts = [&](qint64 pts) {
        if (report.decodedFrames == 0) result.videoFirstPtsMs = pts;
        else if (pts <= result.videoLastPtsMs) ++result.videoNonmonotonicPts;
        result.videoLastPtsMs = pts;
        if (deviceClockCapture) result.decodedVideoPts.observe(pts * 1000);
    };
    std::unique_ptr<NativeVideoDecoder> native;
    if (request.nativePreview) {
        native = std::make_unique<NativeVideoDecoder>(*request.nativePreview, media.codec, request.avTiming,
            request.previewMarkers, !request.previewDecodeTrace.isEmpty(), [&](qint64 pts, std::shared_ptr<const GpuVideoFrame> texture) {
                recordVideoPts(pts);
                const auto index = report.decodedFrames;
                recordPictures(1, timer.nsecsElapsed());
                if (preview) preview({{}, {}, pts, index, 0, std::move(texture)}, result);
            });
        if (!native->ready()) {
            report.message = native->error();
            result.previewDecoder = native->report();
            return result;
        }
    }
    const bool pipeDecoder = !native || request.audio;
    QObject::connect(&encoder, &QProcess::errorOccurred, &encoder, [&](QProcess::ProcessError error) {
        if (error == QProcess::ReadError || error == QProcess::WriteError) encoderIoError = encoder.errorString();
    });
    QObject::connect(&decoder, &QProcess::errorOccurred, &decoder, [&](QProcess::ProcessError error) {
        if (error == QProcess::ReadError || error == QProcess::WriteError) decoderIoError = decoder.errorString();
    });
    if (pipeDecoder && !decoderInput.prepare()) {
        report.message = QStringLiteral("无法创建解码器输入管道（Win32 %1）。").arg(decoderInput.errorCode());
        return result;
    }
    if (pipeDecoder) {
        decoder.start(ffmpeg, decodeArguments(request, deviceClockCapture));
        if (!decoder.waitForStarted(5000)) {
            report.message = decoder.errorString();
            return result;
        }
        decoderInput.closeParentReader();
    }
    // Raw BGRA and multiplexed A/V both need a synchronous FFmpeg stdin on Windows.
    if (request.capture && !encoderInput.prepare()) {
        report.message = QStringLiteral("无法创建编码器输入管道（Win32 %1）。").arg(encoderInput.errorCode());
        terminate(decoder);
        return result;
    }
    // Bound FFmpeg's output while the modem drains. This also leaves room to close a congested segment cleanly.
    const bool fastFile = !request.capture && !request.liveInput && !request.audio && media.videoFps > 60;
    // Adjustable video-only files use FFmpeg's input clock, but a stop or
    // rollover flushes already decoded pictures together. Keep those final
    // Matroska blocks on the same PTS clock as the rest of the transmission.
    const bool muxClock = paceMuxedFile(request)
        || (request.controls && !request.capture && !request.liveInput && !request.audio);
    if (autoBitrate || fastFile || muxClock) {
        if (!encoderOutput.enableBackpressure()) {
            report.message = QStringLiteral("无法创建编码器发送管道。");
            terminate(decoder);
            return result;
        }
        result.encoderBackpressure = encoderOutput.backpressured();
        if (fastFile && result.encoderBackpressure && media.link.backend == psk::Backend::cpu) {
            result.workers = std::max(request.workers, std::min(4, QThread::idealThreadCount()));
        }
    }
    encoder.start(ffmpeg, encodeArguments(request, width, deviceClockCapture, bilibili));
    if (!encoder.waitForStarted(5000)) {
        report.message = encoder.errorString();
        terminate(decoder);
        return result;
    }
    encoderOutput.closeParentWriter();
    if (request.capture) encoderInput.closeParentReader();
    if (avCapture) {
        const auto header = rawAvHeader(QSize(width, media.videoHeight), media.videoFps,
                                        request.captureAudioRate, request.captureAudioChannels, request.cameraNv12);
        if (!encoderInput.write(header.constData(), header.size())) {
            report.message = QStringLiteral("向编码器写入采集流头失败。");
            terminate(encoder);
            terminate(decoder);
            return result;
        }
        encoderInputBytes += header.size();
    }

    QThreadPool pool;
    pool.setMaxThreadCount(result.workers);
    std::deque<Pending> pending;
    std::deque<DeferredPayload> deferred;
    qint64 retryFromNs=0, retryAfterNs=0;
    quint64 firstRejected=0, rejectedRevision=0;
    qint64 lastNackNs=0, backoffNs=0, priorIdleNs=0;
    quint64 lastNackRevision=0;
    unsigned liveRetries=0;
    bool drainingRepair=false;
    const qint64 maxRepairNs=(request.liveInput ? liveRepairMs : 3000)*1000000LL;
    constexpr qsizetype repairLimit=8*1024*1024;
    const auto failRepair = [&](const QString& reason, qint64 now) {
        result.repairFailure=reason;
        if (retryFromNs) result.recoveryMaxMs=std::max(result.recoveryMaxMs,ms(now-retryFromNs));
        if (request.liveInput) {
            report.message=QStringLiteral("直播分组 %1 被拒收，补发 %2 次后仍有缺口（%3）。未保存残缺片段。")
                .arg(firstRejected).arg(liveRetries)
                .arg(reason=="deadline" ? QStringLiteral("超过 %1 ms").arg(liveRepairMs)
                    : reason=="queue" ? QStringLiteral("积压超过 8 MiB") : QStringLiteral("已达补发上限"));
            if (report.carrierHistory.last==psk::LockState::open)
                report.message+=QStringLiteral(" 当前为开环，请开启载波恢复或减小扰动。");
        } else report.message=QStringLiteral("摄像头链路未能在 3 秒或 8 MiB 的重传窗口内恢复，已停止写入不完整的音视频。");
    };
    std::deque<QByteArray> recoveryData;
    qsizetype recoveryBytes = 0;
    std::optional<PacketResult> delivered;
    QByteArray compressed;
    std::deque<BufferedRead> compressedReads;
    QByteArray rawPreview;
    RawAvReader avReader, nativeReader;
    RawAvReader muxReader;
    qint64 clockBaseNs = -1, clockThroughNs = 0, httpReadyNs = -1;
    const bool httpClock = muxClock && request.usesHttpLiveInput();
    bool muxStarted = false;
    const RawAvReader::Block nativeBlock = [&](AvTrack track, qint64 pts, QByteArrayView data) {
        return track != AvTrack::video || native->packet(pts, data);
    };
    const RawAvReader::VideoConfiguration nativeConfiguration = [&](QByteArrayView codec, QByteArrayView extra) {
        return native->configuration(codec, extra);
    };
    const auto decodeBytes = [&](const char* bytes, qsizetype length) {
        if (pipeDecoder && !decoderInput.write(bytes, length)) {
            report.message = QStringLiteral("向音视频解码器送入数据失败。");
            return false;
        }
        if (native && !nativeReader.read(QByteArray(bytes, length), nativeBlock, nativeConfiguration)) {
            report.message = QStringLiteral("读取全分辨率恢复视频失败。%1").arg(native->error());
            return false;
        }
        return true;
    };
    // The sink can pause during startup or a fade. Keep bursts compressed
    // until both decoders can advance together without evicting the next
    // frame from the 120-surface preview queue. Do not slow the radio clock.
    const auto previewFull = [&] {
        if (!native || !deviceClockCapture || !request.controls) return false;
        const auto consumed = request.controls->consumedVideo.load(std::memory_order_relaxed);
        return report.decodedFrames - consumed >= std::clamp(media.videoFps, 24, 100);
    };
    QCryptographicHash sendHash(QCryptographicHash::Sha256);
    QCryptographicHash recvHash(QCryptographicHash::Sha256);
    QCryptographicHash pcmHash(QCryptographicHash::Sha256);
    ProcessLog txLog;
    txLog.redactUrls = bilibiliInput;
    ProcessLog rxLog;
    if (deviceClockCapture) {
        txLog.videoTimestamps = &result.encoderVideoTimestamps;
        if (!native) rxLog.videoTimestamps = &result.decoderVideoTimestamps;
    }
    std::array<std::uint64_t, latencyBuckets> delays{};
    std::array<SenderSample, 40> senderHistory{};
    std::size_t senderSamples = 0;
    qint64 nextSenderSampleNs = 0;
    qint64 nextPreviewNs = 0, resourceSampleNs = 0, nextAirNs = 0, readyNs = 0;
    qint64 previewResourceNs = 0;
    std::array<std::uint64_t, 3> priorCpu{};
    qint64 lastActivityNs = timer.nsecsElapsed(), stopNs = 0;
    qint64 firstCaptureNs = 0, captureBaseMs = deviceClockCapture ? 0 : -1, nextAudioSample = 0;
    std::uint64_t delayCount = 0;
    bool eofQueued = false, decoderClosed = false, encoderFinished = false, captureClosed = false, captureSealed = false;
    bool drainingDevices = false;
    const psk::PacketObservation observation{media.instrument.get(), streamSignalSource(request), request.audio};
    auto activeRevision = std::numeric_limits<std::uint64_t>::max();
    const auto initialRevision = request.controls ? request.controls->link().revision : 0;
    VideoRateMeter rateMeter;
    qint64 pressureSince = 0, quietSince = 0;
    const auto mediaTime = [&](qint64 frames) { return frames * 1000000 / media.videoFps; };
    const auto stopEncoder = [&](qint64 now) {
        stopNs = now;
        if (request.controls && deviceClockCapture)
            drainingDevices = request.capture->beginDeviceDrain(request.captureAudioRate);
        else if (!request.capture) encoder.write("q\n", 2);
    };

    std::optional<std::uint64_t> fixedRevision;
    double fixedAirtime = 0;
    qint64 nextSymbolNs=0;
    quint64 tappedRevision=std::numeric_limits<quint64>::max();
    const auto addPacket = [&](const QByteArray& bytes, bool end, qint64 started, bool held=false, qint64 retryNs=0) {
        auto selected = request.controls ? request.controls->link() : LiveStreamControls::LinkRevision{media.link, 0};
        // A transmitter waiting to retry is silent, but the receiver keeps
        // moving. Charge only intentional backoff to channel time. Exclude
        // worker latency and account for an early wake on parameter changes.
        const auto idleNs = request.liveInput && retryNs
            ? std::max<qint64>(0,std::min(retryNs,retryAfterNs)-lastNackNs) : 0;
        if (selected.config.radio.model != psk::Fading::none ||
            (selected.config.carrier.mode!=psk::SyncMode::ideal && selected.config.carrier.driftHzPerS!=0)) {
            double airStart=result.airtimeSeconds + (result.retryIdleNs+idleNs)*1.e-9;
            if (!pending.empty()) {
                // Single-carrier and fixed OFDM pad even the last partial
                // payload to the same size. After the first measured frame
                // of a revision we can schedule one job per worker. A NACK
                // discards those jobs, so only actual RF attempts advance time.
                // Source type does not affect a padded physical frame's length.
                // Adaptive OFDM remains serial while its next allocation is unknown.
                if (fixedRevision!=selected.revision ||
                    pending.front().linkRevision!=selected.revision ||
                    pending.size()>=std::size_t(result.workers)) return false;
                for (std::size_t i=0;i<pending.size();++i) airStart+=fixedAirtime;
                result.scheduledAhead=std::max(result.scheduledAhead,unsigned(pending.size()));
            }
            selected.config.radio.startSeconds += airStart;
        }
        const auto index = static_cast<std::uint32_t>(result.submittedPackets++);
        if (!held) {
            sendHash.addData(bytes);
            report.sourceBytes += bytes.size();
        }
        if (retryNs) {
            backoffNs=idleNs;
            result.retryIdleNs+=idleNs;
            ++result.retryAttempts;
            if (request.liveInput) ++liveRetries;
        }
        const auto sentUs = media.experiment ? media.experiment->elapsedUs() : -1;
        const auto tapTime=timer.nsecsElapsed();
        const bool showSymbols=request.symbols && (selected.revision!=tappedRevision || tapTime>=nextSymbolNs || end || retryNs);
        if (showSymbols) {
            nextSymbolNs=tapTime+90000000;
            tappedRevision=selected.revision;
        }
        pending.push_back({QtConcurrent::run(&pool, [link = selected.config, bytes, index, end, observation, record = media.experiment, showSymbols] {
            PacketResult packet;
            try {
                const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.constData());
                auto taps = observation;
                // A worker can finish before the previous RF attempt is
                // accepted. Only publish measurements in actual air order.
                if (taps.monitor) {
                    packet.capture=taps.monitor->begin(taps.source);
                    if (packet.capture) taps.replay=&packet.capture->snapshot;
                    taps.monitor=nullptr;
                }
                if (record) packet.iq = record->taps();
                taps.iq = packet.iq.get();
                if (showSymbols) {
                    packet.trace=std::make_shared<psk::SymbolTrace>();
                    taps.trace=packet.trace.get();
                }
                packet.frame = psk::transmit(link, {data, data + bytes.size()}, index, end, taps);
            } catch (const std::exception& error) {
                packet.error = QString::fromUtf8(error.what());
            }
            return packet;
        }), started, end, selected.config, selected.revision, index, bytes, sentUs,retryNs});
        return true;
    };

    const auto submitBytes = [&](qsizetype size, bool end, qint64 now) {
        if (!addPacket(compressed.first(size), end, compressedReads.empty() ? now : compressedReads.front().enteredNs))
            return false;
        compressed.remove(0, size);
        while (size > 0) {
            auto& batch = compressedReads.front();
            const auto consumed = std::min(size, batch.bytes);
            batch.bytes -= consumed;
            size -= consumed;
            if (batch.bytes == 0) compressedReads.pop_front();
        }
        return true;
    };

    const ModemWait modemWait;
    while (report.message.isEmpty()) {
        // Wait functions service both QProcess pipes in this worker, while modem batches run on the pool.
        QCoreApplication::processEvents();
        if (encoder.state() != QProcess::NotRunning) encoder.waitForReadyRead(0);
        if (decoder.state() != QProcess::NotRunning) decoder.waitForReadyRead(0);
        txLog.read(encoder);
        rxLog.read(decoder);
        const qint64 now = timer.nsecsElapsed();
        bool advanced = false;
        if (traceCodec && now >= nextIoSampleNs) {
            const QJsonObject sample{
                {"wall_ms", ms(now)}, {"video_to_encoder", static_cast<qint64>(result.capturedFrames)},
                {"encoder_input_written_bytes", encoderInput.writtenBytes()}, {"encoder_input_pending_bytes", encoderInput.bytesToWrite()},
                {"transmitted_bytes", report.sourceBytes}, {"decoder_input_written_bytes", decoderInput.writtenBytes()},
                {"decoder_input_pending_bytes", decoderInput.bytesToWrite()}, {"decoder_output_bytes", decoderOutputBytes},
                {"decoded_video", report.decodedFrames}, {"decoded_pcm_frames", result.audio.decodedSamples}
            };
            if (now < 6000000000LL) startupIo.append(sample);
            else {
                if (recentIo.size() == 20) recentIo.removeFirst();
                recentIo.append(sample);
            }
            nextIoSampleNs = now + 100000000;
        }

        const auto inputTime = deviceClockCapture && result.capture.mappedVideoPts.count > 0
            ? result.capture.mappedVideoPts.lastUs + mediaTime(1)
            : mediaTime(request.capture ? static_cast<qint64>(result.capturedFrames) : txLog.frames);
        const auto endUs = request.controls ? request.controls->endUs.load() : 0;
        const bool timeToStop = endUs > 0 && request.mediaStartUs + inputTime >= endUs;
        const bool requestedStop = shouldStop && shouldStop();
        if (stopNs == 0 && (requestedStop || timeToStop)) {
            result.stopped = requestedStop;
            result.durationReached = timeToStop;
            stopEncoder(now);
        }
        if (request.capture && !captureClosed) {
            result.capture = request.capture->stats();
            if (!result.capture.error.isEmpty()) {
                report.message = QStringLiteral("摄像头采集失败\n%1").arg(result.capture.error);
                break;
            }
            // Hardware A/V owns its capture clock. Seal it at the source after draining the device periods.
            const bool durationReached = captureLimit > 0 && (!request.audio ? result.capturedFrames >= captureLimit
                : !deviceClockCapture && firstCaptureNs > 0 && now - firstCaptureNs >= captureDurationNs);
            if (!captureSealed && ((stopNs != 0 && !drainingDevices) || durationReached || request.capture->sealed())) {
                if (request.audio) request.capture->seal();
                else request.capture->close(); // Stop at the requested frame count, preserving pending pipe writes.
                captureSealed = true;
            }
            if (!captureClosed && encoder.state() != QProcess::NotRunning && encoderInput.bytesToWrite() < captureBytes) {
                auto sample = request.capture->take(request.audio);
                auto& frame = sample.image;
                // Signal EOF only after both capture queues and all issued pipe writes have drained.
                if (captureSealed && !sample.hasVideo() && sample.pcm.isEmpty() && encoderInput.bytesToWrite() == 0) {
                    encoderInput.close();
                    captureClosed = true;
                }
                if (request.audio && captureBaseMs < 0 && (sample.hasVideo() || !sample.pcm.isEmpty())) captureBaseMs = sample.ptsMs;
                if (!sample.pcm.isEmpty()) {
                    const auto pts = std::max<qint64>(0, sample.ptsMs - captureBaseMs);
                    if (media.experiment) media.experiment->pcm(pts, sample.pcm, true);
                    const auto bytes = encoderInput.writeBlock(AvTrack::audio, pts, sample.pcm);
                    if (bytes < 0) {
                        report.message = QStringLiteral("向编码器写入麦克风音频失败。");
                        break;
                    }
                    encoderInputBytes += bytes;
                    result.audio.captureEncoderSamples += sample.audioFrames;
                    advanced = true;
                }
                if (!frame.isNull()) {
                    frame = frame.scaled(width, media.videoHeight, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                 .convertToFormat(QImage::Format_ARGB32);
                    if (frame.size() != QSize(width, media.videoHeight)) {
                        QImage padded(width, media.videoHeight, QImage::Format_ARGB32);
                        padded.fill(Qt::black);
                        QPainter painter(&padded);
                        painter.drawImage((width - frame.width()) / 2, (media.videoHeight - frame.height()) / 2, frame);
                        painter.end();
                        frame = std::move(padded);
                    }
                }
                if (sample.hasVideo()) {
                    if (request.cameraNv12 ? sample.nv12.size() != captureBytes : frame.sizeInBytes() != captureBytes) {
                        report.message = QStringLiteral("摄像头帧与编码器输入格式不符。");
                        break;
                    }
                    const QByteArrayView pixels = request.cameraNv12 ? QByteArrayView(sample.nv12)
                        : QByteArrayView(reinterpret_cast<const char*>(frame.constBits()), captureBytes);
                    if (media.experiment) {
                        const auto pts = request.audio ? std::max<qint64>(0,sample.ptsMs-captureBaseMs)
                            : mediaTime(static_cast<qint64>(result.capturedFrames))/1000;
                        media.experiment->camera(pts,pixels,QSize(width,media.videoHeight),request.cameraNv12);
                    }
                    const auto bytes = request.audio
                        ? encoderInput.writeBlock(AvTrack::video, std::max<qint64>(0, sample.ptsMs - captureBaseMs), pixels)
                        : (encoderInput.write(pixels.data(), pixels.size()) ? pixels.size() : -1);
                    if (bytes < 0) {
                        report.message = QStringLiteral("向编码器写入摄像头帧失败。");
                        break;
                    }
                    encoderInputBytes += bytes;
                    if (firstCaptureNs == 0) firstCaptureNs = now;
                    ++result.capturedFrames;
                    advanced = true;
                }
            }
        }
        if (request.capture && request.audio && !captureClosed && now > 8000000000LL
            && (result.capturedFrames == 0 || result.capture.audioSamples == 0)) {
            request.capture->fail(QStringLiteral("摄像头或麦克风启动后 8 秒内未提供数据。"));
            report.message = request.capture->stats().error;
            break;
        }
        const auto encoderWrittenBefore = encoderInput.writtenBytes();
        if (encoderInput.bytesToWrite() > 0 && !encoderInput.pump()) {
            txLog.read(encoder);
            report.message = QStringLiteral("编码器输入管道写入失败（Win32 %1）\n%2").arg(encoderInput.errorCode()).arg(txLog.message());
            break;
        }
        if (encoderInput.writtenBytes() > encoderWrittenBefore) advanced = true;

        auto available = encoderOutput.available();
        if (available < 0) {
            report.message = QStringLiteral("读取编码器发送管道失败。");
            break;
        }
        const auto queuedCompressedBytes = available + compressed.size();
        result.compressedQueueBytes = queuedCompressedBytes;
        if (drainingRepair && !retryFromNs && deferred.empty() && queuedCompressedBytes<fileReadLimit) {
            drainingRepair=false;
            pressureSince=quietSince=0;
            rateMeter={};
        }
        if (drainingRepair && (queuedCompressedBytes>repairLimit || (retryFromNs && now-retryFromNs>maxRepairNs))) {
            failRepair(queuedCompressedBytes>repairLimit ? "queue" : "deadline",now);
            break;
        }
        if (autoBitrate && !drainingRepair && stopNs == 0 && encoder.state() != QProcess::NotRunning && !captureClosed) {
            const auto buffered = queuedCompressedBytes + static_cast<qint64>(pending.size()) * packetSize;
            if (buffered >= fileReadLimit) {
                if (!pressureSince) pressureSince = now;
            } else {
                pressureSince = 0;
            }
            if (buffered < packetSlots * packetSize) {
                if (!quietSince) quietSince = now;
            } else {
                quietSince = 0;
            }
            const bool congested = buffered >= compressedLimit / 2 || (pressureSince && now - pressureSince >= 350000000);
            const bool currentRevision = rateMeter.revision == activeRevision;
            const double airKbps = currentRevision ? (congested ? rateMeter.pressureEstimate() : rateMeter.airKbps) : 0;
            const int currentKbps = request.bitrateKbps;
            int proposed = airKbps > 0 ? videoBitrateBudget(airKbps, request.audio) : currentKbps;
            QString reason = QStringLiteral("airtime_budget");
            if (congested) {
                // The local modem or receiver can drain more slowly than the simulated radio.
                if (currentRevision && rateMeter.sampleSince >= pressureSince)
                    proposed = std::min(proposed, videoBitrateBudget(rateMeter.drainKbps, request.audio));
                const int pressurePercent = airKbps > 0 ? 75 : 65;
                const int pressureTarget = (currentKbps * pressurePercent / 100 / 100) * 100;
                proposed = std::min(proposed, std::max(minimumVideoKbps, pressureTarget));
                reason = QStringLiteral("queue_pressure");
            }
            proposed = std::min(proposed, request.autoBitrateLimitKbps);
            // Ignore small fluctuations while the queue is draining promptly.
            const bool shouldDecrease = proposed < currentKbps
                && (congested || currentKbps - proposed >= std::max(100, currentKbps / 12));
            // A higher target needs sustained spare capacity on a newly selected link. This avoids repeated upsizing on the same link.
            const bool canIncrease = airKbps > 0 && rateMeter.revision > initialRevision && quietSince
                && now - std::max(quietSince, rateMeter.revisionSince) >= 3000000000LL
                && proposed - currentKbps >= std::max(300, currentKbps / 5);
            if (shouldDecrease || canIncrease) {
                result.bitrateChange = {proposed, airKbps, currentRevision ? rateMeter.drainKbps : 0.0,
                    buffered, canIncrease ? QStringLiteral("link_headroom") : reason};
                stopEncoder(now);
            }
        }
        result.compressedQueuePeakBytes = std::max(result.compressedQueuePeakBytes,
                                                   static_cast<std::uint64_t>(queuedCompressedBytes));
        if (now >= nextSenderSampleNs || queuedCompressedBytes > compressedLimit) {
            senderHistory[senderSamples++ % senderHistory.size()] = {
                now, queuedCompressedBytes, static_cast<qint64>(pending.size()),
                static_cast<qint64>(result.submittedPackets), static_cast<qint64>(report.frames), decoderInput.bytesToWrite(),
                nextAirNs, !pending.empty() && pending.front().future.isFinished()
            };
            nextSenderSampleNs = now + 100000000;
        }
        if (queuedCompressedBytes > compressedLimit && !autoBitrate && !drainingRepair) {
            for (auto i = senderSamples - std::min(senderSamples, senderHistory.size()); i < senderSamples; ++i) {
                const auto& sample = senderHistory[i % senderHistory.size()];
                result.compressedQueueOverflowHistory.append(QJsonObject{
                    {"wall_ms", ms(sample.elapsedNs)}, {"queued_bytes", sample.queuedBytes},
                    {"pending_frames", sample.pendingFrames}, {"submitted_frames", sample.submittedFrames},
                    {"delivered_frames", sample.deliveredFrames}, {"decoder_queued_bytes", sample.decoderQueuedBytes},
                    {"next_air_ms", ms(sample.nextAirNs)}, {"first_pending_ready", sample.firstPendingReady}
                });
            }
            report.message = QStringLiteral("发送压缩缓冲达到 512 KiB，链路处理速度低于输入速率。");
            if (result.airtimeSeconds > 0) {
                const double airKbps = report.recoveredBytes * 8.0 / (1000.0 * result.airtimeSeconds);
                report.message += QStringLiteral(" 编码目标 %1 kbit/s，已送达分组的空口净速率 %2 kbit/s，复基带 %3 MS/s。")
                    .arg(request.bitrateKbps).arg(airKbps, 0, 'f', 0)
                    .arg((request.controls ? request.controls->link().config.sampleRate : media.link.sampleRate) / 1e6);
            }
            break;
        }
        auto readSize = result.encoderBackpressure
            ? std::min<qint64>(available, std::max<qsizetype>(0, fileReadLimit - compressed.size())) : available;
        if (muxClock) {
            // Absorb HTTP jitter upstream of the modem and the 120-surface
            // decoder queue. The bounded encoder pipe applies backpressure
            // while the socket fills. Include this wait in first-picture time.
            if (httpClock && available > 0 && httpReadyNs < 0) {
                result.firstCompressedMs = ms(now);
                httpReadyNs = now + 1000000000LL;
            }
            readSize = now < std::max(clockThroughNs,httpReadyNs) ? 0 : std::min<qint64>(readSize,4096);
        }
        if (readSize > 0) {
            if (result.firstCompressedMs == 0) result.firstCompressedMs = ms(now);
            const auto data = encoderOutput.read(readSize);
            if (data.size() != readSize) {
                report.message = QStringLiteral("读取编码器发送管道失败。");
                break;
            }
            if (muxClock && !muxReader.read(data,[&](AvTrack track,qint64 pts,QByteArrayView) {
                    if (track!=AvTrack::video) return true;
                    if (!muxStarted) {
                        clockBaseNs=now-pts*1000000;
                        muxStarted=true;
                    }
                    // A late HTTP segment must not be emitted as a multi-second
                    // burst into the receiver after an actual network stall.
                    if (httpClock && now-clockThroughNs>200000000 && clockThroughNs>0)
                        clockBaseNs=std::max<qint64>(clockBaseNs,now-pts*1000000-100000000);
                    clockThroughNs=clockBaseNs+pts*1000000;
                    return true;
                })) {
                report.message = QStringLiteral("无法读取发送端视频时间戳。");
                break;
            }
            compressed += data;
            compressedReads.push_back({data.size(), now});
            available -= data.size();
            advanced = true;
        }
        if (!encoderFinished && encoder.state() == QProcess::NotRunning) {
            txLog.read(encoder);
            encoderFinished = true;
            result.encoderOk = exitedSuccessfully(encoder);
            report.encodeMs = ms(now);
            if (request.capture && result.encoderOk && !captureClosed) {
                result.encoderOk = false;
                report.message = QStringLiteral("采集结束前编码器提前退出。\n%1").arg(txLog.message());
                break;
            }
        }
        if (encoderFinished && !result.encoderOk) {
            const auto diagnostic = txLog.message();
            if (request.liveInput && diagnostic.contains(QStringLiteral("403 Forbidden"), Qt::CaseInsensitive))
                report.message = QStringLiteral("直播源拒绝访问（HTTP 403），请检查直播间状态和访问权限。");
            else if (request.liveInput && diagnostic.contains(QStringLiteral("Error opening input"), Qt::CaseInsensitive))
                report.message = QStringLiteral("无法打开直播源。\n%1").arg(diagnostic);
            else
                report.message = QStringLiteral("NVENC 编码失败\n%1").arg(diagnostic);
            break;
        }
        // Preserve the precise failed payload and all later, speculative
        // bytes. A fresh on-air sequence gives each attempt its own noise.
        // After a NACK, only the missing payload may be sent until verified.
        while (!deferred.empty() && static_cast<qsizetype>(pending.size()) < packetSlots) {
            if (retryFromNs && !pending.empty()) break;
            if (retryFromNs && now<retryAfterNs && !(request.liveInput && request.controls
                && request.controls->link().revision!=lastNackRevision)) break;
            const auto& item=deferred.front();
            if (!addPacket(item.bytes,item.last,item.startedNs,true,retryFromNs?now:0)) break;
            deferred.pop_front();
        }
        while (!retryFromNs && deferred.empty() && static_cast<qsizetype>(pending.size()) < packetSlots && compressed.size() >= packetSize) {
            if (!submitBytes(packetSize, false, now)) break;
        }
        const bool inputDrained = encoderFinished && available == 0;
        if (!retryFromNs && deferred.empty() && compressed.size() < packetSize && static_cast<qsizetype>(pending.size()) < packetSlots && !eofQueued
            && (inputDrained || (!compressedReads.empty()
                && now - compressedReads.front().enteredNs > (request.audio ? 5000000 : 15000000)))) {
            if (submitBytes(compressed.size(), inputDrained, now)) eofQueued = inputDrained;
        }
        result.inFlightBytesPeak = std::max(result.inFlightBytesPeak,
            static_cast<std::uint64_t>(available + compressed.size() + (pending.size()+deferred.size()) * packetSize));

        while (!pending.empty()) {
            auto& waiting = pending.front();
            if (waiting.retryNs && request.liveInput && timer.nsecsElapsed()-retryFromNs>maxRepairNs) {
                failRepair("deadline",timer.nsecsElapsed());
                break;
            }
            if (!delivered) {
                if (!waiting.future.isFinished()) break;
                delivered = waiting.future.takeResult();
                if (!delivered->error.isEmpty()) {
                    report.message = delivered->error;
                    break;
                }
                const auto onAir = static_cast<qint64>(delivered->frame.samples * 1e9 / waiting.link.sampleRate);
                readyNs = std::max(nextAirNs, std::max(waiting.retryNs,waiting.startedNs)) + onAir;
                nextAirNs = readyNs;
            }
            if (now < readyNs || decoderInput.bytesToWrite() >= decoderLimit) break;
            const auto& frame = delivered->frame;
            if (request.controls && waiting.linkRevision != activeRevision) {
                activeRevision = waiting.linkRevision;
                const auto& link = waiting.link;
                result.linkChanges.append(QJsonObject{{"first_packet",qint64(waiting.sequence)},
                    {"revision",qint64(activeRevision)},{"lost",qint64(report.carrierHistory.losses)},
                    {"backoff_ms",ms(result.retryIdleNs)},{"air_ms",result.airtimeSeconds*1000},
                    {"relocked",qint64(report.carrierHistory.relocks)},{"rejected",qint64(report.dropped)},
                    {"decoded_frames",report.decodedFrames},{"decoded_pcm",result.audio.decodedSamples},
                    {"wall_ms",ms(now)},{"link",int(link.mode)},{"sample_rate_hz",link.sampleRate},
                    {"snr_db",link.sampleSnrDb},{"echo_gain",link.echoGain},{"fec",link.fec},
                    {"channel",m8::configJson(link)},
                    {"radio",m8::radioJson(link.radio)},{"carrier",carrierJson(link.carrier)}});
            }
            report.frames++;
            report.bits += frame.wireBits;
            report.errors += frame.bitErrors;
            report.corrections += frame.correctedWords;
            report.samples += frame.samples;
            const double airtime = frame.samples / waiting.link.sampleRate;
            if (request.symbols)
                request.symbols->deliver(waiting.link,waiting.linkRevision,waiting.sequence,waiting.last,
                    waiting.payload,frame,result.airtimeSeconds+result.retryIdleNs*1.e-9,delivered->trace);
            result.airtimeSeconds += airtime;
            if (waiting.link.mode==psk::PhysicalLink::adaptiveOfdm) fixedRevision.reset();
            else {
                fixedRevision=waiting.linkRevision;
                fixedAirtime=airtime;
            }
            result.peakMobileMarginDb=std::max(result.peakMobileMarginDb,frame.mobileMarginDb);
            report.linkMs += frame.milliseconds;
            report.gpuBytes = std::max(report.gpuBytes, frame.gpuBytes);
            for (std::size_t i = 0; i < frame.tones.size(); ++i) report.tones[i] += frame.tones[i];
            const double latency = ms(now - waiting.startedNs);
            result.packetDelayMaxMs = std::max(result.packetDelayMaxMs, latency);
            const auto bucket = static_cast<std::size_t>(std::clamp(std::ceil(latency), 0.0, static_cast<double>(delays.size() - 1)));
            ++delays[bucket];
            ++delayCount;
            const bool valid = frame.valid && frame.finalFrame == waiting.last;
            report.carrierHistory.append(waiting.sequence,frame.carrier,valid);
            if(media.instrument) media.instrument->recordCarrier(observation.source,waiting.sequence,frame.carrier,valid);
            if(delivered->capture) observation.monitor->publish(std::move(delivered->capture));
            if (media.experiment) media.experiment->packet(waiting.link,waiting.linkRevision,waiting.sequence,
                waiting.last,waiting.payload,frame,delivered->iq,latency,queuedCompressedBytes,waiting.sentUs,
                waiting.retryNs ? qint64(firstRejected) : -1,waiting.retryNs ? backoffNs : 0);
            if (autoBitrate) rateMeter.observe(waiting.linkRevision, now, valid ? frame.payload.size() : 0,
                airtime, waiting.payload.size() == packetSize);
            if (valid) {
                if (waiting.retryNs) {
                    const auto elapsed=ms(now-retryFromNs);
                    ++result.repairedPackets;
                    result.repairedRejections+=waiting.sequence-firstRejected;
                    result.recoveryMaxMs=std::max(result.recoveryMaxMs,elapsed);
                    const QJsonObject event{{"first_rejected",qint64(firstRejected)},
                        {"accepted",qint64(waiting.sequence)},{"start_ms",ms(retryFromNs)},{"end_ms",ms(now)},
                        {"retries",qint64(waiting.sequence-firstRejected)},
                        {"backoff_ms",ms(result.retryIdleNs-priorIdleNs)},
                        {"bytes",waiting.payload.size()},{"decoded_frames",report.decodedFrames},
                        {"decoded_pcm",result.audio.decodedSamples},{"rejected_revision",qint64(rejectedRevision)},
                        {"accepted_revision",qint64(waiting.linkRevision)}};
                    if (result.recoveryEvents.size()>=96) result.recoveryEvents.removeFirst();
                    result.recoveryEvents.append(event);
                    // Preserve the actual ACK across a live radio change even
                    // when many unrelated retries later rotate out the tail.
                    if (rejectedRevision != waiting.linkRevision) {
                        if (result.recoveryTransitions.size() >= 32) result.recoveryTransitions.removeFirst();
                        result.recoveryTransitions.append(event);
                    }
                    retryFromNs=retryAfterNs=0;
                }
                const auto length = static_cast<qsizetype>(frame.payload.size());
                if (length) {
                    const auto* bytes = reinterpret_cast<const char*>(frame.payload.data());
                    if (!request.metricsOnly && output.write(bytes, length) != length) {
                        report.message = QStringLiteral("写入恢复视频失败。");
                        break;
                    }
                    if (!recoveryData.empty() || previewFull()) {
                        if (recoveryBytes + length > repairLimit) {
                            report.message = QStringLiteral("接收端恢复队列超过 8 MiB，播放速度持续低于输入速度。");
                            break;
                        }
                        recoveryData.emplace_back(bytes, length);
                        recoveryBytes += length;
                        result.recoveryQueuePeakBytes = std::max(result.recoveryQueuePeakBytes, recoveryBytes);
                    } else if (!decodeBytes(bytes, length)) break;
                    recvHash.addData(QByteArrayView(bytes, length));
                    report.recoveredBytes += length;
                }
            } else {
                ++report.dropped;
                if (request.replay) request.replay->observe(result);
                diagnostics::packetRejected(media, &request, waiting.link, waiting.linkRevision, waiting.sequence,
                                            waiting.last, waiting.payload, frame, report.dropped);
                // A live URL is another continuous byte stream. Never feed
                // the decoder the suffix of a damaged Matroska element.
                if (request.liveInput || (request.capture && (retryFromNs || waiting.link.carrier.mode!=psk::SyncMode::ideal))) {
                    if (!retryFromNs) {
                        firstRejected=waiting.sequence;
                        rejectedRevision=waiting.linkRevision;
                        retryFromNs=now;
                        priorIdleNs=result.retryIdleNs;
                        liveRetries=0;
                    } else if (request.liveInput && liveRetries>=liveRetryLimit) {
                        failRepair("retry_limit",now);
                        break;
                    }
                    lastNackNs=now;
                    lastNackRevision=waiting.linkRevision;
                    retryAfterNs=now+(request.liveInput ? (liveRetries ? 20000000LL : 2000000LL) : 10000000LL);
                    // Widen the spacing for correlated errors while keeping
                    // the last attempt inside the original 250 ms deadline.
                    if (request.liveInput && liveRetries+1==liveRetryLimit)
                        retryAfterNs=retryFromNs+maxRepairNs*4/5;
                    drainingRepair=true;
                    // The front attempt used airtime. Later worker results
                    // have not been transmitted and must use the new revision.
                    for (auto it=pending.rbegin();it!=pending.rend();++it)
                        deferred.push_front({it->payload,it->last,it->startedNs});
                    pending.clear();
                    result.submittedPackets=report.frames;
                    delivered.reset();
                    advanced=true;
                    break;
                }
            }
            delivered.reset();
            pending.pop_front();
            advanced = true;
        }

        while (!recoveryData.empty() && !previewFull() && decoderInput.bytesToWrite() < decoderLimit) {
            const auto& data = recoveryData.front();
            if (!decodeBytes(data.constData(), data.size())) break;
            recoveryBytes -= data.size();
            recoveryData.pop_front();
            advanced = true;
        }
        if (!report.message.isEmpty()) break;
        result.decoderBytesPeak = std::max(result.decoderBytesPeak, static_cast<std::uint64_t>(decoderInput.bytesToWrite()));
        const auto writtenBefore = decoderInput.writtenBytes();
        if (!decoderInput.pump()) {
            rxLog.read(decoder);
            report.message = QStringLiteral("解码器输入管道写入失败（Win32 %1）\n%2").arg(decoderInput.errorCode()).arg(rxLog.message());
            break;
        }
        if (decoderInput.writtenBytes() > writtenBefore) advanced = true;
        if (eofQueued && pending.empty() && deferred.empty() && recoveryData.empty() && !decoderClosed && decoderInput.bytesToWrite() == 0) {
            decoderClosed = true;
            if (pipeDecoder) decoderInput.close();
            if (native && (!nativeReader.complete() || !native->finish())) {
                report.message = QStringLiteral("全分辨率恢复视频在结束时校验失败。%1").arg(native->error());
                break;
            }
        }
        if (decoder.bytesAvailable() > 0) {
            if (decoder.bytesAvailable() + rawPreview.size() + avReader.buffered() > rawPreviewLimit) {
                report.message = QStringLiteral("解码预览缓冲达到上限。接收数据处理速度低于解码速度。");
                break;
            }
            if (request.audio) {
                auto bytes = decoder.readAllStandardOutput();
                decoderOutputBytes += bytes.size();
                if (!avReader.read(std::move(bytes), [&](AvTrack track, qint64 pts, QByteArrayView payload) {
                    if (!native && track == AvTrack::video) {
                        if (payload.size() != previewBytes) return false;
                        recordVideoPts(pts);
                        recordPictures(1, now);
                        const auto* pixels = reinterpret_cast<const uchar*>(payload.data());
                        if (preview) preview({QImage(pixels, previewWidth, previewHeight, previewWidth * 4,
                                                       QImage::Format_ARGB32).copy(), {}, pts, report.decodedFrames - 1}, result);
                    } else {
                        if (payload.size() % playbackFrameBytes) return false;
                        auto& audio = result.audio;
                        const qint64 startSample = pts * playbackSampleRate / 1000;
                        if (!audio.decodedBlocks++) {
                            firstDecodedPcmNs = now;
                            audio.firstPtsMs = pts;
                            nextAudioSample = startSample;
                        }
                        const auto displacement = startSample - nextAudioSample;
                        if (std::abs(displacement) > playbackSampleRate / 1000) {
                            audio.decodedGapSamples += std::max<qint64>(0, displacement);
                            audio.decodedOverlapSamples += std::max<qint64>(0, -displacement);
                            nextAudioSample = startSample;
                        }
                        audio.lastPtsMs = pts;
                        const auto samples = payload.size() / playbackFrameBytes;
                        audio.decodedSamples += samples;
                        nextAudioSample += samples;
                        pcmHash.addData(payload);
                        if (media.experiment) media.experiment->pcm(pts,payload);
                        if (preview) preview({{}, payload.toByteArray(), pts}, result);
                    }
                    return true;
                })) {
                    report.message = QStringLiteral("接收解复用后的 PCM 或 BGRA 数据无效。");
                    break;
                }
            } else {
                rawPreview += decoder.readAllStandardOutput();
                const auto complete = rawPreview.size() / previewBytes;
                if (complete > 0) {
                    recordPictures(complete, now);
                    if (preview) {
                        for (qsizetype i = 0; i < complete; ++i) {
                            const auto* pixels = reinterpret_cast<const uchar*>(rawPreview.constData() + i * previewBytes);
                            preview({QImage(pixels, previewWidth, previewHeight, previewWidth * 4,
                                            QImage::Format_ARGB32).copy(), {}, 0, report.decodedFrames - complete + i}, result);
                        }
                    }
                    rawPreview.remove(0, complete * previewBytes);
                }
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
            if ((native || request.resourceTracking) && ((request.resourceTracking && !previewResourceNs)
                || now - previewResourceNs >= 1000000000)) {
                const std::array cpu{psk::processCpuMicroseconds(),
                    encoder.processId() ? psk::processCpuMicroseconds(encoder.processId()) : std::uint64_t{0},
                    decoder.processId() ? psk::processCpuMicroseconds(decoder.processId()) : std::uint64_t{0}};
                if (previewResourceNs > 0 || request.resourceTracking) {
                    auto sample = gpuMemory.utilization();
                    sample.insert(QStringLiteral("wall_ms"), ms(now));
                    sample.insert(QStringLiteral("host_working_set_bytes"), static_cast<qint64>(ram));
                    sample.insert(QStringLiteral("device_vram_bytes"), static_cast<qint64>(gpuMemory.used()));
                    constexpr const char* cpuKeys[]{"app_cpu_one_core_percent", "encoder_cpu_one_core_percent", "audio_decode_cpu_one_core_percent"};
                    for (size_t i = 0; i < cpu.size(); ++i) {
                        if (previewResourceNs && cpu[i] && priorCpu[i] && cpu[i] >= priorCpu[i])
                            sample.insert(QString::fromLatin1(cpuKeys[i]), (cpu[i] - priorCpu[i]) * 100000.0 / (now - previewResourceNs));
                    }
                    if (request.resourceTracking) result.latestLoad = sample;
                    if (native && previewResourceNs) result.previewResources.append(sample);
                }
                priorCpu = cpu;
                previewResourceNs = now;
            }
        }
        report.encodedFrames = txLog.frames;
        result.mediaDurationUs = deviceClockCapture && result.decodedVideoPts.count > 0
            ? result.decodedVideoPts.lastUs + mediaTime(1) : mediaTime(report.encodedFrames);
        if (preview && now >= nextPreviewNs) {
            nextPreviewNs = now + 33000000;
            result.wallMs = ms(now);
            if (media.experiment) media.experiment->metrics(result);
            if (request.replay) request.replay->observe(result);
            preview({}, result);
        }

        if (advanced) lastActivityNs = now;
        if ((!pipeDecoder && decoderClosed) || (pipeDecoder && decoder.state() == QProcess::NotRunning)) {
            rxLog.read(decoder);
            result.decoderOk = decoderClosed && (!pipeDecoder || exitedSuccessfully(decoder)) && report.decodedFrames > 0 && rawPreview.isEmpty()
                && (!request.audio || (avReader.complete() && result.audio.decodedBlocks > 0));
            if (!result.decoderOk) {
                report.message = (decoderClosed ? QStringLiteral("接收流解码中断\n%1")
                    : QStringLiteral("解码器在接收流结束前退出\n%1")).arg(rxLog.message());
            }
            break;
        }
        // The hardware codec can populate its cache before a file session supplies any bytes.
        const bool fileStarting = !request.capture && !request.liveInput && result.firstCompressedMs == 0;
        const qint64 idleLimitNs = fileStarting ? 20000000000LL : 8000000000LL;
        if (now - lastActivityNs > idleLimitNs || (stopNs != 0 && now - stopNs > 8000000000LL)) {
            if (request.capture && result.capturedFrames == 0) {
                report.message = QStringLiteral("摄像头启动后 8 秒内未提供可编码的画面。");
                request.capture->fail(report.message);
            } else {
                report.message = fileStarting ? QStringLiteral("文件编码器等待首批压缩数据超时。")
                                              : QStringLiteral("连续链路等待数据超时。");
            }
            break;
        }
        if (!advanced) modemWait.pause(!pending.empty());
    }

    result.wallMs = ms(timer.nsecsElapsed());
    if (native) {
        result.previewDecoder = native->report();
        if (!request.previewDecodeTrace.isEmpty()) result.previewDecoder.insert(QStringLiteral("trace_written"),
            native->writeTrace(request.previewDecodeTrace));
    }
    else if (report.decodedFrames) result.previewDecoder = {{"decoder", "FFmpeg / NVIDIA NVDEC"},
        {"preview_width", previewWidth}, {"preview_height", previewHeight}, {"preview_format", "BGRA"},
        {"scale", "NVDEC mapped-output resize"},
        {"host_transfer", "480x270 NV12 hwdownload, CPU BGRA conversion and QImage copy"}};
    if (result.audio.decodedBlocks > 0) result.audio.decodedSha256 = pcmHash.result().toHex();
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
        && (!request.audio || (result.capture.audioSamples > 0 && result.capture.audioDiscardedAtClose == 0
            && result.audio.captureEncoderSamples == static_cast<qint64>(result.capture.audioSamples)))
        && ((request.audio && !deviceClockCapture) || result.capturedFrames == static_cast<std::uint64_t>(report.encodedFrames))
        && (!deviceClockCapture || (result.capture.discardedAtClose == 0 && result.capture.rateLimited == 0
            && result.capture.received == result.capturedFrames)));
    const auto checkRealtime = [&](bool passed, const char* key) {
        if (!passed) result.realtimeFailures.append(QString::fromLatin1(key));
    };
    checkRealtime(result.compressedQueueOverflowHistory.isEmpty(), "send_queue_overflow");
    checkRealtime(result.encoderOk && result.decoderOk, "codec");
    // Keep raw RF failures in packet_errors. URL playback can still meet
    // its deadline if every rejected byte range was recovered in order.
    checkRealtime(report.dropped == 0 || (request.liveInput && result.repairFailure.isEmpty()
        && report.dropped == result.repairedRejections && report.sourceBytes == report.recoveredBytes
        && result.recoveryMaxMs<=liveRepairMs && sendHash.result()==recvHash.result()), "crc");
    checkRealtime(report.encodedFrames == report.decodedFrames && report.decodedFrames >= 2 * media.videoFps, "frame_count");
    checkRealtime(result.decodedFps() >= media.videoFps * 0.97 && result.decodedFps() <= media.videoFps * realtimeFpsUpperRatio,
                  "decode_delivery_fps");
    checkRealtime(result.packetDelay95Ms <= 250, "packet_p95_ms");
    checkRealtime(result.firstFrameMs - result.firstCompressedMs <= 2000, "link_to_first_picture_ms");
    checkRealtime(captureKeptUp, "capture");
    // A remote EOF can leave a perfectly valid prefix. Its payload digest
    // does not establish that the source ran for the requested duration.
    const double wantedSeconds = request.controls
        ? (request.controls->endUs.load()-request.mediaStartUs)/1e6 : media.videoSeconds;
    const double videoSeconds = report.decodedFrames / double(std::max(1,media.videoFps));
    const bool liveShort = request.liveInput && !result.stopped && !result.durationReached &&
        wantedSeconds>0 && videoSeconds+0.5<wantedSeconds;
    checkRealtime(!liveShort, "live_duration");
    checkRealtime(!request.audio || result.videoNonmonotonicPts == 0, "video_timestamp_order");
    bool packetTimestampsOk = true;
    if (deviceClockCapture) {
        checkRealtime(!result.capture.sustainedOverrate, "capture_sustained_overrate");
        const auto ordered = [](const TimestampStats& clock, qint64 count) {
            return clock.count == count && clock.missing == 0 && clock.duplicates == 0 && clock.backwards == 0;
        };
        const auto packetsOrdered = [&](const VideoPacketTimestamps& clock, qint64 count) {
            return clock.invalidRecords == 0 && ordered(clock.pts, count) && ordered(clock.dts, count);
        };
        const bool decodedOrdered = native ? ordered(result.decodedVideoPts, report.decodedFrames)
                                            : packetsOrdered(result.decoderVideoTimestamps, report.decodedFrames);
        packetTimestampsOk = packetsOrdered(result.encoderVideoTimestamps, report.encodedFrames) && decodedOrdered;
        checkRealtime(packetTimestampsOk, "video_packet_timestamps");
    }
    result.keptUp = result.realtimeFailures.isEmpty();
    const auto exitCode = [](const QProcess& process) -> QJsonValue {
        return process.state() == QProcess::NotRunning ? QJsonValue(process.exitCode()) : QJsonValue();
    };
    if (traceCodec) {
        result.codecIo = {
            {"encoder_exit_code", exitCode(encoder)}, {"decoder_exit_code", exitCode(decoder)},
            {"capture_sealed", captureSealed}, {"encoder_input_close_requested", captureClosed},
            {"encoder_input_accepted_bytes", encoderInputBytes}, {"encoder_input_written_bytes", encoderInput.writtenBytes()},
            {"encoder_input_pending_bytes", encoderInput.bytesToWrite()}, {"encoder_io_error", encoderIoError},
            {"encoder_pipe_error_code", static_cast<qint64>(encoderInput.errorCode())},
            {"decoder_input_close_requested", decoderClosed}, {"decoder_input_written_bytes", decoderInput.writtenBytes()},
            {"decoder_input_pending_bytes", decoderInput.bytesToWrite()}, {"decoder_output_bytes", decoderOutputBytes},
            {"first_decoded_pcm_ms", firstDecodedPcmNs < 0 ? QJsonValue() : QJsonValue(ms(firstDecodedPcmNs))},
            {"startup", startupIo}, {"recent", recentIo}
        };
    }
    if (!result.encoderOk || !result.decoderOk || !packetTimestampsOk) {
        txLog.read(encoder);
        rxLog.read(decoder);
        result.codecFailure = {
            {"encoder_exit_code", exitCode(encoder)}, {"decoder_exit_code", exitCode(decoder)},
            {"decoder_input_close_requested", decoderClosed}, {"decoder_input_written_bytes", decoderInput.writtenBytes()},
            {"decoder_input_pending_bytes", decoderInput.bytesToWrite()}, {"decoder_io_error", decoderIoError},
            {"decoder_pipe_error_code", static_cast<qint64>(decoderInput.errorCode())},
            {"idle_ms", result.wallMs - ms(lastActivityNs)}
        };
        if (request.capture) {
            result.codecFailure.insert(QStringLiteral("encoder_input_close_requested"), captureClosed);
            result.codecFailure.insert(QStringLiteral("encoder_input_pending_bytes"), encoderInput.bytesToWrite());
            result.codecFailure.insert(QStringLiteral("encoder_input_written_bytes"), encoderInput.writtenBytes());
            result.codecFailure.insert(QStringLiteral("encoder_pipe_error_code"), static_cast<qint64>(encoderInput.errorCode()));
            result.codecFailure.insert(QStringLiteral("encoder_stderr_tail"), QString::fromLocal8Bit(txLog.tail));
            result.codecFailure.insert(QStringLiteral("decoder_stderr_tail"), QString::fromLocal8Bit(rxLog.tail));
        }
    }
    terminate(encoder);
    terminate(decoder);
    pool.waitForDone();

    if (report.sourceBytes > 0) result.txSha256 = sendHash.result().toHex();
    if (report.recoveredBytes > 0) result.rxSha256 = recvHash.result().toHex();
    if (!result.encoderOk || !result.decoderOk || report.dropped!=result.repairedRejections || report.frames != result.submittedPackets
        || report.recoveredBytes != report.sourceBytes || result.txSha256 != result.rxSha256 || !report.message.isEmpty()) {
        if (!request.metricsOnly) output.cancelWriting();
        if (report.frames && report.dropped == report.frames && !report.recoveredBytes && result.encoderOk && !retryFromNs) {
            // An empty decoder pipe produces a misleading container error.
            // Keep it for diagnosis and lead with the actual link outcome.
            auto cause = QStringLiteral("全部 %1 个通信帧均被拒收，解码器未收到有效数据。").arg(report.dropped);
            if (report.carrierHistory.last == psk::LockState::open)
                cause += QStringLiteral("当前关闭载波恢复，请检查频偏和相跳，或切换到开启恢复。");
            else if (report.carrierHistory.last == psk::LockState::acquiring)
                cause += QStringLiteral("载波尚未捕获，请检查训练相关度、频偏与信道质量。");
            report.message = report.message.isEmpty() ? cause : cause + '\n' + report.message;
        }
        if (report.message.isEmpty()) report.message = QStringLiteral("收到 %1 / %2 个通信帧，接收流未通过完整性校验。")
            .arg(report.frames - report.dropped).arg(report.frames);
        return result;
    }
    if (!request.metricsOnly && !output.commit()) {
        report.message = output.errorString();
        return result;
    }
    report.written = !request.metricsOnly;
    result.recovered = true;
    report.sha256 = result.rxSha256;
    report.message = request.audio
        ? QStringLiteral("已从解调数据恢复 %1 帧画面和 %2 个 PCM 采样帧，CRC32 与 SHA-256 校验通过。")
            .arg(report.decodedFrames).arg(result.audio.decodedSamples)
        : QStringLiteral("连续流已从解调数据恢复，NVDEC 解码 %1 帧，CRC32 与 SHA-256 校验通过。")
            .arg(report.decodedFrames);
    if (result.repairedPackets)
        report.message += QStringLiteral(" 空口拒收 %1 次，重传 %2 次，已补回 %3 个分组，最长等待 %4 ms。")
            .arg(report.dropped).arg(result.retryAttempts).arg(result.repairedPackets).arg(result.recoveryMaxMs,0,'f',1);
    if (liveShort)
        report.message += QStringLiteral(" 直播提前结束，恢复视频约 %1 秒，目标 %2 秒。")
            .arg(videoSeconds,0,'f',2).arg(wantedSeconds,0,'f',2);
    return result;
}

QJsonObject streamReport(const StreamRequest& request, const StreamResult& result)
{
    const auto& media = request.media;
    const auto& stats = result.media;
    const double air = result.airtimeSeconds;
    const auto frameCount = [](std::uint64_t value) { return static_cast<qint64>(value); };
    QJsonArray allocation;
    for (const auto count : stats.tones) allocation.append(frameCount(count));
    QJsonObject json{
        {"version", QCoreApplication::applicationVersion()}, {"run_id", media.runId},
        {"experiment",media.experiment ? QFileInfo(media.experiment->path()).fileName() : QString{}},
        {"input", request.liveInput ? QUrl(media.input).toDisplayString(QUrl::RemoveUserInfo | QUrl::RemoveQuery | QUrl::RemoveFragment)
                                    : media.input},
        {"output", request.metricsOnly ? QJsonValue() : QJsonValue(media.output)}, {"status", stats.message},
        {"written", stats.written}, {"recovered", result.recovered}, {"metrics_only", request.metricsOnly},
        {"codec", media.codec == VideoCodec::av1 ? "AV1" : "HEVC"}, {"requested_height", media.videoHeight},
        {"requested_fps", media.videoFps}, {"requested_seconds", media.videoSeconds},
        {"requested_video_kbps", request.bitrateKbps}, {"workers", result.workers}, {"loop_input", request.repeatFile},
        {"source_kind", request.cameraInput ? "qt-camera" : request.capture ? "synthetic-capture" : request.liveInput ? "live-url" : "file"},
        {"camera", request.cameraInput}, {"camera_name", request.cameraName},
        {"camera_preset_height", request.cameraPresetHeight}, {"camera_preset_fps", request.cameraPresetFps},
        {"camera_format_width", std::max(0, request.cameraFormatSize.width())},
        {"camera_format_height", std::max(0, request.cameraFormatSize.height())},
        {"camera_format_min_fps", request.cameraFormatMinFps}, {"camera_format_max_fps", request.cameraFormatMaxFps},
        {"camera_pixel_format", request.cameraPixelFormat}, {"camera_nv12_passthrough", request.cameraNv12},
        {"capture_input_width", std::max(0, result.capture.inputSize.width())},
        {"capture_input_height", std::max(0, result.capture.inputSize.height())}, {"capture_input_fps", result.capture.inputFps},
        {"capture_input_frames", frameCount(result.capture.received)}, {"capture_frames", frameCount(result.capturedFrames)},
        {"capture_rate_limited_frames", frameCount(result.capture.rateLimited)},
        {"capture_overwritten_frames", frameCount(result.capture.overwritten)}, {"capture_error", result.capture.error},
        {"capture_video_queue_limit_frames", result.capture.videoQueueLimit}, {"capture_video_queue_peak_frames", result.capture.videoQueuePeak},
        {"capture_discarded_at_close_frames", frameCount(result.capture.discardedAtClose)},
        {"capture_device_window_ms", (result.capture.deviceWindowUs + 999) / 1000},
        {"capture_device_warmup_ms", result.capture.deviceWarmupUs / 1000.0},
        {"capture_warmup_discarded_video_frames", frameCount(result.capture.warmupVideoFrames)},
        {"capture_video_timestamp_fallback_frames", frameCount(result.capture.videoTimestampFallbacks)},
        {"capture_input_gap_max_ms", result.capture.maxVideoGapUs / 1000.0},
        {"hardware_input", request.hardwareInput}, {"encoder_ok", result.encoderOk}, {"decoder_ok", result.decoderOk},
        {"kept_up", result.keptUp}, {"realtime_failures", result.realtimeFailures},
        {"stopped", result.stopped}, {"wall_ms", result.wallMs},
        {"preview_requested", result.previewEnabled}, {"qt_platform", QGuiApplication::platformName()},
        {"playback_kept_up", result.playbackKeptUp(media.videoFps)},
        {"encoded_frames", stats.encodedFrames}, {"decoded_frames", stats.decodedFrames},
        {"video_lost_frames", std::max(0, stats.encodedFrames - stats.decodedFrames)}, {"decoded_fps_span", result.decodedFps()},
        {"presented_frames", frameCount(result.presentedFrames)}, {"presentation_fps", result.presentationFps},
        {"decoded_preview_width", result.previewEnabled && stats.decodedFrames > 0
            ? result.previewDecoder.value(request.nativePreview ? "native_width" : "preview_width").toInt() : 0},
        {"decoded_preview_height", result.previewEnabled && stats.decodedFrames > 0
            ? result.previewDecoder.value(request.nativePreview ? "native_height" : "preview_height").toInt() : 0},
        {"preview_mode", request.nativePreview ? "native" : "economy"}, {"preview_decoder", result.previewDecoder},
        {"preview_renderer", result.previewRenderer}, {"preview_error", result.previewError}, {"preview_fallback_reason", result.previewFallback},
        {"presentation_measurement", request.nativePreview ? "application-gpu-submit" : "qt-paint"},
        {"preview_dropped_frames", frameCount(result.previewDroppedFrames)},
        {"unpresented_frames", result.previewEnabled ? std::max<qint64>(0, stats.decodedFrames - frameCount(result.presentedFrames)) : 0},
        {"first_presented_ms", result.firstPresentedMs}, {"presentation_gap_max_ms", result.presentationGapMaxMs},
        {"decode_gap_max_ms", result.decodeGapMaxMs},
        {"encoder_elapsed_ms", stats.encodeMs}, {"modem_worker_ms_sum", stats.linkMs}, {"preview_first_ms", result.firstFrameMs},
        {"encoded_first_bytes_ms", result.firstCompressedMs},
        {"first_bytes_to_first_picture_ms", std::max(0.0, result.firstFrameMs - result.firstCompressedMs)},
        {"preview_last_ms", result.lastFrameMs}, {"packet_p95_ms", result.packetDelay95Ms}, {"packet_peak_ms", result.packetDelayMaxMs},
        {"packet_delay_basis", "oldest-payload-byte-from-encoder-read-to-ordered-delivery"},
        {"tx_bytes", stats.sourceBytes}, {"rx_bytes", stats.recoveredBytes}, {"sha256", QString::fromLatin1(stats.sha256)},
        {"tx_sha256", QString::fromLatin1(result.txSha256)}, {"rx_sha256", QString::fromLatin1(result.rxSha256)},
        {"submitted_packet_frames", frameCount(result.submittedPackets)}, {"packet_frames", frameCount(stats.frames)},
        {"packet_errors", frameCount(stats.dropped)}, {"wire_bits", frameCount(stats.bits)}, {"wire_errors", frameCount(stats.errors)},
        {"ber_before_fec", stats.bits > 0 ? static_cast<double>(stats.errors) / stats.bits : 0},
        {"hamming_syndromes", frameCount(stats.corrections)},
        {"tone_counts", allocation}, {"simulated_samples", frameCount(stats.samples)},
        {"peak_mobile_margin_db",result.peakMobileMarginDb},{"radio_lookahead_packets",int(result.scheduledAhead)},
        {"rf_without_rejections",stats.frames>0 && stats.dropped==0},
        {"simulated_air_ms", air * 1000}, {"effective_air_bps", air > 0 ? stats.recoveredBytes * 8.0 / air : 0},
        {"effective_wall_bps", result.wallMs > 0 ? stats.recoveredBytes * 8000.0 / result.wallMs : 0},
        {"host_working_set_peak_bytes", static_cast<qint64>(result.peakWorkingSetBytes)},
        {"device_vram_baseline_bytes", static_cast<qint64>(result.gpuDesktopStartBytes)},
        {"device_vram_peak_bytes", static_cast<qint64>(result.gpuDesktopPeakBytes)},
        {"modem_cuda_buffers_peak_bytes", static_cast<qint64>(stats.gpuBytes)},
        {"encoder_stdout_backpressure", result.encoderBackpressure},
        {"compressed_queue_limit_bytes", static_cast<qint64>(compressedLimit)},
        {"compressed_queue_peak_bytes", static_cast<qint64>(result.compressedQueuePeakBytes)},
        {"compressed_in_flight_peak_bytes", static_cast<qint64>(result.inFlightBytesPeak)},
        {"pending_decoder_bytes_peak", static_cast<qint64>(result.decoderBytesPeak)},
        {"snr_db", media.link.sampleSnrDb}, {"sample_rate_hz", media.link.sampleRate},
        {"nominal_bandwidth_hz", psk::nominalLinkBandwidthFraction * media.link.sampleRate},
        {"psk_order", static_cast<int>(media.link.modulation)}, {"link", static_cast<int>(media.link.mode)},
        {"fec", media.link.fec}, {"seed", static_cast<qint64>(media.link.seed)}, {"echo_gain", media.link.echoGain},
        {"echo_samples", media.link.echoSamples}, {"fade_depth", media.link.fadeDepth},
        {"initial_channel",m8::configJson(media.link)},
        {"radio",m8::radioJson(media.link.radio)},
        {"carrier",carrierJson(media.link.carrier)},{"carrier_history",carrierSummary(stats.carrierHistory)},
        {"backend", media.link.backend == psk::Backend::cuda ? "CUDA" : "CPU"}
    };
    if (!result.resourceReport.isEmpty()) json.insert("system_resources",result.resourceReport);
    if (request.autoBitrateLimitKbps > 0) json.insert(QStringLiteral("auto_video_bitrate_limit_kbps"), request.autoBitrateLimitKbps);
    const auto& change = result.bitrateChange;
    if (change.nextKbps > 0) {
        json.insert(QStringLiteral("video_bitrate_change"), QJsonObject{
            {"next_kbps", change.nextKbps}, {"reason", change.reason}, {"air_kbps", change.airKbps},
            {"drain_kbps", change.drainKbps}, {"buffered_bytes", change.bufferedBytes}
        });
    }
    if (request.capture || request.liveInput) {
        json.insert("carrier_recovery",QJsonObject{{"retries",frameCount(result.retryAttempts)},
            {"backoff_ms",ms(result.retryIdleNs)},
            {"failure",result.repairFailure},{"deadline_ms",request.liveInput ? liveRepairMs : 3000},
            {"retry_limit",request.liveInput ? QJsonValue(int(liveRetryLimit)) : QJsonValue(QJsonValue::Null)},
            {"repaired_packets",frameCount(result.repairedPackets)},{"repaired_rejections",frameCount(result.repairedRejections)},
            {"unrepaired_rejections",frameCount(stats.dropped-result.repairedRejections)},
            {"max_ms",result.recoveryMaxMs},{"receiver_queue_peak_bytes",result.recoveryQueuePeakBytes},
            {"events",result.recoveryEvents},{"cross_revision_events",result.recoveryTransitions}});
    }
    if (request.carrierTrial) {
        json.insert("carrier_trial",result.carrierTrialSamples);
        json.insert("sink_muted",!request.headlessAudio && !request.liveInput);
    }
    if (request.controls) {
        json.insert(QStringLiteral("session_start_us"), request.mediaStartUs);
        json.insert(QStringLiteral("media_duration_us"), result.mediaDurationUs);
        json.insert(QStringLiteral("duration_reached"), result.durationReached);
        json.insert(QStringLiteral("duration_limit_us"), request.controls->endUs.load());
        json.insert(QStringLiteral("link_changes"), result.linkChanges);
    }
    if (!result.bilibiliRoomId.isEmpty()) json.insert(QStringLiteral("bilibili_room_id"), result.bilibiliRoomId);
    if (!result.bilibiliStreamFormat.isEmpty()) json.insert(QStringLiteral("bilibili_stream_format"), result.bilibiliStreamFormat);
    if (!result.compressedQueueOverflowHistory.isEmpty()) {
        json.insert(QStringLiteral("compressed_queue_overflow_history"), result.compressedQueueOverflowHistory);
    }
    if (!result.codecFailure.isEmpty()) json.insert(QStringLiteral("codec_failure"), result.codecFailure);
    if (!result.codecIo.isEmpty()) json.insert(QStringLiteral("codec_io"), result.codecIo);
    if (!result.previewResources.isEmpty()) {
        json.insert(QStringLiteral("preview_resource_samples"), result.previewResources);
        json.insert(QStringLiteral("logical_processor_count"), QThread::idealThreadCount());
    }
    if (request.audio && request.capture && request.capture->usesDeviceClock()) {
        const auto& capture = result.capture;
        json.insert(QStringLiteral("capture_timestamp_fps"), capture.timestampFps);
        json.insert(QStringLiteral("capture_peak_rate_window_fps"), capture.peakRateWindowFps);
        json.insert(QStringLiteral("capture_rate_ceiling_fps"), media.videoFps * realtimeFpsUpperRatio);
        json.insert(QStringLiteral("capture_sustained_overrate"), capture.sustainedOverrate);
        const auto packetTimes = [](const VideoPacketTimestamps& clock) {
            return QJsonObject{{"pts", clock.pts.json()}, {"dts", clock.dts.json()}, {"invalid_records", clock.invalidRecords}};
        };
        json.insert(QStringLiteral("capture_video_timestamps"), QJsonObject{
            {"device_start_time", capture.deviceVideoTime.json()}, {"callback_arrival", capture.arrivalVideoTime.json()},
            {"mapped_pts", capture.mappedVideoPts.json()}, {"encoder_before_mux", packetTimes(result.encoderVideoTimestamps)},
            {"decoder_before_mux", packetTimes(result.decoderVideoTimestamps)}, {"received_pts", result.decodedVideoPts.json()},
            {"boundary_frames", frameCount(capture.videoBoundaryFrames)},
            {"boundary_rounded_frames", frameCount(capture.videoBoundaryRoundedFrames)},
            {"intervals_over_one_and_half_frame_periods", frameCount(capture.videoLongGaps)}
        });
    }
    if (request.audio) {
        const auto& audio = result.audio;
        const auto& capture = result.capture;
        const auto& input = capture.audioInput;
        json.insert(QStringLiteral("video_first_pts_ms"), result.videoFirstPtsMs);
        json.insert(QStringLiteral("video_last_pts_ms"), result.videoLastPtsMs);
        json.insert(QStringLiteral("video_nonmonotonic_pts_count"), frameCount(result.videoNonmonotonicPts));
        json.insert(QStringLiteral("audio"), QJsonObject{
            {"codec", "Opus"}, {"target_kbps", 96}, {"sample_rate_hz", playbackSampleRate}, {"channels", playbackChannels},
            {"microphone", request.microphoneName}, {"capture_rate_hz", request.captureAudioRate},
            {"capture_channels", request.captureAudioChannels}, {"capture_samples", frameCount(result.capture.audioSamples)},
            {"capture_target_samples", result.capture.audioTargetSamples},
            {"capture_warmup_discarded_samples", frameCount(result.capture.warmupAudioFrames - result.capture.audioPrerollFrames)},
            {"capture_preroll_reused_samples", frameCount(result.capture.audioPrerollFrames)},
            {"capture_head_trimmed_samples", frameCount(result.capture.audioHeadTrimSamples)},
            {"capture_tail_trimmed_samples", frameCount(result.capture.audioTailTrimSamples)},
            {"capture_estimated_initial_offset_ms", result.capture.firstAudioOffsetUs / 1000.0},
            {"capture_failure_reason", capture.audioFailure},
            {"capture_failure_us", capture.audioFailureUs < 0 ? QJsonValue() : QJsonValue(capture.audioFailureUs)},
            {"capture_input", QJsonObject{
                {"source", input.source}, {"sample_format", input.format},
                {"ready_read", input.readyRead.json()}, {"reads", input.reads.json()},
                {"requested_buffer_frames", input.requestedBufferFrames}, {"buffer_frames", input.bufferFrames},
                {"native_period_frames", input.nativePeriodFrames}, {"peak_available_frames", input.peakAvailableFrames},
                {"max_read_frames", input.maxReadFrames}, {"bytes_read", input.bytesRead}, {"frames_read", input.framesRead},
                {"partial_frame_bytes", input.partialFrameBytes}, {"source_processed_us", input.sourceProcessedUs},
                {"overrun_events", input.overrunEvents}, {"known_lost_frames", input.knownLostFrames},
                {"qt_error", input.sourceError}
            }},
            {"capture_fifo", QJsonObject{
                {"submitted_frames", capture.audioSubmittedSamples}, {"admitted_frames", frameCount(capture.audioSamples)},
                {"dequeued_frames", capture.audioDequeuedSamples}, {"encoder_accepted_frames", audio.captureEncoderSamples},
                {"peak_frames", capture.audioQueuePeakSamples}, {"limit_frames", capture.audioQueueLimitSamples},
                {"rejected_frames", capture.audioQueueRejectedSamples}, {"discarded_at_close_frames", capture.audioDiscardedAtClose}
            }},
            {"first_pts_ms", audio.firstPtsMs}, {"last_block_pts_ms", audio.lastPtsMs},
            {"decoded_blocks", audio.decodedBlocks}, {"decoded_sample_frames", audio.decodedSamples},
            {"missing_timestamp_samples", audio.decodedGapSamples}, {"overlap_timestamp_samples", audio.decodedOverlapSamples},
            {"played_sample_frames", audio.playedSamples}, {"silence_sample_frames", audio.silenceSamples},
            {"dropped_sample_frames", audio.droppedSamples}, {"underruns", audio.underruns},
            {"sink_processed_sample_frames", audio.processedSamples}, {"sink_buffer_frames", audio.sinkBufferFrames},
            {"output_device", audio.outputDevice}, {"output_restarts", audio.outputRestarts},
            {"resubmitted_sample_frames", audio.resubmittedSamples},
            {"startup_pcm_reserve_frames", audio.startupReserveSamples}, {"startup_video_ms",audio.startupVideoMs},
            {"minimum_refill_reserve_frames", audio.minimumRefillReserveSamples},
            {"pcm_queue_peak_frames", audio.queuePeakSamples}, {"first_pcm_queue_overflow_pts_ms", audio.firstQueueOverflowPtsMs},
            {"max_refill_interval_ms", audio.maxRefillIntervalMs}, {"max_underrun_ms", audio.maxUnderrunMs},
            {"decoded_pcm_sha256", QString::fromLatin1(audio.decodedSha256)},
            {"played_pcm_sha256", QString::fromLatin1(audio.playedSha256)}, {"sink", audio.sink}, {"sink_error", audio.error},
            {"sync_samples", audio.syncSamples}, {"sync_absolute_p95_ms", audio.syncP95Ms},
            {"sync_absolute_max_ms", audio.syncMaxMs}, {"first_at_sink_ms", audio.firstAtSinkMs},
        });
    }
    return json;
}

bool writeStreamReport(const QString& filename, const StreamRequest& request, const StreamResult& result)
{
    QSaveFile file(filename);
    const auto data = QJsonDocument(streamReport(request, result)).toJson();
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}
