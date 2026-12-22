#include "lab_theme.hpp"
#include "continuous_page.hpp"
#include "psklab/continuous_lab.hpp"
#include "plot.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollArea>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QVBoxLayout>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <sstream>

namespace {
using namespace psk;
using namespace psk::continuous;

QString eventText(Event event)
{
    switch(event) {
    case Event::candidate:return "前导候选";
    case Event::tracking:return "捕获并跟踪";
    case Event::reacquired:return "重新捕获";
    case Event::lost:return "失锁";
    case Event::badHeader:return "帧头拒收";
    case Event::badCrc:return "正文 CRC 失败";
    case Event::truncated:return "帧不完整";
    case Event::delivered:return "校验通过";
    }
    return {};
}
QString real(double x,int decimals=2) {
    return std::isfinite(x)?QString::number(x,'f',decimals):QString("—");
}

bool voltageWav(const Capture& c,const QString& path,qsizetype& clipped)
{
    if (c.tx.empty() || c.rx.empty()) return false;
    QByteArray b("RIFF");
    const auto word=[&](quint32 n,int count=4) {
        char bytes[4];
        qToLittleEndian(n,bytes);
        b.append(bytes,count);
    };
    const auto fs=c.setup.rx.format.fs;
    word(quint32(36+2*c.rx.size()));
    b.append("WAVEfmt ");
    word(16);word(1,2);word(1,2);word(fs);word(2*fs);word(2,2);word(16,2);
    b.append("data");word(quint32(c.rx.size()*2));
    const double scale=32768/c.setup.rx.adc.fullScale;
    clipped=0;
    for (auto& v:c.rx) {
        auto x=std::round(v.rf*scale);
        clipped+=x< -32768 || x>32767;
        word(quint16(qint16(std::clamp(x,-32768.,32767.))),2);
    }
    QSaveFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(b)==b.size() && f.commit();
}

Capture readVoltage(const Settings& preset,const QString& path)
{
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly)) throw in.errorString();
    auto fail=[] {throw QString("需要完整的单声道 PCM16 WAV，采样率为 8 / 6.4 / 4 / 2 kHz。");};
    auto header=in.read(12);
    if (header.size()!=12 || !header.startsWith("RIFF") || !header.endsWith("WAVE") ||
        qFromLittleEndian<quint32>(header.constData()+4)!=in.size()-8) fail();
    qint64 start=0,length=0;
    int fs=0;
    while (!in.atEnd()) {
        const auto tag=in.read(8);
        if (tag.size()!=8) fail();
        const qint64 n=qFromLittleEndian<quint32>(tag.constData()+4);
        const auto next=in.pos()+n+(n&1);
        if (next>in.size()) fail();
        if (tag.startsWith("fmt ")) {
            if (n<16) fail();
            const auto fmt=in.read(16);
            const auto w=[&](int j){return qFromLittleEndian<quint16>(fmt.constData()+j);};
            if(fmt.size()!=16 || w(0)!=1 || w(2)!=1 || w(12)!=2 || w(14)!=16) fail();
            fs=int(qFromLittleEndian<quint32>(fmt.constData()+4));
        }
        if (tag.startsWith("data")) {start=in.pos();length=n;}
        if (!in.seek(next)) fail();
    }
    if (std::find(sampleRates.begin(),sampleRates.end(),fs)==sampleRates.end() ||
        !start || !length || (length&1) || !in.seek(start)) fail();
    if (length>120*fs) throw QString("窗口保留全部样点供复核，请导入 60 秒内的波形。");
    Capture c;
    c.setup.ids.clear();
    c.setup.rx=preset;
    c.setup.rx.format.fs=fs;
    Receiver rx(c.setup.rx);
    double volts[257];
    while (length) {
        const auto count=std::min<qint64>(257,length/2);
        auto bytes=in.read(2*count);
        if (bytes.size()!=2*count) fail();
        for (int i=0;i<count;++i)
            volts[i]=qFromLittleEndian<qint16>(bytes.constData()+2*i)*preset.adc.fullScale/32768;
        rx.push(volts,std::size_t(count),c.events,&c.rx);
        length-=2*count;
    }
    rx.finish(c.events);
    c.adc=rx.meter();
    return c;
}

struct Live {
    Bench b;
    Transmitter tx;
    Medium path;
    Receiver rx;
    Bits packet;
    // Used only by the post-delivery instrument. Not accessible to Receiver.
    std::array<Bits,256> references;
    std::optional<Quality> last;
    std::uint64_t elapsed=0,seq=0,correct=0;
    int remaining=0;
    std::size_t index=0;
    QElapsedTimer timer;
    explicit Live(Bench setup):b(std::move(setup)),tx(b.rx.format,b.tx,b.dac),
        path(b.rx.format,b.path),rx(b.rx),remaining(b.leading){timer.start();}
    void pump(std::uint64_t target,Capture& c)
    {
        std::vector<double> data;
        const auto s=b.rx.format.sps();
        while (elapsed<target) {
            if (!remaining && index==packet.size()) {
                packet=pilot();
                const auto wire=wireBcd(b.ids[seq%b.ids.size()],std::uint8_t(seq));
                references[std::uint8_t(seq)]=wire;
                packet.insert(packet.end(),wire.begin(),wire.end());
                ++seq;
                index=0;
            }
            if (!remaining) {++index;remaining=s;}
            const double symbol=!index ? 0 : packet[index-1] ? 1 : -1;
            path.push(tx.step(symbol).rf,data);
            --remaining;
            ++elapsed;
        }
        const auto first=c.events.size();
        rx.push(data.data(),data.size(),c.events,&c.rx);
        for(std::size_t i=first;i<c.events.size();++i) {
            const auto& r=c.events[i];
            if (bcdText(r.message).empty()) continue;
            ++correct;
            last=measure(r,references[r.message.sequence]);
        }
        c.dac=tx.meter();
        c.adc=rx.meter();
        if (c.rx.size()>3200) c.rx.erase(c.rx.begin(),c.rx.end()-3200);
        if (c.events.size()>18) c.events.erase(c.events.begin(),c.events.end()-18);
    }
};

class Page final : public QWidget {
public:
    QString root;
    QLineEdit* digits=new QLineEdit("3199 0039");
    QComboBox *rate,*order,*sync,*method,*interpolation,*design,*fading,*view;
    QDoubleSpinBox *eb,*cfo,*phase,*ppm,*delay,*echo,*echoMs,*noise,*scale,*width,*local;
    QSpinBox *lead,*seed,*adc,*dac,*fixed;
    QCheckBox* awgn=new QCheckBox("加性白噪声");
    QLabel *summary=new QLabel,*measurement=new QLabel,*hint=new QLabel,*status=new QLabel;
    QPushButton *start=new QPushButton("开始连续收发"),*once=new QPushButton("逐块验证"),
        *open=new QPushButton("独立解调 WAV"),*save=new QPushButton("保存电压 WAV"),*csv=new QPushButton("导出逐点 CSV");
    QTableWidget* table=new QTableWidget(0,8);
    Plot* trace=new Plot;
    Capture capture;
    std::unique_ptr<Live> live;
    QTimer tick;
    QWidget* fields=new QWidget;
    bool recorded=false;
    QPushButton* retry=new QPushButton("重解样例");
    QString voltageSample;
    explicit Page(const QString& folder):root(folder)
    {
        setObjectName("continuousPage");
        auto* row=new QHBoxLayout(this);
        row->setContentsMargins(0,5,0,0);
        row->setSpacing(14);
        auto* side=new QScrollArea;
        side->setObjectName("engineeringSidebar");
        side->setWidgetResizable(true);
        side->setFrameShape(QFrame::NoFrame);
        side->setFixedWidth(290);
        auto* form=new QFormLayout(fields);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setContentsMargins(9,8,15,10);
        form->setSpacing(7);
        const auto combo=[&](QString title,QStringList items) {
            auto* v=new QComboBox;
            v->addItems(items);form->addRow(title,v);return v;
        };
        const auto spin=[&](QString title,int low,int high,int val) {
            auto* v=new QSpinBox;
            v->setRange(low,high);v->setValue(val);form->addRow(title,v);return v;
        };
        const auto num=[&](QString title,double low,double high,double val,int decimals=2) {
            auto* v=new QDoubleSpinBox;
            v->setDecimals(decimals);v->setRange(low,high);v->setValue(val);form->addRow(title,v);return v;
        };
        const auto section=[&](QString t){
            auto* h=new QLabel(t);h->setObjectName("section");form->addRow(h);
        };
        section("发送与采样");
        form->addRow("BCD 帧序列",digits);
        digits->setToolTip("每组四位数字，用空格或逗号分隔。连续模式循环发送，滤波器和时钟始终运行。");
        rate=combo("采样率 / Hz",{"8000","6400","4000","2000"});
        order=combo("FIR 阶数",{"128","127","64","63","33","32"});
        design=combo("滤波器",{"频率采样","汉宁窗","汉明窗","布莱克曼窗"});
        width=num("带宽倍率",.4,2,1);
        lead=spin("前置空白 / 点",0,80000,117);
        section("接收机");
        sync=combo("载波环路",{"闭环跟踪","开环观察"});
        method=combo("判决",{"中心抽样","码元平均","波形匹配"});
        interpolation=combo("抽样插值",{"带限 sinc","线性"});
        local=num("接收 LO / ΔHz",-40,40,0);
        section("物理信道与时钟");
        form->addRow(awgn);
        awgn->setChecked(true);
        eb=num("标称 Eb/N₀ / dB",-30,60,12);
        connect(awgn,&QCheckBox::toggled,eb,&QWidget::setEnabled);
        seed=spin("噪声种子",1,999999,3199);
        cfo=num("发射 ΔHz",-40,40,7);
        phase=num("发射初相 / °",-360,360,52);
        ppm=num("ADC 钟差 / ppm",-1000,1000,240);
        noise=num("相噪 °/√ms",0,40,.1);
        delay=num("传播时延 / ms",0,120,.125,3);
        echo=num("回波增益",0,.95,0);
        echoMs=num("回波延时 / ms",0,25,.375,3);
        fading=combo("平坦衰落",{"无","瑞利","莱斯"});
        fading->setToolTip("Doppler 按 2400 MHz、3 km/h 计算，莱斯 K = 8 dB。");
        section("转换器与 FIR");
        scale=num("满量程 ±V",.05,32,4);
        adc=spin("ADC 位宽",0,20,12);
        dac=spin("DAC 位宽",0,20,12);
        fixed=spin("FIR 位宽",0,20,16);
        for (auto* v:{adc,dac,fixed}) {
            v->setSpecialValueText("浮点");
            v->setToolTip("0 关闭量化，4 至 20 位使用有符号饱和。FIR 为整数乘加，NCO 和环路为浮点。");
        }
        side->setWidget(fields);row->addWidget(side);
        auto* col=new QVBoxLayout;
        col->setSpacing(9);
        row->addLayout(col,1);
        auto* bar=new QHBoxLayout;
        once->setObjectName("continuousVerify");
        once->setProperty("primary",true);
        for(auto* v:{once,start,open,save,csv}) bar->addWidget(v);
        retry->setObjectName("sampleRedecode");
        retry->hide();
        bar->addWidget(retry);
        connect(retry,&QPushButton::clicked,this,[this]{importFile(voltageSample);});
        bar->addStretch();
        col->addLayout(bar);
        summary->setObjectName("section");
        for(auto* v:{summary,measurement,hint}) {
            v->setWordWrap(true);
            v->setTextInteractionFlags(Qt::TextSelectableByMouse);
            col->addWidget(v);
        }
        auto* select=new QHBoxLayout;
        select->addWidget(new QLabel("接收时钟"));
        view=new QComboBox;
        view->addItems({"前导相关与跟踪","接收低通 I / Q","带通与 ADC 电压","环路频偏估计","定时修正"});
        select->addWidget(view);
        select->addStretch();
        col->addLayout(select);
        col->addWidget(trace,3);
        table->setHorizontalHeaderLabels({"样点 n","事件","前导中心","相关系数","频偏 / Hz","已判位","纠错字","接收 BCD"});
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        table->verticalHeader()->hide();
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setMinimumHeight(140);
        col->addWidget(table,2);
        status->setWordWrap(true);
        col->addWidget(status);
        connect(view,&QComboBox::currentIndexChanged,this,[this]{plot();});
        connect(once,&QPushButton::clicked,this,[this]{verify();});
        connect(start,&QPushButton::clicked,this,[this]{toggle();});
        connect(&tick,&QTimer::timeout,this,[this]{
            if(!live) return;
            const auto next=live->timer.elapsed()*live->b.rx.format.fs/1000;
            live->pump(std::min<std::uint64_t>(next,live->elapsed+1600),capture);
            render();
        });
        connect(save,&QPushButton::clicked,this,[this]{
            const auto path=QFileDialog::getSaveFileName(this,"导出固定量程电压",root+"/bpsk-volts.wav","PCM16 WAV (*.wav)");
            if (!path.isEmpty()) saveFile(path);
        });
        connect(open,&QPushButton::clicked,this,[this]{
            const auto path=QFileDialog::getOpenFileName(this,"只读取实电压采样",root,"PCM16 WAV (*.wav)");
            if (!path.isEmpty()) {retry->hide();voltageSample.clear();importFile(path);}
        });
        connect(csv,&QPushButton::clicked,this,[this]{
            const auto path=QFileDialog::getSaveFileName(this,"逐级导出",root+"/bpsk-samples.csv","CSV (*.csv)");
            if (path.isEmpty()) return;
            status->setText(exportTrace(path)?"逐点记录已保存  "+path:"写入失败，原文件保留");
        });
        const auto dirty=[this]{
            status->setText(voltageSample.isEmpty()?"参数有变化。图表和导出仍对应上一次运行，点击逐块验证重新测量。"
                :"参数有变化。点击重解样例，使用新的接收参数处理同一段录音。");
        };
        for(auto* box:fields->findChildren<QComboBox*>()) connect(box,&QComboBox::currentIndexChanged,this,dirty);
        for(auto* box:fields->findChildren<QDoubleSpinBox*>()) connect(box,&QDoubleSpinBox::valueChanged,this,dirty);
        for(auto* box:fields->findChildren<QSpinBox*>()) connect(box,&QSpinBox::valueChanged,this,dirty);
        connect(awgn,&QCheckBox::toggled,this,dirty);
        connect(digits,&QLineEdit::textChanged,this,dirty);
        save->setEnabled(false);
        csv->setEnabled(false);
    }

    Settings settings() const
    {
        Settings x;
        x.format={rate->currentText().toInt(),order->currentText().toInt(),
                  FilterMethod(design->currentIndex()),width->value(),true};
        x.loop=sync->currentIndex()?SyncMode::open:SyncMode::closed;
        x.strategy=Strategy(method->currentIndex());
        x.sinc=!interpolation->currentIndex();
        x.lo.offsetHz=local->value();
        x.adc={adc->value(),scale->value(),fixed->value()};
        if ((x.adc.bits && x.adc.bits<4) || (x.adc.firBits && x.adc.firBits<4))
            throw QString("ADC 与 FIR 位宽可取 0 或 4–20 位。");
        return x;
    }

    Bench setup() const
    {
        Bench b;
        b.rx=settings();
        auto frames=digits->text().split(QRegularExpression("[，,\\s]+"),Qt::SkipEmptyParts);
        if (frames.empty() || frames.size()>16) throw QString("请输入 1 至 16 组四位 BCD 数字。");
        b.ids.clear();
        for (const auto& id:frames) {
            if (!QRegularExpression("^[0-9]{4}$").match(id).hasMatch()) throw QString("每组 BCD 需要四位数字。");
            b.ids.push_back(id.toStdString());
        }
        b.leading=lead->value();
        b.dac={dac->value(),scale->value(),fixed->value()};
        if (b.dac.bits && b.dac.bits<4) throw QString("DAC 位宽可取 0 或 4–20 位。");
        b.tx={cfo->value(),phase->value(),noise->value(),0,379};
        auto& h=b.path;
        h.clockPpm=ppm->value();
        h.delaySec=delay->value()/1000;
        h.echoSec=echoMs->value()/1000;
        h.echoGain=echo->value();
        h.deviation=awgn->isChecked()?noiseSigma(b.rx.format,eb->value()):0;
        h.seed=seed->value();
        h.radio.model=Fading(fading->currentIndex());
        return b;
    }
    void showEvent(int row,const Report& r)
    {
        auto state=eventText(r.event);
        const auto text=QString::fromStdString(bcdText(r.message));
        if (r.event==Event::delivered && text.isEmpty()) state="非 BCD 报文";
        const QStringList cells{QString::number(r.when),state,real(r.first,1),real(r.score,3),real(r.hz,3),
            QString::number(r.symbols.size()),QString::number(r.message.corrected),text};
        for (int col=0;col<cells.size();++col) {
            auto* item=new QTableWidgetItem(cells[col]);
            item->setTextAlignment(Qt::AlignCenter);
            if (col==7 || col==1) labtheme::tint(item,(r.event==Event::lost || r.event==Event::badCrc ||
                r.event==Event::badHeader || r.event==Event::truncated)?labtheme::Tone::Warning:labtheme::Tone::Success);
            table->setItem(row,col,item);
        }
    }
    void render()
    {
        const auto& c=capture;
        const auto& f=c.setup.rx.format;
        auto header=QString("%1 Hz  ·  %2 阶  ·  ").arg(f.fs).arg(f.order);
        if (c.setup.rx.loop==SyncMode::open) header+="开环  ·  ";
        if (live) {
            header+=QString("连续采样 %1  ·  已交付 %2 帧  ·  保留最近 18 个事件").arg(c.adc.samples).arg(live->correct);
            if (live->last) {
                const auto& q=*live->last;
                measurement->setText(QString("最近交付帧   未校正 EVM %1%    前导与环路 %2%    事后拟合残差 %3%   ·   纠错前 %4 / %5 位")
                    .arg(real(q.raw),real(q.trained),real(q.fitted)).arg(q.errors).arg(q.compared));
            } else measurement->setText("滚动搜索与判决同步进行，停止时未收完整的帧将标记为截断。");
        } else if (recorded) {
            int count=0;
            for (const auto& r:c.events) count+=!bcdText(r.message).empty();
            header+=QString("独立录音  ·  已解调 %1 帧  ·  无参考位，BER 与 EVM 不可用").arg(count);
            measurement->setText("录音不包含起点、发送比特或频偏。接收端使用本地约定的 BPSK 前导和滤波器。");
        } else {
            Counts q;
            q.add(c);
            header+=QString("正确交付 %1 / %2 帧  ·  未捕获 %3  ·  未判 %4 位  ·  纠错前 BER %5")
                .arg(q.delivered).arg(q.sent).arg(q.sent-q.captured).arg(q.missing)
                .arg(q.bits ? QString("%1 / %2").arg(q.errors).arg(q.bits) : "不可用");
            const auto rms=[&](double v){return q.bits ? real(std::sqrt(v/q.bits))+"%" : QString("—");};
            measurement->setText(QString("EVM   未校正 %1    前导与环路 %2    事后拟合残差 %3     |     Eb  映射 %4   信息 %5 V²·点")
                .arg(rms(q.raw2),rms(q.trained2),rms(q.fitted2),real(c.mappedEb()),real(c.infoEb())));
        }
        summary->setText(header);
        const auto clip=[](const Meter& m){return m.samples?real(100.*m.clipped/m.samples,3)+"%":QString("—");};
        hint->setText(QString("削顶  ADC %1   DAC %2    |    ADC 量化信噪比 %3 dB    |    FIR 乘加 %4 / 接收样点    饱和 %5 次")
            .arg(clip(c.adc),clip(c.dac),real(c.adc.snrDb()),c.adc.samples?real(double(c.adc.mac+c.dac.mac)/c.adc.samples,1):"—")
            .arg(c.dac.saturated+c.adc.saturated));
        table->setRowCount(int(c.events.size()));
        for(int i=0;i<table->rowCount();++i) showEvent(i,c.events[i]);
        if (live) table->scrollToBottom();
        plot();
        if (f.fs==2000)
            status->setText("退化实验  ·  载频在奈奎斯特频率，I/Q 退化、边带混叠。即使个别符号可判，也不能证明波形可逆。");
        else if (c.events.empty()) status->setText("未捕获有效前导，未判决位不计入 BER。");
        else status->setText("接收端独立计时  ·  前导 64 码元  ·  帧头与正文分别校验  ·  单位幅度标称 Eb/N₀  ·  CPU 逐样点计算");
        save->setEnabled(!live && !recorded && !c.tx.empty());
        csv->setEnabled(!live && !c.rx.empty());
    }
    void plot()
    {
        const int v=view->currentIndex();
        QVector<Trace> y;
        const auto& history=capture.rx;
        QString units;
        if (v<3) {
            const QStringList a{"前导相关","I","ADC"}, b{"跟踪状态","Q","带通"};
            y.push_back({a[v],QColor("#57dece"),{}});
            y.push_back({b[v],QColor("#91aeff"),{}});
            const auto spacing=v==0?std::max<std::size_t>(1,history.size()/8000):1;
            const auto end=v==0 ? history.size():std::min<std::size_t>(history.size(),1400);
            std::size_t begin=0;
            if (v && (live || (capture.tx.empty() && !recorded))) begin=history.size()-end;
            else if (v && !capture.events.empty() && end)
                begin=std::min(history.size()-end,std::size_t(std::max(0.,capture.events.front().first-200)));
            for (std::size_t i=begin;i<begin+end;i+=spacing) {
                const auto& x=history[i];
                y[0].points.emplace_back(double(x.n),v==0?x.correlation:v==1?x.g.real():x.adc);
                y[1].points.emplace_back(double(x.n),v==0?double(x.tracking):v==1?x.g.imag():x.e);
            }
            units=v==0?"归一值":"电压 / V";
        } else {
            for(const auto& r:capture.events) if(!r.symbols.empty()) {
                Trace line{QString(),QColor("#57dece"),{}};
                for(const auto& d:r.symbols) line.points.emplace_back(d.at,v==3?d.hz:d.timing);
                y.push_back(std::move(line));
            }
            units=v==3?"频偏 / Hz":"修正 / 点";
        }
        trace->setPlot(view->currentText(),v==0?"相关来自滑动前导窗，状态 1 表示正在解调":"横轴为 ADC 本地样点",
                       "接收样点 n",units,std::move(y));
    }
    template<class T> void attempt(T fn) {
        try {fn();}
        catch(const QString& error) {status->setText(error);}
        catch(const std::exception& e) {status->setText(QString::fromUtf8(e.what()));}
    }
    void verify() {attempt([&]{
        capture=run(setup());
        voltageSample.clear();
        retry->hide();
        recorded=false;
        render();
    });}
    void saveFile(const QString& path) {
        qsizetype clips=0;
        status->setText(voltageWav(capture,path,clips)
            ?QString("固定量程 ±%1 V    PCM16 额外削顶 %2 点    %3").arg(capture.setup.rx.adc.fullScale).arg(clips).arg(path)
            :QString("WAV 写入失败"));
    }
    bool exportTrace(const QString& path) const {
        QSaveFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return false;
        std::ostringstream bytes;
        writeTrace(capture,bytes);
        const auto encoded=bytes.str();
        return f.write(encoded.data(),qint64(encoded.size()))==qint64(encoded.size()) && f.commit();
    }
    void importFile(const QString& path) {attempt([&]{
        capture=readVoltage(settings(),path);
        recorded=true;
        render();
    });}
    void toggle()
    {
        if (live) {
            tick.stop();
            live->rx.finish(capture.events);
            render();
            status->setText(QString("连续收发已停止，累计交付 %1 帧。逐块验证可导出从起点开始的完整波形。").arg(live->correct));
            live.reset();
            start->setText("开始连续收发");
        } else {
            attempt([&]{
                live=std::make_unique<Live>(setup());
                voltageSample.clear();
                retry->hide();
                capture={};
                capture.setup=live->b;
                recorded=false;
                render();
                start->setText("停止连续收发");
                tick.start(45);
            });
        }
        for(auto* v:{once,open}) v->setEnabled(!live);
        fields->setEnabled(!live);
    }
};
} // namespace

QWidget* continuousPage(const QString& root)
{
    return new Page(root);
}

bool continuousRunning(QWidget* page)
{
    return static_cast<Page*>(page)->live!=nullptr;
}

void runContinuousSample(QWidget* page,samples::Id id,const QString& input)
{
    auto* p=static_cast<Page*>(page);
    const bool nullSignal=id==samples::Id::nyquist;
    p->digits->setText(nullSignal?"3199":"3199 0039");
    for (auto* box:{p->order,p->sync,p->method,p->interpolation,p->design,p->fading,p->view})
        box->setCurrentIndex(0);
    p->rate->setCurrentIndex(nullSignal?3:0);
    p->awgn->setChecked(false);
    p->lead->setValue(317);
    p->width->setValue(1);
    p->scale->setValue(4);
    p->seed->setValue(3199);
    p->eb->setValue(12);
    p->echoMs->setValue(.375);
    for(auto* field:{p->adc,p->dac,p->fixed}) field->setValue(0);
    for(auto* field:{p->noise,p->delay,p->ppm,p->echo,p->local}) field->setValue(0);
    p->phase->setValue(nullSignal?90:23);
    p->cfo->setValue(nullSignal?0:2);
    if (id==samples::Id::damaged) {
        p->voltageSample=input;
        p->retry->show();
        p->retry->setToolTip(input);
        p->importFile(input);
    } else p->verify();
}

int checkContinuousPage(QWidget& window,const QString& output)
{
    auto* p=dynamic_cast<Page*>(window.findChild<QWidget*>("continuousPage"));
    if(!p || !p->isVisible()) return 1;
    QTemporaryDir dir;
    if(!dir.isValid()) return 2;
    auto save=[&](QString name) {
        QApplication::processEvents();
        return output.isEmpty() || (QDir().mkpath(output) && window.grab().save(QDir(output).filePath(name+".png")));
    };
    p->once->click();
    if(p->capture.events.empty() || bcdText(p->capture.events.back().message)!="0039" || !save("engineering")) return 3;
    const auto wav=dir.filePath("stream.wav");
    p->saveFile(wav);
    p->digits->setText("1111");
    p->phase->setValue(-150);
    p->importFile(wav);
    if(!p->recorded || p->capture.events.size()!=6 || bcdText(p->capture.events[2].message)!="3199" ||
       bcdText(p->capture.events.back().message)!="0039" || !save("independent")) return 4;
    p->phase->setValue(90);
    p->rate->setCurrentIndex(3);
    p->awgn->setChecked(false);
    p->ppm->setValue(0);
    p->noise->setValue(0);
    p->cfo->setValue(0);
    p->once->click();
    if(!p->capture.events.empty() || !p->summary->text().contains("不可用") || !save("nyquist")) return 5;
    p->rate->setCurrentIndex(0);
    p->phase->setValue(20);
    p->start->click();
    if(!p->live) return 6;
    for (int i=1;i<=120;++i) p->live->pump(i*320,p->capture);
    p->view->setCurrentIndex(3);
    p->render();
    if(p->live->correct!=3 || !save("loop")) return 7;
    p->start->click();
    return 0;
}
