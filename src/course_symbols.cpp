#include "course_symbols.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

CourseCapture::CourseCapture(const psk::Run& r,std::size_t limit)
    :config(r.config),training(r.trainingSymbols),sps(r.samplesPerSymbol),
     width(psk::bitsPerSymbol(config.modulation)),total(r.constellation.size()),sigma(r.noiseDeviation)
{
    const auto n=std::min(total,limit);
    const auto nbits=std::min(n*width,r.sent.size());
    tx.assign(r.sent.begin(),r.sent.begin()+nbits);
    rx.assign(r.received.begin(),r.received.begin()+nbits);
    decisions.assign(r.constellation.begin(),r.constellation.begin()+n);
    clock.assign(r.decisionSample.begin(),r.decisionSample.begin()+n);
    const auto span=std::max((training+n+3)*sps,
        std::size_t(std::ceil(clock.empty()?0.:std::max(0.,*std::max_element(clock.begin(),clock.end()))))+3*sps);
    for (std::size_t i=0;i<nodes.size();++i)
        nodes[i].assign(r.nodes[i].begin(),r.nodes[i].begin()+std::min(r.nodes[i].size(),span));
}

class CourseSymbols::Scope final : public QWidget {
public:
    std::shared_ptr<const CourseCapture> data;
    int k=0;
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(rect(),QColor("#101f31"));
        const QColor tx("#56deca"),rx("#9bb9ff"),warn("#ffbc72"),ink("#e2eefe"),muted("#9fbbd5");
        if (!data || data->clock.empty()) {
            p.setPen(muted);
            p.drawText(rect(),Qt::AlignCenter,"完成实验后选择测量点查看码元");
            return;
        }
        const auto& d=*data;
        const double center=(d.training+k)*d.sps+(d.sps-1)*.5;
        const double decided=d.clock[k];
        const auto word=[&](const psk::Bits& bits){
            QString v;
            for (int j=k*d.width;j<(k+1)*d.width;++j)
                v+=j<int(bits.size())?QChar('0'+bits[j]):QChar(0xb7);
            return v;
        };
        const auto sent=word(d.tx),received=word(d.rx);
        const auto z=d.decisions[k];
        p.setPen(sent==received?tx:warn);
        p.drawText(10,21,QString("发送 %1   →   判决 %2   ·   %3   |   判决输入 %4 %5 %6j")
            .arg(sent,received,sent==received?"一致":"误码").arg(z.real(),0,'f',3)
            .arg(z.imag()<0?"−":"+").arg(std::abs(z.imag()),0,'f',3));
        p.setPen(muted);
        p.drawText(10,43,QString("发送中心 %1   →   接收抽样 %2 点    ·    偏移 %3 T    ·    前导 %4 码元    ·    噪声 σ %5")
            .arg(center,0,'f',1).arg(decided,0,'f',2).arg((decided-center)/d.sps,0,'f',3)
            .arg(d.training).arg(d.sigma,0,'g',3));
        static const QStringList names{"s   数字基带","b   发送低通","c   PSK 调制","d   信道输出","e   接收带通","f    相干解调","g   接收低通"};
        const int x0=116,x1=width()-12;
        const double h=(height()-84.)/7;
        const double step=(x1-x0)/(5.*d.sps);
        for (int i=0;i<7;++i) {
            const auto& a=d.nodes[i];
            const double t=i<3?center:decided, y=54+(i+.5)*h;
            const int begin=std::max(0,int(std::ceil(t-2.5*d.sps)));
            const int end=std::min(int(a.size()),int(std::floor(t+2.5*d.sps))+1);
            const int mid=(x0+x1)/2;
            p.fillRect(QRectF(mid-.5*d.sps*step,y-.48*h,d.sps*step,.96*h),QColor("#21394d"));
            p.setPen(QColor("#31475e"));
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
        p.drawText(10,height()-9,"窗口 ±2.5 T   ·   各行独立归一   ·   FIR 已补偿群延时   ·   虚线对准各自时钟");
        p.setPen(tx);p.drawText(width()-116,height()-9,"实部");
        p.setPen(rx);p.drawText(width()-60,height()-9,"虚部");
    }
};

CourseSymbols::CourseSymbols(const QString& scope)
{
    auto* layout=new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    header_=new QLabel;
    layout->addWidget(header_);
    scope_=new Scope;
    scope_->setObjectName(scope+"SymbolDiagram");
    scope_->setMinimumHeight(310);
    layout->addWidget(scope_,1);
    auto* row=new QHBoxLayout;
    play_=new QPushButton("自动逐码元");
    play_->setCheckable(true);
    cursor_=new QSlider(Qt::Horizontal);
    cursor_->setObjectName(scope+"SymbolCursor");
    cursor_->setPageStep(1);
    error_=new QPushButton("首个误码");
    row->addWidget(play_);
    row->addWidget(cursor_,1);
    row->addWidget(error_);
    layout->addLayout(row);
    auto* timer=new QTimer(this);
    timer->setInterval(450);
    connect(play_,&QPushButton::toggled,timer,[timer](bool on){if (on) timer->start();else timer->stop();});
    connect(timer,&QTimer::timeout,this,[this]{
        if (isVisible()) cursor_->setValue((cursor_->value()+1)%(cursor_->maximum()+1));
    });
    connect(cursor_,&QSlider::valueChanged,this,[this]{refresh();});
    connect(cursor_,&QSlider::sliderPressed,this,[this]{play_->setChecked(false);});
    connect(error_,&QPushButton::clicked,this,[this]{
        play_->setChecked(false);
        const auto& d=*scope_->data;
        const auto it=std::mismatch(d.tx.begin(),d.tx.end(),d.rx.begin());
        cursor_->setValue(int(it.first-d.tx.begin())/d.width);
    });
    setEnabled(false);
}

void CourseSymbols::showCapture(std::shared_ptr<const CourseCapture> capture)
{
    scope_->data=std::move(capture);
    const auto& d=*scope_->data;
    setEnabled(!d.clock.empty());
    cursor_->setRange(0,std::max(0,int(d.clock.size())-1));
    error_->setEnabled(d.tx!=d.rx);
    refresh();
}

void CourseSymbols::refresh()
{
    const auto& d=*scope_->data;
    const auto& c=d.config.channel;
    scope_->k=cursor_->value();
    header_->setText(QString("%1  ·  %2 Hz  ·  %3  ·  %4  ·  回波 %5  ·  码元 %6 / %7%8")
        .arg(d.width==1?"BPSK":d.width==2?"QPSK":"8PSK").arg(d.config.sampleRate)
        .arg(c.noise?QString("Eb/N₀ %1 dB").arg(c.ebN0Db):"无噪声",
             c.radio.model==psk::Fading::rician?"莱斯":c.radio.model==psk::Fading::rayleigh?"瑞利":"静态")
        .arg(c.echoGain).arg(scope_->k+1).arg(d.clock.size())
        .arg(d.total>d.clock.size()?QString("（共 %1）").arg(d.total):QString()));
    scope_->update();
}
