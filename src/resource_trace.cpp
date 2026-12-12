#include "resource_trace.hpp"

#include "av_playback.hpp"
#include "av_container.hpp"
#include "experiment.hpp"
#include "live_page.hpp"
#include "system_probe.hpp"

#include <QFuture>
#include <QThread>
#include <QTimer>
#include <QtConcurrentRun>
#include <algorithm>

namespace resources {

void Intervals::begin(int fps)
{
    *this = {};
    thresholdNs = std::max<qint64>(50000000,2500000000LL/std::max(1,fps));
}

void Intervals::observe(qint64 now,qint64 previous)
{
    const auto gap=now-previous;
    if (gap>maxNs) { maxNs=gap; endedNs=now; }
    if (gap>=thresholdNs) ++gaps;
}

struct Trace::State {
    QElapsedTimer clock;
    QTimer heartbeat;
    qint64 previousBeat=0, lateUs=0;
    std::shared_ptr<SystemProbe> probe=std::make_shared<SystemProbe>();
    QFuture<QJsonObject> pending;
    QJsonObject host, worst, lastIncident;
    QJsonArray tail;
    qint64 previousPoll=-1, maxPollGap=0, hostUs=-1, startedUs=0, emittedUs=0, gatewayUs=-1;
    int slowReplies=0, timeouts=0;
    qint64 previousFrames=0, previousDrops=0, previousCapture=0, previousOverwrites=0;
    int previousAudio=0, intervals=0, totalGaps=0, alerts=0, relax=0;
    bool inFlight=false;

    State()
    {
        clock.start();
        heartbeat.setTimerType(Qt::PreciseTimer);
        QObject::connect(&heartbeat,&QTimer::timeout,&heartbeat,[this] {
            const auto now=clock.nsecsElapsed()/1000;
            lateUs=std::max(lateUs,now-previousBeat-heartbeat.interval()*1000);
            previousBeat=now;
        });
        heartbeat.start(100);
    }
    // Keep at most one outstanding request. A stalled driver or a late ICMP
    // response never blocks playback or holds a reference to a window.
    bool refresh(qint64 now,bool gateway,bool final)
    {
        bool ready=false;
        if (inFlight && pending.isFinished()) {
            host=pending.result();
            hostUs=startedUs;
            inFlight=false;
            ready=true;
        }
        if (!inFlight && !final && (hostUs<0 || now-startedUs>=1000000)) {
            startedUs=now;
            inFlight=true;
            pending=QtConcurrent::run([sensor=probe,gateway,clock=clock,now]{
                const auto queuedUs=clock.nsecsElapsed()/1000-now;
                auto result=sensor->read(gateway);
                result.insert("worker_wait_ms",queuedUs/1000.0);
                return result;
            });
        }
        return final || ready || now-emittedUs>=1500000;
    }
};

Trace::Trace() : s(std::make_unique<State>()) {}
Trace::~Trace() = default;

const QJsonArray& Trace::samples() const { return s->tail; }
bool Trace::slowUi() const { return s->relax>0; }

bool Trace::poll(const StreamRequest& req, PlaybackBuffer& buffer, StreamDisplay& display,
                 AvPlayback* audio, bool gateway, StreamResult* final)
{
    const auto now=s->clock.nsecsElapsed()/1000;
    if (s->previousPoll>=0) s->maxPollGap=std::max(s->maxPollGap,now-s->previousPoll);
    s->previousPoll=now;
    if (!s->refresh(now,gateway,final!=nullptr)) return false;

    const auto span=now-s->emittedUs;
    const auto recorded=req.media.experiment;
    const auto at=recorded ? recorded->elapsedUs() : now;
    const auto state=buffer.queueState();
    const auto stats=final?*final:buffer.stats();
    const auto gaps=display.takeIntervals();
    const auto frames=qint64(display.presentedFrames());
    const auto drops=qint64(buffer.dropped());
    // Short final windows reuse a timestamped recent system observation only.
    QJsonObject sample;
    if (s->hostUs>=0 && now-s->hostUs<=2000000) {
        sample=s->host;
        sample.insert("host_age_ms",(now-s->hostUs)/1000.0);
    }
    if (!gateway) {
        for (const auto* key:{"gateway_ms","gateway_probes","gateway_timeouts","gateway_timeout_pct"}) sample.remove(key);
        sample.insert("gateway_state","off");
    }
    const auto load=stats.latestLoad;
    for (auto i=load.constBegin(); i!=load.constEnd(); ++i) sample.insert(i.key(),i.value());
    if (!sample.value("device_vram_bytes").toInteger()) sample.remove("device_vram_bytes");
    if (load.contains("app_cpu_one_core_percent")) {
        const auto n=std::max(1,QThread::idealThreadCount());
        const double app=load.value("app_cpu_one_core_percent").toDouble()/n;
        sample.insert("app_cpu_pct",app);
        sample.insert("pipeline_cpu_pct",app+(load.value("encoder_cpu_one_core_percent").toDouble()
                      +load.value("audio_decode_cpu_one_core_percent").toDouble())/n);
    }
    sample.insert("us",at);
    sample.insert("interval_ms",span/1000.0);
    sample.insert("ui_poll_gap_ms",s->maxPollGap/1000.0);
    sample.insert("ui_timer_late_ms",std::max(s->lateUs,now-s->previousBeat-100000)/1000.0);
    s->lateUs=0;
    sample.insert("presented",frames);
    sample.insert("decoded",stats.media.decodedFrames);
    sample.insert("gpu_mib",stats.media.gpuBytes/1048576.0);
    sample.insert("video_queue",int(state.videoFrames));
    sample.insert("compressed_bytes",stats.compressedQueueBytes);
    sample.insert("preview_drops",drops);
    sample.insert("new_drops",drops-s->previousDrops);
    sample.insert("frame_gap_ms",gaps.maxNs/1e6);
    sample.insert("gap_threshold_ms",gaps.thresholdNs/1e6);
    if (gaps.maxNs) sample.insert("gap_end_us",std::max<qint64>(0,at-gaps.endedNs/1000));
    sample.insert("stalls",gaps.gaps);
    s->totalGaps+=gaps.gaps;
    sample.insert("total_stalls",s->totalGaps);
    if (span>=250000) sample.insert("submission_fps",(frames-s->previousFrames)*1e6/span);
    if (req.capture) {
        const auto captured=req.capture->stats();
        const auto gap=req.capture->takeCallbackGapUs();
        const auto size=captured.inputSize.isEmpty()?req.cameraFormatSize:captured.inputSize;
        if (gap>=0) sample.insert("callback_gap_ms",gap/1000.0);
        sample.insert("capture_overwrites",qint64(captured.overwritten));
        sample.insert("new_overwrites",qint64(captured.overwritten)-s->previousOverwrites);
        sample.insert("input_width",size.width());
        sample.insert("input_height",size.height());
        sample.insert("capture_format",req.cameraInput?req.cameraPixelFormat:QStringLiteral("fixture"));
        if (span>=250000) {
            const double fps=(qint64(captured.received)-s->previousCapture)*1e6/span;
            sample.insert("capture_fps",fps);
            // This is the uncompressed payload of the negotiated format. It is
            // not a measurement of USB wire rate. MJPEG is variable-length.
            const auto fmt=req.cameraPixelFormat.toUpper();
            const double bytes=fmt=="NV12" || fmt=="NV21" || fmt=="YUV420P" ? 1.5 :
                fmt=="YUYV" || fmt=="UYVY" ? 2.0 : 0;
            if (bytes && !size.isEmpty()) sample.insert("pixel_mb_s",size.width()*double(size.height())*bytes*fps/1e6);
        }
        s->previousCapture=qint64(captured.received);
        s->previousOverwrites=qint64(captured.overwritten);
    }
    if (audio) {
        StreamAudioResult a;
        audio->record(a);
        sample.insert("pcm_queue_ms",state.audioSampleFrames*1000.0/playbackSampleRate);
        sample.insert("startup_pcm_ms",a.startupReserveSamples*1000.0/playbackSampleRate);
        sample.insert("startup_video_ms",a.startupVideoMs);
        sample.insert("underruns",a.underruns);
        sample.insert("new_underruns",a.underruns-s->previousAudio);
        s->previousAudio=a.underruns;
    }
    QStringList issues;
    if (gaps.gaps) issues << QStringLiteral("提交间隔 %1 ms").arg(gaps.maxNs/1e6,0,'f',1);
    if (sample.value("new_underruns").toInteger()>0) issues << QStringLiteral("音频欠载");
    if (sample.value("new_drops").toInteger()>0) issues << QStringLiteral("预览丢帧");
    if (sample.value("new_overwrites").toInteger()>0) issues << QStringLiteral("采集覆盖");
    const bool pressure=!issues.isEmpty() || sample.value("cpu_pct").toDouble()>=90 || s->maxPollGap>=80000;
    s->relax=pressure?3:std::max(0,s->relax-1);
    // Only count a new ICMP result once, even if the final partial window
    // contains the most recent observation again. Network events alone do
    // not change preview refresh, link parameters, or the playback verdict.
    if (gateway && s->hostUs!=s->gatewayUs) {
        s->gatewayUs=s->hostUs;
        if (sample.value("gateway_state")=="slow") {
            ++s->slowReplies;
            issues << QStringLiteral("网关慢应答 %1 ms").arg(sample.value("gateway_ms").toInt());
        } else if (sample.value("gateway_state")=="timeout") {
            ++s->timeouts;
            issues << QStringLiteral("网关超时");
        }
    }
    if (!issues.isEmpty()) {
        sample.insert("incident",issues.join(QStringLiteral(" · ")));
        s->lastIncident=sample;
        if (++s->alerts<=300 && recorded)
            recorded->action(sample.value("incident").toString(),{{"us",at}});
    }
    if (s->worst.isEmpty() || gaps.maxNs/1e6>s->worst.value("frame_gap_ms").toDouble())
        s->worst=sample;
    if (recorded) recorded->resources(sample);
    ++s->intervals;
    s->emittedUs=now;
    s->maxPollGap=0;
    s->previousDrops=drops;
    s->previousFrames=frames;
    if (s->tail.size()>=60) s->tail.removeFirst();
    s->tail.append(sample);
    if (final) {
        final->resourceReport={{"count",s->intervals},{"stall_count",s->totalGaps},{"incident_windows",s->alerts},
            {"gateway_slow_replies",s->slowReplies},{"gateway_timeouts",s->timeouts},
            {"worst_gap",s->worst},{"recent",s->tail}};
        if (!s->lastIncident.isEmpty()) final->resourceReport.insert("last_incident",s->lastIncident);
    }
    return true;
}

} // namespace resources
