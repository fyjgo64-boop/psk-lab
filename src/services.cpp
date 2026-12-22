#include "services.hpp"
#include "diagnostics.hpp"
#include "psklab/resources.hpp"
#include "psklab/eye.hpp"

#include <QBuffer>
#include <limits>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPainter>
#include <QProcess>
#include <QStandardPaths>
#include <QThread>
#include <QTemporaryDir>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <deque>
#include <stdexcept>

namespace mux {
namespace {

constexpr int header = 24;
constexpr int chunk = int(psk::payloadBytes) - header;
constexpr int pcmBytes = 320; // 20 ms of mono, signed 16-bit LE at 8 kHz
constexpr int width = 192, height = 108;
constexpr int deadlines[] = {100,120,350,1000}; // ms, applies to queued fragments
constexpr int limits[] = {12,12,96,160};          // packets per service
constexpr int history = 512;
using Bytes = std::vector<std::uint8_t>;

struct Message {
    int service;
    quint32 id;
    qint64 us;
    QByteArray data;
    int part = 0;

    int count() const { return (int(data.size()) + chunk - 1) / chunk; }
    qint64 queuedBytes() const { return data.size()-part*chunk+(count()-part)*header; }
    QByteArray packet() const
    {
        QByteArray bytes(header,0);
        bytes[0]='M'; bytes[1]='9'; bytes[2]=1; bytes[3]=char(service);
        qToBigEndian(id,bytes.data()+4);
        qToBigEndian(us,bytes.data()+8);
        qToBigEndian<quint16>(quint16(part),bytes.data()+16);
        qToBigEndian<quint16>(quint16(count()),bytes.data()+18);
        qToBigEndian<quint32>(quint32(data.size()),bytes.data()+20);
        bytes.append(QByteArrayView(data).sliced(part*chunk).first(std::min<qsizetype>(chunk,data.size()-part*chunk)));
        return bytes;
    }
};

struct Envelope {
    int service = 0;
    quint32 id = 0;
    qint64 us = 0;
    int part = 0, parts = 0, size = 0;

    bool read(QByteArrayView bytes)
    {
        if (bytes.size() <= header || bytes.size() > int(psk::payloadBytes)
            || bytes.first(2) != "M9" || bytes[2] != 1 || quint8(bytes[3]) >= services) return false;
        const auto* p = bytes.data();
        service = p[3];
        id = qFromBigEndian<quint32>(p+4);
        us = qFromBigEndian<qint64>(p+8);
        part = qFromBigEndian<quint16>(p+16);
        parts = qFromBigEndian<quint16>(p+18);
        const auto length = qFromBigEndian<quint32>(p+20);
        if (!length || length > 64000 || us < 0 || part >= parts) return false;
        size = int(length);
        return parts == (size+chunk-1)/chunk && bytes.size() == header+std::min(chunk,size-part*chunk);
    }
};

// Separate, strictly in-order reassembly at the receiver. A gap cannot splice
// two JPEG frames or deliver a partially recovered file as an intact one.
struct Assembly {
    Envelope first;
    int next = 0;
    QByteArray data;
    bool append(const Envelope& e, QByteArrayView bytes)
    {
        if (e.part == 0) {
            first = e;
            data.clear();
            next = 0;
        }
        if (e.id != first.id || e.us != first.us || e.part != next || first.size != e.size) return false;
        data.append(bytes.sliced(header));
        return ++next == e.parts && data.size() == e.size;
    }
};

QByteArray jpeg(const QImage& image)
{
    QByteArray bytes;
    QBuffer file(&bytes);
    if (!file.open(QIODevice::WriteOnly) || !image.save(&file,"JPEG",72) || bytes.size() > 64000)
        throw std::runtime_error("JPEG encoding failed");
    return bytes;
}

QByteArray testPicture(quint32 index)
{
    QImage image(width,height,QImage::Format_RGB32);
    image.fill(QColor("#13293b"));
    QPainter p(&image);
    p.setPen(QColor("#284b63"));
    for (int x=0;x<width;x+=12) p.drawLine(x,0,x,height);
    for (int y=0;y<height;y+=12) p.drawLine(0,y,width,y);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor("#43e3cc"));
    const double t = index * .16;
    p.drawEllipse(QPointF(96+72*std::sin(t),54+31*std::sin(t*2)),13,13);
    p.setPen(Qt::white);
    p.drawText(8,18,QStringLiteral("PSK   %1").arg(index,5,10,QLatin1Char('0')));
    p.end();
    return jpeg(image);
}

QByteArray extract(const QString& path, const QStringList& args, const std::atomic_bool& stop, bool optional)
{
    QProcess proc;
    const auto exe = QStandardPaths::findExecutable("ffmpeg");
    if (exe.isEmpty()) throw std::runtime_error("FFmpeg unavailable");
    proc.start(exe, QStringList{"-v","error","-nostdin","-protocol_whitelist","file","-threads","2",
        "-i",path,"-t","4"} + args + QStringList{"pipe:1"});
    QElapsedTimer clock;
    clock.start();
    if (!proc.waitForStarted(5000)) throw std::runtime_error("FFmpeg failed to start");
    while (!proc.waitForFinished(40) && proc.state()!=QProcess::NotRunning) {
        if (stop || clock.elapsed()>15000) {
            proc.kill();
            proc.waitForFinished();
            if (stop) return {};
            throw std::runtime_error("FFmpeg decode timeout");
        }
    }
    if (proc.exitStatus()!=QProcess::NormalExit || proc.exitCode()!=0) {
        if (optional) return {};
        throw std::runtime_error("Cannot decode local video");
    }
    return proc.readAllStandardOutput();
}

struct Sources {
    QVector<QByteArray> pictures;
    QByteArray audioTrack, file;
    qsizetype filePosition = 0;

    void open(const Input& input, const std::atomic_bool& stop, Snapshot& state)
    {
        if (!input.dataFile.isEmpty()) {
            QFile data(input.dataFile);
            if (!QFileInfo(data).isFile() || !data.open(QIODevice::ReadOnly)
                || data.size()<1 || data.size()>16*1024*1024)
                throw std::runtime_error("Data file must be readable and 1 byte to 16 MiB");
            file = data.read(16*1024*1024+1);
            if (file.size()!=data.size() || file.size()>16*1024*1024)
                throw std::runtime_error("Data file read failed");
        }
        state.source = QStringLiteral("动态测试图 + 扫频音");
        if (input.movie.isEmpty()) return;
        if (!QFileInfo(input.movie).isFile()) throw std::runtime_error("Expected a local movie");
        const auto path = QFileInfo(input.movie).absoluteFilePath();
        auto raw = extract(path, {"-an","-vf","fps=10,scale=192:108:force_original_aspect_ratio=decrease,pad=192:108:(ow-iw)/2:(oh-ih)/2",
            "-frames:v","40","-pix_fmt","rgb24","-f","rawvideo"},stop,false);
        if (stop) return;
        constexpr int frameBytes = width*height*3;
        if (raw.isEmpty() || raw.size()%frameBytes) throw std::runtime_error("No complete video frames");
        for (int i=0;i<raw.size();i+=frameBytes)
            pictures.push_back(jpeg(QImage(reinterpret_cast<const uchar*>(raw.constData()+i),width,height,width*3,QImage::Format_RGB888)));
        audioTrack = extract(path,{"-vn","-ac","1","-ar","8000","-f","s16le"},stop,true);
        const auto bytes = pictures.size()*5*pcmBytes;
        if (audioTrack.size()<pcmBytes) audioTrack.clear();
        else audioTrack.resize(bytes,0);
        state.source = QStringLiteral("本机片段 %1 s 循环 · %2").arg(pictures.size()/10.,0,'f',1)
            .arg(audioTrack.isEmpty()?QStringLiteral("无可用音轨，使用扫频音"):QStringLiteral("原音轨"));
    }

    QByteArray generate(int s, quint32 id, qint64 us, const Settings& opt)
    {
        if (s==telemetry) {
            QByteArray b(12,0);
            // A simulated sensor and a real process observation share the same timestamp.
            const auto temp = qRound(100*(24+2.2*std::sin(us*1.e-6)+(opt.alarm?18:0)));
            qToBigEndian<qint32>(temp,b.data());
            qToBigEndian<quint64>(psk::workingSet().current,b.data()+4);
            return b;
        }
        if (s==video) return pictures.isEmpty() ? testPicture(id) : pictures[id%pictures.size()];
        if (s==audio) {
            if (!audioTrack.isEmpty()) return audioTrack.mid(id%(audioTrack.size()/pcmBytes)*pcmBytes,pcmBytes);
            QByteArray b(pcmBytes,0);
            for (int i=0;i<pcmBytes/2;++i) {
                const double t = ((id%50)*160+i)/8000.;
                qToLittleEndian<qint16>(qint16(6400*std::sin(2*psk::pi*(300*t+400*t*t))),b.data()+2*i);
            }
            return b;
        }
        if (!file.isEmpty()) {
            const auto b = file.mid(filePosition,chunk);
            filePosition += b.size();
            return b;
        }
        QByteArray b(chunk,0);
        for (int i=0;i<chunk;++i) b[i]=char((id*73+i*31)&255);
        return b;
    }
};

using Queues = std::array<std::deque<Message>,services>;

struct Arbiter {
    int cursor = 0;
    int choose(const Queues& queues, Policy policy)
    {
        if (policy == Policy::arrival) {
            int oldest = -1;
            for (int s=0;s<services;++s)
                if (!queues[s].empty() && (oldest<0 || queues[s].front().us < queues[oldest].front().us)) oldest=s;
            return oldest;
        }
        // Service real-time datagrams first, then alternate video and bulk.
        int start = 0;
        if (policy == Policy::realtime) {
            if (!queues[telemetry].empty()) return telemetry;
            if (!queues[audio].empty()) return audio;
            start = video;
        }
        for (int i=0;i<services-start;++i) {
            if (cursor<start || cursor>=services) cursor=start;
            const int s = cursor++;
            if (!queues[s].empty()) return s;
        }
        return -1;
    }
};

QJsonObject configuration(const Settings& c)
{
    return {{"link",m8::configJson(c.link)},{"policy",int(c.policy)},{"sensor_hz",c.sensorHz},
            {"alarm",c.alarm},{"audio",c.pcm},{"video",c.picture},{"background_kbps",c.backgroundKbps}};
}

void addPoint(QVector<QPointF>& line, double x, double y)
{
    if (line.size()>=history) line.removeFirst();
    line.push_back({x,y});
}

struct Receiver {
    std::array<Assembly,services> buffers;
    std::array<std::deque<double>,services> delays;
    QByteArray file, sound;
    quint32 fileNext = 0;
    qint64 pcmEnd = -1;
    bool fileBroken = false;

    void accept(const Bytes& payload, Snapshot& snap, const QByteArray& reference)
    {
        const QByteArrayView bytes(reinterpret_cast<const char*>(payload.data()),qsizetype(payload.size()));
        Envelope e;
        if (!e.read(bytes)) throw std::runtime_error("Invalid service header");
        auto& c = snap.flow[e.service];
        ++c.good;
        const double latency = (snap.now-e.us/1e6)*1000;
        auto& samples = delays[e.service];
        samples.push_back(latency);
        if (samples.size()>history) samples.pop_front();
        addPoint(snap.delays[e.service],snap.now,latency);
        if (latency>deadlines[e.service]) ++c.late;
        auto& assembly = buffers[e.service];
        if (!assembly.append(e,bytes)) return;
        const auto& data = assembly.data;
        if (e.service == telemetry) {
            if (data.size()!=12) throw std::runtime_error("Invalid sensor message");
            snap.temperature = qFromBigEndian<qint32>(data.constData())/100.;
            snap.memoryMiB = qFromBigEndian<quint64>(data.constData()+4)/1048576.;
            snap.reading = e.id;
            snap.sensorDelay = latency;
            snap.receivedAt = snap.now;
            addPoint(snap.sensor,snap.now,snap.temperature);
        } else if (e.service == video) {
            auto image = QImage::fromData(data,"JPEG");
            if (image.size()!=QSize(width,height)) throw std::runtime_error("Invalid picture");
            snap.frame = image;
            snap.frameAt = snap.now;
        } else if (e.service == audio) {
            if (data.size()!=pcmBytes) throw std::runtime_error("Invalid audio block");
            snap.pcm.clear();
            for (int i=0;i<pcmBytes/2;++i)
                snap.pcm.append({i/8.,qFromLittleEndian<qint16>(data.constData()+2*i)/32768.});
            // Keep the last 30 seconds. Gaps on the source timeline are silence.
            constexpr int capacity = 30*8000*2;
            auto gap = std::clamp<qint64>((e.us-std::max<qint64>(0,pcmEnd))*8/1000,0,capacity/2);
            sound.append(QByteArray(gap*2,0));
            sound.append(data);
            if (sound.size()>capacity) sound.remove(0,sound.size()-capacity);
            pcmEnd=e.us+20000;
        } else if (!reference.isEmpty()) {
            if (e.id!=fileNext++) fileBroken=true;
            if (!fileBroken) {
                file.append(data);
                if (file.size()==reference.size()) snap.fileDone=file==reference;
            }
        }
        ++c.complete;
        c.bytes+=data.size();
    }

    void summarize(Snapshot& snap) const
    {
        for (int s=0;s<services;++s) {
            if (delays[s].empty()) continue;
            auto sample = delays[s];
            const auto at = sample.begin()+((sample.size()*95+99)/100-1);
            std::nth_element(sample.begin(),at,sample.end());
            snap.flow[s].delay95=*at;
        }
    }
};

QByteArray wave(const QByteArray& pcm)
{
    if (pcm.isEmpty()) return {};
    QByteArray b("RIFF");
    const auto word = [&](quint32 v, int size=4) {
        char bytes[4];
        qToLittleEndian(v,bytes);
        b.append(bytes,size);
    };
    word(36+quint32(pcm.size()));
    b.append("WAVEfmt ");
    word(16); word(1,2); word(1,2); word(8000); word(16000); word(2,2); word(16,2);
    b.append("data");
    word(quint32(pcm.size()));
    return b+pcm;
}

void measureNoise(Snapshot& snap, const psk::Signal& samples, const psk::LinkConfig& cfg)
{
    // Capture the actual additive term, excluding deterministic echoes and
    // multiplicative fading. Use the model sigma, not a fitted sample variance.
    snap.noiseSampleRate=cfg.sampleRate;
    if (!cfg.noise) {
        snap.expectedPower=snap.noisePower=0;
        snap.noiseCount=0;
        snap.density.clear();
        snap.spectrum.clear();
        return;
    }
    snap.expectedPower=std::pow(10.,-cfg.sampleSnrDb/10.);
    snap.noiseCount=int(samples.size());
    const double sigma=std::sqrt(snap.expectedPower/2);
    std::array<int,32> counts{};
    snap.noisePower=0;
    for (auto x:samples) {
        const int bin=int(std::floor((x.real()/sigma+4)*4));
        if (bin>=0 && bin<int(counts.size())) ++counts[bin];
        snap.noisePower+=std::norm(x);
    }
    snap.noisePower/=snap.noiseCount;
    snap.density.clear();
    for (int i=0;i<int(counts.size());++i)
        snap.density.append({(i+.5)*.25-4,counts[i]*4./snap.noiseCount});

    // Two-sided Welch PSD of complex noise, Hann, 50% overlap, no doubling.
    constexpr int n=256;
    std::array<double,n> power{},w{};
    double sumW2=0;
    for (int i=0;i<n;++i) {
        w[i]=.5-.5*std::cos(2*psk::pi*i/(n-1));
        sumW2+=w[i]*w[i];
    }
    int blocks=0;
    psk::Signal data(n);
    for (int start=0;start+n<=snap.noiseCount;start+=n/2) {
        for (int i=0;i<n;++i) data[i]=w[i]*samples[start+i];
        psk::fft(data);
        for (int i=0;i<n;++i) power[i]+=std::norm(data[(i+n/2)%n]);
        ++blocks;
    }
    snap.spectrum.clear();
    for (int i=0;i<n && blocks;++i) {
        const double density=power[i]/(blocks*cfg.sampleRate*sumW2);
        snap.spectrum.append({(i-n/2)*cfg.sampleRate/n/1e6,10*std::log10(std::max(1.e-30,density))});
    }
}

QByteArray report(const Snapshot& snap, const QJsonArray& changes, qint64 truncated)
{
    QJsonArray rows;
    for (int s=0;s<services;++s) {
        const auto& c=snap.flow[s];
        QJsonArray delays;
        for (auto p:snap.delays[s]) delays.append(QJsonArray{p.x(),p.y()});
        rows.append(QJsonObject{{"service",serviceName(s)},{"generated",c.offered},{"tx",c.dispatched},
            {"valid",c.good},{"rejected",c.dispatched-c.good},{"queue_drop",c.discarded},{"queued",c.waiting},
            {"late",c.late},{"complete_messages",c.complete},{"delivered_bytes",c.bytes},
            {"net_kbps",snap.now>0?c.bytes*.008/snap.now:0},{"wire_bits",c.bits},{"wire_errors",c.errors},
            {"delay_p95_ms",c.good ? QJsonValue(c.delay95) : QJsonValue::Null},{"recent_delay_s_ms",delays}});
    }
    QJsonArray sensor, gain, density, psd;
    for (auto p:snap.sensor) sensor.append(QJsonArray{p.x(),p.y()});
    for (auto p:snap.gain) gain.append(QJsonArray{p.x(),p.y()});
    for (auto p:snap.density) density.append(QJsonArray{p.x(),p.y()});
    for (auto p:snap.spectrum) psd.append(QJsonArray{p.x(),p.y()});
    return QJsonDocument(QJsonObject{{"schema","psklab-m9-1"},{"duration_s",snap.now},{"busy_s",snap.busy},
        {"wall_s",snap.wall},{"services",rows},{"settings_history",changes},{"history_dropped",truncated},
        {"carrier_history",carrierSummary(snap.carrierHistory)},
        {"recent_sensor_s_degC",sensor},{"recent_fading_s_db",gain},{"file_verified",snap.fileDone},
        {"noise",QJsonObject{{"power",snap.noisePower},{"expected_power",snap.expectedPower},{"samples",snap.noiseCount},
                            {"fs",snap.noiseSampleRate},{"i_pdf",density},{"psd_mhz_db_hz",psd}}},
        {"source",snap.source},{"error",snap.error}}).toJson();
}

} // namespace

QString serviceName(int s)
{
    static const QStringList names{QStringLiteral("遥测"),QStringLiteral("音频"),QStringLiteral("视频"),QStringLiteral("后台数据")};
    return names.value(s);
}

QString describePayload(QByteArrayView packet)
{
    Envelope e;
    if (!e.read(packet)) return QStringLiteral("无效的 M9 分组");
    auto text = QStringLiteral("%1 #%2  ·  分片 %3/%4  ·  产生 %5 ms")
        .arg(serviceName(e.service)).arg(e.id).arg(e.part+1).arg(e.parts).arg(e.us/1000.,0,'f',1);
    if (e.service==telemetry && e.size==12)
        text += QStringLiteral("\n%1 °C   ·   进程 %2 MiB").arg(qFromBigEndian<qint32>(packet.data()+header)/100.)
            .arg(qFromBigEndian<quint64>(packet.data()+header+4)/1048576.,0,'f',1);
    return text;
}

Result simulate(const Input& input, const ReadSettings& settings, const Observer& publish,
                const std::atomic_bool& stop, bool paced)
{
    Result result;
    auto& snap = result.last;
    Sources sources;
    Receiver rx;
    MediaRequest media;
    media.multiplex = true;
    MediaResult metrics;
    QJsonArray changes;
    qint64 truncated = 0;
    try {
        sources.open(input,stop,snap);
        if (stop) return result;
        snap.settings = settings();
        media.link = snap.settings.link;
        m8::Recorder::start(media,input.recording);
        if (media.experiment) snap.experiment = media.experiment->path();
        else if (input.recording.mode!=m8::Mode::light) throw std::runtime_error("M8 recorder unavailable");
        Queues queues;
        qint64 queuedBytes=0;
        Arbiter arbiter;
        std::array<quint32,services> serial{};
        std::array<qint64,services> release{};
        std::array<int,services> period{};
        QElapsedTimer clock;
        clock.start();
        auto previous = std::numeric_limits<quint64>::max();
        double refresh = 0, nextNoise = 0;
        std::array<double,services> nextSymbol{};
        const auto pace = [&] {
            if (paced) {
                while (!stop) {
                    const auto remaining = qRound64(snap.now*1e6) - clock.nsecsElapsed()/1000;
                    if (remaining<=0) break;
                    QThread::usleep(static_cast<unsigned long>(std::min<qint64>(remaining,5000)));
                }
            }
            snap.wall=clock.nsecsElapsed()/1.e9;
        };
        while (!stop && (!input.seconds || qRound64(snap.now*1e6) < qint64(input.seconds)*1000000)) {
            const auto opt=settings();
            const auto now=qRound64(snap.now*1e6);
            auto link=opt.link;
            link.radio.startSeconds=snap.now;
            if (opt.revision!=previous) {
                if (opt.sensorHz<0 || opt.sensorHz>100 || opt.backgroundKbps<0 || opt.backgroundKbps>20000
                    || link.sampleRate<125000 || link.sampleRate>32e6) throw std::invalid_argument("invalid M9 rate");
                const int updated[] = {opt.sensorHz?1000000/opt.sensorHz:0,opt.pcm?20000:0,opt.picture?100000:0,
                    opt.backgroundKbps?chunk*8000/opt.backgroundKbps:0};
                for (int s=0;s<services;++s) {
                    if (period[s]!=updated[s]) release[s]=now;
                    period[s]=updated[s];
                }
                auto entry=configuration(opt);
                entry.insert("at_us",now);
                entry.insert("sequence",qint64(metrics.frames));
                if (changes.size()>=256) {changes.removeFirst(); ++truncated;}
                changes.append(entry);
                if (media.experiment) media.experiment->action(QStringLiteral("多业务设置"),entry);
                nextNoise=0;
                nextSymbol.fill(0);
                snap.symbols={};
                snap.picturePacket={};
                snap.latestService=-1;
                previous=opt.revision;
            }
            snap.settings=opt;
            // All four sources evolve on the same simulation clock, including
            // while another service owns the radio. No parallel air intervals.
            qint64 wake=now+10000;
            for (int s=0;s<services;++s) {
                auto& c=snap.flow[s];
                auto& q=queues[s];
                while (!q.empty() && (!period[s] || now-q.front().us >= deadlines[s]*1000)) {
                    const auto count=q.front().count()-q.front().part;
                    queuedBytes-=q.front().queuedBytes();
                    c.waiting-=count;
                    c.discarded+=count;
                    q.pop_front();
                }
                if (!period[s] || (s==bulk && !sources.file.isEmpty() && sources.filePosition==sources.file.size())) continue;
                while (release[s]<=now) {
                    const auto time=release[s];
                    release[s]+=period[s];
                    const auto id=serial[s]++;
                    auto bytes=sources.generate(s,id,time,opt);
                    if (bytes.isEmpty()) break;
                    Message message{s,id,time,std::move(bytes)};
                    const auto count=message.count();
                    c.offered+=count;
                    if (c.waiting+count>limits[s] || now-time>=deadlines[s]*1000) c.discarded+=count;
                    else {
                        c.waiting+=count;
                        queuedBytes+=message.queuedBytes();
                        q.push_back(std::move(message));
                    }
                }
                if (release[s]>now) wake=std::min(wake,release[s]);
            }
            const int s=arbiter.choose(queues,opt.policy);
            if (s<0) {
                snap.now=wake/1e6;
                pace();
            } else {
                auto& message=queues[s].front();
                const auto bytes=message.packet();
                queuedBytes-=bytes.size();
                const auto us=message.us;
                const bool pictureEnd=s==video && message.part+1==message.count();
                if (++message.part==message.count()) queues[s].pop_front();
                auto& c=snap.flow[s];
                ++c.dispatched;
                --c.waiting;
                const auto seq=static_cast<quint32>(metrics.frames);
                const auto* p=reinterpret_cast<const std::uint8_t*>(bytes.constData());
                auto iq=media.experiment?media.experiment->taps():nullptr;
                const auto sentUs=media.experiment?media.experiment->elapsedUs():-1;
                psk::Signal noise;
                auto trace=input.symbolView && (pictureEnd || snap.now>=nextSymbol[s])
                    ?std::make_shared<psk::SymbolTrace>():nullptr;
                const auto frame=psk::transmit(link,{p,p+bytes.size()},seq,false,
                    {input.monitor.get(),psk::SignalSource::multiplex,false,nullptr,iq.get(),snap.now>=nextNoise?&noise:nullptr,trace.get()});
                if (trace) {
                    snap.symbols[s]={trace,0,opt.revision,false,{},snap.now,serviceName(s)+" · 实采"};
                    snap.latestService=s;
                    nextSymbol[s]=snap.now+.1;
                }
                if (!noise.empty()) {
                    measureNoise(snap,noise,link);
                    nextNoise=snap.now+.25;
                }
                const double interval=frame.samples/link.sampleRate;
                snap.carrierHistory.append(seq,frame.carrier,frame.valid && !frame.finalFrame);
                if(input.monitor) input.monitor->recordCarrier(psk::SignalSource::multiplex,seq,
                    frame.carrier,frame.valid && !frame.finalFrame);
                const auto gain=link.radio.gain(link.seed);
                addPoint(snap.gain,snap.now,20*std::log10(std::max(1e-8,std::abs(gain))));
                snap.busy+=interval;
                snap.now+=interval;
                pace();
                c.bits+=frame.wireBits;
                c.errors+=frame.bitErrors;
                ++metrics.frames;
                metrics.bits+=frame.wireBits;
                metrics.errors+=frame.bitErrors;
                if (media.experiment) {
                    media.experiment->packet(link,opt.revision,seq,false,bytes,frame,iq,
                        (snap.now-us/1e6)*1000,queuedBytes,sentUs);
                }
                if (frame.valid && !frame.finalFrame) {
                    const auto before=snap.frameAt;
                    rx.accept(frame.payload,snap,sources.file);
                    if (trace && snap.frameAt!=before) {
                        snap.picturePacket=snap.symbols[video];
                        snap.picturePacket.focusPayloadByte=int(bytes.size())-1;
                        snap.picturePacket.source=QString("JPEG %1 ms · 末包实采").arg(qRound(snap.frameAt*1000));
                    }
                } else {
                    ++metrics.dropped;
                    diagnostics::packetRejected(media,nullptr,link,opt.revision,seq,false,bytes,frame,metrics.dropped);
                }
            }
            if (publish && snap.wall>=refresh) {
                rx.summarize(snap);
                publish(snap);
                refresh=snap.wall+.1;
            }
        }
        if (snap.fileDone) result.receivedFile=rx.file;
        result.receivedAudio=wave(rx.sound);
    } catch (const std::exception& e) {
        snap.error=QString::fromUtf8(e.what());
    }
    rx.summarize(snap);
    if (media.experiment) {
        media.experiment->finish(metrics);
        if (!QFileInfo::exists(snap.experiment)) snap.error+=QStringLiteral(" M8 记录未能保存。");
    }
    qint64 dropped=0;
    for (const auto& flow:snap.flow) dropped+=flow.discarded;
    diagnostics::servicesFinished(media,metrics,dropped,snap.error);
    result.report=report(snap,changes,truncated);
    return result;
}

int checkServices(const QString& movie, const QString& destination)
{
    const std::atomic_bool stop{false};
    Settings opt;
    opt.link.mode=psk::PhysicalLink::adaptiveOfdm;
    opt.link.sampleRate=4e6;
    opt.link.sampleSnrDb=37;
    Input input;
    input.monitor=std::make_shared<psk::SignalMonitor>();
    input.monitor->setActive(true);
    input.movie=movie;
    input.seconds=2;
    const auto run=[&]{return simulate(input,[&]{return opt;},{},stop,false);};
    const auto sound=run();
    const auto captured=input.monitor->latest(psk::SignalSource::multiplex);
    if (!captured || captured->decisions.empty() || captured->waveforms.empty()) return 16;
    if (!sound.last.error.isEmpty() || sound.last.sensor.isEmpty() || sound.last.frame.isNull()
        || sound.receivedAudio.size()!=44+100*pcmBytes || !sound.receivedAudio.startsWith("RIFF")) return 2;
    if (sound.last.flow[telemetry].complete!=20 || sound.last.flow[video].complete!=20
        || sound.last.flow[audio].complete!=100 || sound.last.flow[bulk].complete!=200) return 3;
    double integrated=0, area=0;
    for (const auto& p:sound.last.spectrum) integrated+=std::pow(10.,p.y()/10.)*sound.last.noiseSampleRate/256;
    for (const auto& p:sound.last.density) area+=p.y()*.25;
    if (std::abs(integrated/sound.last.expectedPower-1)>.12 || std::abs(area-1)>.01 ||
        std::abs(sound.last.noisePower/sound.last.expectedPower-1)>.12) return 11;
    const auto base=m8::directory();
    if (base.isEmpty()) return 12;
    QTemporaryDir folder(base+"/m9-file-XXXXXX");
    if (!folder.isValid()) return 12;
    QFile fixture(folder.filePath("payload.bin"));
    const QByteArray original=QByteArray("sample\0",7).repeated(563);
    if (!fixture.open(QIODevice::WriteOnly|QIODevice::NewOnly) || fixture.write(original)!=original.size()) return 13;
    fixture.close();
    const auto originalMovie=input.movie;
    input.movie.clear();
    input.dataFile=fixture.fileName();
    input.seconds=1;
    const auto transfer=run();
    if (!transfer.last.fileDone || transfer.receivedFile!=original || transfer.last.flow[bulk].complete!=4) return 14;
    input.monitor->clear(psk::SignalSource::multiplex);
    opt.link.mode=psk::PhysicalLink::singleCarrier;
    const auto single=run();
    const auto tapped=input.monitor->latest(psk::SignalSource::multiplex);
    if (!tapped || !single.last.fileDone || single.receivedFile!=original) return 17;
    psk::EyeWindow eye;
    eye.update(*tapped,psk::EyeStage::decision,false,true,false);
    if (eye.traces().empty() || !eye.measure().height || !eye.measure().decisionMargin) return 18;
    opt.link.mode=psk::PhysicalLink::adaptiveOfdm;
    opt.link.sampleSnrDb=-10;
    const auto damaged=run();
    if (!damaged.last.error.isEmpty() || damaged.last.fileDone || !damaged.receivedFile.isEmpty() ||
        !damaged.last.flow[bulk].dispatched) return 15;
    input.movie=originalMovie;
    input.dataFile.clear();
    // A missing first or middle fragment must not be filled from another message.
    Assembly assembly;
    Message message{video,42,12,QByteArray(chunk*2+4,'A')};
    Envelope e;
    for (int i:{0,2}) {
        message.part=i;
        const auto b=message.packet();
        if (!e.read(b) || assembly.append(e,b)) return 4;
    }
    if (e.read(QByteArray(24,'M'))) return 5;
    opt.link.sampleSnrDb=-10;
    input.seconds=1;
    const auto weak=run();
    if (!weak.last.error.isEmpty() || !weak.last.frame.isNull() || !weak.last.sensor.isEmpty()
        || !weak.receivedAudio.isEmpty() || !weak.last.flow[telemetry].dispatched) return 6;
    opt.link.sampleSnrDb=37;
    opt.link.sampleRate=500000;
    opt.backgroundKbps=6000;
    input.seconds=3;
    QJsonArray runs;
    runs.append(QJsonDocument::fromJson(sound.report).object());
    runs.append(QJsonDocument::fromJson(weak.report).object());
    qint64 baseline=0;
    for (auto policy : {Policy::arrival,Policy::roundRobin,Policy::realtime}) {
        opt.policy=policy;
        const auto test=run();
        const auto& state=test.last;
        if (!state.error.isEmpty() || state.busy>state.now+1e-6 || state.now<3
            || !state.flow[bulk].discarded) return 7;
        for (const auto& c:state.flow) {
            if (c.offered!=c.dispatched+c.discarded+c.waiting || c.good>c.dispatched || c.waiting<0) return 8;
        }
        if (policy==Policy::arrival) baseline=state.flow[telemetry].complete;
        if (policy==Policy::realtime && (state.flow[telemetry].complete<=baseline ||
            state.flow[telemetry].delay95>60 || !state.flow[audio].complete)) return 9;
        runs.append(QJsonDocument::fromJson(test.report).object());
    }
    if (!destination.isEmpty()) {
        QFile file(destination);
        const auto data=QJsonDocument(runs).toJson();
        if (!file.open(QIODevice::WriteOnly|QIODevice::NewOnly) || file.write(data)!=data.size()) return 10;
    }
    return 0;
}

} // namespace mux
