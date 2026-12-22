#include "lab_theme.hpp"
#include "file_symbols.hpp"
#include "carrier_report.hpp"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <cmath>

namespace {
using Trace=psk::SymbolTrace;
using Tap=psk::SymbolTap;
using Part=psk::FrameSample::Part;
QString word(unsigned value,int width) {
    return QString::number(value,2).rightJustified(width,'0');
}
QString alphabet(int width) {
    if (width==1) return "BPSK";
    if (width==2) return "QPSK";
    if (width==3) return "8PSK";
    return QString::number(1<<width)+"QAM";
}
QString iq(psk::Complex z,int precision=2) {
    return QStringLiteral("%1%2%3j").arg(z.real(),0,'f',precision)
        .arg(std::signbit(z.imag())?"":"+").arg(z.imag(),0,'f',precision);
}
QString carrier(int k) {
    return k>0 ? QString("+%1").arg(k) : QString::number(k);
}
QString partName(Part kind,bool single) {
    switch(kind) {
    case Part::guard: return "保护间隔";
    case Part::training: return single?"训练码元":"训练块";
    case Part::pilot: return "跟踪导频";
    case Part::feedback: return "反向选阶反馈";
    default: return single?"数据码元":"数据块";
    }
}
QString frameStatus(const Trace& f) {
    if (f.accepted) return "CRC 通过";
    switch(f.failure) {
    case psk::FrameFailure::crc: return "CRC 拒收";
    case psk::FrameFailure::header: return "帧头错误";
    case psk::FrameFailure::sequence: return "帧序错误";
    case psk::FrameFailure::length: return "长度错误";
    default: return "末帧标志错误";
    }
}
QString pathName(const psk::LinkConfig& c) {
    if (c.radio.model==psk::Fading::rayleigh) return "瑞利";
    if (c.radio.model==psk::Fading::rician) return "莱斯";
    return c.echoGain?"双径":"直达";
}
QString field(const Trace& f,std::size_t byte) {
    if (byte<12) return QString("帧头 [%1]").arg(byte);
    if (byte<12+f.payloadSize) return QString("负载 [%1]").arg(byte-12);
    if (byte<12+psk::payloadBytes) return "尾帧补齐";
    return "CRC32";
}
QString hexByte(std::uint8_t b) {
    return "0x"+QString::number(b,16).rightJustified(2,'0').toUpper();
}
QString bits(const psk::Bits& vector,const Tap& t) {
    QString result;
    for (int b=0;b<t.width;++b)
        result+=t.firstBit+b<vector.size()?QChar('0'+vector[t.firstBit+b]):QChar(0xb7);
    return result;
}
int toneAt(int index) { return index<20 ? index-20 : index-19; }
bool pilot(int k) { return std::abs(k)==7 || std::abs(k)==17; }
bool serial(const Trace& f) { return f.link.mode==psk::PhysicalLink::singleCarrier; }
bool mismatch(const Trace& f,const Tap& t) {
    const auto n=t.firstBit<f.encoded.size()?std::min<std::size_t>(t.width,f.encoded.size()-t.firstBit):0;
    return ((t.txWord^t.rxWord)>>(t.width-n))!=0;
}
// The inverse address is based on the actual tap order, including all
// training and pilot slots. Feedback has duration but no forward taps.
int airSample(const Trace& f,int tap) {
    if (serial(f)) return tap*2;
    const int block=tap/40;
    return block*80+16+(block>=int(f.air.training)?int(f.air.feedbackBits)*2:0);
}
}

class TraceCanvas final : public QWidget {
public:
    explicit TraceCanvas(QWidget* parent):QWidget(parent) {
        setObjectName("symbolDiagram");
        setMinimumHeight(358);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
        setCursor(Qt::CrossCursor);
    }
    std::shared_ptr<const Trace> frame;
    psk::LinkConfig config;
    int sample=0, tone=0, bit=0;
    bool packet=false;
    std::function<void(int)> selectSample,selectTone;
protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override {
        if(e->buttons().testFlag(Qt::LeftButton)) mousePressEvent(e);
    }
private:
    QRect waves_,tones_;
    int first_=0,span_=0;
};

void TraceCanvas::mousePressEvent(QMouseEvent* e)
{
    if (!frame) return;
    const auto pos=e->position().toPoint();
    if (waves_.contains(pos)) {
        selectSample(first_+qRound((pos.x()-waves_.left())*double(span_-1)/std::max(1,waves_.width()-1)));
    } else if (tones_.contains(pos)) {
        selectTone(std::clamp((pos.x()-tones_.left())*40/tones_.width(),0,39));
    }
}

void TraceCanvas::paintEvent(QPaintEvent*)
{
    const auto& palette=labtheme::colors();
    const auto &tx=palette.tx,&rx=palette.rx,&amber=palette.warning,&bad=palette.error,
               &ink=palette.text,&muted=palette.muted,&grid=palette.grid,&dark=palette.field;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const auto draw=[&](QRect box,const QString& str,QColor col,int size=12,bool bold=false,
                        int alignment=Qt::AlignCenter) {
        QFont f=font();
        f.setPixelSize(size);
        f.setBold(bold);
        p.setFont(f);
        p.setPen(col);
        p.drawText(box,alignment,p.fontMetrics().elidedText(str,Qt::ElideRight,box.width()));
    };
    const int left=Qt::AlignLeft|Qt::AlignVCenter;
    const auto panel=[&](QRect rect,QColor fill,QColor edge) {
        p.setBrush(fill); p.setPen(edge);
        p.drawRoundedRect(rect.adjusted(0,0,-1,-1),6,6);
    };
    const auto& c=frame?frame->link:config;
    const bool sc=c.mode==psk::PhysicalLink::singleCarrier;
    const bool adaptive=c.mode==psk::PhysicalLink::adaptiveOfdm;
    const auto* t=frame?frame->at(sample,tone):nullptr;
    const auto slot=frame?psk::locateFrameSample(frame->air,c.mode,sample):
        psk::FrameSample{Part::data,0,0,1,false};
    const bool hasWord=t && t->width;
    const bool hasBit=hasWord && t->firstBit+bit<frame->encoded.size();
    const bool wrong=hasWord && mismatch(*frame,*t);
    const auto origin=hasBit?frame->origin(t->firstBit+bit):psk::BitOrigin{};
    const auto path=pathName(c);
    const auto role=slot.part==Part::data && !hasWord && frame?QString("跟踪导频"):partName(slot.part,sc);
    const auto selectedWord=hasWord?word(t->txWord,t->width):role;
    const auto coded=c.fec?"Hamming (7,4)":"不纠错";
    const auto modulation=hasWord?alphabet(t->width):adaptive?QString("自适应"):alphabet(psk::bitsPerSymbol(c.modulation));
    // The two ends of the diagram refer to the source byte of the selected
    // encoded bit. Interleaving means adjacent mapped bits need not be neighbours.
    struct Stage { QString title,value,detail; QColor color; };
    const QString ref=frame?role:"等待帧";
    const auto state=t?carrierStateLabel(t->lock):carrierModeLabel(c.carrier.mode);
    std::array<Stage,7> stages{{
        {"分帧 + CRC",hasBit?field(*frame,origin.byte):frame?ref:"文件字节",
            hasBit?hexByte(frame->framed.at(origin.byte)):"1 KiB / 帧",tx},
        {c.fec?"Hamming · 交织":"串行比特",hasWord?bits(frame->encoded,*t):QString(coded),
            hasBit && c.fec?QString("码字第 %1 位").arg(origin.column):c.fec?"按列读出":"直通",tx},
        {adaptive?"扰码 · 映射":"码元映射",frame?selectedWord:modulation,
            hasWord?modulation:sc?"串行 PSK":"36 数据 + 4 导频",tx},
        {sc?"发射成形":"多载波合成",sc?"根升余弦":"64 点 IFFT",
            sc?"2 点 / T":"加 16 点前缀",tx},
        {"无线信道",path+(c.echoGain && c.radio.model!=psk::Fading::none?" + 回波":""),
            c.noise?QString("SNR %1 dB").arg(c.sampleSnrDb):QString("无加性噪声"),amber},
        {sc?"匹配 · 同步":"去前缀 · FFT",state,sc?"抽样 / 校相":"导频 / 均衡",rx},
        {adaptive?"判决 · 解扰":"判决 · 恢复",hasWord?word(t->rxWord,t->width):frame?ref:"解码 + CRC",
            frame?frameStatus(*frame):"接收文件",wrong || (frame && !frame->accepted)?bad:rx}
    }};
    const bool feedback=slot.part==Part::feedback;
    if (feedback) {
        // Each feedback field describes one of the 36 DATA tones. Its
        // value comes from the mapper, not from a synthetic return modem.
        const int fieldIndex=int(slot.index/3);
        int active=0, ordinal=0;
        for (;active<40;++active)
            if (!pilot(toneAt(active)) && ordinal++==fieldIndex) break;
        const auto* allocation=frame->at(int(frame->air.training*80+frame->air.feedbackBits*2),active);
        const QString level=allocation?alphabet(allocation->width):QString("—");
        stages={{
            {"发送缓存","暂停数据映射","等待选阶",tx},
            {"装载表",QString("第 %1 / 36 路").arg(fieldIndex+1),"每路 3 位",tx},
            {"映射阶数",level,"下一数据段",tx},
            {"等效反馈",QString("第 %1 / 108 位").arg(slot.index+1),"2 点 / 位",amber},
            {"反馈时隙","216 采样点","无反向波形",amber},
            {"子载波选阶","k="+carrier(toneAt(active)),level,rx},
            {"接收估计",QString("%1 dB").arg(frame->toneSnr[active],0,'f',1),"训练序列",rx}
        }};
    }
    const bool compact=width()<900;
    const int gap=compact?10:19;
    const int available=width()-6*gap;
    const int fontPx=width()>=970?13:width()<715?10:11;
    for (int i=0;i<7;++i) {
        const auto& s=stages[i];
        const int x=i*available/7+i*gap, w=(i+1)*available/7-i*available/7;
        if (i) {
            p.setPen(QPen(s.color,1.5));
            p.drawLine(x-gap+2,34,x-3,34);
            const int tip=feedback?x-gap+2:x-3,tail=tip+(feedback?4:-4);
            p.drawLine(tail,30,tip,34);p.drawLine(tail,38,tip,34);
        }
        panel({x,1,w,68},labtheme::wash(s.color),labtheme::wash(s.color,45));
        draw({x+2,5,w-4,18},compact && s.title=="Hamming · 交织"?"编码 · 交织":s.title,s.color,fontPx,true);
        draw({x+2,25,w-4,20},s.value,ink,fontPx+1,true);
        draw({x+2,46,w-4,17},s.detail,muted,fontPx-1);
    }
    tones_={};
    waves_={};
    if (!frame) {
        panel({0,79,width(),height()-80},dark,grid);
        draw({10,92,width()-20,height()-128},packet?"等待分组 · 码元、传播波形与接收判决将同步显示":
            "发送文件后，同一空口时刻的码元、传播波形与接收判决将在这里联动显示",muted,14);
        return;
    }
    const auto& f=*frame;
    const int foot=sc?50:88;
    const int bottom=height()-foot;
    const int scopeWidth=std::clamp(width()/4,152,288);
    const int main=width()-scopeWidth-9;
    const int labelW=width()>1000?126:compact?88:102;
    const int top=78;
    const int margin=20;
    const int bitsH=40;
    const int plotTop=top+margin+bitsH;
    const int chartH=bottom-plotTop-6;
    panel({0,top,main,bottom-top},dark,grid);
    panel({main+9,top,scopeWidth,bottom-top},dark,grid);
    const int plotW=main-labelW-8;
    waves_={labelW,top+margin,plotW,bottom-top-margin-6};
    const int n=int(f.samples);
    const int win=sc?(plotW>575?32:plotW>400?24:16):240;
    span_=std::min(n,win);
    first_=std::clamp(sample-span_/2,0,n-span_);
    if (!sc && slot.part!=Part::feedback) {
        // Keep the entire selected OFDM block and enough of its neighbours
        // in view. A prefix is part of the same parallel symbol.
        first_=std::clamp(sample-slot.offset-80,0,n-span_);
    }
    const auto xAt=[&](int pos) {
        return labelW+(pos-first_)*double(plotW-1)/(span_-1);
    };
    draw({9,top,96,margin},"共用样点轴",muted,11,false,left);
    draw({labelW,top,plotW/3,margin},QString("%1").arg(first_+1),muted,11,false,left);
    draw({labelW+plotW/2-122,top,74,margin},"I  同相",tx,11,true);
    draw({labelW+plotW/2-48,top,74,margin},"Q  正交",palette.violet,11,true);
    draw({labelW+plotW/2+26,top,96,margin},QString("%1 MS/s").arg(c.sampleRate/1e6),ink,11);
    draw({labelW,top,plotW-2,margin},QString("%1").arg(first_+span_),muted,11,false,Qt::AlignRight|Qt::AlignVCenter);
    draw({8,top+margin,labelW-8,20},sc?"映射字":"映射字  k="+carrier(toneAt(tone)),tx,11,false,left);
    draw({8,top+margin+20,labelW-8,20},"判决字",rx,11,false,left);
    p.save();p.setClipRect(waves_);
    for (int i=first_;i<first_+span_;) {
        const auto a=psk::locateFrameSample(f.air,c.mode,i);
        const auto* item=f.at(i,tone);
        const int start=i-a.offset, end=start+a.length;
        const auto l=qRound(xAt(start)), r=qRound(xAt(end));
        const bool active=sample>=start && sample<end;
        if(!sc && a.part!=Part::feedback)
            p.fillRect(l,plotTop,qRound(xAt(start+16))-l,chartH,palette.raised);
        if(a.part==Part::feedback) {
            p.fillRect(l,top+margin,r-l,bottom-top-margin-6,labtheme::wash(amber));
        } else {
            p.setPen(grid);
            p.drawLine(l,top+margin,l,bottom-6);
            const bool error=item && mismatch(f,*item);
            if (active || error) p.fillRect(l,top+margin,r-l,bitsH,error?labtheme::wash(bad,27):labtheme::wash(tx,25));
            if (item && item->width) {
                const int px=std::min(13,std::max(9,(r-l-1)*5/(3*item->width)));
                draw({l,top+margin,r-l,20},word(item->txWord,item->width),tx,px,active);
                draw({l,top+margin+20,r-l,20},word(item->rxWord,item->width),error?bad:rx,px,active);
            } else {
                const QString mark=a.part==Part::training?"T":a.part==Part::guard?"G":"P";
                draw({l,top+margin,r-l,bitsH},mark,amber,12,true);
            }
        }
        i=end;
    }
    p.restore();
    const auto addr=f.iqIndex(sample);
    const std::array<const psk::Signal*,4> series{&f.tx,&f.clean,&f.channel,&f.receiver};
    const QStringList names={sc?"发射 RRC":"发射 IFFT + CP","传播后 · 加噪前","信道输出",sc?"匹配滤波后":"同步后 · 去前缀前"};
    double peak=1;
    for (int i=first_;i<first_+span_;++i) if (const auto q=f.iqIndex(i))
        for (const auto* z:series) peak=std::max({peak,std::abs((*z)[*q].real()),std::abs((*z)[*q].imag())});
    const auto sampleX=xAt(sample);
    for (int row=0;row<4;++row) {
        const auto& z=*series[row];
        const auto y=plotTop+row*chartH/4,h=plotTop+(row+1)*chartH/4-y;
        const double mid=y+h*.5,scale=(h-6)*.5/peak;
        p.setPen(grid);p.drawLine(6,y,main-6,y);
        p.setPen(palette.border);p.drawLine(labelW,qRound(mid),main-8,qRound(mid));
        draw({8,y+1,labelW-9,h/2},names[row],ink,11,false,left);
        draw({8,y+h/2,labelW-9,h/2},addr?iq(z[*addr]):"无正向采样",muted,11,false,left);
        for (int q=1;q>=0;--q) {
            const auto color=q?palette.violet:tx;
            QPainterPath line;
            bool connected=false;
            for (int i=first_;i<first_+span_;++i) {
                const auto a=f.iqIndex(i);
                if (!a) {connected=false;continue;}
                const QPointF pt(xAt(i),mid-scale*(q?z[*a].imag():z[*a].real()));
                if(connected) line.lineTo(pt); else line.moveTo(pt);
                connected=true;
            }
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(color,1.25));
            p.drawPath(line);
            if (addr) {
                p.setBrush(color);p.setPen(Qt::NoPen);
                p.drawEllipse(QPointF(sampleX,mid-scale*(q?z[*addr].imag():z[*addr].real())),3.,3.);
            }
        }
    }
    p.setPen(QPen(amber,1,Qt::DashLine));
    p.drawLine(QPointF(sampleX,plotTop),QPointF(sampleX,bottom-6));
    if (f.air.feedbackBits) {
        const int lo=std::max(first_,int(f.air.training)*80);
        const int hi=std::min(first_+span_,int(f.air.training)*80+int(f.air.feedbackBits)*2);
        if (xAt(hi)-xAt(lo)>55)
            draw({qRound(xAt(lo)),top+margin,qRound(xAt(hi)-xAt(lo)),bitsH},"← 反馈占时",amber,11,true);
    }
    const int sx=main+9;
    const QString title=hasWord ? modulation+(sc?QString{}:"   k="+carrier(t->tone)) : role;
    draw({sx,top+3,scopeWidth,20},title,ink,13,true);
    const int side=std::min(scopeWidth-30,bottom-top-87);
    if (t && slot.part!=Part::guard) {
        const QPointF center(sx+scopeWidth*.5,top+25+(bottom-top-91)*.5);
        const double extent=std::max({1.55,std::abs(t->received.real())*1.1,std::abs(t->received.imag())*1.1,
                                      std::abs(t->before.real())*1.1,std::abs(t->before.imag())*1.1});
        const double radius=side*.5;
        const auto pt=[&](psk::Complex v) {
            return center+QPointF(v.real(),-v.imag())*(radius/extent);
        };
        p.setPen(palette.border); p.setBrush(Qt::NoBrush);
        p.drawLine(center-QPointF(radius,0),center+QPointF(radius,0));
        p.drawLine(center-QPointF(0,radius),center+QPointF(0,radius));
        p.drawEllipse(center,radius/extent,radius/extent);
        draw({int(center.x()+radius),int(center.y()-20),13,17},"I",muted,10);
        draw({int(center.x()+2),int(center.y()-radius),14,15},"Q",muted,10);
        if (hasWord) {
            p.setPen(Qt::NoPen);p.setBrush(palette.disabled);
            for (const auto z:psk::constellationAlphabet(1<<t->width))
                p.drawEllipse(pt(z),1.65,1.65);
            // The cloud contains received decisions on this same tone, not
            // bins from unrelated modulation orders or generated jitter.
            p.setBrush(QColor(120,175,255,95));
            for (int j=sc?0:tone;j<int(f.taps.size());j+=sc?1:40) {
                const auto& tap=f.taps[j];
                if(tap.width==t->width && std::abs(tap.received.real())<extent && std::abs(tap.received.imag())<extent)
                    p.drawEllipse(pt(tap.received),1.25,1.25);
            }
            p.setPen(QPen(amber,1,Qt::DashLine));
            p.drawLine(pt(t->before),pt(t->received));
            p.setPen(QPen(wrong?bad:rx,1.4));
            p.drawLine(pt(t->sent),pt(t->received));
        }
        p.setPen(Qt::NoPen);p.setBrush(amber);p.drawEllipse(pt(t->before),3.4,3.4);
        p.setPen(QPen(tx,1.8));p.setBrush(Qt::NoBrush);p.drawEllipse(pt(t->sent),6.,6.);
        if (hasWord) {
            p.setPen(Qt::NoPen);p.setBrush(wrong?bad:rx);p.drawEllipse(pt(t->received),3.3,3.3);
        }
        draw({sx+7,bottom-59,scopeWidth-14,17},"○ 发射   "+iq(t->sent,3),tx,12);
        draw({sx+7,bottom-41,scopeWidth-14,17},(sc?"● 抽样   ":"● FFT    ")+iq(t->before,3),amber,12);
        draw({sx+7,bottom-23,scopeWidth-14,17},hasWord?(sc?"● 校相   ":"● 均衡   ")+iq(t->received,3):"参考信号 · 无数据判决",wrong?bad:rx,12);
    } else {
        draw({sx+5,top+35,scopeWidth-10,bottom-top-52},t?"保护间隔内不判决":"108 位等效反馈 · 216 点",amber,12);
    }
    if (!sc) {
        const int y=bottom+4;
        draw({6,y,115,33},"并行子载波",muted,12,true,left);
        tones_={98,y,width()-100,32};
        p.setPen(Qt::NoPen);
        for (int j=0;j<40;++j) {
            const int index=toneAt(j);
            const auto* s=f.at(sample,j);
            const bool selected=j==tone;
            const int x=tones_.left()+j*tones_.width()/40;
            const int w=tones_.left()+(j+1)*tones_.width()/40-x;
            const auto color=!s?grid:mismatch(f,*s)?bad:!s->width?amber:rx;
            p.fillRect(x,y,w-1,32,selected?ink:labtheme::wash(color));
            draw({x,y,w-1,16},QString::number(index),selected?dark:ink,10,selected);
            draw({x,y+15,w-1,17},!s?"–":s->width?QString::number(s->width):slot.part==Part::training?"T":"P",
                 selected?dark:color,11,true);
        }
    }
    QString info,decode;
    if (hasBit) {
        const auto byte=origin.byte;
        info=QString("编码位 %1   ·   %2").arg(t->firstBit+bit+1).arg(field(f,byte));
        if (!packet && byte>=12 && byte<12+f.payloadSize)
            info+=QString("   ·   文件偏移 %1 B").arg(std::uint64_t(f.sequence)*psk::payloadBytes+byte-12);
        if (c.fec)
            info+=QString("   ·   %1半字  %2 / 7   ·   伴随式 %3").arg(origin.nibble?"低":"高")
                .arg(origin.column).arg(word(origin.syndrome,3));
        info+=QString("   ·   发送 %1  →  译码 %2").arg(hexByte(f.framed[byte]),hexByte(f.recovered[byte]));
        decode=QString("判决 %1").arg(word(t->rxWord,t->width));
        if (adaptive) decode+="   →   解扰 "+bits(f.detected,*t);
        if (c.fec) {
            QString before,after;
            const auto row=2*byte+origin.nibble;
            for (int k=0;k<7;++k) {
                before+=QChar('0'+f.detected[k*(f.detected.size()/7)+row]);
                after+=QChar('0'+f.correctedWords[row*7+k]);
            }
            const auto nibble=(f.recovered[byte]>>(origin.nibble?0:4))&15;
            decode+=QString("   →   解交织 %1   →   Hamming %2   →   提取 %3").arg(before,after,word(nibble,4));
        } else decode+="   →   按位组帧";
        decode+="   →   "+frameStatus(f)+(f.accepted?" · 收入负载":" · 拒收本帧");
    } else if (hasWord) info="末码元映射补零 · 已超出本帧的有效编码位";
    else if (slot.part==Part::feedback) info="接收端 → 发送端   ·   36 路选阶，每路 3 位   ·   只计反馈时长";
    else if (slot.part==Part::training) info="T   已知训练序列   ·   帧起点搜索与增益估计";
    else if (slot.part==Part::guard) info="G   保护间隔   ·   根升余弦脉冲拖尾不携带独立数据位";
    else info=sc?"P   每 8 个数据码元插入一个跟踪导频":"P   子载波 ±7 和 ±17 传输跟踪导频   ·   与 36 路数据并行";
    if (decode.isEmpty()) decode="参考与控制时隙不输出独立文件位";
    if(compact) {
        decode.replace("   →   "," → ").replace(" · 收入负载","").replace(" · 拒收本帧","");
        info.replace("   ·   ","  ");
    }
    draw({4,height()-47,width()-8,22},decode,f.accepted?rx:bad,compact?11:12,true,left);
    draw({4,height()-24,width()-8,23},info,wrong?bad:ink,compact?11:12,false,left);
    setAccessibleDescription(decode+"\n"+info);
}

FileSymbolView::FileSymbolView(QWidget* parent,const QString& scope):QFrame(parent),external_(!scope.isEmpty())
{
    setObjectName("panel");
    auto* layout=new QVBoxLayout(this);
    layout->setContentsMargins(10,6,10,6);
    layout->setSpacing(4);
    auto* controls=new QHBoxLayout;
    controls->setSpacing(5);
    const auto button=[&](const char* text,const char* name,bool toggle=false) {
        auto* b=new QPushButton(QString::fromUtf8(text));
        b->setObjectName(name);
        b->setCursor(Qt::PointingHandCursor);
        b->setCheckable(toggle);
        controls->addWidget(b);
        return b;
    };
    caption_=new QLabel("码元链路");
    caption_->setObjectName("section");
    controls->addWidget(caption_);
    mode_=symbolModeBox("symbolMode",scope=="live"?"画面追踪":scope=="m8"?"回放追踪":scope=="mux"?"业务追踪":"分组追踪");
    controls->addWidget(mode_);
    frame_=new QSpinBox;
    frame_->setObjectName("symbolFrame");
    frame_->setPrefix("帧 ");
    frame_->setRange(1,1);
    frame_->setKeyboardTracking(false);
    controls->addWidget(frame_);
    count_=new QLabel("/ 0");
    controls->addWidget(count_);
    controls->addStretch();
    auto* restart=button("从头","symbolRestart");
    restart->setToolTip("从第 1 帧的第 1 点连续慢放，跨帧时自动核对原帧数据");
    auto* prev=button("◀","symbolPrev");
    prev->setToolTip("上一个码元、导频或 OFDM 块");
    play_=button("慢放","symbolPlay",true);
    auto* next=button("▶","symbolNext");
    next->setToolTip("下一个码元、导频或 OFDM 块");
    speed_=new QComboBox;
    speed_->setObjectName("symbolSpeed");
    for(int n:{2,4,8}) speed_->addItem(QString("%1 秒/帧").arg(n),-1000*n);
    for(int n:{1,5,20}) speed_->addItem(QString("%1 格/s").arg(n),1000/n);
    speed_->setCurrentIndex(1);
    speed_->setToolTip("秒/帧按整帧演示，短训练、反馈和保护段放慢显示。格/s 逐个码元、OFDM 块或反馈位移动。仅改变观察速度。");
    controls->addWidget(speed_);
    tone_=new QComboBox;
    tone_->setObjectName("symbolTone");
    for(int i=0;i<40;++i) tone_->addItem("k="+carrier(toneAt(i))+(pilot(toneAt(i))?" P":""));
    tone_->setToolTip("切换同一 OFDM 块内的并行子载波。下方数字为该路映射位宽，P 为导频，T 为训练。");
    controls->addWidget(tone_);
    bit_=new QSpinBox;
    bit_->setObjectName("symbolBit");
    bit_->setRange(1,1);
    bit_->setPrefix("位 ");
    bit_->setToolTip("当前映射字中要追溯的位，1 为最高位");
    controls->addWidget(bit_);
    auto* payload=button("负载","symbolPayload");
    payload->setToolTip("定位本帧首个负载字节关联的编码位");
    error_=button("首错","symbolError");
    error_->setToolTip("定位已发数据的首个错位，包括后来被纠错的位");
    layout->addLayout(controls);
    canvas_=new TraceCanvas(this);
    layout->addWidget(canvas_,1);
    sample_=new QSlider(Qt::Horizontal);
    sample_->setObjectName("frameSample");
    sample_->setToolTip("整帧样点游标 · 拖动即可冻结观察，左右键逐点移动。切回连续演示从帧头重新开始。");
    layout->addWidget(sample_);
    readout_=new QLabel;
    readout_->setObjectName("frameReadout");
    readout_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    layout->addWidget(readout_);
    timer_=new QTimer(this);
    timer_->setObjectName(scope+"_symbolClock");
    timer_->setTimerType(Qt::PreciseTimer);
    connect(play_,&QPushButton::toggled,this,[this](bool active){
        play_->setText(active?"暂停":"慢放");
        if (active) {setClock();timer_->start();} else timer_->stop();
    });
    connect(speed_,&QComboBox::currentIndexChanged,this,&FileSymbolView::setClock);
    connect(timer_,&QTimer::timeout,this,&FileSymbolView::tick);
    connect(play_,&QPushButton::clicked,this,[this](bool active){
        if (!active) pin();
    });
    connect(restart,&QPushButton::clicked,this,[this]{
        pin();
        requestFrame(0,Target::first);
        play_->setChecked(true);
    });
    connect(prev,&QPushButton::clicked,this,[this]{pin();move(-1);});
    connect(next,&QPushButton::clicked,this,[this]{pin();move(1);});
    connect(sample_,&QSlider::valueChanged,this,[this]{pin();updateCursor();});
    connect(sample_,&QSlider::sliderPressed,this,[this]{pin();});
    canvas_->selectSample=[this](int n){pin();sample_->setValue(n);};
    canvas_->selectTone=[this](int n){pin();tone_->setCurrentIndex(n);};
    connect(tone_,&QComboBox::currentIndexChanged,this,[this]{pin();updateCursor();});
    connect(bit_,&QSpinBox::valueChanged,this,[this]{pin();updateCursor();});
    connect(frame_,&QSpinBox::valueChanged,this,[this](int n){pin();requestFrame(n-1);});
    connect(mode_,&QComboBox::currentIndexChanged,this,[this]{
        play_->setChecked(false);
        play_->setEnabled(!tracking());
        speed_->setEnabled(!tracking());
        if (!following()) {
            if (onPin) onPin();
            return;
        }
        pending_=-1;
        if (book_) newest_=book_->latest();
        if (newest_.trace) receive(newest_,true);
        if (onResume) onResume();
    });
    connect(payload,&QPushButton::clicked,this,[this]{pin();jump(false);});
    connect(error_,&QPushButton::clicked,this,[this]{
        if(external_) {pin();jump(true);return;}
        if (!book_) return;
        pin();
        const int index=book_->firstErrorFrame();
        if(index>=0) requestFrame(index,Target::error);
    });
    connect(&lookup_,&QFutureWatcher<FileTraceFrame>::finished,this,[this]{
        const auto result=lookup_.result();
        const bool show=loadingBook_==book_ && pending_==loading_ && !following();
        loading_=-1;
        loadingBook_.reset();
        if (show) {
            pending_=-1;
            display(result);
            if(result.trace) {position(target_);setClock();}
            else play_->setChecked(false);
        } else if(pending_>=0) fetch();
    });
    if (external_) {
        canvas_->packet=true;
        canvas_->setMinimumHeight(323);
        caption_->hide();
        frame_->hide();
        count_->hide();
        restart->hide();
        layout->setContentsMargins(6,4,6,4);
        setMinimumWidth(610);
        setStyleSheet("QPushButton{padding:0 6px;min-height:24px;} QComboBox,QSpinBox{min-height:23px;}");
        for (auto* child:findChildren<QWidget*>()) {
            const auto name=child->objectName();
            if (name.startsWith("symbol") || name.startsWith("frame")) child->setObjectName(scope+"_"+name);
        }
        payload->setToolTip("联动画面或音轨时定位媒体块的末字节，其余情况下定位负载开头");
        error_->setToolTip("定位观察包内第一个判错的编码位");
        clearFeed("等待业务分组");
    } else start({});
}

void FileSymbolView::clearFeed(const QString& message)
{
    newest_={};
    start({});
    readout_->setText(message);
    readout_->setToolTip({});
}

void FileSymbolView::receive(const FileTraceFrame& frame,bool force)
{
    newest_=frame;
    if (!frame.trace || (!force && !following())) return;
    // A normal refresh queues only the newest trace. Switching RF settings
    // starts a new sweep immediately, never splice samples between packets.
    if (!force && current_.trace && frame.revision==current_.revision) {
        if (mode()==SymbolMode::cycle && frame.trace->link.mode==current_.trace->link.mode) return;
        // The latest air capture can also complete a JPEG. Switching to
        // picture tracking must still select its final byte in the same trace.
        if (frame.trace==current_.trace && frame.focusPayloadByte==current_.focusPayloadByte
            && frame.source==current_.source) return;
    }
    setEnabled(true);
    if (external_) error_->setEnabled(frame.trace->errors!=0);
    display(frame);
    if (mode()==SymbolMode::cycle) startCycle();
    else if (tracking() && frame.focusPayloadByte<0) position(frame.trace->payloadSize?Target::payload:Target::first);
}

void FileSymbolView::start(std::shared_ptr<FileTraceBook> book)
{
    book_=std::move(book);
    newest_={};
    cycles_=0;
    pending_=-1;
    caption_->setText("码元链路");
    play_->setChecked(false);
    if (!following()) {
        const QSignalBlocker modeBlock(mode_);
        mode_->setCurrentIndex(int(SymbolMode::cycle));
    }
    error_->setEnabled(false);
    setEnabled(false);
    const QSignalBlocker block(frame_);
    frame_->setRange(1,1);
    count_->setText("/ 0");
    display({});
}

void FileSymbolView::configure(const psk::LinkConfig& link)
{
    if(current_.trace) return;
    canvas_->config=link;
    tone_->setVisible(link.mode!=psk::PhysicalLink::singleCarrier);
    canvas_->update();
}

void FileSymbolView::refresh(quint64 frames)
{
    if (!book_ || !frames) return;
    const QSignalBlocker block(frame_);
    frame_->setMaximum(int(std::min<quint64>(frames,INT_MAX)));
    count_->setText(QString("/ %1").arg(frames));
    error_->setEnabled(book_->firstErrorFrame()>=0);
    const auto latest=book_->latest();
    if (!latest.trace) return;
    frame_->setMaximum(std::max(frame_->maximum(),int(latest.trace->sequence+1)));
    receive(latest);
}

void FileSymbolView::pin()
{
    mode_->setCurrentIndex(int(SymbolMode::frozen));
    play_->setChecked(false);
}

int FileSymbolView::cursor() const {return sample_->value();}

void FileSymbolView::setClock()
{
    const int speed=speed_->currentData().toInt();
    timer_->setInterval(speed>0?speed:SymbolCycle::tickMs);
    if (!current_.trace || speed>0) return;
    const auto& f=*current_.trace;
    const auto& a=f.air;
    const int guard=serial(f)?int(a.guards):0; // 2 samples/T, half of the guards at either end.
    const int training=int(a.training)*(serial(f)?2:80);
    const int feedback=int(a.feedbackBits)*2;
    const int dataPoints=int(f.samples)-2*guard-training-feedback;
    sweep_.reset(-speed,{guard,training,feedback,dataPoints,guard});
    sweep_.seek(cursor());
}

void FileSymbolView::startCycle()
{
    position(Target::first);
    if (!play_->isChecked()) play_->setChecked(true);
    else setClock();
}

void FileSymbolView::tick()
{
    if (!play_->isChecked() || !isVisible() || !current_.trace || pending_>=0 || tracking()) return;
    const bool timed=speed_->currentData().toInt()<0;
    if (cursor()==sample_->maximum() && (!timed || sweep_.atEnd())) {
        if (mode()==SymbolMode::cycle) {
            ++cycles_;
            receive(newest_,true);
        } else move(1);
        return;
    }
    if (!timed) {
        const auto& f=*current_.trace;
        const auto slot=psk::locateFrameSample(f.air,f.link.mode,cursor());
        if (cursor()-slot.offset+slot.length>=int(f.samples)) position(Target::last);
        else move(1);
        return;
    }
    const QSignalBlocker guard(sample_);
    sample_->setValue(sweep_.next());
    updateCursor();
}

void FileSymbolView::position(Target target)
{
    if(!current_.trace) return;
    if (target==Target::payload || target==Target::error) {
        jump(target==Target::error);
        return;
    }
    const QSignalBlocker guard(sample_);
    sample_->setValue(target==Target::first?0:sample_->maximum());
    updateCursor();
}

void FileSymbolView::requestFrame(int index,Target target)
{
    if(!book_ || index<0) return;
    if(current_.trace && current_.trace->sequence==quint32(index)) {
        pending_=-1;
        position(target);
        return;
    }
    pending_=index;
    target_=target;
    const QSignalBlocker block(frame_);
    frame_->setValue(index+1);
    display({nullptr,0,0,false,QString("正在核对第 %1 帧…").arg(index+1)});
    if (loading_<0) fetch();
}

void FileSymbolView::fetch()
{
    loading_=pending_;
    loadingBook_=book_;
    lookup_.setFuture(QtConcurrent::run([book=book_,index=loading_] {return book->read(quint32(index));}));
}

void FileSymbolView::display(FileTraceFrame frame)
{
    const bool first=!current_.trace;
    current_=std::move(frame);
    canvas_->frame=current_.trace;
    const QSignalBlocker guard(sample_), frameBlock(frame_);
    if (!current_.trace) {
        sample_->setRange(0,0);
        readout_->setText(current_.error.isEmpty()?"等待首个物理帧":current_.error);
        canvas_->update();
        return;
    }
    const auto& f=*current_.trace;
    frame_->setValue(int(f.sequence+1));
    caption_->setText(serial(f)?"码元链路 · 单载波":
        f.link.mode==psk::PhysicalLink::adaptiveOfdm?"码元链路 · 自适应 OFDM":"码元链路 · 固定 OFDM");
    tone_->setVisible(!serial(f));
    sample_->setRange(0,int(f.samples)-1);
    if (tracking() && current_.focusPayloadByte>=0) jump(false);
    else if (first || mode()==SymbolMode::cycle) sample_->setValue(0);
    updateCursor();
}

const psk::SymbolTap* FileSymbolView::selected() const
{
    return current_.trace?current_.trace->at(sample_->value(),tone_->currentIndex()):nullptr;
}

int FileSymbolView::selectedPayloadByte() const
{
    const auto* tap=selected();
    if (!tap || !tap->width) return -1;
    const auto index=tap->firstBit+bit_->value()-1;
    if (index>=current_.trace->encoded.size()) return -1;
    const auto offset=int(current_.trace->origin(index).byte)-12;
    return offset>=0 && offset<int(current_.trace->payloadSize)?offset:-1;
}

void FileSymbolView::jump(bool error)
{
    if(!current_.trace) return;
    const auto& f=*current_.trace;
    auto target=error?f.firstError():std::optional<std::size_t>(f.link.fec?24:96);
    if (!error && current_.focusPayloadByte>=0) {
        const auto byte=12+std::size_t(current_.focusPayloadByte);
        // Column 3 of the interleaved Hamming word holds a data bit.
        target=f.link.fec?2*(f.encoded.size()/7)+2*byte:8*byte;
    }
    if(!target || (!error && !f.payloadSize)) return;
    for(int i=0;i<int(f.taps.size());++i) {
        const auto& tap=f.taps[i];
        if(!tap.width || *target<tap.firstBit || *target>=tap.firstBit+tap.width) continue;
        const QSignalBlocker a(sample_),b(tone_),d(bit_);
        sample_->setValue(airSample(f,i));
        if(!serial(f)) tone_->setCurrentIndex(i%40);
        bit_->setRange(1,tap.width);
        bit_->setValue(int(*target-tap.firstBit)+1);
        updateCursor();
        return;
    }
}

void FileSymbolView::move(int direction)
{
    if (!current_.trace) return;
    const auto& f=*current_.trace;
    int n=sample_->value();
    const auto slot=psk::locateFrameSample(f.air,f.link.mode,n);
    n-=slot.offset;
    n+=direction>0?slot.length:-1;
    if (n<0 || n>=int(f.samples)) {
        if (!following() && book_) {
            const int index=int(f.sequence)+direction;
            if (index>=0 && index<frame_->maximum()) {
                requestFrame(index,direction>0?Target::first:Target::last);
                return;
            }
        }
        play_->setChecked(false);
        return;
    }
    const auto next=psk::locateFrameSample(f.air,f.link.mode,n);
    const QSignalBlocker guard(sample_);
    sample_->setValue(n-next.offset+(next.length==80?16:0));
    updateCursor();
}

void FileSymbolView::updateCursor()
{
    if (!current_.trace) return;
    const auto& f=*current_.trace;
    const int n=sample_->value();
    const auto slot=psk::locateFrameSample(f.air,f.link.mode,n);
    const auto* t=selected();
    const QSignalBlocker guard(bit_);
    bit_->setRange(1,t?std::max(1,t->width):1);
    bit_->setEnabled(t && t->width>1);
    sample_->setPageStep(slot.length);
    canvas_->sample=n;
    canvas_->tone=tone_->currentIndex();
    canvas_->bit=bit_->value()-1;
    canvas_->update();
    auto name=partName(slot.part,serial(f))+QString(" #%1").arg(slot.index+1);
    if (slot.cyclicPrefix) name+=" · 循环前缀";
    else if (!serial(f) && slot.part==Part::data) name+=" · 36 数据 + 4 导频并行";
    QString detail;
    if (t && t->width)
        detail=serial(f)?QString("抽样 %1").arg(t->clock+1,0,'f',2)
            :QString("k=%1 · 估计 %2 dB").arg(carrier(t->tone)).arg(f.toneSnr[canvas_->tone],0,'f',1);
    const QString stamp=QString("%1 · 第 %2 帧 · 样点 %3 / %4 · %5 ms    %6    %7    误码 %8 · 修正 %9")
        .arg(current_.source.isEmpty()?(current_.replay?"原参复算":"实采"):current_.source).arg(f.sequence+1).arg(n+1).arg(f.samples)
        .arg((current_.airStartSeconds>=0?current_.airStartSeconds+n/f.link.sampleRate:
             (current_.startSample+n)/f.link.sampleRate)*1000,0,'f',6).arg(name,detail).arg(f.errors).arg(f.corrected)
        +QString("    %1 · 对齐偏移 %2 点").arg(carrierModeLabel(f.link.carrier.mode)).arg(f.timingOffset,0,'f',2);
    if (external_) {
        readout_->setText(QString("%1  ·  包 #%2  ·  参数 v%3  ·  点 %4/%7  ·  %5  ·  误码 %6")
            .arg(current_.source).arg(f.sequence).arg(current_.revision).arg(n+1)
            .arg(partName(slot.part,serial(f))+" "+QString::number(slot.index+1)+(slot.cyclicPrefix?" CP":"")).arg(f.errors).arg(f.samples));
    } else readout_->setText(stamp);
    readout_->setToolTip(stamp+"\n"+describeMedium(f.link)+QString("\n定时捕获偏移 %1 点 · 参数版本 %2")
        .arg(f.timingOffset,0,'f',3).arg(current_.revision));
}
