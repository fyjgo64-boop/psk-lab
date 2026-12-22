#include "experiment.hpp"
#include "av_container.hpp"
#include "diagnostics.hpp"
#include "stream.hpp"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <future>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <thread>

namespace m8 {
namespace {
constexpr auto magic = "PSKEXP01";
constexpr int MiB = 1024 * 1024;
constexpr int maxBody = 40 * MiB;
constexpr int maxMeta = 65536;
constexpr int maxRecords = 2000000;
constexpr qint64 maxDisk = 8192LL * MiB;
constexpr qint64 reserveDisk = 1024LL * MiB;
constexpr qint64 mediaWindow = 10000000;
constexpr qint64 iqWindow = 100000;
qint64 liveLimit(Mode mode) { return (mode == Mode::synchronized ? 1024LL : 256LL) * MiB; }
QByteArray json(const QJsonObject& obj) { return QJsonDocument(obj).toJson(QJsonDocument::Compact); }
qint64 number(quint64 v) { return static_cast<qint64>(v); }

QByteArray fileHash(const QString& path)
{
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file)) return {};
    return hash.result().toHex();
}

struct Item {
    QJsonObject meta;
    QByteArray bytes;
    QImage image;
    qsizetype cost() const { return bytes.size() + image.sizeInBytes() + 1024; }
    qint64 time() const { return meta.value("us").toInteger(); }
};

// Keep the reference decoder entirely outside the communication path. It sees
// the exact bytes sent to the modulator, even if the receiver rejects them.
class Reference {
    QProcess decoder;
    QByteArray output;
    bool started = false;
    bool original = false;
    int index = 0;
public:
    bool failed = false;
    QString cuvid;
    std::deque<std::pair<qint64,qint64>> timestamps;
    std::function<void(Item)> emitImage;
    void drain()
    {
        output += decoder.readAllStandardOutput();
        decoder.readAllStandardError();
        while (!timestamps.empty()) {
            const auto end = output.indexOf("\xff\xd9");
            if (end < 0) break;
            if (!output.startsWith("\xff\xd8") || end > MiB) { failed = true; return; }
            const auto [pts, us] = timestamps.front();
            timestamps.pop_front();
            emitImage({{{"k",original?"original":"tx"},{"id",index++},{"us",us},{"pts",pts}}, output.left(end+2), {}});
            output.remove(0,end+2);
        }
        if (output.size() > 8 * MiB || timestamps.size() > 600) failed = true;
    }
    void openSource(const QString& path,qint64 offset,int fps)
    {
        // Decode only the local file selected at recording time. Imported packages
        // never supply a filename or launch a player. Match the encoder's fps filter.
        const auto exe = QStandardPaths::findExecutable("ffmpeg");
        if (exe.isEmpty()) { failed=true; return; }
        started=original=true;
        decoder.start(exe,{"-v","error","-nostdin","-threads","2","-protocol_whitelist","file","-readrate","1",
            "-ss",QString::number(offset/1e6,'f',6),"-i",path,"-map","0:v:0","-an","-filter_threads","1",
            "-vf",QStringLiteral("fps=%1,scale=480:270:force_original_aspect_ratio=decrease:force_divisible_by=2").arg(fps),
            "-fps_mode","passthrough","-c:v","mjpeg","-q:v","5","-threads","2","-f","image2pipe","pipe:1"});
        if (!decoder.waitForStarted(4000)) failed=true;
    }
    void sourceFrame(qint64 pts,qint64 us)
    {
        if (!started || failed) return;
        timestamps.emplace_back(pts,us);
        if (output.indexOf("\xff\xd9")<0) decoder.waitForReadyRead(0);
        drain();
    }
    void send(const QByteArray& bytes)
    {
        if (failed) return;
        if (!started) {
            started = true;
            const auto ffmpeg = QStandardPaths::findExecutable("ffmpeg");
            if (ffmpeg.isEmpty()) { failed = true; return; }
            QStringList args{"-v","error","-nostdin","-protocol_whitelist","pipe","-threads","2"};
            // Resize during NVDEC mapping. Cold scale_cuda kernel compilation
            // can take longer than the entire reference FIFO at 120 fps.
            if (!cuvid.isEmpty())
                args << "-hwaccel" << "cuda" << "-hwaccel_output_format" << "cuda"
                     << "-c:v" << cuvid << "-resize" << "480x270";
            // This is the encoder's own Matroska stream. Waiting for a full
            // five-second probe at 120 fps consumes the entire 600-PTS FIFO.
            args << "-probesize" << "262144" << "-analyzeduration" << "500000" << "-fpsprobesize" << "0"
                 << "-f" << "matroska" << "-i" << "pipe:0" << "-map" << "0:v:0" << "-an" << "-filter_threads" << "1"
                 << "-vf" << (!cuvid.isEmpty()
                    ? "hwdownload,format=nv12"
                    : "scale=480:270:force_original_aspect_ratio=decrease:force_divisible_by=2")
                 // Preserve the Matroska millisecond clock. Using the guessed
                 // rate collapses distinct USB frame times into the same PTS.
                 << "-fps_mode" << "passthrough" << "-enc_time_base:v" << "1/1000"
                 << "-c:v" << "mjpeg" << "-q:v" << "5" << "-threads" << "2"
                 << "-f" << "image2pipe" << "pipe:1";
            decoder.start(ffmpeg,args);
            if (!decoder.waitForStarted(4000)) { failed = true; return; }
        }
        if (decoder.bytesToWrite() > 8*MiB || decoder.write(bytes) != bytes.size()) { failed = true; return; }
        decoder.waitForBytesWritten(0);
        decoder.waitForReadyRead(0);
        drain();
    }
    void finish()
    {
        if (!started) return;
        if (original) {
            QElapsedTimer timeout;
            timeout.start();
            while (!failed && !timestamps.empty() && timeout.elapsed()<4000) {
                decoder.waitForReadyRead(50);
                drain();
                if (decoder.state()==QProcess::NotRunning) break;
            }
            if (decoder.state()!=QProcess::NotRunning) { decoder.kill(); decoder.waitForFinished(2000); }
            failed |= !timestamps.empty();
            return;
        }
        decoder.closeWriteChannel();
        if (failed || !decoder.waitForFinished(8000)) {
            decoder.kill();
            decoder.waitForFinished(2000);
            failed = true;
        }
        drain();
        failed |= decoder.exitCode() != 0 || !timestamps.empty();
    }
};
} // namespace

QString directory()
{
    const auto root = qEnvironmentVariable("PSKLAB_EXPERIMENT_DIR",
        QCoreApplication::applicationDirPath() + "/results/experiments");
    const auto path = QDir::cleanPath(QDir::fromNativeSeparators(root));
    if (!path.startsWith("D:/", Qt::CaseInsensitive) || !QDir().mkpath(path)) return {};
    const auto real = QFileInfo(path).canonicalFilePath();
    return real.startsWith("D:/", Qt::CaseInsensitive) ? real : QString{};
}

QString latest()
{
    const auto dir = directory();
    if (dir.isEmpty()) return {};
    const auto files = QDir(dir).entryInfoList({"*.pskexp"}, QDir::Files, QDir::Time);
    return files.isEmpty() ? QString{} : files.first().absoluteFilePath();
}

QJsonObject radioJson(const psk::Radio& r)
{
    return {{"model", r.model == psk::Fading::none ? "none" : r.model == psk::Fading::rayleigh ? "rayleigh" : "rician"},
        {"carrier_mhz", r.carrierMHz}, {"speed_kmh", r.speedKmh}, {"k_db", r.kDb},
        {"max_doppler_hz", r.dopplerHz()}, {"start_s", r.startSeconds}};
}

QJsonObject configJson(const psk::LinkConfig& c)
{
    QJsonObject config{{"mode",int(c.mode)},{"psk",int(c.modulation)},{"fec",c.fec},{"snr",c.sampleSnrDb},
        {"echo",c.echoGain},{"delay",c.echoSamples},{"fade",c.fadeDepth},{"fs",c.sampleRate},
        {"seed",QString::number(c.seed)},{"backend",int(c.backend)}};
    // Preserve the JSON shape of historical recordings for default settings.
    if (!c.noise) config.insert("awgn",false);
    if (c.delaySymbols!=0) config.insert("timing_t",c.delaySymbols);
    if (c.frameDelaySymbols!=0) config.insert("frame_offset_t",c.frameDelaySymbols);
    if (c.radio.model != psk::Fading::none || c.carrier.mode!=psk::SyncMode::ideal)
        config.insert("radio", radioJson(c.radio));
    if (c.carrier.mode != psk::SyncMode::ideal) config.insert("carrier",carrierJson(c.carrier));
    if (c.mode==psk::PhysicalLink::adaptiveOfdm && c.radio.model!=psk::Fading::none)
        config.insert("mobile_loading",c.mobileLoading);
    return config;
}

psk::LinkConfig parseConfig(const QJsonObject& obj)
{
    psk::LinkConfig c;
    const int mode = obj.value("mode").toInt(-1), order = obj.value("psk").toInt();
    const int backend = obj.value("backend").toInt(-1);
    bool ok = false;
    c.seed = obj.value("seed").toString().toULongLong(&ok);
    c.sampleSnrDb = obj.value("snr").toDouble(-100);
    c.echoGain = obj.value("echo").toDouble(-1);
    c.echoSamples = obj.value("delay").toInt();
    c.fadeDepth = obj.value("fade").toDouble(-1);
    if (obj.contains("awgn") && !obj.value("awgn").isBool()) throw std::invalid_argument("invalid noise switch");
    c.noise=obj.value("awgn").toBool(true);
    if (obj.contains("timing_t")) c.delaySymbols=obj.value("timing_t").toDouble(-1);
    if (obj.contains("frame_offset_t")) c.frameDelaySymbols=obj.value("frame_offset_t").toInt(-1);
    c.sampleRate = obj.value("fs").toDouble();
    c.carrier=readCarrier(obj.value("carrier"));
    if (obj.contains("radio")) {
        const auto radio = obj.value("radio").toObject();
        const auto model = radio.value("model").toString();
        if (model == "rayleigh") c.radio.model = psk::Fading::rayleigh;
        else if (model == "rician") c.radio.model = psk::Fading::rician;
        else if (model != "none") throw std::invalid_argument("unsupported radio model");
        c.radio.carrierMHz = radio.value("carrier_mhz").toDouble(-1);
        c.radio.speedKmh = radio.value("speed_kmh").toDouble(-1);
        c.radio.kDb = radio.value("k_db").toDouble(-100);
        c.radio.startSeconds = radio.value("start_s").toDouble(-1);
        if (!c.radio.valid() || c.sampleRate <= 2 * c.radio.dopplerHz())
            throw std::invalid_argument("invalid recorded radio parameters");
    }
    if (!ok || mode < 0 || mode > 2 || (order != 2 && order != 4 && order != 8)
        || backend < 0 || backend > 1 || !obj.value("fec").isBool() || c.sampleRate < 1 || c.sampleRate > 1e10
        || c.sampleSnrDb < -30 || c.sampleSnrDb > 60 || c.echoGain < 0 || c.echoGain > .95
        || std::abs(c.delaySymbols)>.48 || c.frameDelaySymbols<0 || c.frameDelaySymbols>psk::maxFrameDelaySymbols
        || c.echoSamples < 1 || c.echoSamples > 80 || c.fadeDepth < 0 || c.fadeDepth > .9)
        throw std::invalid_argument("Invalid recorded link");
    c.mode = static_cast<psk::PhysicalLink>(mode);
    if (c.mode==psk::PhysicalLink::adaptiveOfdm && c.radio.model!=psk::Fading::none)
        c.mobileLoading=obj.value("mobile_loading").toBool(false);
    c.modulation = static_cast<psk::Psk>(order);
    c.backend = static_cast<psk::Backend>(backend);
    c.fec = obj.value("fec").toBool();
    return c;
}

QJsonObject verdict(const psk::Delivery& frame, bool last)
{
    QJsonArray tones;
    for (auto count : frame.tones) tones.append(number(count));
    return {{"ok",frame.valid && frame.finalFrame == last},{"failure",int(frame.failure)},
        {"final",frame.finalFrame},{"bits",number(frame.wireBits)},{"errors",number(frame.bitErrors)},
        {"corrections",number(frame.correctedWords)},{"samples",number(frame.samples)},{"tones",tones}};
}

QByteArray iqBytes(const psk::PacketIq& iq)
{
    static_assert(Q_BYTE_ORDER == Q_LITTLE_ENDIAN && sizeof(float) == 4);
    QByteArray result;
    qsizetype size = 0;
    for (const auto& node : iq.nodes) size += node.size() * sizeof(float);
    result.reserve(size);
    for (const auto& node : iq.nodes)
        if (!node.empty()) result.append(reinterpret_cast<const char*>(node.data()), node.size() * sizeof(float));
    return result;
}

struct Recorder::State {
    Options settings;
    QString filename, source;
    std::unique_ptr<QTemporaryDir> temp;
    QElapsedTimer clock;
    QJsonObject header, summary;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Item> queue;
    // Raw samples are much larger than the timeline. Their short history must
    // not evict packets or PCM while the reference decoder is opening.
    std::array<std::deque<Item>,2> recent;
    std::array<qsizetype,2> recentBytes{};
    qsizetype backlog = 0;
    std::atomic<int> lost{0};
    std::atomic<bool> limited{false};
    std::atomic<qint64> trigger{-1};
    unsigned vectorSeen = 0;
    bool rejected = false;
    bool closing = false, video = false;
    std::thread writer;
    qint64 txOffset = 0, rxOffset = 0, sampleOffset = 0, lastStats = -100000;
    qint64 cameraIndex = 0;
    double air = 0;
    quint64 revision = std::numeric_limits<quint64>::max();

    qint64 now() const { return clock.nsecsElapsed()/1000; }
    bool wanted(qint64 span) const
    {
        const auto t = trigger.load();
        return !limited && (settings.mode == Mode::full ||
            (settings.mode == Mode::synchronized && span == mediaWindow) || t < 0 || now() <= t+span);
    }
    void push(Item item)
    {
        if (limited) return;
        if (!item.meta.contains("us")) item.meta.insert("us",now());
        const std::lock_guard guard(mutex);
        if (closing) return;
        if (settings.mode==Mode::synchronized && (item.meta.value("k")=="iq" || item.meta.value("k")=="camera")) {
            const int i=item.meta.value("k")=="iq"?0:1;
            auto& ring=recent[i];
            auto& size=recentBytes[i];
            const auto t=trigger.load();
            const auto cutoff=(t<0?item.time():t)-iqWindow;
            if (item.bytes.size()>maxBody) {++lost;return;}
            size+=item.cost();
            ring.push_back(std::move(item));
            while (!ring.empty() && (ring.front().time()<cutoff || size>160*MiB)) {
                if (ring.front().time()>=cutoff) ++lost;
                size-=ring.front().cost();
                ring.pop_front();
            }
            return;
        }
        if (backlog + item.cost() > 160 * MiB || item.bytes.size() > maxBody) {
            ++lost;
            return;
        }
        backlog += item.cost();
        queue.push_back(std::move(item));
        wake.notify_one();
    }
    void run();
};

void Recorder::State::run()
{
    QFile file(filename + ".part");
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly) || file.write(magic,8) != 8) {
        limited = true;
        diagnostics::failure("experiment.write", QStringLiteral("实验记录无法创建，收发继续。"));
        return;
    }
    QCryptographicHash digest(QCryptographicHash::Sha256);
    auto hash = source.isEmpty() ? std::future<QByteArray>{} : std::async(std::launch::async,fileHash,source);
    const qint64 budget = qint64(settings.limitMiB)*MiB;
    int records = 0;
    bool ioFailed = false;
    auto write = [&](const Item& item, bool final = false) {
        if (ioFailed || (limited && !final)) return;
        const auto meta = json(item.meta);
        if (!final && (file.pos()+meta.size()+item.bytes.size()+maxMeta+16 > budget || records >= maxRecords-1
            || (records % 256 == 0 && QStorageInfo(directory()).bytesAvailable() < reserveDisk))) {
            limited = true;
            return;
        }
        char lengths[8];
        qToLittleEndian<quint32>(static_cast<quint32>(meta.size()), lengths);
        qToLittleEndian<quint32>(static_cast<quint32>(item.bytes.size()), lengths+4);
        if (file.write(lengths,8) != 8 || file.write(meta) != meta.size() || file.write(item.bytes) != item.bytes.size()) {
            limited = ioFailed = true;
            return;
        }
        if (!final) {
            digest.addData(QByteArrayView(lengths,8));
            digest.addData(meta);
            digest.addData(item.bytes);
        }
        ++records;
    };
    const auto smi=QStandardPaths::findExecutable("nvidia-smi");
    if (!smi.isEmpty()) {
        QProcess probe;
        probe.start(smi,{"--query-gpu=driver_version","--format=csv,noheader"});
        if (probe.waitForFinished(1500) && !probe.exitCode())
            header.insert("gpu_driver",QString::fromLatin1(probe.readAllStandardOutput().trimmed().left(100)));
        else { probe.kill(); probe.waitForFinished(500); }
    }
    write({header, {}, {}});
    // The two FFmpeg decoders return asynchronously. Evicting all tracks
    // against whichever happened to finish last would shorten other tracks.
    std::array<std::deque<Item>,6> rings;
    std::array<qsizetype,6> sizes{};
    const bool continuous = settings.mode == Mode::synchronized;
    const std::array<qint64,6> spans{iqWindow,continuous?iqWindow:mediaWindow,mediaWindow,mediaWindow,
                                         mediaWindow+2000000,mediaWindow+2000000};
    // 10 s of 720p30 NV12 takes 396 MiB. Leave at least half the archive for
    // payloads, post-trigger media, and IQ. Never preallocate the ring.
    const int cameraMiB = std::min(448, settings.limitMiB / 2);
    const std::array<int,6> budgets{160,cameraMiB,32,96,64,64};
    qint64 lastFlush = 0;
    auto retain = [&](Item row, bool iq) {
        const auto kind=row.meta.value("k").toString();
        const auto group=iq?0:kind=="camera"?1:kind=="pcm"?2:kind=="rx"?3:kind=="tx"?4:5;
        auto& ring=rings[group];
        auto& size=sizes[group];
        const auto span=spans[group];
        if (settings.mode == Mode::full || (continuous && group >= 2)) { write(row); return; }
        const auto t = trigger.load();
        if (t >= 0) {
            if (row.time() >= t-span && row.time() <= t+span) write(row);
            return;
        }
        size += row.cost();
        ring.push_back(std::move(row));
        while (!ring.empty() && (ring.front().time()+span < ring.back().time() || size > budgets[group]*MiB)) {
            if (ring.front().time()+span >= ring.back().time()) ++lost;
            size -= ring.front().cost();
            ring.pop_front();
        }
    };
    auto flush = [&] {
        const auto t = trigger.load();
        // Preserve the two preview timelines before spending space on raw pixels.
        for (const int i : {3,4,5,2,0,1}) {
            for (const auto& r : rings[i]) if (t<0 || (r.time()>=t-spans[i] && r.time()<=t+spans[i])) write(r);
            rings[i].clear();
        }
    };
    RawAvReader reader;
    Reference reference, original;
    if (header.value("native").toBool() && header.value("height").toInt()>=1080 &&
        (header.value("height").toInt()>=2160 || header.value("fps").toInt()>60))
        reference.cuvid=header.value("codec").toInt()==int(VideoCodec::av1) ? "av1_cuvid" : "hevc_cuvid";
    reference.emitImage = [&](Item row) { retain(std::move(row),false); };
    original.emitImage = reference.emitImage;
    if (video && !source.isEmpty() && !header.value("repeat").toBool())
        original.openSource(source,header.value("start_us").toInteger(),header.value("fps").toInt());
    int txIndex = 0;
    bool mapping = video;
    bool flushed = false;
    while (true) {
        Item row;
        {
            std::unique_lock lock(mutex);
            wake.wait(lock,[&]{ return closing || !queue.empty(); });
            if (queue.empty()) break;
            backlog -= queue.front().cost();
            row = std::move(queue.front());
            queue.pop_front();
        }
        if (limited) continue;
        if (trigger >= 0 && !flushed) { flush(); flushed=true; }
        const auto k = row.meta.value("k").toString();
        if (k == "iq") retain(std::move(row),true);
        else if (k == "rx" || k == "camera" || k == "pcm" || k == "original") {
            if (!row.image.isNull()) {
                QBuffer jpeg(&row.bytes);
                jpeg.open(QIODevice::WriteOnly);
                if (!row.image.save(&jpeg, "JPEG", continuous ? 72 : 80)) ++lost;
                row.image = {};
            }
            retain(std::move(row),false);
        } else {
            write(row);
            // The reference decoder consumes the original media bytes once.
            // Retries are still recorded with their own radio time and IQ.
            if (k == "packet" && mapping && !row.meta.contains("retry_of")) {
                const auto bytes = row.bytes.left(row.meta.value("n").toInt());
                mapping = reader.read(bytes, [&](AvTrack track, qint64 pts, QByteArrayView) {
                    const int index = track == AvTrack::video ? txIndex++ : -1;
                    const auto sentUs=row.meta.value("sent_us").toInteger(row.time());
                    write({{{"k","block"},{"us",sentUs},{"id",index},{"pts",pts},
                        {"begin",reader.blockBegin()},{"end",reader.blockEnd()},
                        {"packet",row.meta.value("id")}}, {}, {}});
                    if (index >= 0 && wanted(mediaWindow)) {
                        if (!reference.failed) reference.timestamps.emplace_back(pts,sentUs);
                        original.sourceFrame(pts,sentUs);
                    }
                    return true;
                });
                if (mapping && wanted(mediaWindow)) reference.send(bytes);
            }
        }
        if (now()-lastFlush > 500000) { file.flush(); lastFlush = now(); }
    }
    reference.finish();
    original.finish();
    flush();
    if (temp) {
        QFile input(temp->filePath("source.mkv"));
        if (input.open(QIODevice::ReadOnly)) {
            if (input.size() >= liveLimit(settings.mode)) ++lost;
            while (!input.atEnd() && !limited) {
                auto chunk = input.read(MiB);
                if (chunk.isEmpty()) { ++lost; break; }
                write({{{"k","live"},{"us",now()}},chunk,{}});
            }
        } else ++lost;
    }
    if (!source.isEmpty()) {
        const auto sha=hash.get();
        if (sha.isEmpty()) ++lost;
        summary.insert("source_sha256",QString::fromLatin1(sha));
    }
    summary.insert("original_failed",original.failed);
    summary.insert("lost",lost.load());
    summary.insert("limited",limited.load());
    summary.insert("mapping",mapping);
    summary.insert("reference_failed",reference.failed);
    summary.insert("trigger_us",trigger.load());
    summary.insert("records",records);
    summary.insert("k","end");
    digest.addData(json(summary));
    summary.insert("sha256",QString::fromLatin1(digest.result().toHex()));
    write({summary,{},{}},true);
    const bool ok = !ioFailed && file.flush();
    file.close();
    if (!ok || !file.rename(filename)) {
        diagnostics::failure("experiment.write",QStringLiteral("实验记录写入不完整，原接收判定不变。"));
    } else if (limited || lost || reference.failed || original.failed || (video && !mapping)) {
        diagnostics::failure("experiment.partial",QStringLiteral("实验记录有缺失，请核对容量、采样缺口和参考解码状态。"),
            {{"limited",limited.load()},{"lost",lost.load()},{"reference_failed",reference.failed}});
    }
}

void Recorder::start(MediaRequest& media, Options settings, const StreamRequest* stream)
{
    if (settings.mode == Mode::light) return;
    if (directory().isEmpty() || QStorageInfo(directory()).bytesAvailable() < reserveDisk) {
        diagnostics::failure("experiment.start",QStringLiteral("实验目录需要位于 D 盘并至少留出 1 GiB 空间。"));
        return;
    }
    settings.limitMiB = std::clamp(settings.limitMiB,16,8192);
    media.experiment = std::make_shared<Recorder>(media,settings,stream);
}

Recorder::Recorder(const MediaRequest& media, Options settings, const StreamRequest* stream) : s(std::make_unique<State>())
{
    s->settings = settings;
    s->clock.start();
    s->filename = QDir(directory()).filePath(QDateTime::currentDateTimeUtc().toString("yyyyMMdd-hhmmss-zzz-")
        + QUuid::createUuid().toString(QUuid::Id128) + ".pskexp");
    const bool local = !stream || (!stream->capture && !stream->liveInput && !stream->cameraInput);
    if (local && QFileInfo(media.input).isFile()) s->source = QFileInfo(media.input).absoluteFilePath();
    s->video = stream != nullptr;
    s->header = {{"k","header"},{"us",0},{"version",PSKLAB_VERSION},{"run_id",media.runId},
        {"utc",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},{"mode",int(settings.mode)},
        {"iq_mask",int(settings.iqMask)},{"limit_mib",settings.limitMiB},{"initial",configJson(media.link)},
        {"vector_mask",int(settings.vectorTrigger)},{"evm_limit_pct",settings.evmLimit},
        {"cpu",qEnvironmentVariable("PROCESSOR_IDENTIFIER")},{"cores",QThread::idealThreadCount()},
        {"os",QSysInfo::prettyProductName()},{"qt",qVersion()},{"gpu",QString::fromStdString(psk::cudaDevice())},
        {"source_name",QFileInfo(s->source).fileName()},{"source_size",s->source.isEmpty()?0:QFileInfo(s->source).size()},
        {"source",!stream?"file":stream->liveInput?"live":stream->cameraInput?"camera":stream->capture?"fixture":"video"},
        {"height",media.videoHeight},{"fps",media.videoFps},{"codec",int(media.codec)},{"duration_s",media.videoSeconds}};
    if (media.multiplex) s->header.insert("payload_format","m9-mux-1");
    if (stream) {
        s->header.insert("repeat",stream->repeatFile);
        s->header.insert("start_us",stream->mediaStartUs);
        s->header.insert("audio",stream->audio);
        s->header.insert("native",bool(stream->nativePreview));
        s->header.insert("bitrate",stream->bitrateKbps);
        s->header.insert("auto_limit",stream->autoBitrateLimitKbps);
        s->header.insert("workers",stream->workers);
        s->header.insert("capture_rate",stream->captureAudioRate);
        s->header.insert("capture_channels",stream->captureAudioChannels);
        s->header.insert("hardware_input",stream->hardwareInput);
        if (stream->liveInput) {
            s->temp = std::make_unique<QTemporaryDir>(directory()+"/live-XXXXXX");
            if (!s->temp->isValid()) { ++s->lost; s->temp.reset(); }
        }
    }
    s->writer = std::thread([this]{ s->run(); });
}

Recorder::~Recorder() { finish({}); }
QString Recorder::path() const { return s->filename; }
qint64 Recorder::elapsedUs() const { return s->now(); }
QString Recorder::liveCopy() const { return s->temp ? s->temp->filePath("source.mkv") : QString{}; }
qint64 Recorder::liveCopyLimit() const { return liveLimit(s->settings.mode); }
bool Recorder::pictures() const { return s->wanted(mediaWindow); }

std::shared_ptr<psk::PacketIq> Recorder::taps() const
{
    const auto mask = s->wanted(iqWindow) ? s->settings.iqMask : 0;
    if (!mask && !s->settings.vectorTrigger) return {};
    auto iq = std::make_shared<psk::PacketIq>();
    iq->mask = mask;
    if (s->settings.vectorTrigger) iq->meter.emplace();
    return iq;
}

void Recorder::packet(const psk::LinkConfig& link, quint64 revision, quint32 sequence, bool last,
                      const QByteArray& bytes, const psk::Delivery& frame, const std::shared_ptr<psk::PacketIq>& iq,
                      double delayMs, qint64 queuedBytes, qint64 sentUs, qint64 retryOf, qint64 backoffNs)
{
    if (s->limited) return;
    const auto us = s->now();
    const bool valid = frame.valid && frame.finalFrame == last;
    if (!valid && !s->rejected) {
        s->rejected = true;
        if (!s->settings.vectorTrigger) s->trigger = us;
        if (!(s->settings.vectorTrigger & 8)) action(QStringLiteral("首次拒收"),{{"id",qint64(sequence)},{"us",us}});
    }
    if (revision != s->revision) {
        s->revision = revision;
        action(sequence ? QStringLiteral("链路参数生效") : QStringLiteral("首个分组"),
               {{"id",qint64(sequence)},{"link",configJson(link)},{"us",sentUs>=0 ? sentUs : us}});
    }
    QByteArray body = bytes;
    if (valid && !frame.payload.empty())
        body.append(reinterpret_cast<const char*>(frame.payload.data()), frame.payload.size());
    const auto air0 = s->air;
    s->air += frame.samples * 1e6 / link.sampleRate;
    const auto tx=retryOf>=0 ? s->txOffset-bytes.size() : s->txOffset;
    QJsonObject meta{{"k","packet"},{"us",us},{"id",qint64(sequence)},{"revision",number(revision)},{"link",configJson(link)},
        {"last",last},{"n",bytes.size()},{"tx",tx},{"rx",s->rxOffset},{"sample",s->sampleOffset},
        {"sent_us",sentUs>=0 ? sentUs : std::max<qint64>(0,us-qRound64(delayMs*1000))},
        {"air0",air0},{"air",s->air},{"delay_ms",delayMs},{"queued",queuedBytes},{"result",verdict(frame,last)}};
    if (retryOf>=0) meta.insert("retry_of",retryOf);
    if (backoffNs>0) meta.insert("backoff_ns",backoffNs);
    if (iq && iq->meter && iq->meter->energy>0) {
        const auto& v=*iq->meter;
        const double rms=100*std::sqrt(v.error/v.energy);
        QJsonObject metrics{{"rms_pct",rms},{"peak_pct",100*std::sqrt(v.peak*v.count/v.energy)},
            {"count",number(v.count)},{"peak_index",number(v.peakIndex)}};
        if (v.firstWrong) metrics.insert("first_wrong",number(*v.firstWrong));
        unsigned flags=0;
        if (rms>s->settings.evmLimit) flags|=1;
        if (v.firstWrong) flags|=2;
        if (frame.carrier.losses) flags|=4;
        if (!valid) flags|=8;
        flags &= s->settings.vectorTrigger;
        metrics.insert("flags",int(flags));
        // Record the first occurrence of each class. Keep the rolling IQ
        // window centred on the first armed event, including corrected errors.
        const auto fresh=flags & ~s->vectorSeen;
        if (fresh) {
            if (s->trigger<0) s->trigger=us;
            s->vectorSeen|=fresh;
            // One packet can contain e.g. a slip, a bad decision and a later
            // error peak. Give each event its own unambiguous cursor.
            const auto mark=[&](QString name,std::size_t focus) {
                if(!metrics.contains("focus")) metrics.insert("focus",number(focus));
                auto event=metrics;
                event.insert("focus",number(focus));
                action(name,{{"id",qint64(sequence)},{"us",us},{"vector",event}});
            };
            if (fresh&4) {
                auto focus=v.peakIndex;
                for (const auto& p:frame.carrier.points) {
                    if (p.state!=psk::LockState::lost || !p.symbol) continue;
                    const auto k=p.symbol-1;
                    focus=std::min(v.count-1,link.mode==psk::PhysicalLink::singleCarrier ? k-k/9 : k*36);
                    break;
                }
                mark(QStringLiteral("失锁"),focus);
            }
            if (fresh&2) mark(QStringLiteral("码元误判"),*v.firstWrong);
            if (fresh&1) mark(QStringLiteral("EVM 超限"),v.peakIndex);
            if (fresh&8) mark(QStringLiteral("首次拒收"),v.firstWrong.value_or(v.peakIndex));
        }
        meta.insert("vector",metrics);
    }
    s->push({std::move(meta),body,{}});
    s->sampleOffset += frame.samples;
    if (retryOf<0) s->txOffset += bytes.size();
    s->rxOffset += body.size()-bytes.size();
    if (iq && iq->mask) {
        QJsonArray counts;
        for (const auto& node : iq->nodes) counts.append(number(node.size()/2));
        s->push({{{"k","iq"},{"us",us},{"id",qint64(sequence)},{"counts",counts}},iqBytes(*iq),{}});
    }
}

void Recorder::submission(qint64 index, qint64 pts, quint64 count, const QImage& image)
{
    const auto us = s->now();
    QImage picture;
    const QSize box = s->settings.mode == Mode::synchronized ? QSize(384,216) : QSize(640,360);
    if (pictures() && !image.isNull()) picture = image.width() > box.width() || image.height() > box.height()
        ? image.scaled(box,Qt::KeepAspectRatio,Qt::FastTransformation) : image;
    s->push({{{"k","rx"},{"us",us},{"id",index},{"pts",pts},{"presented",number(count)}},{},picture});
}

void Recorder::pcm(qint64 pts, QByteArrayView samples, bool input)
{
    if (pictures()) s->push({{{"k","pcm"},{"pts",pts},{"input",input}},QByteArray(samples.data(),samples.size()),{}});
}

void Recorder::camera(qint64 pts, QByteArrayView pixels, QSize size, bool nv12)
{
    if (!pictures()) return;
    if (s->settings.mode == Mode::synchronized) {
        // Pin the source timestamp before any asynchronous codec or preview work.
        const auto* data = reinterpret_cast<const uchar*>(pixels.data());
        const auto box = size.scaled(320,180,Qt::KeepAspectRatio);
        QImage preview;
        if (nv12) {
            // Render only the preview pixels. Keep both full-size planes unchanged.
            preview = QImage(box,QImage::Format_RGB32);
            const auto* chroma=data+size.width()*size.height();
            for (int y=0;y<box.height();++y) {
                auto* row=reinterpret_cast<QRgb*>(preview.scanLine(y));
                const int sy=y*size.height()/box.height();
                for (int x=0;x<box.width();++x) {
                    const int sx=x*size.width()/box.width();
                    const int yy=298*(data[sy*size.width()+sx]-16);
                    const auto* uv=chroma+(sy/2)*size.width()+(sx&~1);
                    const int u=uv[0]-128,v=uv[1]-128;
                    auto channel=[yy](int c){return std::clamp((yy+c+128)>>8,0,255);};
                    row[x]=qRgb(channel(409*v),channel(-100*u-208*v),channel(516*u));
                }
            }
        } else {
            preview=QImage(data,size.width(),size.height(),size.width()*4,QImage::Format_ARGB32)
                .scaled(box,Qt::IgnoreAspectRatio,Qt::FastTransformation).copy();
        }
        s->push({{{"k","original"},{"pts",pts},{"id",s->cameraIndex++},{"nv12",nv12}}, {},preview});
        if (!s->wanted(iqWindow)) return;
    }
    s->push({{{"k","camera"},{"pts",pts},{"w",size.width()},{"h",size.height()},{"nv12",nv12}},
             QByteArray(pixels.data(),pixels.size()),{}});
}

void Recorder::metrics(const StreamResult& r)
{
    const auto now = s->now();
    if (now-s->lastStats < 100000) return;
    s->lastStats = now;
    s->push({{{"k","stats"},{"us",now},{"encoded",r.media.encodedFrames},{"decoded",r.media.decodedFrames},
        {"packets",number(r.media.frames)},{"rejected",number(r.media.dropped)},{"rx",r.media.recoveredBytes},
        {"gpu_mib",double(r.media.gpuBytes)/MiB},{"peak_queue",number(r.compressedQueuePeakBytes)}},{},{}});
}

void Recorder::resources(const QJsonObject& sample)
{
    // Use the existing stats envelope so previous readers can still open the experiment.
    s->push({{{"k","stats"},{"us",sample.value("us")},{"resources",sample},
        {"decoded",sample.value("decoded")},{"gpu_mib",sample.value("gpu_mib")}},{},{}});
}

void Recorder::action(const QString& name, QJsonObject details)
{
    details.insert("k","event");
    details.insert("name",name);
    s->push({details,{},{}});
}

void Recorder::finish(const MediaResult& media, const StreamResult* result)
{
    if (!s->writer.joinable()) return;
    action(result && result->stopped ? QStringLiteral("手动停止") : QStringLiteral("片段结束"));
    {
        const std::lock_guard guard(s->mutex);
        s->summary = {{"us",s->now()},{"packets",number(media.frames)},{"rejected",number(media.dropped)},
            {"encoded",media.encodedFrames},{"decoded",media.decodedFrames},{"written",media.written},
            {"cancelled",media.cancelled},{"tx_bytes",s->txOffset},{"rx_bytes",s->rxOffset}};
        if (result) {
            s->summary.insert("presented",number(result->presentedFrames));
            s->summary.insert("retries",number(result->retryAttempts));
            s->summary.insert("repaired_packets",number(result->repairedPackets));
            s->summary.insert("preview_drops",number(result->previewDroppedFrames));
            s->summary.insert("max_gap_ms",result->presentationGapMaxMs);
            s->summary.insert("realtime_failures",result->realtimeFailures);
            if (!result->resourceReport.isEmpty()) {
                s->summary.insert("resource_windows",result->resourceReport.value("count"));
                s->summary.insert("stall_count",result->resourceReport.value("stall_count"));
            }
        }
        for (auto& ring:s->recent) {
            while (!ring.empty()) {
                s->backlog+=ring.front().cost();
                s->queue.push_back(std::move(ring.front()));
                ring.pop_front();
            }
        }
        s->closing = true;
    }
    s->wake.notify_one();
    s->writer.join();
    s->temp.reset();
}

// The live input is an independent remux. Decode it locally only after the
// archive digest passes. No network protocol or media path comes from the log.
static bool decodeLive(Archive& archive)
{
    QProcess decoder;
    const auto exe=QStandardPaths::findExecutable("ffmpeg");
    if (exe.isEmpty()) return false;
    // A stream switch can deliver adjacent decoded frames with backwards
    // source PTS. Carry the original input time separately from the strictly
    // increasing JPEG transport index. Do not invent or discard source times.
    decoder.start(exe,{"-v","error","-nostdin","-protocol_whitelist","pipe","-copyts",
        "-threads","3","-f","matroska","-i","pipe:0","-map","0:v:0","-an","-filter_threads","1",
        "-vf","scale=320:180:force_original_aspect_ratio=decrease:force_divisible_by=2,settb=1/1000,setpts=N",
        "-stats_enc_pre:v","pipe:2","-stats_enc_pre_fmt:v","src {n} {tbi} {ptsi}",
        "-fps_mode","passthrough","-enc_time_base:v","1/1000","-c:v","mjpeg","-q:v","6",
        "-threads","2","-f","matroska","pipe:1"});
    if (!decoder.waitForStarted(4000)) return false;
    QElapsedTimer timeout;
    timeout.start();
    RawAvReader frames;
    qint64 bytes=0;
    qint64 lastPts=-1;
    QByteArray stamps;
    auto drain=[&] {
        stamps+=decoder.readAllStandardError();
        return stamps.size()<=4*MiB && timeout.elapsed()<90000 && frames.read(decoder.readAllStandardOutput(),
            [&](AvTrack track,qint64 pts,QByteArrayView image) {
                lastPts=pts;
                bytes+=image.size();
                if (track!=AvTrack::video || bytes>256LL*MiB || image.size()>MiB ||
                    pts!=archive.liveImages.size() || pts>=120000) return false;
                archive.liveImages.emplaceBack(image.data(),image.size());
                return true;
            });
    };
    bool ok=true;
    for (const auto& row:archive.source) {
        const auto data=archive.load(row);
        if (data.fields.value("k")!="live" || data.bytes.size()!=row.bytes ||
            decoder.write(data.bytes)!=data.bytes.size()) {ok=false;break;}
        while (decoder.bytesToWrite()>0) {
            decoder.waitForBytesWritten(50);
            if (decoder.state()==QProcess::NotRunning || !drain()) {ok=false;break;}
        }
        if (!ok) break;
    }
    decoder.closeWriteChannel();
    while (ok && decoder.state()!=QProcess::NotRunning) {
        decoder.waitForFinished(50);
        ok=drain();
    }
    if (!ok) {decoder.kill();decoder.waitForFinished(1000);}
    bool complete=ok && drain() && decoder.exitStatus()==QProcess::NormalExit && decoder.exitCode()==0 &&
        frames.complete() && !archive.liveImages.isEmpty();
    bool damaged=false;
    if (complete) {
        for (const auto& line:stamps.split('\n')) {
            if (line.trimmed().isEmpty()) continue;
            // FFmpeg also reports corrupt input on stderr. Retain good frames
            // only when every JPEG still has its own unambiguous source stamp.
            if (!line.startsWith("src ")) {damaged=true;continue;}
            const auto fields=line.trimmed().split(' ');
            bool valid=false;
            const int id=int(archive.original.size());
            const auto pts=fields.value(3).toLongLong(&valid);
            if (!valid || pts<0 || pts>864000000 || fields.size()!=4 || fields[0]!="src" ||
                fields[1]!=QByteArray::number(id) || fields[2]!="1/1000" || id>=archive.liveImages.size()) {
                complete=false;
                break;
            }
            archive.original.append(Row{pts*1000,0,-1,int(archive.liveImages[id].size()),id,pts});
        }
        complete &= archive.original.size()==archive.liveImages.size();
        std::stable_sort(archive.original.begin(),archive.original.end(),
                         [](const Row& l,const Row& r){return l.pts<r.pts;});
    }
    if (damaged) archive.summary.insert("live_source_damaged",true);
    if (!complete || damaged) diagnostics::failure("experiment.live",complete
        ? QStringLiteral("直播源存在解码错误，已保留能核对时间戳的画面。") : QStringLiteral("直播原始画面提取失败。"),
        {{"frames",int(archive.liveImages.size())},{"last_pts",lastPts},{"decoded_bytes",bytes},
         {"pending",frames.buffered()},{"elapsed_ms",timeout.elapsed()},{"timestamps",int(archive.original.size())},
         {"exit",decoder.exitCode()}});
    return complete;
}

Record Archive::load(const Row& row, bool body) const
{
    if (row.header==-1) return { {}, body?liveImages.value(row.id):QByteArray{} };
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || !file.seek(row.offset)) return {};
    const auto fields = QJsonDocument::fromJson(file.read(row.header)).object();
    return {fields, body ? file.read(row.bytes) : QByteArray{}};
}

std::shared_ptr<Archive> Archive::read(const QString& path)
{
    auto a = std::make_shared<Archive>();
    a->error = QStringLiteral("实验文件格式、完整性或长度校验失败。");
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly) || file.size()>maxDisk || file.read(8)!=magic) return a;
    a->path = path;
    QCryptographicHash digest(QCryptographicHash::Sha256);
    int records = 0;
    while (!file.atEnd() && records < maxRecords) {
        const auto lengths = file.read(8);
        if (lengths.size()!=8) return a;
        const auto h = qFromLittleEndian<quint32>(lengths.constData());
        const auto n = qFromLittleEndian<quint32>(lengths.constData()+4);
        if (!h || h>maxMeta || n>maxBody || h+n>file.size()-file.pos()) return a;
        const auto offset = file.pos();
        const auto meta = file.read(h);
        auto obj = QJsonDocument::fromJson(meta).object();
        const auto k = obj.value("k").toString();
        Row r{obj.value("us").toInteger(-1),offset,int(h),int(n),obj.value("id").toInt(-1)};
        r.pts = obj.value("pts").toInteger(-1);
        r.packet = obj.value("packet").toInt(-1);
        if (r.us<0 || r.us>864000000000LL) return a;
        if (k=="end") {
            const auto checksum=obj.take("sha256").toString().toLatin1();
            digest.addData(json(obj));
            if (n || !file.atEnd() || a->header.isEmpty() || obj.value("records").toInt() != records
                || checksum != digest.result().toHex()) return a;
            obj.insert("sha256",QString::fromLatin1(checksum));
            a->summary = obj;
            const auto byTime = [](const Row& l,const Row& b){return l.us<b.us;};
            for (auto* v : {&a->frames,&a->sender,&a->original,&a->events,&a->stats,&a->resources,&a->audio})
                std::stable_sort(v->begin(),v->end(),byTime);
            if (a->header.value("source")=="live" && !a->source.isEmpty() && a->original.isEmpty()
                && !decodeLive(*a)) {
                a->original.clear();
                a->liveImages.clear();
                a->summary.insert("live_decode_failed",true);
            }
            a->error.clear();
            return a;
        }
        if (!records) {
            if (k!="header" || n) return a;
            a->header = obj;
        } else if (k=="packet") {
            const int sent = obj.value("n").toInt(-1);
            if (sent<0 || sent>int(psk::payloadBytes) || n<quint32(sent) || n-sent>psk::payloadBytes
                || r.id<0 || (!a->packets.isEmpty() && (a->packets.last().id>=r.id || a->packets.last().us>r.us))) return a;
            try { parseConfig(obj.value("link").toObject()); } catch (...) { return a; }
            a->packets.push_back(r);
        } else if (k=="iq") { if (r.id<0 || n>8*MiB) return a; a->iq.insert(r.id,r); }
        else if (k=="rx" || k=="tx" || k=="original") {
            if (n>MiB || r.id<0 || obj.value("pts").toInteger(-1)<0 || obj.value("pts").toInteger()>864000000) return a;
            (k=="rx"?a->frames:k=="original"?a->original:a->sender).push_back(r);
        } else if (k=="block") {
            if (r.id>=0) a->videoBlocks.insert(r.pts,static_cast<int>(a->blocks.size()));
            a->blocks.push_back(r);
        }
        else if (k=="pcm") {
            if (n>MiB || r.pts < -10000 || r.pts>864000000) return a;
            a->audio.push_back(r);
            if (!obj.value("input").toBool()) {
                if (n%playbackFrameBytes!=0) return a;
                a->decodedAudio.push_back(r);
            }
        }
        else if (k=="camera" || k=="live") a->source.push_back(r);
        else if (k=="event") { if (a->events.size()>10000) return a; a->events.push_back(r); }
        else if (k=="stats") {
            if (obj.value("resources").isObject()) a->resources.push_back(r);
            else a->stats.push_back(r);
        }
        else return a;
        digest.addData(lengths);
        digest.addData(meta);
        const auto body = file.read(n);
        if (body.size()!=n) return a;
        digest.addData(body);
        ++records;
    }
    return a;
}

int Archive::referenceAt(qint64 pts) const
{
    if (original.isEmpty()) return -1;
    auto it=std::lower_bound(original.cbegin(),original.cend(),pts,[](const Row& r,qint64 t){return r.pts<t;});
    if (liveImages.isEmpty()) return it==original.cend() || it->pts!=pts ? -1 : int(it-original.cbegin());
    // A 30 Hz live source can produce a 120 Hz encoded track. Retain the
    // original frame's own timestamp; never label duplicates as new captures.
    if (it!=original.cbegin() && (it==original.cend() || pts-(it-1)->pts<=it->pts-pts)) --it;
    return std::abs(it->pts-pts)<=80 ? int(it-original.cbegin()) : -1;
}

int Archive::packetForFrame(qint64 pts) const
{
    // Encoded video has no B frames. Match its PTS, not the ordinal of decoded images.
    const int index = videoBlocks.value(pts,-1);
    return index<0 ? -1 : blocks[index].packet;
}
} // namespace m8
