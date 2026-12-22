#include "lab_theme.hpp"
#include "course_symbols.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSlider>
#include <QSignalBlocker>
#include <QtConcurrentRun>
#include <utility>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

CourseCapture::CourseCapture(const psk::Run& r)
    :config(r.config),nodes(r.nodes),tx(r.sent),rx(r.received),decisions(r.constellation),
     clock(r.decisionSample),training(r.trainingSymbols),sps(r.samplesPerSymbol),
     width(psk::bitsPerSymbol(config.modulation)),sigma(r.noiseDeviation),causal(r.config.firPath!=psk::FirPath::aligned),
     telegram(r.telegram.has_value()) {}

class CourseSymbols::Scope final : public QWidget {
public:
    std::shared_ptr<const CourseCapture> data;
    int k=0;
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(rect(),labtheme::colors().surface);
        const auto& palette=labtheme::colors();
        const auto &tx=palette.tx,&rx=palette.rx,&warn=palette.warning,&ink=palette.text,&muted=palette.muted;
        if (!data) {
            p.setPen(muted);
            p.drawText(rect(),Qt::AlignCenter,"完成实验后选择测量点查看码元");
            return;
        }
        const auto& d=*data;
        if (k < -d.training || k >= int(d.clock.size())) {
            p.setPen(warn);
            p.drawText(rect(),Qt::AlignCenter,"无有效观测，未形成判决");
            return;
        }
        const double center=(d.training+k)*d.sps+(d.sps-1)*.5;
        const double lag=d.causal ? d.config.filterOrder*.5 : 0.;
        const double decided=k<0?center+3*lag:d.clock[k];
        const auto word=[&](const psk::Bits& bits){
            QString v;
            for (int j=k*d.width;j<(k+1)*d.width;++j)
                v+=j<int(bits.size())?QChar('0'+bits[j]):QChar(0xb7);
            return v;
        };
        if (k<0) {
            p.setPen(warn);
            p.drawText(10,21,QString("接收同步   ·   已知前导 %1 / %2").arg(d.training+k+1).arg(d.training));
            p.setPen(muted);
            p.drawText(10,43,QString("各节点按发送时钟 %1 点观察   ·   前导用于估计定时和载波，不计入数据 BER").arg(center,0,'f',1));
        } else {
            const auto sent=word(d.tx),received=word(d.rx);
            const auto z=d.decisions[k];
            p.setPen(sent==received?tx:warn);
            const auto part=!d.telegram ? QString{} : k*d.width<int(psk::telegramHeaderBits) ? QString("帧头   ") : QString("正文与校验   ");
            p.drawText(10,21,part+QString("发送 %1   →   判决 %2   ·   %3   |   判决输入 %4 %5 %6j")
                .arg(sent,received,sent==received?"一致":"误码").arg(z.real(),0,'f',3)
                .arg(z.imag()<0?"−":"+").arg(std::abs(z.imag()),0,'f',3));
            p.setPen(muted);
            p.drawText(10,43,QString("发送中心 %1   →   接收抽样 %2 点    ·    偏移 %3 T    ·    前导 %4 码元    ·    噪声 σ %5")
                .arg(center,0,'f',1).arg(decided,0,'f',2).arg((decided-center)/d.sps,0,'f',3)
                .arg(d.training).arg(d.sigma,0,'g',3));
        }
        static const QStringList names{"s   数字基带","b   发送低通","c   PSK 调制","d   信道输出","e   接收带通","f    相干解调","g   接收低通"};
        const int x0=116,x1=width()-12;
        const double h=(height()-84.)/7;
        const double step=(x1-x0)/(5.*d.sps);
        for (int i=0;i<7;++i) {
            const auto& a=d.nodes[i];
            const double t=i==0?center:i<3?center+lag:i==3?decided-2*lag:i<=5?decided-lag:decided;
            const double y=54+(i+.5)*h;
            const int begin=std::max(0,int(std::ceil(t-2.5*d.sps)));
            const int end=std::min(int(a.size()),int(std::floor(t+2.5*d.sps))+1);
            const int mid=(x0+x1)/2;
            p.fillRect(QRectF(mid-.5*d.sps*step,y-.48*h,d.sps*step,.96*h),labtheme::wash(tx));
            p.setPen(palette.border);
            p.drawLine(QPointF(x0,y),QPointF(x1,y));
            p.setPen(i==3?warn:ink);
            p.drawText(10,qRound(y)+4,names[i]);
            double peak=.001;
            for (int j=begin;j<end;++j) peak=std::max(peak,std::abs(a[j]));
            for (int q=0;q<2;++q) {
                QPainterPath path;
                for (int j=begin;j<end;++j) {
                    const double value=q?a[j].imag():a[j].real();
                    QPointF point(mid+(j-t)*step,y-value*.40*h/peak);
                    if (j==begin) path.moveTo(point); else path.lineTo(point);
                }
                p.setPen(QPen(q?rx:tx,1.45));
                p.drawPath(path);
            }
            p.setPen(QPen(warn,1,Qt::DashLine));
            p.drawLine(QPointF(mid,y-.48*h),QPointF(mid,y+.48*h));
        }
        p.setPen(muted);
        p.drawText(10,height()-9,d.causal
            ? QString("窗口 ±2.5 T   ·   每级 FIR 延时 %1 点   ·   虚线跟随三级实际时延").arg(lag)
            : QString("窗口 ±2.5 T   ·   各行独立归一   ·   FIR 已补偿群延时   ·   虚线对准各自时钟"));
        p.setPen(tx);p.drawText(width()-116,height()-9,"实部");
        p.setPen(rx);p.drawText(width()-60,height()-9,"虚部");
    }
};

CourseSymbols::CourseSymbols(const QString& scope)
{
    auto* layout=new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    header_=new QLabel;
    header_->setObjectName(scope+"SymbolInfo");
    layout->addWidget(header_);
    scope_=new Scope;
    scope_->setObjectName(scope+"SymbolDiagram");
    scope_->setMinimumHeight(310);
    layout->addWidget(scope_,1);
    auto* row=new QHBoxLayout;
    mode_=symbolModeBox(scope+"SymbolMode","判决追踪");
    mode_->setToolTip("连续演示包含已发送的前导和全部数据。判决追踪定位首个误码，无误码时定位最后一个判决。");
    speed_=new QComboBox;
    speed_->setObjectName(scope+"SymbolSpeed");
    for (int seconds:{2,4,8}) speed_->addItem(QString("%1 秒/帧").arg(seconds),-1000*seconds);
    speed_->setCurrentIndex(1);
    for (int n:{1,5,20}) speed_->addItem(QString("%1 格/s").arg(n),1000/n);
    cursor_=new QSlider(Qt::Horizontal);
    cursor_->setObjectName(scope+"SymbolCursor");
    cursor_->setPageStep(1);
    error_=new QPushButton("首个误码");
    row->addWidget(mode_);
    row->addWidget(speed_);
    row->addWidget(cursor_,1);
    row->addWidget(error_);
    layout->addLayout(row);
    timer_=new QTimer(this);
    timer_->setObjectName(scope+"SymbolClock");
    timer_->setTimerType(Qt::PreciseTimer);
    connect(timer_,&QTimer::timeout,this,[this]{
        if (!isVisible() || !scope_->data || mode()!=SymbolMode::cycle) return;
        const QSignalBlocker block(cursor_);
        cursor_->setValue(speed_->currentData().toInt()<0?cycle_.next():(cursor_->value()+1)%(cursor_->maximum()+1));
        refresh();
    });
    connect(speed_,&QComboBox::currentIndexChanged,this,&CourseSymbols::resetClock);
    connect(mode_,&QComboBox::currentIndexChanged,this,&CourseSymbols::showCurrent);
    connect(cursor_,&QSlider::valueChanged,this,[this]{mode_->setCurrentIndex(int(SymbolMode::frozen));refresh();});
    connect(cursor_,&QSlider::sliderPressed,this,[this]{mode_->setCurrentIndex(int(SymbolMode::frozen));});
    connect(error_,&QPushButton::clicked,this,[this]{
        mode_->setCurrentIndex(int(SymbolMode::frozen));
        const auto& d=*scope_->data;
        const auto it=std::mismatch(d.tx.begin(),d.tx.end(),d.rx.begin(),d.rx.end());
        cursor_->setValue(d.training+int(it.first-d.tx.begin())/d.width);
    });
    connect(&work_,&QFutureWatcher<Capture>::finished,this,[this]{
        const bool use=loading_==requested_;
        loading_=0;
        if (use) accept(work_.result());
        else if (pending_) fetch();
    });
    setEnabled(false);
}

void CourseSymbols::showCapture(Capture capture)
{
    ++requested_;
    pending_={};
    accept(std::move(capture));
}

void CourseSymbols::selectPoint(psk::Configuration config,psk::ErrorPoint point)
{
    ++requested_;
    // Reuse the exact sweep seed, input length and receiver. Only one row
    // is being computed at a time, even if the user scrolls the table fast.
    pending_=[config,point]()->Capture {
        Capture capture;
        try {
            psk::sweep(config,{point.sampleRate},{point.ebN0Db},point.bits,[&](const psk::Run& run){
                if (run.bitErrors==point.errors && run.sent.size()==point.bits)
                    capture=std::make_shared<CourseCapture>(run);
                return true;
            });
        } catch (const std::exception&) {return {};}
        return capture;
    };
    if (mode()!=SymbolMode::frozen) {
        timer_->stop();
        header_->setText("正在按扫描点的参数和种子复算整帧…");
    }
    if (!loading_) fetch();
}

void CourseSymbols::fetch()
{
    loading_=requested_;
    work_.setFuture(QtConcurrent::run(std::exchange(pending_,{})));
}

void CourseSymbols::accept(Capture capture)
{
    latest_=std::move(capture);
    if (!latest_) {
        timer_->stop();
        header_->setText("整帧复算未通过核对");
        scope_->data.reset();
        scope_->update();
        setEnabled(false);
        return;
    }
    setEnabled(true);
    showCurrent();
}

void CourseSymbols::showCurrent()
{
    timer_->stop();
    speed_->setEnabled(mode()==SymbolMode::cycle);
    if (mode()==SymbolMode::frozen && scope_->data) {refresh();return;}
    if (!latest_) return;
    scope_->data=latest_;
    const auto& d=*latest_;
    const QSignalBlocker block(cursor_);
    if (!d.training && d.clock.empty()) {
        cursor_->setRange(0,0);
        error_->setEnabled(false);
        header_->setText("无有效接收样点，未形成判决");
        scope_->update();
        return;
    }
    cursor_->setRange(0,d.training+int(d.clock.size())-1);
    const auto diff=std::mismatch(d.tx.begin(),d.tx.end(),d.rx.begin(),d.rx.end());
    const bool mismatch=diff.first!=d.tx.end() && diff.second!=d.rx.end();
    error_->setEnabled(mismatch);
    if (mode()==SymbolMode::track) {
        cursor_->setValue(!mismatch?cursor_->maximum():d.training+int(diff.first-d.tx.begin())/d.width);
    } else cursor_->setValue(0);
    resetClock();
    refresh();
}

void CourseSymbols::resetClock()
{
    if (!scope_->data || mode()!=SymbolMode::cycle ||
        (!scope_->data->training && scope_->data->clock.empty())) return;
    const int speed=speed_->currentData().toInt();
    if (speed<0) {
        cycle_.reset(-speed,{scope_->data->training,int(scope_->data->clock.size())});
        cycle_.seek(cursor_->value());
    }
    timer_->start(speed<0?SymbolCycle::tickMs:speed);
}

void CourseSymbols::refresh()
{
    if (!scope_->data) return;
    const auto& d=*scope_->data;
    const auto& c=d.config.channel;
    scope_->k=cursor_->value()-d.training;
    header_->setText(QString("%1  ·  %2 Hz  ·  %3  ·  %4  ·  回波 %5  ·  码元 %6 / %7%8")
        .arg(d.width==1?"BPSK":d.width==2?"QPSK":"8PSK").arg(d.config.sampleRate)
        .arg(c.noise?QString("Eb/N₀ %1 dB").arg(c.ebN0Db):"无噪声",
             c.radio.model==psk::Fading::rician?"莱斯":c.radio.model==psk::Fading::rayleigh?"瑞利":"静态")
        .arg(c.echoGain).arg(cursor_->value()+1).arg(cursor_->maximum()+1)
        .arg(scope_->data!=latest_?"   ·   冻结中，切换模式查看新结果":""));
    scope_->update();
}
