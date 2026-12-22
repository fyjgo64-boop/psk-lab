#include "lab_theme.hpp"
#include "live_symbols.hpp"
#include "file_symbols.hpp"
#include "carrier_report.hpp"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QtConcurrentRun>
#include <algorithm>

namespace {
QString conditions(const psk::LinkConfig& c)
{
    return QString("%1 · %2 · %3 MS/s · 回波 %4 · %5 Hz")
        .arg(c.radio.model==psk::Fading::rician?"莱斯":c.radio.model==psk::Fading::rayleigh?"瑞利":"静态",
             c.noise?QString("%1 dB").arg(c.sampleSnrDb):QString("无噪声"))
        .arg(c.sampleRate/1e6).arg(c.echoGain)
        .arg(c.carrier.mode==psk::SyncMode::ideal?0:c.carrier.hz);
}
}

void StreamSymbolFeed::deliver(const psk::LinkConfig& link,quint64 revision,quint32 sequence,bool last,
                               const QByteArray& bytes,const psk::Delivery& frame,double start,
                               const std::shared_ptr<psk::SymbolTrace>& raw)
{
    Packet packet;
    packet.link=link;
    packet.revision=revision;
    packet.sequence=sequence;
    packet.start=start;
    packet.last=last;
    packet.valid=frame.valid && frame.finalFrame==last;
    packet.samples=frame.samples;
    packet.errors=frame.bitErrors;
    packet.corrections=frame.correctedWords;
    packet.packetStart=bytes_;
    packet.payload=bytes;
    // Keep at most one large direct capture. The index holds only packet
    // inputs and verdicts, not the media or expanded waveform for every block.
    {
        const std::lock_guard lock(gate_);
        current_=packet;
        if (raw) air_={raw,0,revision,false,{},start,"空口实采"};
    }
    if (!packet.valid || !mapping_ || frame.payload.empty()) return;
    const auto* p=reinterpret_cast<const char*>(frame.payload.data());
    const auto length=qsizetype(frame.payload.size());
    bytes_+=length;
    const bool ok=reader_.read(QByteArray(p,length),[&](AvTrack track,qint64 pts,QByteArrayView){
        if (reader_.blockEnd()<=packet.packetStart || reader_.blockEnd()>bytes_) return false;
        packet.pts=pts;
        packet.begin=reader_.blockBegin();
        packet.end=reader_.blockEnd();
        packet.video=track==AvTrack::video?videoIndex_++:-1;
        const std::lock_guard lock(gate_);
        auto& records=track==AvTrack::video?video_:audio_;
        records.push_back(packet);
        if (records.size()>512) records.pop_front();
        return true;
    });
    if (!ok) {
        const std::lock_guard lock(gate_);
        mapping_=false;
    }
}

StreamSymbolFeed::Selection StreamSymbolFeed::select(qint64 index,qint64 pts,int mode) const
{
    const std::lock_guard lock(gate_);
    Selection out;
    out.current=current_;
    out.air=air_;
    if (mode==1 || index<0 || !current_.valid) return out;
    const auto& records=mode==2?audio_:video_;
    // Low-delay encoding uses no B frames. Video-only raw BGRA has no PTS.
    // Native and multiplexed pictures retain timestamps, including gaps.
    auto chosen=std::find_if(records.rbegin(),records.rend(),[&](const Packet& p){
        if (mode==2) return pts>=0 && p.pts<=pts;
        return pts>=0?p.pts==pts:p.video==index;
    });
    if (chosen==records.rend()) {out.missing=true;return out;}
    // Do not make new RF parameters look as though they were already used
    // for a buffered picture. Until the preview catches up expose live RF.
    if (chosen->revision!=current_.revision) return out;
    out.media=*chosen;
    out.mapped=true;
    return out;
}

FileTraceFrame StreamSymbolFeed::Packet::reconstruct() const
{
    FileTraceFrame result;
    result.source=!valid?QString("拒收包 · 复算"):
        video<0?QString("音轨 %1 ms · 复算").arg(pts):QString("画面 #%1 · %2 ms · 复算").arg(video).arg(pts);
    result.revision=revision;
    result.airStartSeconds=start;
    result.replay=true;
    if (end>packetStart && end<=packetStart+payload.size()) result.focusPayloadByte=int(end-1-packetStart);
    auto trace=std::make_shared<psk::SymbolTrace>();
    psk::PacketObservation tap;
    tap.trace=trace.get();
    try {
        const auto* data=reinterpret_cast<const std::uint8_t*>(payload.constData());
        const auto check=psk::transmit(link,{data,data+payload.size()},sequence,last,tap);
        if (trace->samples!=samples || trace->errors!=errors || trace->corrected!=corrections || trace->accepted!=valid
            || (valid && !std::equal(check.payload.begin(),check.payload.end(),data,data+payload.size())))
            result.error="分组复算结果与原接收记录不一致";
        else result.trace=std::move(trace);
    } catch (const std::exception& e) {
        result.error=QString::fromUtf8(e.what());
    }
    return result;
}

LiveSymbols::LiveSymbols(QWidget* parent):QWidget(parent)
{
    setObjectName("liveSymbols");
    auto* layout=new QVBoxLayout(this);
    layout->setContentsMargins(2,1,2,1);
    layout->setSpacing(2);
    auto* row=new QHBoxLayout;
    mode_=new QComboBox;
    mode_->setObjectName("liveSymbolSource");
    mode_->addItems({"随接收画面","当前空口"});
    mode_->setToolTip("画面按视频块末字节所在的接收包联动。音轨选择画面时间戳之前最近的音频块。空口显示实际调制解调抽取的整包。");
    row->addWidget(mode_);
    status_=new QLabel("等待开始收发");
    status_->setObjectName("liveSymbolStatus");
    status_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    status_->setProperty("compact",true);
    row->addWidget(status_,1);
    layout->addLayout(row);
    graph_=new FileSymbolView(this,"live");
    mode_->hide();
    graph_->onResume=[this]{
        mode_->setVisible(graph_->tracking());
        sample(lastIndex_,lastPts_);
    };
    graph_->onPin=[this]{mode_->hide();sample(lastIndex_,lastPts_);};
    layout->addWidget(graph_,1);
    connect(mode_,&QComboBox::currentIndexChanged,this,[this] {
        if (!graph_->tracking()) return;
        sample(lastIndex_,lastPts_);
    });
    connect(&job_,&QFutureWatcher<FileTraceFrame>::finished,this,[this]{
        auto task=std::move(task_);
        if (!feed_ || feed_!=task || !graph_->following() ||
            taskMode_!=(graph_->tracking()?mode_->currentIndex():1)) return;
        const auto now=feed_->select(-1,-1,1).current;
        if (waiting_.revision!=now.revision || waiting_.revision<requested_ || waiting_.valid!=now.valid
            || (!now.valid && waiting_.sequence!=now.sequence)) return;
        present(waiting_,job_.result());
    });
}

void LiveSymbols::present(const StreamSymbolFeed::Packet& packet,const FileTraceFrame& frame)
{
    if (!frame.trace) {
        ++failed_;
        graph_->clearFeed(frame.error);
        return;
    }
    graph_->receive(frame);
    if (!packet.valid) return;
    const int selected=graph_->selectedPayloadByte();
    if (selected<0 || selected!=frame.focusPayloadByte) {
        ++failed_;
        graph_->clearFeed("码元逆映射未命中媒体块末字节");
        return;
    }
    ++matched_;
    if (packet.video<0) ++audioMatches_;
    lastMatch_={{"sequence",qint64(packet.sequence)},{"revision",qint64(packet.revision)},
        {"video",packet.video},{"pts_ms",packet.pts},{"start_byte",packet.packetStart},
        {"block_start",packet.begin},{"selected_byte",packet.packetStart+selected},
        {"end_byte",packet.packetStart+packet.payload.size()},{"block_end",packet.end},
        {"snr_db",packet.link.sampleSnrDb},{"echo",packet.link.echoGain},
        {"sample_rate",packet.link.sampleRate},{"track",packet.video<0?"audio":"video"}};
}

void LiveSymbols::begin(std::shared_ptr<StreamSymbolFeed> feed,bool audio)
{
    const QSignalBlocker block(mode_);
    if (audio && mode_->count()<3) mode_->addItem("随接收音轨");
    if (!audio && mode_->count()>2) mode_->removeItem(2);
    feed_=std::move(feed);
    requested_=matched_=airUpdates_=audioMatches_=failed_=0;
    lastIndex_=lastPts_=-1;
    lastMatch_={};
    graph_->clearFeed("等待首个接收分组");
    mode_->setVisible(graph_->tracking());
    status_->setText("等待空口发射");
}

void LiveSymbols::pending(const psk::LinkConfig& link,quint64 revision)
{
    requested_=revision;
    status_->setText(QString("待生效 v%1 · ").arg(revision)+conditions(link));
    status_->setToolTip(describeMedium(link));
    if (!graph_->current().trace) graph_->configure(link);
}

void LiveSymbols::sample(qint64 index,qint64 pts,bool final)
{
    lastIndex_=index;
    lastPts_=pts;
    if (!feed_) return;
    const int mode=graph_->tracking()?mode_->currentIndex():1;
    const auto selection=feed_->select(index,pts,mode);
    const auto& now=selection.current;
    if (final) task_.reset(); // An earlier worker must not replace the drained frame.
    if (!now.samples || (now.revision<requested_ && !final)) return;
    QString state;
    if (!graph_->following()) state="观察冻结";
    else if (!now.valid) state="拒收 · 空口";
    else if (!graph_->tracking()) state="空口演示";
    else if (mode==1) state="空口追踪";
    else if (index<0) state="等待首画面";
    else if (selection.missing) state="未匹配 · 空口";
    else if (!selection.mapped) state="画面缓冲中";
    else state=mode==2?"音轨联动":"画面联动";
    status_->setText(QString("%1 · 在用 v%2 · %3").arg(state).arg(now.revision).arg(conditions(now.link)));
    status_->setToolTip(describeMedium(now.link)+"\n"+carrierModeLabel(now.link.carrier.mode)
        +QString(" · 最近空口包 #%1").arg(now.sequence));
    if (!graph_->following()) {
        // Keep a candidate for resume without moving the inspected packet.
        if (selection.air.trace && selection.air.revision==now.revision) graph_->receive(selection.air);
        return;
    }
    const bool missedRejection=!now.valid && (!selection.air.trace || selection.air.trace->sequence!=now.sequence);
    if (!selection.mapped && !missedRejection) {
        if (selection.air.trace && selection.air.revision==now.revision && selection.air.trace!=graph_->newest().trace) {
            graph_->receive(selection.air);
            ++airUpdates_;
        }
        return;
    }
    const auto& chosen=missedRejection?now:selection.media;
    if (task_ || (graph_->current().trace && graph_->current().replay
        && graph_->current().trace->sequence==chosen.sequence && (missedRejection ||
            (lastMatch_.value("video").toInteger()==chosen.video && lastMatch_.value("pts_ms").toInteger()==chosen.pts)))) return;
    if (final) {
        // Playback is already drained. Resolve the last picture before the
        // segment report is sealed, even when the last timer tick was earlier.
        present(chosen,chosen.reconstruct());
        return;
    }
    task_=feed_;
    taskMode_=mode;
    waiting_=chosen;
    job_.setFuture(QtConcurrent::run([chosen] {return chosen.reconstruct();}));
}

QJsonObject LiveSymbols::evidence() const
{
    const auto& viewed=graph_->current();
    return {{"mode",!graph_->following()?"frozen":graph_->tracking()?"track":"cycle"},
            {"cycles_completed",graph_->completedCycles()},{"cursor_sample",graph_->cursor()},
            {"observed_packet",viewed.trace?qint64(viewed.trace->sequence):-1},{"observed_revision",qint64(viewed.revision)},
            {"matched",matched_},{"audio_matches",audioMatches_},{"direct_air_updates",airUpdates_},{"mismatches",failed_},
            {"last_match",lastMatch_},{"displayed_video_index",lastIndex_},{"displayed_pts_ms",lastPts_}};
}
