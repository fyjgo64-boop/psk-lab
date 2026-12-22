#include "lab_theme.hpp"
#include "services.hpp"
#include "file_symbols.hpp"
#include "radio_controls.hpp"
#include "window.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <cmath>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFrame>
#include <QGridLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtConcurrentRun>
#include <mutex>

namespace mux {
namespace {

QLabel* label(const QString& title, const char* name="muted")
{
    auto* w = new QLabel(title);
    w->setObjectName(name);
    return w;
}

QSpinBox* integer(int lo, int hi, int value, const QString& suffix)
{
    auto* field=new QSpinBox;
    field->setRange(lo,hi);
    field->setValue(value);
    field->setKeyboardTracking(false);
    field->setSuffix(suffix);
    return field;
}

QComboBox* choice(const QStringList& options,int index=0)
{
    auto* w=new QComboBox;
    w->addItems(options);
    w->setCurrentIndex(index);
    return w;
}

QString decimal(double x,int n=1) { return QString::number(x,'f',n); }

struct Session {
    std::mutex gate;
    Settings settings;
    Snapshot latest;
    std::atomic_bool stop{false};
};

class Page final : public QScrollArea {
public:
    Page(const QString& root, std::shared_ptr<psk::SignalMonitor> monitor);
    ~Page() override
    {
        if (session) session->stop=true;
        watcher.waitForFinished();
    }
    bool running() const { return bool(session); }
    void applyChannel(const ChannelProfile& profile);
    void runSample();
    Result result;
private:
    QString root;
    Input input;
    std::shared_ptr<Session> session;
    QFutureWatcher<Result> watcher;
    QTimer poll;
    RadioControls* radio = new RadioControls;
    QComboBox* policy = choice({QStringLiteral("先到先发"),QStringLiteral("逐包轮转"),QStringLiteral("遥测与音频优先")},2);
    QComboBox* mode = choice({QStringLiteral("单载波 QPSK"),QStringLiteral("固定 QPSK-OFDM"),QStringLiteral("自适应 PSK/QAM-OFDM")},2);
    QComboBox* rate = new QComboBox;
    QComboBox* view = choice({QStringLiteral("遥测温度"),QStringLiteral("分组时延"),QStringLiteral("移动衰落包络"),
        QStringLiteral("信道冲激响应"),QStringLiteral("信道幅频响应"),QStringLiteral("接收音频波形"),
        QStringLiteral("高斯噪声分布"),QStringLiteral("白噪声功率谱密度"),QStringLiteral("码元链路")},8);
    QComboBox* service=new QComboBox;
    FileSymbolView* symbols=new FileSymbolView(nullptr,"mux");
    QDoubleSpinBox* snr = new QDoubleSpinBox;
    QDoubleSpinBox* echo = new QDoubleSpinBox;
    QSpinBox* delay = integer(1,80,3,QStringLiteral(" 点"));
    QSpinBox* seed = integer(0,2147483647,3199,{});
    QSpinBox* seconds = integer(0,3600,0," s");
    QSpinBox* sensor = integer(0,100,10," Hz");
    QSpinBox* bulkRate = integer(0,20000,800," kbit/s");
    QCheckBox* fec = new QCheckBox(QStringLiteral("Hamming 纠错"));
    QCheckBox* alarm = new QCheckBox(QStringLiteral("模拟高温"));
    QCheckBox* audioOn = new QCheckBox(QStringLiteral("音频"));
    QCheckBox* videoOn = new QCheckBox(QStringLiteral("视频"));
    QPushButton* start = new QPushButton(QStringLiteral("开始实验"));
    QPushButton* halt = new QPushButton(QStringLiteral("停止"));
    QPushButton* movie = new QPushButton(QStringLiteral("选取录像"));
    QPushButton* dataFile = new QPushButton(QStringLiteral("选取文件"));
    QPushButton* clear = new QPushButton(QStringLiteral("恢复测试源"));
    QPushButton* save = new QPushButton(QStringLiteral("导出测量"));
    QPushButton* saveFile = new QPushButton(QStringLiteral("保存收件"));
    QPushButton* saveAudio = new QPushButton(QStringLiteral("保存音频"));
    QPushButton* replay = new QPushButton(QStringLiteral("M8 复算"));
    QLabel* summary = label({});
    QLabel* state = label({});
    QLabel* receipt = label({}, "section");
    QLabel* sensorNote = label({});
    QLabel* picture = new QLabel;
    QLabel* caption = label({});
    QCheckBox* stats = new QCheckBox("展开各业务统计");
    QTableWidget* grid = new QTableWidget(services,10);
    Plot* plot = new Plot;

    void read();
    void begin();
    void refresh(const Snapshot& snap);
    void showPlot(const Snapshot& snap);
    void exportBytes(const QByteArray& data, const QString& suffix);
};

Page::Page(const QString& directory, std::shared_ptr<psk::SignalMonitor> monitor) : root(directory)
{
    setObjectName("wirelessPage");
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
    input.monitor=std::move(monitor);
    auto* content=new QWidget;
    auto* column=new QVBoxLayout(content);
    column->setContentsMargins(2,0,8,3);
    column->setSpacing(8);
    auto* top=new QHBoxLayout;
    top->addWidget(label(QStringLiteral("无线多业务"),"title"));
    top->addWidget(label(QStringLiteral("M9   /   单链路时分复用")));
    top->addStretch();
    auto* settings=new QPushButton(QStringLiteral("信道与同步设置"));
    settings->setObjectName("serviceChannelSettings");
    top->addWidget(settings);
    for (auto* b:{replay,saveFile,saveAudio,save}) {b->setEnabled(false);top->addWidget(b);}
    column->addLayout(top);

    auto* panel=new QFrame;
    panel->setObjectName("panel");
    auto* card=new QVBoxLayout(panel);
    card->setContentsMargins(11,9,11,9);
    auto* fields=new QGridLayout;
    fields->setHorizontalSpacing(9);
    fields->setVerticalSpacing(6);
    const auto field=[&](int row,int slot,const QString& name,QWidget* w) {
        fields->addWidget(label(name),row,slot*2);
        fields->addWidget(w,row,slot*2+1);
        fields->setColumnStretch(slot*2+1,slot?2:3);
    };
    for (const double value : {.25,.5,1.,2.,4.,8.}) rate->addItem(QString::number(value)+" MS/s",value*1e6);
    rate->setCurrentIndex(3);
    rate->setObjectName("serviceRate");
    view->setObjectName("servicePlot");
    snr->setObjectName("serviceSnr");
    snr->setRange(-30,60);
    snr->setSuffix(" dB");
    snr->setValue(37);
    snr->setKeyboardTracking(false);
    echo->setObjectName("serviceEcho");
    delay->setObjectName("serviceDelay");
    echo->setRange(0,.95);
    echo->setSingleStep(.05);
    echo->setKeyboardTracking(false);
    seconds->setSpecialValueText(QStringLiteral("手动停止"));
    seconds->setObjectName("serviceSeconds");
    sensor->setSpecialValueText(QStringLiteral("关闭"));
    bulkRate->setSpecialValueText(QStringLiteral("关闭"));
    bulkRate->setSingleStep(200);
    sensor->setToolTip(QStringLiteral("模拟温度与当前应用工作集，每个读数占一个通信分组。"));
    policy->setToolTip(QStringLiteral("先到先发按消息时间排序。逐包轮转每次发一包。优先模式先发遥测，再发音频，视频与后台轮转。"));
    for (auto* w:{fec,audioOn,videoOn}) w->setChecked(true);
    field(0,0,QStringLiteral("通信链路"),mode);
    field(0,1,QStringLiteral("复基带采样率"),rate);
    field(0,2,QStringLiteral("采样 SNR"),snr);
    field(0,3,QStringLiteral("回波增益"),echo);
    field(0,4,QStringLiteral("时延"),delay);
    field(1,0,QStringLiteral("调度策略"),policy);
    field(1,1,QStringLiteral("遥测频率"),sensor);
    field(1,2,QStringLiteral("后台负载"),bulkRate);
    field(1,3,QStringLiteral("随机种子"),seed);
    field(1,4,QStringLiteral("时长"),seconds);
    card->addLayout(fields);
    card->addWidget(radio);
    auto* row=new QHBoxLayout;
    for (auto* w:{audioOn,videoOn,alarm,fec}) row->addWidget(w);
    row->addStretch();
    for (auto* b:{movie,dataFile,clear,start,halt}) row->addWidget(b);
    card->addLayout(row);
    column->addWidget(panel);
    start->setObjectName("serviceStart");
    halt->setObjectName("serviceStop");
    start->setProperty("primary",true);
    halt->setEnabled(false);
    alarm->setObjectName("serviceAlarm");
    summary->setText(QStringLiteral("每个业务独立排队，共用同一空口。降至 0.5 MS/s，比较三种调度策略。"));
    auto* band=new QHBoxLayout;
    band->addWidget(summary,1);
    stats->setObjectName("muxCounters");
    band->addWidget(stats);
    column->addLayout(band);
    grid->hide();
    connect(stats,&QCheckBox::toggled,grid,&QWidget::setVisible);
    connect(view,&QComboBox::currentIndexChanged,this,[this](int i){
        stats->setVisible(i==8);
        grid->setVisible(i!=8 || stats->isChecked());
    });
    grid->setHorizontalHeaderLabels({QStringLiteral("业务"),QStringLiteral("产生包"),QStringLiteral("待发送"),
        QStringLiteral("队列丢弃"),QStringLiteral("通过 / 发送"),QStringLiteral("拒收"),QStringLiteral("完整消息"),
        QStringLiteral("纠错前 BER"),QStringLiteral("净 kbit/s"),QStringLiteral("P95 ms")});
    grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    grid->setSelectionMode(QAbstractItemView::NoSelection);
    grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    grid->verticalHeader()->hide();
    grid->verticalHeader()->setDefaultSectionSize(26);
    grid->setAlternatingRowColors(true);
    grid->setFixedHeight(139);
    grid->setToolTip(QStringLiteral("队列丢弃包括满队、过期或关闭业务。拒收为物理帧判决失败。时延含排队与空口，按最近 512 个通过分组统计。"));
    for (int i=0;i<services;++i)
        for (int j=0;j<grid->columnCount();++j) {
            auto* item=new QTableWidgetItem;
            item->setTextAlignment(Qt::AlignCenter);
            grid->setItem(i,j,item);
        }
    column->addWidget(grid);
    auto* lower=new QHBoxLayout;
    auto* chart=new QVBoxLayout;
    auto* tools=new QHBoxLayout;
    tools->addWidget(view);
    service->setObjectName("muxSymbolSource");
    service->addItems({"随接收画面","当前空口"});
    service->setCurrentIndex(1);
    for (int i=0;i<services;++i) service->addItem(serviceName(i));
    tools->addWidget(service);
    tools->addStretch();
    auto* hint=label(QStringLiteral("滚轮缩放 · 双击复位"));
    tools->addWidget(hint);
    hint->hide();
    connect(view,&QComboBox::currentIndexChanged,hint,[hint](int i){hint->setVisible(i!=8);});
    chart->addLayout(tools);
    chart->addWidget(plot,1);
    plot->hide();
    chart->addWidget(symbols,1);
    symbols->clearFeed("等待多业务实验开始");
    lower->addLayout(chart,3);
    auto* preview=new QFrame;
    preview->setObjectName("panel");
    auto* right=new QVBoxLayout(preview);
    right->addWidget(receipt);
    right->addWidget(sensorNote);
    picture->setAlignment(Qt::AlignCenter);
    picture->setMinimumSize(220,114);
    picture->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
    right->addWidget(picture,1);
    right->addWidget(caption);
    lower->addWidget(preview,2);
    column->addLayout(lower,1);
    state->setText(QStringLiteral("默认发送模拟温度、进程内存、扫频音、动态测试图和测试数据。可选本地录像前 4 秒循环与 16 MiB 以内文件。"));
    column->addWidget(state);
    setWidget(content);

    connect(start,&QPushButton::clicked,this,&Page::begin);
    connect(halt,&QPushButton::clicked,this,[this] {
        if (session) session->stop=true;
        halt->setEnabled(false);
        state->setText(QStringLiteral("正在完成当前包并保存实验…"));
    });
    const auto describe=[this] {
        state->setText(QStringLiteral("录像  %1     /     后台  %2")
            .arg(input.movie.isEmpty()?QStringLiteral("动态测试图"):QFileInfo(input.movie).fileName(),
                 input.dataFile.isEmpty()?QStringLiteral("测试数据"):QFileInfo(input.dataFile).fileName()));
    };
    connect(movie,&QPushButton::clicked,this,[this,describe] {
        auto file=QFileDialog::getOpenFileName(this,QStringLiteral("选取本地录像（前 4 秒循环）"),root,
            QStringLiteral("录像 (*.mp4 *.mkv *.avi *.mov *.webm *.ts)"),nullptr,QFileDialog::DontUseNativeDialog);
        if (!file.isEmpty()) {input.movie=file; describe();}
    });
    connect(dataFile,&QPushButton::clicked,this,[this,describe] {
        auto file=QFileDialog::getOpenFileName(this,QStringLiteral("选取后台文件（至多 16 MiB）"),root,
            QStringLiteral("所有文件 (*)"),nullptr,QFileDialog::DontUseNativeDialog);
        if (!file.isEmpty()) {input.dataFile=file; describe();}
    });
    connect(clear,&QPushButton::clicked,this,[this,describe] {input.movie.clear();input.dataFile.clear();describe();});
    connect(save,&QPushButton::clicked,this,[this] {exportBytes(result.report,".json");});
    connect(saveFile,&QPushButton::clicked,this,[this] {exportBytes(result.receivedFile,".bin");});
    connect(saveAudio,&QPushButton::clicked,this,[this] {exportBytes(result.receivedAudio,".wav");});
    connect(replay,&QPushButton::clicked,this,[this] {
        static_cast<Window*>(window())->selectPage(4);
        m8::open(*window(),result.last.experiment);
    });
    symbols->onResume=[this]{
        if (service->currentIndex()<2) {
            const QSignalBlocker block(service);
            service->setCurrentIndex(symbols->tracking()?0:1);
        }
        showPlot(result.last);
    };
    connect(service,&QComboBox::currentIndexChanged,this,[this] {
        symbols->clearFeed("等待所选业务的分组");
        showPlot(result.last);
    });
    connect(view,&QComboBox::currentIndexChanged,this,[this] {
        showPlot(result.last);
        plot->resetScale();
    });
    for (auto* w:{mode,rate,policy}) connect(w,&QComboBox::currentIndexChanged,this,&Page::read);
    connect(snr,&QDoubleSpinBox::valueChanged,this,&Page::read);
    for (auto* w:{sensor,bulkRate,seed,delay}) connect(w,&QSpinBox::valueChanged,this,&Page::read);
    connect(echo,&QDoubleSpinBox::valueChanged,this,&Page::read);
    for (auto* w:{audioOn,videoOn,alarm,fec}) connect(w,&QCheckBox::toggled,this,&Page::read);
    radio->changed=[this] {read();};
    connect(&poll,&QTimer::timeout,this,[this] {
        if (!session) return;
        {
            const std::lock_guard lock(session->gate);
            result.last=session->latest;
        }
        refresh(result.last);
    });
    connect(&watcher,&QFutureWatcher<Result>::finished,this,[this] {
        poll.stop();
        result=watcher.result();
        session.reset();
        for (auto* w:{movie,dataFile,clear,start}) w->setEnabled(true);
        seconds->setEnabled(true);
        halt->setEnabled(false);
        save->setEnabled(!result.report.isEmpty());
        saveAudio->setEnabled(!result.receivedAudio.isEmpty());
        saveFile->setEnabled(!result.receivedFile.isEmpty());
        replay->setEnabled(!result.last.experiment.isEmpty() && QFileInfo::exists(result.last.experiment));
        refresh(result.last);
        auto text=result.last.error;
        if (text.isEmpty()) {
            text=QStringLiteral("实验已停止。测量保留最近 512 点，音频可保存最近 30 秒。");
            if (!input.dataFile.isEmpty()) text+=result.last.fileDone?
                QStringLiteral(" 后台文件已逐字节核对。"):QStringLiteral(" 后台文件未完整恢复，禁止保存残缺收件。");
        }
        state->setText(text);
    });
    refresh(result.last);
    read();
}

void Page::applyChannel(const ChannelProfile& profile)
{
    const QSignalBlocker a(snr),b(echo),c(delay),d(seed);
    radio->restore(profile);
    if (profile.full()) {
        snr->setValue(profile.packetSnr);
        echo->setValue(profile.path.echoGain);
        delay->setValue(profile.path.echoSamples);
    }
    snr->setEnabled(profile.path.noise);
    if (profile.full() || profile.change==ChannelProfile::Change::seed) seed->setValue(int(profile.path.seed));
    read();
}

void Page::read()
{
    Settings opt;
    opt.policy=static_cast<Policy>(policy->currentIndex());
    opt.sensorHz=sensor->value();
    opt.backgroundKbps=bulkRate->value();
    opt.alarm=alarm->isChecked();
    opt.pcm=audioOn->isChecked();
    opt.picture=videoOn->isChecked();
    radio->configure(opt.link);
    opt.link.mode=static_cast<psk::PhysicalLink>(mode->currentIndex());
    opt.link.sampleRate=rate->currentData().toDouble();
    opt.link.sampleSnrDb=snr->value();
    opt.link.fec=fec->isChecked();
    opt.link.seed=seed->value();
    opt.link.echoGain=echo->value();
    opt.link.echoSamples=delay->value();
    if (session) {
        const std::lock_guard lock(session->gate);
        opt.revision=session->settings.revision+1;
        session->settings=opt;
    } else if (!result.last.now) {
        result.last.settings=opt;
        showPlot(result.last);
    }
}

void Page::runSample()
{
    if (running()) return;
    clear->click();
    mode->setCurrentIndex(int(psk::PhysicalLink::adaptiveOfdm));
    rate->setCurrentIndex(rate->findData(500000.));
    policy->setCurrentIndex(int(Policy::realtime));
    seconds->setValue(5);
    bulkRate->setValue(6000);
    sensor->setValue(10);
    fec->setChecked(true);
    audioOn->setChecked(true);
    videoOn->setChecked(true);
    alarm->setChecked(false);
    view->setCurrentIndex(8);
    stats->setChecked(true);
    service->setCurrentIndex(1);
    begin();
}

void Page::begin()
{
    if (session) return;
    if (!sensor->value() && !bulkRate->value() && !videoOn->isChecked() && !audioOn->isChecked()) {
        state->setText(QStringLiteral("请至少开启一项业务。"));
        return;
    }
    input.recording=m8::options(window());
    input.symbolView=true;
    symbols->clearFeed("等待首个业务分组");
    input.seconds=seconds->value();
    input.monitor->clear(psk::SignalSource::multiplex);
    session=std::make_shared<Session>();
    read();
    result={};
    for (auto* w:{movie,dataFile,clear,start,replay,save,saveAudio,saveFile}) w->setEnabled(false);
    seconds->setEnabled(false);
    halt->setEnabled(true);
    state->setText(input.recording.mode==m8::Mode::light ?
        QStringLiteral("实时实验 · 支持切换链路与调度。试试模拟高温，观察接收时延。"):
        QStringLiteral("M8 正在记录业务负载及所选 I/Q，实验包可能包含私有数据。"));
    poll.start(120);
    watcher.setFuture(QtConcurrent::run([job=session,sources=input] {
        return simulate(sources,[&] {
            const std::lock_guard lock(job->gate);
            return job->settings;
        },[&](const Snapshot& update) {
            const std::lock_guard lock(job->gate);
            job->latest=update;
        },job->stop);
    }));
}

void Page::exportBytes(const QByteArray& bytes,const QString& suffix)
{
    if (bytes.isEmpty()) return;
    const auto target=QFileDialog::getSaveFileName(this,QStringLiteral("保存到新文件"),
        QDir(root).filePath("M9-"+QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz")+suffix),
        {},nullptr,QFileDialog::DontUseNativeDialog|QFileDialog::DontConfirmOverwrite);
    if (target.isEmpty()) return;
    QFile f(target);
    if (!QFileInfo(target).absoluteDir().canonicalPath().startsWith("D:/",Qt::CaseInsensitive)
        || !f.open(QIODevice::WriteOnly|QIODevice::NewOnly)) {
        state->setText(QStringLiteral("请在 D 盘选择尚不存在且可写的新文件。"));
        return;
    }
    if (f.write(bytes)!=bytes.size() || !f.flush()) {
        f.remove();
        state->setText(QStringLiteral("保存失败，请检查磁盘剩余空间。"));
        return;
    }
    state->setText(QStringLiteral("已保存  ")+QFileInfo(target).fileName());
}

void Page::refresh(const Snapshot& v)
{
    for (int i=0;i<services;++i) {
        const auto& c=v.flow[i];
        const auto values=QStringList{serviceName(i),QString::number(c.offered),QString::number(c.waiting),
            QString::number(c.discarded),QStringLiteral("%1 / %2").arg(c.good).arg(c.dispatched),
            QString::number(c.dispatched-c.good),QString::number(c.complete),
            c.bits?QString::number(double(c.errors)/c.bits,'g',3):QStringLiteral("—"),
            v.now?decimal(.008*c.bytes/v.now):QStringLiteral("—"),c.good?decimal(c.delay95):QStringLiteral("—")};
        for (int j=0;j<grid->columnCount();++j) {
            auto* item=grid->item(i,j);
            item->setText(values[j]);
            labtheme::tint(item,(j==3 && c.discarded) || (j==5 && c.good<c.dispatched) ? labtheme::Tone::Warning:labtheme::Tone::Text);
        }
    }
    if (v.now>0) {
        summary->setText(QStringLiteral("仿真 %1 s    ·    实耗 %2 s    ·    空口占用 %3%    ·    %4    ·    %5")
            .arg(decimal(v.now),decimal(v.wall),decimal(100*v.busy/v.now),v.source,
                v.fileDone?QStringLiteral("收件已核对"):QStringLiteral("Ctrl+I 查看波形")));
    } else if (running()) summary->setText(QStringLiteral("准备信源…"));
    const double age=v.now-v.receivedAt;
    receipt->setText(v.receivedAt<0?QStringLiteral("等待接收遥测"):
        QStringLiteral("%1 °C    /    进程 %2 MiB").arg(decimal(v.temperature,2),decimal(v.memoryMiB)));
    labtheme::tint(receipt,v.temperature>=35?labtheme::Tone::Warning:labtheme::Tone::Success);
    sensorNote->setText(v.receivedAt<0?QStringLiteral("模拟温度与实测进程内存"):
        QStringLiteral("#%1    时延 %2 ms    距上次 %3 s").arg(v.reading).arg(decimal(v.sensorDelay),decimal(age)));
    if (v.frame.isNull()) picture->setText(QStringLiteral("尚无可解码的接收帧"));
    else picture->setPixmap(QPixmap::fromImage(v.frame).scaled(picture->size(),Qt::KeepAspectRatio,Qt::SmoothTransformation));
    caption->setText(v.frameAt<0?QStringLiteral("接收预览 · JPEG 192×108"):
        QStringLiteral("接收 JPEG 192×108   ·   距上帧 %1 s").arg(decimal(v.now-v.frameAt)));
    showPlot(v);
}

void Page::showPlot(const Snapshot& v)
{
    const bool chain=view->currentIndex()==8;
    service->setVisible(chain);
    symbols->setVisible(chain);
    plot->setVisible(!chain);
    if (chain) {
        const int choice=service->currentIndex();
        const int s=choice<2?v.latestService:choice-2;
        const auto frame=choice==0 && v.picturePacket.trace?v.picturePacket:
            s>=0?v.symbols[s]:FileTraceFrame{};
        if (frame.trace) symbols->receive(frame);
        else if (symbols->following() && symbols->current().trace) symbols->clearFeed("等待当前配置的分组");
        return;
    }
    const auto& link=v.settings.link;
    const QColor colors[]{QColor("#4addcd"),QColor("#97abff"),QColor("#ffb766"),QColor("#ec8bb3")};
    QString title=view->currentText(), note, x=QStringLiteral("仿真时间 / s"), y;
    QVector<Trace> lines;
    if (view->currentIndex()==0) {
        note=QStringLiteral("仅显示成功解调的读数 · 橙色阈值 35 °C");
        y="°C";
        lines.append({{},colors[0],v.sensor,Qt::SolidLine,true,true});
        lines.append({{},colors[2],{{v.sensor.isEmpty()?0.:v.sensor.first().x(),35.},{std::max(.1,v.now),35.}},Qt::DashLine});
    } else if (view->currentIndex()==1) {
        note=QStringLiteral("排队 + 发送，按到达时刻统计");
        y="ms";
        for (int i=0;i<services;++i) lines.append({serviceName(i),colors[i],v.delays[i],Qt::SolidLine,true,true});
    } else if (view->currentIndex()==2) {
        note=QStringLiteral("各包起点的模型增益 · 不含回波与噪声");
        y="dB";
        lines.append({{},colors[0],v.gain,Qt::SolidLine,true,true});
    } else if (view->currentIndex()>=6 && !v.settings.link.noise) {
        note=QStringLiteral("高斯白噪声已关闭");
    } else if (view->currentIndex()==6) {
        note=QStringLiteral("I 路按理论标准差归一化 · %1 点 · 区间宽度 0.25").arg(v.noiseCount);
        x="I / σ"; y=QStringLiteral("概率密度");
        Trace theory{QStringLiteral("理论"),colors[2],{},Qt::DashLine};
        for (int i=-80;i<=80;++i) {
            const double z=i/20.;
            theory.points.append({z,std::exp(-z*z/2)/std::sqrt(2*psk::pi)});
        }
        lines.append({QStringLiteral("实测"),colors[0],v.density,Qt::SolidLine,true});
        lines.append(theory);
    } else if (view->currentIndex()==7) {
        note=QStringLiteral("复噪声双边谱 · 256 点 Hann 窗 · 50% 重叠");
        x="MHz"; y="dB/Hz";
        lines.append({QStringLiteral("实测"),colors[0],v.spectrum});
        if (v.noiseCount) {
            const auto value=10*std::log10(v.expectedPower/v.noiseSampleRate);
            const auto end=v.noiseSampleRate/2e6;
            lines.append({QStringLiteral("理论"),colors[2],{{-end,value},{end,value}},Qt::DashLine});
        }
    } else if (view->currentIndex()==5) {
        note=QStringLiteral("最近成功解码的 20 ms 单声道 PCM");
        x="ms"; y=QStringLiteral("幅度");
        lines.append({{},colors[0],v.pcm});
    } else {
        const double h=std::abs(link.radio.gain(link.seed,v.now));
        note=QStringLiteral("当前模型瞬时值 · 回波时延 %1 μs").arg(decimal(link.echoSamples*1e6/link.sampleRate,2));
        if (view->currentIndex()==3) {
            x=QStringLiteral("延迟 / 样点"); y="|h|";
            const QVector<QPointF> taps{{0,h},{double(link.echoSamples),h*link.echoGain}};
            lines.append({{},colors[0],taps,Qt::SolidLine,false,false,true});
            lines.append({{},colors[0],taps,Qt::SolidLine,true,true});
            lines.append({{},colors[1],{{-1,0},{double(link.echoSamples)+1,0}},Qt::DashLine});
        } else {
            x="MHz"; y="dB";
            Trace response{{},colors[0],{}};
            for (int i=-256;i<=256;++i) {
                const double f=i/512.;
                const double amplitude=h*std::abs(1.+std::polar(link.echoGain,.4-2*psk::pi*f*link.echoSamples));
                response.points.append({f*link.sampleRate/1e6,20*std::log10(std::max(amplitude,1.e-8))});
            }
            lines.append(response);
        }
    }
    plot->setPlot(title,note,x,y,lines,{},false,running() && v.now>0);
}

} // namespace

QWidget* workspace(const QString& root, std::shared_ptr<psk::SignalMonitor> monitor)
{
    return new Page(root,std::move(monitor));
}

void applyChannel(QWidget& window,const ChannelProfile& profile)
{
    auto* page=static_cast<Page*>(window.findChild<QWidget*>("wirelessPage"));
    if (page) page->applyChannel(profile);
}

bool running(QWidget& window)
{
    const auto* page=dynamic_cast<Page*>(window.findChild<QWidget*>("wirelessPage"));
    return page && page->running();
}

void runSample(QWidget& window)
{
    if (auto* page=dynamic_cast<Page*>(window.findChild<QWidget*>("wirelessPage"))) page->runSample();
}

int checkUi(QWidget& window, const QString& screenshot)
{
    auto& main=static_cast<Window&>(window);
    const auto wait=[](auto done) {
        QElapsedTimer clock;
        clock.start();
        while (!done() && clock.elapsed()<15000) {
            QApplication::processEvents(QEventLoop::AllEvents,20);
            QThread::msleep(5);
        }
        return done();
    };
    if (!wait([&]{return main.hasRun();})) return 1;
    main.selectPage(5);
    auto* page=static_cast<Page*>(main.findChild<QWidget*>("wirelessPage"));
    if (!page || !page->isVisible()) return 2;
    QTemporaryDir folder(QCoreApplication::applicationDirPath()+"/temp/m9-ui-XXXXXX");
    if (!folder.isValid()) return 3;
    qputenv("PSKLAB_EXPERIMENT_DIR",folder.path().toUtf8());
    main.findChild<QComboBox*>("m8Recording")->setCurrentIndex(1);
    main.findChild<QComboBox*>("m8VectorTrigger")->setCurrentIndex(3);
    page->findChild<QComboBox*>("radioModel")->setCurrentIndex(2);
    page->findChild<QComboBox*>("carrierMode")->setCurrentIndex(2);
    page->findChild<QDoubleSpinBox*>("carrierHz")->setValue(350);
    page->findChild<QSpinBox*>("serviceSeconds")->setValue(3);
    auto* button=page->findChild<QPushButton*>("serviceStart");
    button->click();
    QTimer::singleShot(600,page,[page] {
        page->findChild<QCheckBox*>("serviceAlarm")->setChecked(true);
        page->findChild<QDoubleSpinBox*>("carrierJump")->setValue(65);
        page->findChild<QComboBox*>("serviceRate")->setCurrentIndex(1);
    });
    if (!wait([&]{return !page->running();})) return 4;
    const auto& state=page->result.last;
    if (!state.error.isEmpty() || state.frame.isNull() || state.temperature<35 || state.settings.link.sampleRate!=500000
        || !state.flow[telemetry].complete || !state.flow[bulk].discarded || !button->isEnabled()
        || !state.carrierHistory.relocks || !state.carrierHistory.losses) return 5;
    if (!screenshot.isEmpty() && (QFileInfo::exists(screenshot) || !main.grab().save(screenshot))) return 6;
    auto* view=page->findChild<QComboBox*>("servicePlot");
    auto* service=page->findChild<QComboBox*>("muxSymbolSource");
    if (!service || !state.picturePacket.trace || state.picturePacket.revision!=state.settings.revision) return 11;
    auto* selector=page->findChild<QComboBox*>("mux_symbolMode");
    auto* diagram=page->findChild<QWidget*>("mux_symbolDiagram");
    if (!selector || !diagram) return 13;
    auto* graph=static_cast<FileSymbolView*>(diagram->parentWidget());
    if (service->currentIndex()!=1 || graph->mode()!=SymbolMode::cycle
        || !graph->current().trace || graph->current().revision!=state.settings.revision) return 13;
    selector->setCurrentIndex(int(SymbolMode::track));
    if (service->currentIndex()!=0 || graph->current().trace!=state.picturePacket.trace
        || graph->selectedPayloadByte()!=state.picturePacket.focusPayloadByte) return 14;
    selector->setCurrentIndex(int(SymbolMode::frozen));
    if (graph->following() || graph->current().trace!=state.picturePacket.trace) return 15;
    selector->setCurrentIndex(int(SymbolMode::cycle));
    if (service->currentIndex()!=1 || graph->cursor()!=0) return 16;
    for (int s=0;s<services;++s) {
        service->setCurrentIndex(s+2);
        if (state.flow[s].dispatched && (!state.symbols[s].trace || graph->current().trace!=state.symbols[s].trace))
            return 12;
    }
    for (int i=0;i<view->count();++i) {
        view->setCurrentIndex(i);
        if (page->grab().isNull()) return 10;
    }
    const auto archive=m8::Archive::read(state.experiment);
    if (!archive || !archive->error.isEmpty() || archive->header.value("payload_format")!="m9-mux-1"
        || archive->packets.isEmpty() || archive->load(archive->packets.last(),false).fields.value("queued").toInteger()<=0) return 7;
    const auto check=m8::checkWorkspace(main,state.experiment,folder.filePath("replay.png"));
    if (check) return 20+check;
    const auto linked=m8::checkVectors(main,state.experiment,folder.filePath("vectors.json"));
    if (linked) return 60+linked;
    main.selectPage(5);
    page->findChild<QSpinBox*>("serviceSeconds")->setValue(0);
    main.findChild<QComboBox*>("m8Recording")->setCurrentIndex(0);
    button->click();
    QTimer::singleShot(150,page,[page] {page->findChild<QPushButton*>("serviceStop")->click();});
    if (!wait([&]{return !page->running();}) || !page->result.last.error.isEmpty()) return 9;
    return 0;
}
} // namespace mux
