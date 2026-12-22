#include "lab_theme.hpp"
#include "vector_scope.hpp"
#include "carrier_report.hpp"
#include "signal_report.hpp"
#include "psklab/link.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace {
using namespace psk;
enum Display { Scatter, Density, Path, Amplitude, Phase, Evm, Histogram, Heat, BitsView, MagHist, PhaseHist };
QString num(double d,int digits=2) { return QString::number(d,'f',digits); }
QString bits(unsigned word,int width) { return QString::number(word,2).rightJustified(width,'0'); }
QJsonArray iq(Complex z) { return {z.real(),z.imag()}; }

const std::vector<CarrierPoint>& carrier(const SignalSnapshot& s)
{
    return s.vectorCarrier.empty() ? s.carrier.points : s.vectorCarrier;
}

bool compatible(const SignalSnapshot& a,const SignalSnapshot& b)
{
    return a.source==b.source && a.mode==b.mode && a.modulationOrder==b.modulationOrder
        && a.sampleRate==b.sampleRate && a.samplesPerSymbol==b.samplesPerSymbol
        && a.carrier.settings==b.carrier.settings && a.eyeSettings==b.eyeSettings
        && a.acquisitionId==b.acquisitionId && a.sequence<b.sequence;
}
}

class VectorCanvas final : public QWidget {
    VectorScope& v;
    struct Hit { QPointF point; int row; };
    QVector<Hit> hits_;
    QVector<std::pair<QRectF,int>> cells_;
    QRectF table_;
    int tableFirst_ = 0;
    void drawIQ(QPainter& p,QRectF rect);
    void drawErrors(QPainter& p,QRectF rect);
    void drawLinked(QPainter& p,QRectF rect);
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;
public:
    explicit VectorCanvas(VectorScope* parent): QWidget(parent),v(*parent) {
        setMinimumSize(460,170);
        setObjectName("vectorCanvas");
        setCursor(Qt::CrossCursor);
    }
};

VectorScope::VectorScope(QWidget* parent,bool live) : QWidget(parent)
{
    auto* layout=new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    layout->setSpacing(5);
    auto* bar=new QHBoxLayout;
    auto* controls=new QHBoxLayout;
    const auto combo=[&](QHBoxLayout* line,const char* id,QStringList items) {
        auto* box=new QComboBox;
        box->setObjectName(id);
        box->addItems(items);
        line->addWidget(box);
        return box;
    };
    const auto button=[&](QHBoxLayout* line,const QString& name,const char* id,auto handler) {
        auto* b=new QPushButton(name);
        b->setObjectName(id);
        b->setAutoDefault(false);
        line->addWidget(b);
        connect(b,&QPushButton::clicked,this,handler);
        return b;
    };
    mode_=combo(bar,"vectorMode",{"星座与判决域","概率密度","真实 IQ 轨迹","幅度误差","相位误差","逐点 EVM","EVM 直方图","时频 EVM","收发比特表","幅差直方图","相差直方图"});
    order_=combo(bar,"vectorOrder",{});
    order_->addItem("全部阶数",0);
    for (int order:{2,4,8,16,64,256}) order_->addItem(modulationOrderName(order),order);
    tap_=combo(bar,"vectorTap",{"接收采样","信道输出","发送成形","校正前"});
    axis_=combo(bar,"vectorEye",{"I 眼","Q 眼"});
    persist_=new QCheckBox("余辉");
    persist_->setObjectName("vectorPersistence");
    persist_->setToolTip("最多叠加最近 12 次同配置快照。误差统计、判决和游标仅指当前快照。");
    bar->addWidget(persist_);
    button(bar,"清除","vectorClear",[this]{ persistence_.clear(); if(data_) persistence_.push_back(data_); canvas_->update(); });
    bar->addStretch();
    bar->addWidget(new QLabel("点"));
    row_=new QSpinBox;
    row_->setObjectName("vectorIndex");
    row_->setKeyboardTracking(false);
    bar->addWidget(row_);
    button(bar,"峰值","vectorPeak",[this]{ if(pause) pause(); select(int(stats_.worst)); });
    button(bar,"最小裕量","vectorMargin",[this]{ if(pause) pause(); select(int(stats_.closest)); });
    button(bar,"下个误判","vectorWrong",[this]{
        const int n=int(stats_.points.size());
        for (int i=1;i<=n;++i) if(stats_.points[(selected_+i)%n].wrong()) {
            if(pause) pause();
            select((selected_+i)%n);return;
        }
    });
    layout->addLayout(bar);
    metrics_=new QLabel;
    metrics_->setWordWrap(true);
    metrics_->setObjectName("vectorMetrics");
    metrics_->setToolTip("EVM 与带符号幅度差都按当前筛选的发送符号 RMS 归一化。相位按接收乘发送共轭的主值统计，零幅度不计。裕量是到发送判决域最近边界的有符号距离。");
    layout->addWidget(metrics_);
    canvas_=new VectorCanvas(this);
    layout->addWidget(canvas_,1);
    detail_=new QLabel;
    detail_->setObjectName("vectorDetail");
    detail_->setWordWrap(true);
    detail_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(detail_);
    trigger_=combo(controls,"vectorTrigger",{"不触发","EVM 超限","码元误判","失锁","任一异常","分组拒收"});
    trigger_->setToolTip("检查仪器收到的快照，保留触发前 4 次和后 3 次。需要逐包检查请在底部 M8 记录中设置触发。");
    limit_=new QDoubleSpinBox;
    limit_->setObjectName("vectorLimit");
    limit_->setRange(.01,10000);
    limit_->setValue(15);
    limit_->setSuffix(" %");
    controls->addWidget(limit_);
    auto* arm=button(controls,"重新布防","vectorArm",[this]{rearm();});
    locate_=button(controls,"定位触发","vectorLocate",[this]{locateEvent();});
    event_=new QLabel;
    event_->setObjectName("vectorEvent");
    controls->addWidget(event_,1);
    send_=button(controls,"送入 M8","vectorReplay",[this]{
        if (!sendToReplay || !data_) return;
        auto copy=clip_;
        copy.mode=mode_->currentIndex();copy.order=order_->currentIndex();
        copy.tap=tap_->currentIndex();copy.axis=axis_->currentIndex();
        if(copy.event<0 && !stats_.points.empty()) copy.index=int(stats_.points[selected_].index);
        sendToReplay(std::move(copy));
    });
    layout->addLayout(controls);
    for (auto* w:QList<QWidget*>{trigger_,limit_,arm,locate_,send_,event_}) w->setVisible(live);
    connect(mode_,&QComboBox::currentIndexChanged,this,[this]{updateControls();canvas_->update();});
    connect(order_,&QComboBox::currentIndexChanged,this,[this]{rebuild();});
    connect(tap_,&QComboBox::currentIndexChanged,this,[this]{select(selected_);});
    connect(axis_,&QComboBox::currentIndexChanged,this,[this]{rebuild();});
    connect(persist_,&QCheckBox::toggled,this,[this]{persistence_.clear();if(data_)persistence_.push_back(data_);canvas_->update();});
    connect(row_,&QSpinBox::valueChanged,this,[this](int r){if(pause) pause(); select(r-1);});
    connect(trigger_,&QComboBox::currentIndexChanged,this,[this]{rearm();});
    connect(limit_,&QDoubleSpinBox::valueChanged,this,[this]{rearm();});
    updateControls();
}

bool VectorScope::armed() const { return trigger_->currentIndex()!=0; }

void VectorScope::restoreView(const Clip& clip)
{
    mode_->setCurrentIndex(clip.mode);
    order_->setCurrentIndex(clip.order);
    tap_->setCurrentIndex(clip.tap);
    axis_->setCurrentIndex(clip.axis);
}

void VectorScope::clear()
{
    data_.reset(); persistence_.clear(); clip_={}; replay_=-1; selected_=0; stats_={};
    metrics_->clear();detail_->clear();event_->clear();updateControls();canvas_->update();
}

void VectorScope::rearm()
{
    clip_={}; replay_=-1;
    event_->setText(trigger_->currentIndex() ? "已布防 · 等待新快照" : "快照触发关闭");
    if (data_) clip_.frames.push_back(data_);
    updateControls();
}

void VectorScope::locateEvent()
{
    if (clip_.event<0) return;
    replay_=clip_.event;
    order_->setCurrentIndex(0);
    display(clip_.frames.at(replay_),clip_.index);
    if(freezeEvent) freezeEvent(data_);
    replay_=-1;
    event_->setText(clip_.reason+" · 已定位");
}

int VectorScope::order() const
{
    return data_ && data_->mode==SignalMode::adaptiveOfdm ? order_->currentData().toInt() : 0;
}

void VectorScope::updateControls()
{
    const bool ofdm=data_ && data_->fftSize;
    order_->setVisible(data_ && data_->mode==SignalMode::adaptiveOfdm);
    axis_->setVisible(!ofdm);
    tap_->setVisible(mode_->currentIndex()==Path);
    limit_->setEnabled(trigger_->currentIndex()==1 || trigger_->currentIndex()==4);
    locate_->setEnabled(clip_.event>=0);
    send_->setEnabled(bool(sendToReplay) && !clip_.frames.empty());
    persist_->setEnabled(mode_->currentIndex()==Scatter || mode_->currentIndex()==Density);
}

void VectorScope::accept(Frame frame,int focus)
{
    if (!frame || frame->decisions.empty()) {clear();return;}
    if (data_ && (data_->source!=frame->source || (frame->mode!=SignalMode::passbandPsk
            && frame->acquisitionId!=data_->acquisitionId))) clear();
    if (replay_>=0 || frame==data_) return;
    if (clip_.event<0) {
        while (clip_.frames.size()>=5) clip_.frames.pop_front();
        clip_.frames.push_back(frame);
    } else if (int(clip_.frames.size())<=clip_.event+3) clip_.frames.push_back(frame);
    const int mode=trigger_->currentIndex();
    if (mode && clip_.event<0) {
        const auto all=vectorStats(*frame);
        const bool evm=(mode==1 || mode==4) && all.evm>limit_->value();
        const bool wrong=(mode==2 || mode==4) && all.wrong;
        const bool lost=(mode==3 || mode==4) && frame->carrier.losses;
        const bool rejected=(mode==5 || mode==4) && !frame->frameValid.value_or(true);
        if ((evm || wrong || lost || rejected) && !all.points.empty()) {
            clip_.event=int(clip_.frames.size())-1;
            clip_.reason=QStringLiteral("#%1 · ").arg(frame->sequence)
                + (lost?"失锁":wrong?"码元误判":rejected?"分组拒收":"EVM 超限");
            clip_.index=int(all.points[all.worst].index);
            if (wrong) for(const auto& p:all.points) if(p.wrong()) {clip_.index=int(p.index);break;}
            if (lost) {
                clip_.index=-1;
                for(const auto& p:carrier(*frame)) if(p.state==LockState::lost) {
                    for(const auto& d:all.points) if (frame->decisions[d.index].symbol+1>=p.symbol) {
                        clip_.index=int(d.index);break;
                    }
                    break;
                }
                if (clip_.index<0) clip_.reason+=" · 超出判决窗";
            }
            focus=clip_.index;
        }
    }
    if (clip_.event>=0)
        event_->setText(clip_.reason+QStringLiteral(" · 前 %1 后 %2").arg(clip_.event).arg(int(clip_.frames.size())-clip_.event-1));
    display(std::move(frame),focus);
}

void VectorScope::display(Frame frame,int focus)
{
    if (!persist_->isChecked() || !data_ || !compatible(*data_,*frame) || frame->sequence<data_->sequence)
        persistence_.clear();
    if (persistence_.empty() || persistence_.back()!=frame) persistence_.push_back(frame);
    while (persistence_.size()>12) persistence_.pop_front();
    data_=std::move(frame);
    rebuild();
    if (focus>=0) selectDecision(focus);
}

void VectorScope::selectDecision(int index)
{
    if (!data_) return;
    if (order() && std::none_of(stats_.points.begin(),stats_.points.end(),[&](const auto& p){return int(p.index)==index;}))
        order_->setCurrentIndex(0);
    for (int i=0;i<int(stats_.points.size());++i)
        if (int(stats_.points[i].index)==index) {select(i);return;}
}

void VectorScope::rebuild()
{
    if (!data_) return;
    stats_=vectorStats(*data_,order());
    eye_.clear();
    if (!data_->fftSize) eye_.update(*data_,EyeStage::decision,axis_->currentIndex()==1,false,false);
    updateControls();
    const auto& a=stats_;
    if (a.points.empty()) {
        metrics_->setText("该快照没有所选阶数的判决点");detail_->clear();canvas_->update();return;
    }
    metrics_->setText(QStringLiteral("%1 点 · RMS / 峰值    标称 EVM %2 / %3 %    幅差 %4 / %5 %    相差 %6 / %7°    误判 %8")
        .arg(a.points.size()).arg(num(a.evm),num(a.points[a.worst].evm),num(a.magRms),num(a.magPeak),
            a.phases?num(a.phaseRms):"—",a.phases?num(a.phasePeak):"—").arg(a.wrong));
    select(std::clamp(selected_,0,int(a.points.size())-1));
}

SignalNode VectorScope::waveformNode() const
{
    switch(tap_->currentIndex()) {
    case 1: return SignalNode::channel;
    case 2: return data_->shapedNode();
    case 3: return data_->fftSize ? SignalNode::channel : data_->preCarrierNode();
    default: return data_->fftSize ? SignalNode::rxOfdmTime :
        data_->mode==SignalMode::passbandPsk ? SignalNode::rxLowPass : SignalNode::rxMatched;
    }
}

void VectorScope::select(int row)
{
    if (!data_ || row<0 || row>=int(stats_.points.size())) return;
    selected_=row;
    const QSignalBlocker block(row_);
    row_->setRange(1,int(stats_.points.size())); row_->setValue(row+1);
    const auto& x=stats_.points[row];
    const auto& d=data_->decisions[x.index];
    samples_=vectorWindow(*data_,x.index,waveformNode());
    spectrum_={};
    if(samples_.samples.size()>=2) spectrum_=spectrum(samples_.samples,data_->sampleRate,true,Backend::cpu);
    detail_->setText(QStringLiteral("符号 %1%2 · %3   %4 → %5%6    裕量 %7    EVM %8%    幅差 %9%    相差 %10°    I/Q %11, %12")
        .arg(d.symbol).arg(d.tone?QStringLiteral(" / k %1").arg(d.tone):QString{},modulationOrderName(x.order),
            bits(x.tx,x.width),bits(x.rx,x.width),x.validBits<x.width?" (含填充)":"",num(x.margin,4),num(x.evm),num(x.magnitude))
        .arg(x.phase?num(*x.phase):"—",num(d.received.real(),3),num(d.received.imag(),3)));
    detail_->setToolTip(QStringLiteral("映射位偏移 %1 · 有效 %2 位 · 发送 (%3, %4) · 判决输入 (%5, %6)")
        .arg(x.bit).arg(x.validBits).arg(num(d.sent.real(),6),num(d.sent.imag(),6),
            num(d.received.real(),6),num(d.received.imag(),6)));
    canvas_->update();
}

void VectorCanvas::paintEvent(QPaintEvent*)
{
    const auto& palette=labtheme::colors();
    hits_.clear();cells_.clear();table_={};
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QFont f=font();f.setPixelSize(12);p.setFont(f);
    p.setPen(palette.text);
    p.fillRect(rect(),palette.surface);
    if (!v.data_ || v.stats_.points.empty()) {
        p.drawText(rect(),Qt::AlignCenter,"无匹配的判决样点");return;
    }
    const double split=width()*.53;
    p.setPen(palette.grid);p.drawLine(QPointF(split,6),QPointF(split,height()-6));
    const QRectF left(10,4,split-20,height()-8);
    if (v.mode_->currentIndex()<=Path) drawIQ(p,left);
    else drawErrors(p,left);
    drawLinked(p,QRectF(split+12,4,width()-split-22,height()-8));
}

void VectorCanvas::mousePressEvent(QMouseEvent* e)
{
    int row=-1;
    for(const auto& [rect,i]:cells_) if(rect.contains(e->position())) {row=i;break;}
    if (table_.contains(e->position())) row=tableFirst_+int((e->position().y()-table_.top())/21);
    else if(row<0) {
        double best=18*18;
        for (const auto& hit:hits_) {
            const auto d=e->position()-hit.point;
            if (QPointF::dotProduct(d,d)<best) {best=QPointF::dotProduct(d,d);row=hit.row;}
        }
    }
    if(row>=0 && row<int(v.stats_.points.size())) {
        if(v.pause) v.pause();
        v.select(row);
    }
}

void VectorCanvas::drawIQ(QPainter& p,QRectF rect)
{
    const auto& palette=labtheme::colors();
    const auto& s=*v.data_;
    const auto& stats=v.stats_;
    const auto& focus=stats.points[v.selected_];
    const auto& d=s.decisions[focus.index];
    const int mode=v.mode_->currentIndex();
    const int m=focus.order;
    const double side=std::min(rect.width()-44,rect.height()-50);
    if(side<=10) return;
    QRectF box(0,0,side,side);box.moveCenter(rect.center()+QPointF(6,3));
    double peak=1.19;
    auto expand=[&](Complex z) {peak=std::max({peak,std::abs(z.real()),std::abs(z.imag())});};
    std::vector<Complex> points;
    if (mode==Path) {
        for (const auto z:v.samples_.samples) expand(z);
    } else {
        for(const auto& frame:v.persistence_) {
            if(frame==v.data_) continue;
            const auto old=measureConstellation(*frame,SignalNode::decision,v.order());
            for(const auto& group:old.groups) for(const auto& x:group.second) points.push_back(x.value);
        }
        for(const auto& x:stats.points) points.push_back(s.decisions[x.index].received);
        for(const auto z:points) expand(z);
    }
    const double bound=std::ceil(peak*1.05*4)/4;
    const auto xy=[&](Complex z) {
        return box.center()+QPointF(z.real(),-z.imag())*(side/(2*bound));
    };
    p.setPen(palette.text);
    const auto title=mode==Path
        ?QStringLiteral("%1 · 连续 %2 点 · 起点 n=%3").arg(signalNodeName(v.waveformNode(),s.mode)).arg(v.samples_.samples.size()).arg(v.samples_.first)
        :QStringLiteral("%1 判决域 · %2 帧 / %3 点 · 红色误判").arg(modulationOrderName(m)).arg(v.persistence_.size()).arg(points.size());
    p.drawText(rect,Qt::AlignTop|Qt::AlignHCenter,title);
    p.setPen(palette.grid); p.drawRect(box);
    for (int i=-1;i<=1;++i) {
        p.setPen(i?palette.grid:palette.disabled);
        const double x=bound*.5*i;
        p.drawLine(xy({x,-bound}),xy({x,bound}));p.drawLine(xy({-bound,x}),xy({bound,x}));
    }
    p.setPen(palette.muted);
    p.drawText(box.topLeft()+QPointF(-27,10),"Q");
    p.drawText(box.bottomRight()+QPointF(6,-2),"I");
    p.drawText(rect,Qt::AlignBottom|Qt::AlignHCenter,QStringLiteral("−%1    ·    0    ·    +%1").arg(num(bound)));
    p.save();p.setClipRect(box.adjusted(-2,-2,2,2));
    if (mode==Path) {
        if (v.samples_.samples.empty()) p.drawText(box,Qt::AlignCenter,"窗口缺失 · 不补点");
        const auto n=v.samples_.samples.size();
        for (std::size_t i=0;i<n;++i) {
            const auto pt=xy(v.samples_.samples[i]);
            p.setPen(QPen(QColor::fromHsvF(float(.66-.23*double(i)/n),.68f,.95f),1.3));
            if (i) p.drawLine(xy(v.samples_.samples[i-1]),pt);
            p.setBrush(i?palette.tx:palette.warning);
            p.drawEllipse(pt,1.7,1.7);
            if (!s.fftSize) {
                const double at=double(i+v.samples_.first);
                const bool tx=v.samples_.source==s.shapedNode();
                const auto delay=v.samples_.source==psk::SignalNode::channel ? s.receiverDelay : 0.;
                if (std::abs(at-(tx?d.nominalSample:d.sampleIndex-delay))<=.5) {
                    p.setBrush(Qt::NoBrush);p.setPen(palette.warning);p.drawEllipse(pt,5,5);
                }
            }
        }
        p.restore();return;
    }
    if (mode==Density) {
        constexpr int n=80;
        std::array<int,n*n> bins{};
        int maximum=1;
        for (const auto z:points) {
            const int i=std::clamp(int((z.real()+bound)*n/(2*bound)),0,n-1);
            const int j=std::clamp(int((bound-z.imag())*n/(2*bound)),0,n-1);
            maximum=std::max(maximum,++bins[i+j*n]);
        }
        const double step=side/n;
        for (int i=0;i<n*n;++i) if (bins[i]) {
            const double t=std::log1p(bins[i])/std::log1p(maximum);
            p.fillRect(QRectF(box.left()+(i%n)*step,box.top()+(i/n)*step,step,step),
                QColor::fromHsvF(float(.64-.59*t),.82f,.99f));
        }
        p.restore();
        p.setPen(palette.muted);p.drawText(rect,Qt::AlignBottom|Qt::AlignRight,
            QStringLiteral("峰 %1%").arg(num(100.*maximum/points.size(),1)));
        p.save();p.setClipRect(box.adjusted(-2,-2,2,2));
    } else {
        p.setPen(Qt::NoPen);p.setBrush(QColor(99,178,255,65));
        for(std::size_t i=0;i<points.size()-stats.points.size();++i) p.drawEllipse(xy(points[i]),1.7,1.7);
    }
    p.setPen(QPen(QColor(219,206,142,152),1,Qt::DashLine));
    if (m==2) p.drawLine(xy({0,-bound}),xy({0,bound}));
    else if (m<=8) for(int i=0;i<m;++i) p.drawLine(xy({}),xy(std::polar(2*bound,2*pi*i/m)));
    else {
        const int levels=int(std::sqrt(m));
        for(int j=1;j<levels;++j) {
            const double x=(2*j-levels)/std::sqrt(2.*(m-1)/3);
            p.drawLine(xy({x,-bound}),xy({x,bound}));p.drawLine(xy({-bound,x}),xy({bound,x}));
        }
    }
    for(int pass=0;pass<2;++pass) for(int i=0;i<int(stats.points.size());++i) {
        const auto& x=stats.points[i];
        if (int(x.wrong())!=pass) continue;
        const auto point=xy(s.decisions[x.index].received);
        hits_.append({point,i});
        if (!pass && mode==Density) continue;
        p.setPen(Qt::NoPen);p.setBrush(pass?palette.error:x.order==m?palette.tx:palette.violet);
        const double r=pass?3:1.95;
        p.drawEllipse(point,r,r);
    }
    p.setPen(palette.warning);p.setBrush(Qt::NoBrush);
    const double r=std::clamp(side/std::sqrt(m)/6.,1.4,4.);
    for(auto z:constellationAlphabet(m)) p.drawEllipse(xy(z),r,r);
    p.setPen(QPen(palette.text,1.5));p.drawLine(xy(d.sent),xy(d.received));
    p.drawEllipse(xy(d.received),6,6);
    p.restore();
}

void VectorCanvas::drawErrors(QPainter& p,QRectF rect)
{
    const auto& palette=labtheme::colors();
    const auto& a=v.stats_;
    const auto& s=*v.data_;
    const int mode=v.mode_->currentIndex(),n=int(a.points.size());
    const auto& active=a.points[v.selected_];
    const auto& d=s.decisions[active.index];
    const auto box=rect.adjusted(35,24,-7,-25);
    p.setPen(palette.text);
    if (mode==BitsView) {
        const int rows=std::max(1,int((rect.height()-23)/21));
        tableFirst_=std::clamp(v.selected_-rows/2,0,std::max(0,n-rows));
        table_=rect.adjusted(0,22,0,0);
        const auto line=[&](QStringList cells,double y) {
            const double pos[]{0,.13,.25,.37,.61,.84,1.};
            for(int j=0;j<6;++j) p.drawText(QRectF(rect.x()+rect.width()*pos[j],y,rect.width()*(pos[j+1]-pos[j]),20),
                Qt::AlignCenter,cells[j]);
        };
        line({"符号","k","阶数","发送","判决","裕量"},rect.y());
        for(int i=tableFirst_;i<std::min(n,tableFirst_+rows);++i) {
            const auto& x=a.points[i];const auto& q=s.decisions[x.index];
            const double top=table_.top()+21*(i-tableFirst_);
            if (i==v.selected_) p.fillRect(QRectF(rect.x(),top,rect.width(),21),palette.grid.lighter(135));
            p.setPen(x.wrong()?palette.error:i==v.selected_?palette.text:palette.tx);
            line({QString::number(q.symbol),q.tone?QString::number(q.tone):"—",QString::number(x.order),
                bits(x.tx,x.width),bits(x.rx,x.width),num(x.margin,3)},top);
        }
        return;
    }
    if(mode==Heat) {
        if(!s.fftSize) {p.drawText(rect,Qt::AlignCenter,"时频网格用于 OFDM · 单载波请看逐点 EVM");return;}
        const int first=int(s.decisions.front().symbol);
        const int cols=1+int(s.decisions.back().symbol)-first;
        const double w=box.width()/cols,h=box.height()/41;
        const double peak=std::max(.001,a.points[a.worst].evm);
        p.drawText(rect,Qt::AlignTop|Qt::AlignHCenter,QStringLiteral("k × OFDM 符号 · 蓝 0 → 红 %1%").arg(num(peak)));
        for (int i=0;i<n;++i) {
            const auto& x=a.points[i];const auto& q=s.decisions[x.index];
            const QRectF bin(box.left()+(q.symbol-first)*w,box.top()+(20-q.tone)*h,w,h);
            p.fillRect(bin,QColor::fromHsvF(float(.64*(1-x.evm/peak)),.86f,.98f));
            cells_.append({bin,i});
        }
        p.setPen(QPen(palette.text,2));
        p.drawRect(QRectF(box.left()+(d.symbol-first)*w,box.top()+(20-d.tone)*h,w,h));
        p.setPen(palette.muted);
        for (int k:{20,10,0,-10,-20}) p.drawText(QPointF(rect.x(),box.top()+(20.5-k)*h+4),QString::number(k));
        for(int i=0;i<cols;++i) p.drawText(QPointF(box.left()+(i+.5)*w-5,box.bottom()+17),QString::number(first+i));
        return;
    }
    const bool phase=mode==Phase || mode==PhaseHist, mag=mode==Amplitude || mode==MagHist;
    const bool hist=mode==Histogram || mode==MagHist || mode==PhaseHist;
    if (phase && !a.phases) {p.drawText(rect,Qt::AlignCenter,"零幅度 · 相位未定义");return;}
    const double max=std::max(.001,phase?a.phasePeak:mag?a.magPeak:a.points[a.worst].evm);
    const double hi=mode==Histogram ? a.binWidth*24 : max;
    const double lo=mag || phase?-hi:0;
    const auto value=[&](const VectorPoint& x){return phase?x.phase.value_or(0):mag?x.magnitude:x.evm;};
    const auto fraction=[&](const VectorPoint& x){return (value(x)-lo)/(hi-lo);};
    p.drawText(rect,Qt::AlignTop|Qt::AlignHCenter,v.mode_->currentText()+QStringLiteral(" · %1 至 %2").arg(num(lo),num(hi))+(phase?"°":"%"));
    p.setPen(palette.grid);p.drawRect(box);
    if(hist) {
        std::array<int,24> counts{},indices{};
        const auto bin=[&](const VectorPoint& x){return std::clamp(int(24*fraction(x)),0,23);};
        for(int i=0;i<n;++i) if(!phase || a.points[i].phase) {
            const int j=bin(a.points[i]);++counts[j];indices[j]=i;
        }
        const int high=*std::max_element(counts.begin(),counts.end());
        for(int j=0;j<24;++j) if(counts[j]) {
            const double w=box.width()/24,h=box.height()*counts[j]/high;
            const QRectF bar(box.x()+j*w,box.bottom()-h,w-1,h);
            p.fillRect(bar,j==bin(active)?palette.warning:palette.tx);
            cells_.append({bar,indices[j]});
        }
        p.setPen(palette.muted);p.drawText(rect,Qt::AlignBottom|Qt::AlignHCenter,
            QStringLiteral("每格 %1 · 最高 %2 点 · 当前格 %3 点").arg(num((hi-lo)/24,3)).arg(high).arg(counts[bin(active)]));
    } else {
        const double zero=box.bottom()+box.height()*lo/(hi-lo);
        p.drawLine(QPointF(box.x(),zero),QPointF(box.right(),zero));
        p.setPen(palette.muted);p.drawText(rect,Qt::AlignBottom|Qt::AlignHCenter,QStringLiteral("筛选后点序 1 – %1").arg(n));
        for(int i=0;i<n;++i) {
            const auto& x=a.points[i]; if(phase && !x.phase) continue;
            QPointF pt(box.left()+box.width()*i/std::max(1,n-1),box.bottom()-box.height()*fraction(x));
            hits_.append({pt,i});
            p.setPen(x.wrong()?palette.error:palette.tx);p.drawLine(QPointF(pt.x(),zero),pt);
            if (i==v.selected_) {p.setPen(palette.warning);p.drawEllipse(pt,5,5);}
        }
    }
}

void VectorCanvas::drawLinked(QPainter& p,QRectF rect)
{
    const auto& palette=labtheme::colors();
    const auto& s=*v.data_;
    const auto& points=v.stats_.points;
    const auto& d=s.decisions[points[v.selected_].index];
    const auto section=[&](int i,const QString& title) {
        const double h=rect.height()/3.;
        QRectF r(rect.x(),rect.y()+i*h,rect.width(),h);
        p.setPen(palette.text);p.drawText(r,Qt::AlignTop,p.fontMetrics().elidedText(title,Qt::ElideRight,int(r.width())));
        r.adjust(1,19,-1,-5);
        p.fillRect(r,palette.field);p.setPen(palette.grid);p.drawRect(r);
        return r;
    };
    const auto cursor=[&](QPointF pt) {
        p.setPen(palette.warning);p.drawLine(QPointF(pt.x(),p.clipBoundingRect().top()),QPointF(pt.x(),p.clipBoundingRect().bottom()));
        p.setBrush(palette.warning);p.drawEllipse(pt,3,3);p.setBrush(Qt::NoBrush);
    };
    if (!s.fftSize) {
        const auto& traces=v.eye_.traces();
        const auto box=section(0,QStringLiteral("%1 · 判决中心 n=%2 · ±1 T").arg(v.axis_->currentText(),num(d.sampleIndex,3)));
        double limit=.1;
        for(const auto& t:traces) for(double y:t.samples) limit=std::max(limit,std::abs(y)*1.08);
        p.save();p.setClipRect(box);
        for(int pass=0;pass<2;++pass) for(const auto& t:traces) {
            if(int(t.symbol==d.symbol)!=pass) continue;
            const auto y=[&](double a){return box.center().y()-a*box.height()/(2*limit);};
            QPolygonF line;
            for(int i=0;i<int(t.samples.size());++i)
                line.append({box.left()+box.width()*i/(t.samples.size()-1),y(t.samples[i])});
            p.setPen(pass?QPen(palette.tx,1.7):QPen(QColor(116,163,221,42),.8));
            if(!line.isEmpty())p.drawPolyline(line);
            const QPointF center(box.center().x(),y(t.center));
            if(pass) cursor(center);
            for(int j=0;j<int(points.size());++j) if(s.decisions[points[j].index].symbol==t.symbol) {
                hits_.append({center,j});break;
            }
        }
        p.restore();
    } else {
        const auto box=section(0,QStringLiteral("OFDM 符号 %1 · 数据子载波 EVM · k=%2").arg(d.symbol).arg(d.tone));
        const double max=std::max(.001,v.stats_.points[v.stats_.worst].evm);
        p.save();p.setClipRect(box);
        for(int j=0;j<int(points.size());++j) {
            const auto& sample=s.decisions[points[j].index]; if(sample.symbol!=d.symbol)continue;
            const QPointF pt(box.x()+box.width()*(sample.tone+21)/42.,box.bottom()-(box.height()-4)*points[j].evm/max);
            p.setPen(QPen(points[j].wrong()?palette.error:palette.tx,3));p.drawLine(QPointF(pt.x(),box.bottom()),pt);
            hits_.append({pt,j}); if(j==v.selected_) cursor(pt);
        }
        p.restore();
    }
    const auto& spec=v.spectrum_;
    const double marker=s.fftSize ? d.tone*s.sampleRate/s.fftSize : 0;
    const auto title=QStringLiteral("局部 FFT · n=%1 起 %2 点 · %3 · 0 至 −70 dB")
        .arg(v.samples_.first).arg(v.samples_.samples.size())
        .arg(s.fftSize ? QStringLiteral("k=%1 / %2 Hz").arg(d.tone).arg(num(marker,1)) :
             QStringLiteral("±%1 Hz").arg(num(s.sampleRate*.5,0)));
    const auto box=section(1,title);
    if (!spec.hz.empty()) {
        const auto max=std::max(1.e-12,*std::max_element(spec.amplitude.begin(),spec.amplitude.end()));
        const auto pos=[&](std::size_t i) {
            const double y=std::clamp(20*std::log10(std::max(1.e-12,spec.amplitude[i]/max)),-70.,0.);
            return QPointF(box.x()+(spec.hz[i]/s.sampleRate+.5)*box.width(),box.top()+3-y/70*(box.height()-6));
        };
        QPolygonF line;
        for(std::size_t i=0;i<spec.hz.size();++i) line.append(pos(i));
        p.setPen(palette.violet);p.drawPolyline(line);
        if (s.fftSize) {
            p.save();p.setClipRect(box);
            for(int j=0;j<int(points.size());++j) {
                const auto& q=s.decisions[points[j].index];
                if(q.symbol!=d.symbol) continue;
                const int bin=q.tone+int(spec.hz.size())/2;
                if(bin<0 || bin>=int(spec.hz.size()))continue;
                hits_.append({pos(bin),j}); if(j==v.selected_)cursor(pos(bin));
            }
            p.restore();
        }
    } else {p.setPen(palette.muted);p.drawText(box,Qt::AlignCenter,"没有覆盖该点的连续采样");}
    const auto& pll=carrier(s);
    auto key=d.symbol+1;
    const auto at=std::find_if(pll.begin(),pll.end(),[&](const auto& x){return x.symbol==key;});
    const auto pllBox=section(2,at==pll.end() ? QStringLiteral("PLL · 当前点没有环路观测") :
        QStringLiteral("PLL · #%1 · %2 · 鉴相 %3° · %4 Hz").arg(key).arg(carrierStateLabel(at->state),num(at->errorDeg),num(at->estimateHz)));
    if (pll.empty()) {
        p.setPen(palette.muted);p.drawText(pllBox,Qt::AlignCenter,"理想同步旁路");return;
    }
    const double start=double(pll.front().symbol),span=std::max(1.,pll.back().symbol-start);
    double scale=1;
    for(const auto& q:pll) scale=std::max(scale,std::abs(q.errorDeg));
    const auto position=[&](const CarrierPoint& q) {
        return QPointF(pllBox.left()+(q.symbol-start)/span*pllBox.width(),
            pllBox.center().y()-q.errorDeg/scale*(pllBox.height()*.5-3));
    };
    QPolygonF line;
    p.save();p.setClipRect(pllBox);
    std::size_t j=0;
    for(const auto& q:pll) {
        const auto pt=position(q);
        if(q.state==LockState::lost) p.fillRect(QRectF(pt.x()-2,pllBox.y(),4,pllBox.height()),QColor(230,74,63,95));
        line.append(pt);
        while(j<points.size() && s.decisions[points[j].index].symbol+1<q.symbol) ++j;
        for(auto k=j;k<points.size() && s.decisions[points[k].index].symbol+1==q.symbol;++k) {
            if(!s.fftSize || s.decisions[points[k].index].tone==d.tone) hits_.append({pt,int(k)});
        }
    }
    p.setPen(palette.tx);p.drawPolyline(line);
    if(at!=pll.end()) cursor(position(*at));
    p.restore();
}

QJsonObject VectorScope::report() const
{
    if(!data_ || stats_.points.empty())return {{"available",false},{"order_filter",order()}};
    const auto& a=stats_;const auto& selected=a.points[selected_];
    const auto& d=data_->decisions[selected.index];
    QJsonArray points,histogram,samples,history;
    for(const auto& x:a.points) {
        points.append(QJsonObject{{"index",int(x.index)},{"bit",qint64(x.bit)},{"order",x.order},{"valid_bits",x.validBits},
            {"tx",bits(x.tx,x.width)},{"rx",bits(x.rx,x.width)},{"wrong",x.wrong()},{"margin",x.margin},
            {"evm_pct",x.evm},{"mag_pct",x.magnitude},{"phase_deg",x.phase?QJsonValue(*x.phase):QJsonValue(QJsonValue::Null)}});
    }
    for(auto count:a.histogram)histogram.append(count);
    for(auto z:samples_.samples)samples.append(iq(z));
    for(const auto& h:persistence_)history.append(qint64(h->captureId));
    QJsonObject linked{{"decision",int(selected.index)},{"absolute_decision",qint64(data_->firstDecision+selected.index)},
        {"tx_iq",iq(d.sent)},{"decision_iq",iq(d.received)},
        {"symbol",qint64(d.symbol)},{"tone",d.tone},
        {"tap",signalNodeCode(samples_.source)},{"first",qint64(samples_.first)},{"iq",samples},
        {"fft_hz",d.tone?QJsonValue(d.tone*data_->sampleRate/data_->fftSize):QJsonValue(QJsonValue::Null)}};
    QJsonArray bins;
    for(std::size_t i=0;i<spectrum_.hz.size();++i)
        bins.append(QJsonArray{spectrum_.hz[i],spectrum_.amplitude[i]});
    linked.insert("local_fft_hz_amplitude",bins);
    for(const auto& p:carrier(*data_)) if(p.symbol==d.symbol+1) {
        linked.insert("pll_symbol",qint64(p.symbol));linked.insert("pll_error_deg",p.errorDeg);
        linked.insert("pll_estimate_hz",p.estimateHz);linked.insert("pll_state",carrierStateLabel(p.state));break;
    }
    for (const auto& t:eye_.traces()) if(t.symbol==d.symbol) {
        linked.insert("eye_axis",axis_->currentIndex());linked.insert("eye_center",t.center);break;
    }
    return {{"available",true},{"mode",mode_->currentText()},{"order_filter",order()},{"points",points},{"linked",linked},
        {"rms_pct",a.evm},{"peak_pct",a.points[a.worst].evm},{"peak_index",int(a.points[a.worst].index)},
        {"mag_rms_pct",a.magRms},{"mag_peak_pct",a.magPeak},{"phase_valid",int(a.phases)},
        {"phase_rms_deg",a.phases?QJsonValue(a.phaseRms):QJsonValue(QJsonValue::Null)},
        {"phase_peak_deg",a.phases?QJsonValue(a.phasePeak):QJsonValue(QJsonValue::Null)},
        {"histogram",histogram},{"bin_width",a.binWidth},{"wrong",int(a.wrong)},{"persistence",history},
        {"trigger",clip_.reason},{"trigger_index",clip_.index}};
}

QWidget* vectorReplayPage(QWidget* parent,VectorScope& live,std::function<void()> open)
{
    auto* page=new QWidget(parent);
    auto* layout=new QVBoxLayout(page);
    auto* note=new QLabel("在仪器的「矢量诊断」中选择「送入 M8」，可回看同一业务的触发前后快照。");
    note->setWordWrap(true);
    layout->addWidget(note);
    auto* controls=new QHBoxLayout;
    layout->addLayout(controls);
    auto* play=new QPushButton("逐快照播放");
    play->setCheckable(true);
    play->setEnabled(false);
    auto* seek=new QSlider(Qt::Horizontal);
    seek->setObjectName("m8ClipSeek");
    seek->setEnabled(false);
    auto* target=new QPushButton("回到标记");
    target->setEnabled(false);
    controls->addWidget(play);controls->addWidget(seek,1);controls->addWidget(target);
    auto* scope=new VectorScope(page,false);
    scope->setObjectName("m8ClipScope");
    layout->addWidget(scope,1);
    auto* timer=new QTimer(page);
    timer->setInterval(500);
    const auto clip=std::make_shared<VectorScope::Clip>();
    const auto showFrame=[=](int i) {
        if(i<0 || i>=int(clip->frames.size())) return;
        const auto& frame=clip->frames[i];
        const auto marked=clip->event==i;
        scope->accept(frame,marked?clip->index:-1);
        if(marked) scope->selectDecision(clip->index);
        note->setText(QStringLiteral("内存快照 %1 / %2 · %3 #%4 · 标记 %5 · %6   |   每步 0.5 秒，无媒体轨")
            .arg(i+1).arg(clip->frames.size()).arg(signalSourceName(frame->source)).arg(frame->sequence)
            .arg(clip->event+1).arg(clip->reason.isEmpty()?"手动选点":clip->reason));
    };
    scope->pause=[play]{ play->setChecked(false); };
    QObject::connect(play,&QPushButton::toggled,page,[=](bool on){
        if(on && seek->value()==seek->maximum()) seek->setValue(0);
        if(on) timer->start(); else timer->stop();
        play->setText(on?"暂停":"逐快照播放");
    });
    QObject::connect(timer,&QTimer::timeout,page,[=]{
        seek->setValue(seek->value()+1);
        if(seek->value()==seek->maximum() || !page->isVisible()) play->setChecked(false);
    });
    QObject::connect(seek,&QSlider::sliderPressed,page,scope->pause);
    QObject::connect(seek,&QSlider::valueChanged,page,showFrame);
    QObject::connect(target,&QPushButton::clicked,page,[=]{
        play->setChecked(false);
        if(seek->value()==clip->event) showFrame(clip->event);
        else seek->setValue(clip->event);
    });
    live.sendToReplay=[=](VectorScope::Clip captured){
        if(captured.frames.empty()) return;
        play->setChecked(false);
        scope->clear();
        *clip=std::move(captured);
        scope->restoreView(*clip);
        const int last=int(clip->frames.size())-1;
        if(clip->event<0) clip->event=last;
        const QSignalBlocker block(seek);
        seek->setRange(0,last);
        seek->setValue(clip->event);
        play->setEnabled(last>0);seek->setEnabled(last>0);target->setEnabled(true);
        showFrame(clip->event);
        open();
    };
    return page;
}
