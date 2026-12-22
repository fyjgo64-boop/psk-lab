#include "experiment.hpp"
#include "file_symbols.hpp"
#include "radio_controls.hpp"
#include "resource_trace.hpp"
#include "services.hpp"
#include "diagnostics.hpp"
#include "av_container.hpp"
#ifdef PSKLAB_QT_MULTIMEDIA
#include <QAudioSink>
#include <QMediaDevices>
#endif
#include "plot.hpp"
#include "signal_panel.hpp"
#include "vector_scope.hpp"
#include "eye_plot.hpp"
#include "window.hpp"

#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTimer>
#include <QTabWidget>
#include <QTabBar>
#include <QStyle>
#include <QThread>
#include <QEventLoop>
#include <QUrl>
#include <QtConcurrentRun>

#include <algorithm>
#include <cmath>

namespace m8 {
namespace {
QLabel* label(QString text = {}, const char* name = "")
{
    auto* w = new QLabel(text);
    w->setObjectName(name);
    w->setTextFormat(Qt::PlainText);
    w->setTextInteractionFlags(Qt::TextSelectableByMouse);
    w->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    return w;
}

QPushButton* button(const QString& text, const char* name = "")
{
    auto* b = new QPushButton(text);
    b->setObjectName(name);
    return b;
}

QComboBox* combo(const QStringList& items, const char* name)
{
    auto* box = new QComboBox;
    box->addItems(items);
    box->setObjectName(name);
    return box;
}

QString stamp(qint64 us)
{
    if (us<0) return QStringLiteral("—");
    const auto ms = us / 1000;
    return QStringLiteral("%1:%2.%3").arg(ms/60000,2,10,QChar('0'))
        .arg(ms/1000%60,2,10,QChar('0')).arg(ms%1000,3,10,QChar('0'));
}

int atTime(const QVector<Row>& rows,qint64 us)
{
    return static_cast<int>(std::upper_bound(rows.begin(),rows.end(),us,
        [](qint64 t, const Row& r){return t<r.us;})-rows.begin())-1;
}

QImage picture(QByteArray bytes)
{
    if (bytes.isEmpty() || bytes.size()>1024*1024 || !bytes.startsWith("\xff\xd8")) return {};
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer,"JPEG");
    reader.setAutoDetectImageFormat(false);
    const auto size = reader.size();
    if (size.isEmpty() || size.width()>640 || size.height()>360) return {};
    return reader.read();
}

// Decode only the camera buffer produced by the capture pipeline. BGRA has
// tightly packed rows. For NV12, show measured luma without assuming a matrix.
QImage cameraPicture(const Record& r)
{
    const int w=r.fields.value("w").toInt(), h=r.fields.value("h").toInt();
    if (w<=0 || h<=0 || w>4096 || h>2160 || r.fields.value("k")!="camera") return {};
    const auto* bytes=reinterpret_cast<const uchar*>(r.bytes.constData());
    if (r.fields.value("nv12").toBool() && r.bytes.size()==w*h*3/2)
        return QImage(bytes,w,h,w,QImage::Format_Grayscale8).copy();
    if (r.bytes.size()==w*h*4) return QImage(bytes,w,h,w*4,QImage::Format_ARGB32).copy();
    return {};
}

class Surface final : public QWidget {
public:
    QImage image;
    QString caption, note;
    explicit Surface(const char* name)
    {
        setObjectName(name);
        setMinimumHeight(100);
        setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Expanding);
    }
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.fillRect(rect(),QColor("#060e18"));
        const auto area = rect().adjusted(0,26,0,0);
        if (!image.isNull()) {
            auto fit = image.size().scaled(area.size(),Qt::KeepAspectRatio);
            QRect target(QPoint{},fit);
            target.moveCenter(area.center());
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            p.drawImage(target,image);
        } else {
            p.setPen(QColor("#9fb9d5"));
            p.drawText(area.adjusted(12,3,-12,-3),Qt::AlignCenter|Qt::TextWordWrap,note);
        }
        p.fillRect(0,0,width(),26,QColor("#132a40"));
        p.setPen(QColor("#d9edff"));
        p.drawText(QRect(10,0,width()-20,26),Qt::AlignVCenter|Qt::AlignLeft,caption);
    }
};

class Timeline final : public QSlider {
public:
    QVector<int> marks;
    Timeline() : QSlider(Qt::Horizontal) { setObjectName("m8Seek"); setMinimumHeight(22); }
    void paintEvent(QPaintEvent* event) override
    {
        QSlider::paintEvent(event);
        QPainter p(this);
        p.setPen(QPen(QColor("#ffb15b"),2));
        for (int mark : marks) {
            const auto x = 7+QStyle::sliderPositionFromValue(minimum(),maximum(),mark,width()-14);
            p.drawLine(x,0,x,5);
        }
    }
};

const QStringList modes{QStringLiteral("单载波 PSK"),QStringLiteral("固定 OFDM"),QStringLiteral("自适应 OFDM")};
const QStringList causes{QStringLiteral("末帧标志"),QStringLiteral("帧头"),QStringLiteral("序号"),
                         QStringLiteral("CRC32"),QStringLiteral("长度")};

struct Trial {
    std::shared_ptr<psk::SymbolTrace> symbols;
    psk::LinkConfig link;
    psk::SignalSnapshot snapshot;
    QJsonObject result;
    bool matches = false, equalIq = false, hasIq = false;
    QString error;
};

Trial calculate(const Archive& archive, const Row& row, const std::optional<psk::LinkConfig>& overrideLink,
                bool instrument = true, qint64 selectedFocus = -1, bool symbols=false)
{
    Trial t;
    const auto data = archive.load(row);
    const auto& m = data.fields;
    const auto n = m.value("n").toInt(-1);
    if (n<0 || n>int(psk::payloadBytes) || data.bytes.size()!=row.bytes || n>data.bytes.size()) {
        t.error = QStringLiteral("分组数据已缺失"); return t;
    }
    try {
        const auto original = parseConfig(m.value("link").toObject());
        t.link = overrideLink ? *overrideLink : original;
        // Older ideal/static packets omit radio metadata. When applying
        // mobility to those packets recover their original air-clock origin.
        t.link.radio.startSeconds = overrideLink && !m.value("link").toObject().contains("radio")
            ? m.value("air0").toDouble()*1.e-6 : original.radio.startSeconds;
        const auto* p = reinterpret_cast<const std::uint8_t*>(data.bytes.constData());
        const bool last = m.value("last").toBool();
        psk::PacketObservation observation;
        const auto focus=selectedFocus>=0?selectedFocus:m.value("vector").toObject().value("focus").toInteger(-1);
        if (!overrideLink && focus>=0 && focus<65536) t.snapshot.focusDecision=std::size_t(focus);
        if (instrument) observation.replay = &t.snapshot;
        if (symbols) {
            t.symbols=std::make_shared<psk::SymbolTrace>();
            observation.trace=t.symbols.get();
        }
        psk::PacketIq iq;
        t.hasIq = archive.iq.contains(row.id);
        if (t.hasIq && instrument) {
            iq.mask = archive.header.value("iq_mask").toInt() & 7;
            observation.iq = &iq;
        }
        const auto frame = psk::transmit(t.link,{p,p+n},static_cast<quint32>(row.id),last,observation);
        t.result = verdict(frame,last);
        QByteArray rx;
        if (frame.valid && frame.finalFrame == last && !frame.payload.empty())
            rx = QByteArray(reinterpret_cast<const char*>(frame.payload.data()),frame.payload.size());
        t.matches = t.result == m.value("result").toObject() && rx == data.bytes.sliced(n);
        if (t.hasIq && instrument) {
            const auto saved = archive.load(archive.iq.value(row.id));
            t.equalIq = saved.bytes == iqBytes(iq);
        }
    } catch (const std::exception& ex) { t.error = QString::fromUtf8(ex.what()); }
    return t;
}

QJsonObject compareAll(const std::shared_ptr<Archive>& a, const std::optional<psk::LinkConfig>& change,
                       const std::shared_ptr<std::atomic_bool>& stop)
{
    qint64 ok = 0, equal = 0, bits = 0, errors = 0, original = 0, done = 0;
    for (const auto& row : a->packets) {
        if (*stop) break;
        auto t = calculate(*a,row,change,false);
        if (!t.error.isEmpty()) return {{"error",t.error}};
        original += a->load(row,false).fields.value("result").toObject().value("ok").toBool();
        ok += t.result.value("ok").toBool();
        equal += t.matches;
        bits += t.result.value("bits").toInteger();
        errors += t.result.value("errors").toInteger();
        ++done;
    }
    QJsonObject report{{"checked",done},{"same",equal},{"accepted",ok},{"recorded_accepted",original},
        {"cancelled",bool(*stop)},{"bits",bits},{"errors",errors},{"run_id",a->header.value("run_id")}};
    if (change) report.insert("override",configJson(*change));
    return report;
}

class Page final : public QWidget {
public:
    explicit Page(QWidget* parent);
    ~Page() override { *stop_ = true; }
    bool importFile(const QString& path, const QString& expectedRun = {});
    int verifySync(const QString& report,const QString& sourceFile);
    void showTime(qint64 us, int pinned = -1);
    void setPacket(int index);
    bool ready() const { return archive_ && !archive_->packets.isEmpty(); }
    bool importComplete() const { return load_->isEnabled(); }
    int current() const { return current_; }
    const Trial& trial() const { return trial_; }
    bool applyChannel(const ChannelProfile& profile)
    {
        if (!ready() || current_<0 || compare_.isRunning()) return false;
        pause();
        auto link=alternative();
        profile.apply(link);
        override_=link;
        setControls(link);
        batchResult_={};
        renderPacket(false);
        return true;
    }
    const Archive& archive() const { return *archive_; }
    bool bothImages() const { return !left_->image.isNull() && !right_->image.isNull(); }

private:
    void pause();
    void hideEvent(QHideEvent*) override { pause(); }
    void step(bool packet, int delta);
    void refreshPlots(bool keepScale);
    void setControls(const psk::LinkConfig& c);
    psk::LinkConfig alternative() const;
    void exportData();
    void batch();
    void renderPacket(bool keepScale);
    void resetAudio();
    void pumpAudio(qint64 pts);
    void frame(Surface* panel, const QVector<Row>& list,int index, const QString& title);
    void finishImport();
    std::shared_ptr<Archive> archive_;
    QFutureWatcher<std::shared_ptr<Archive>> loading_;
    QFutureWatcher<QJsonObject> compare_;
    std::shared_ptr<std::atomic_bool> stop_ = std::make_shared<std::atomic_bool>(false);
    QJsonObject batchResult_;
    Trial trial_;
    Record packet_;
    int current_ = -1;
    qint64 cursor_ = 0, startUs_ = 0;
    QElapsedTimer elapsed_;
    QTimer timer_;
    QString expectedRun_;
    bool verifyAudio_ = false;
    QCheckBox* sound_=new QCheckBox(QStringLiteral("接收音轨"));
#ifdef PSKLAB_QT_MULTIMEDIA
    std::unique_ptr<QAudioSink> sink_;
    QIODevice* device_ = nullptr;
    int audioIndex_ = -1;
    qint64 untilMs_ = -1;
    qint64 audioOriginUs_ = -1;
    qint64 audioPositionUs_ = -1;
    int starts_ = 0;
#endif
    QPushButton* load_ = button(QStringLiteral("导入实验"),"m8Import");
    QPushButton* recent_ = button(QStringLiteral("最近一次"),"m8Latest");
    QPushButton* run_ = button(QStringLiteral("播放"),"m8Play");
    QPushButton* apply_ = button(QStringLiteral("改参复算"),"m8Apply");
    QPushButton* baseline_ = button(QStringLiteral("原参数"),"m8Original");
    QPushButton* batch_ = button(QStringLiteral("整段复算"),"m8Batch");
    QPushButton* save_ = button(QStringLiteral("导出…"),"m8Save");
    QComboBox* exports_ = combo({QStringLiteral("对照 JSON"),QStringLiteral("发送字节"),QStringLiteral("接收字节"),
        QStringLiteral("当前分组 I/Q"),QStringLiteral("接收 PCM"),QStringLiteral("采集 PCM"),
        QStringLiteral("摄像头 / 直播原始数据"),QStringLiteral("分组与画面索引")},"m8ExportMode");
    QComboBox* events_ = combo({},"m8Events");
    QComboBox* speed_ = combo({"0.25×","0.5×","1×","2×","4×"},"m8Speed");
    QComboBox* sync_ = combo({QStringLiteral("收发时刻"),QStringLiteral("码流同 PTS"),QStringLiteral("原片同 PTS"),
                              QStringLiteral("帧与分组联动")},"m8Sync");
    QComboBox* plotMode_ = combo({QStringLiteral("频谱与星座"),QStringLiteral("收发波形"),QStringLiteral("收发频谱"),
        QStringLiteral("均衡与判决"),QStringLiteral("信道与载波"),QStringLiteral("眼图与 EVM"),QStringLiteral("锁相环 · PLL"),
        QStringLiteral("同步前后眼图"),QStringLiteral("矢量诊断 · 联动"),QStringLiteral("码元链路")},"m8Plot");
    FileSymbolView* symbols_=nullptr;
    VectorScope* vectors_ = nullptr;
    QComboBox* eyeAxis_ = combo({"I","Q"},"m8EyeAxis");
    QLabel* eyeStats_ = label({},"m8EyeStats");
    QComboBox* mode_ = combo(modes,"m8Mode");
    QComboBox* psk_ = combo({"BPSK","QPSK","8PSK"},"m8Psk");
    QComboBox* backend_ = combo({"CPU","CUDA"},"m8Backend");
    CarrierControls* carrier_=new CarrierControls;
    QDoubleSpinBox* snr_ = new QDoubleSpinBox;
    QDoubleSpinBox* echo_ = new QDoubleSpinBox;
    QSpinBox* delay_ = new QSpinBox;
    QCheckBox* fec_ = new QCheckBox("FEC");
    QSpinBox* number_ = new QSpinBox;
    QLabel* info_ = label({},"m8Info");
    QLabel* status_ = label({},"m8Status");
    QLabel* clock_ = label({},"m8Clock");
    QLabel* detail_ = label({},"m8Details");
    QTabWidget* detailTabs_ = new QTabWidget;
    resources::Panel* resources_ = new resources::Panel(false);
    int resourceIndex_ = -2;
    QJsonArray resourceHistory_;
    QLabel* counts_ = label({},"m8Counts");
    QLabel* iq_ = label({},"m8IQ");
    QWidget* body_ = new QWidget;
    Surface* left_ = new Surface("m8Tx");
    Surface* right_ = new Surface("m8Rx");
    Plot* tx_ = new Plot;
    Plot* rx_ = new Plot;
    Timeline* slider_ = new Timeline;
    std::optional<psk::LinkConfig> override_;
    qint64 selectedFocus_=-1;
};

Page::Page(QWidget* parent) : QWidget(parent)
{
    setObjectName("experimentPage");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    auto* header = new QHBoxLayout;
    auto* title = new QLabel(QStringLiteral("实验复现"));
    title->setObjectName("title");
    header->addWidget(title);
    header->addWidget(info_,1);
    header->addWidget(load_);
    header->addWidget(recent_);
    auto* folder=button(QStringLiteral("实验目录"));
    header->addWidget(folder);
    connect(folder,&QPushButton::clicked,this,[]{
        const auto dir=directory();
        if (!dir.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });
    header->addWidget(exports_);
    header->addWidget(save_);
    load_->setProperty("primary",true);
    layout->addLayout(header);
    layout->addWidget(status_);
    auto* content = new QVBoxLayout(body_);
    content->setContentsMargins(0,0,0,0);
    content->setSpacing(6);
    auto* middle = new QHBoxLayout;
    middle->addWidget(left_,1);
    middle->addWidget(right_,1);
    detail_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
    detail_->setAlignment(Qt::AlignTop|Qt::AlignLeft);
    detail_->setStyleSheet("background:#112134; border:1px solid #263c55; border-radius:8px; padding:8px;");
    detailTabs_->setObjectName("m8DetailsTabs");
    detailTabs_->setMinimumWidth(264);
    detailTabs_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
    detailTabs_->addTab(detail_,QStringLiteral("分组详情"));
    detailTabs_->addTab(resources_,QStringLiteral("系统资源"));
    middle->addWidget(detailTabs_,1);
    content->addLayout(middle,5);
    content->addWidget(clock_);
    content->addWidget(slider_);
    auto* transport = new QHBoxLayout;
    auto* back = button(QStringLiteral("上一帧"),"m8PrevFrame");
    auto* next = button(QStringLiteral("下一帧"),"m8NextFrame");
    auto* prevPacket = button(QStringLiteral("上一包"),"m8PrevPacket");
    auto* nextPacket = button(QStringLiteral("下一包"),"m8NextPacket");
    number_->setPrefix("# ");
    number_->setObjectName("m8Packet");
    number_->setKeyboardTracking(false);
    number_->setMinimumWidth(96);
    events_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    events_->setMinimumContentsLength(6);
    speed_->setCurrentIndex(2);
    for (auto* w : QList<QWidget*>{run_,back,next,speed_,sync_,prevPacket,number_,nextPacket}) transport->addWidget(w);
    transport->addWidget(events_,1);
    content->addLayout(transport);
    auto* graphs = new QHBoxLayout;
    tx_->setMinimumSize(160,130);
    rx_->setMinimumSize(160,130);
    graphs->addWidget(tx_,1);
    graphs->addWidget(rx_,1);
    vectors_=new VectorScope(body_,false);
    vectors_->setObjectName("m8Vectors");
    vectors_->pause=[this]{pause();};
    vectors_->hide();
    graphs->addWidget(vectors_,1);
    symbols_=new FileSymbolView(body_,"m8");
    symbols_->hide();
    graphs->addWidget(symbols_,1);
    content->addLayout(graphs,4);
    eyeStats_->setWordWrap(true);
    eyeStats_->setToolTip(eyeHelp());
    eyeStats_->hide();
    content->addWidget(eyeStats_);
    auto* selector = new QHBoxLayout;
    selector->addWidget(plotMode_);
    selector->addWidget(eyeAxis_);
    eyeAxis_->hide();
    connect(eyeAxis_,&QComboBox::currentIndexChanged,this,[this]{refreshPlots(false);});
    selector->addWidget(sound_);
    sound_->setObjectName("m8Sound");
    sound_->setToolTip(QStringLiteral("1 倍速播放接收端解码的 PCM，按当前画面时间戳定位。"));
#ifndef PSKLAB_QT_MULTIMEDIA
    sound_->hide();
#endif
    connect(sound_,&QCheckBox::toggled,this,[this]{ resetAudio(); });
    selector->addWidget(iq_,1);
    selector->addWidget(counts_,1);
    content->addLayout(selector);
    carrier_->hide();
    content->addWidget(carrier_);
    carrier_->changed=[this]{
        if(ready() && current_>=0 && !compare_.isRunning() && plotMode_->currentIndex()==6) {
            pause();
            override_=alternative();
            batchResult_={};
            renderPacket(false);
        }
    };
    auto* controls = new QHBoxLayout;
    snr_->setRange(-30,60);
    snr_->setSuffix(" dB");
    snr_->setObjectName("m8Snr");
    snr_->setToolTip(QStringLiteral("复基带采样 SNR"));
    echo_->setRange(0,.95);
    echo_->setSingleStep(.05);
    echo_->setPrefix(QStringLiteral("回波 "));
    delay_->setRange(1,80);
    delay_->setSuffix(QStringLiteral(" 点"));
    delay_->setToolTip(QStringLiteral("回波延迟样点数"));
    for (auto* w : QList<QWidget*>{mode_,psk_,snr_,echo_,delay_,fec_,backend_,baseline_,apply_,batch_}) controls->addWidget(w);
    apply_->setProperty("primary",true);
    batch_->setToolTip(QStringLiteral("原参数逐包重算。改参后，将当前对照配置应用于所有已记录分组。"));
    content->addLayout(controls);
    layout->addWidget(body_,1);
    body_->setEnabled(false);
    save_->setEnabled(false);
    info_->setText(QStringLiteral("M8  ·  分组、接收进度和仪器同步回放"));
    status_->setText(QStringLiteral("在底部选择记录模式，执行传输后点“最近一次”。摄像头和直播建议选“长时同步”，并勾选保存许可。"));
    left_->caption = QStringLiteral("发送端  ·  编码参考");
    left_->note = QStringLiteral("实验包内含调制前码流、实际分组参数与通信判决");
    right_->caption = QStringLiteral("接收端  ·  应用提交");
    right_->note = QStringLiteral("导入 .pskexp 开始回放，旧 JSONL 请从“运行日志”打开");
    connect(load_,&QPushButton::clicked,this,[this]{
        const auto path = QFileDialog::getOpenFileName(this,QStringLiteral("打开实验"),directory(),"PSK Lab (*.pskexp)",nullptr,QFileDialog::DontUseNativeDialog);
        if (!path.isEmpty()) importFile(path);
    });
    connect(recent_,&QPushButton::clicked,this,[this]{ importFile(latest()); });
    connect(&loading_,&QFutureWatcherBase::finished,this,[this]{ finishImport(); });
    connect(slider_,&QSlider::sliderPressed,this,[this]{ pause(); });
    connect(slider_,&QSlider::valueChanged,this,[this](int ms){ showTime(qint64(ms)*1000); });
    connect(number_,&QSpinBox::valueChanged,this,[this](int id){
        if (!ready()) return;
        pause();
        const auto& packets = archive_->packets;
        const auto it = std::lower_bound(packets.begin(),packets.end(),id,[](const Row& r,int v){return r.id<v;});
        if (it!=packets.end()) setPacket(static_cast<int>(it-packets.begin()));
    });
    connect(events_,&QComboBox::activated,this,[this](int i){
        pause();
        if (i<0 || !ready()) return;
        const auto us=events_->itemData(i).toLongLong();
        const auto packet=events_->itemData(i,Qt::UserRole+1);
        if (packet.isValid()) {
            const auto& packets=archive_->packets;
            const auto it=std::lower_bound(packets.begin(),packets.end(),packet.toInt(),[](auto& r,int id){return r.id<id;});
            if (it!=packets.end() && it->id==packet.toInt()) {
                override_.reset();
                batchResult_={};
                selectedFocus_=events_->itemData(i,Qt::UserRole+2).toLongLong();
                current_=-1;
                plotMode_->setCurrentIndex(8);
                setPacket(int(it-packets.begin()));
                events_->setCurrentIndex(i);
                return;
            }
        }
        showTime(us);
        if (!resourceHistory_.isEmpty()) {
            const auto sample=resourceHistory_.last().toObject();
            if (sample.value("us").toInteger()==us && sample.contains("incident")) detailTabs_->setCurrentIndex(1);
        }
    });
    connect(back,&QPushButton::clicked,this,[this]{step(false,-1);});
    connect(next,&QPushButton::clicked,this,[this]{step(false,1);});
    connect(prevPacket,&QPushButton::clicked,this,[this]{step(true,-1);});
    connect(nextPacket,&QPushButton::clicked,this,[this]{step(true,1);});
    connect(sync_,&QComboBox::currentIndexChanged,this,[this]{showTime(cursor_);});
    connect(plotMode_,&QComboBox::currentIndexChanged,this,[this](int i){
        carrier_->setVisible(i==6);
        if (i==9) renderPacket(false);
        else refreshPlots(false);
    });
    connect(mode_,&QComboBox::currentIndexChanged,this,[this]{psk_->setEnabled(mode_->currentIndex()!=2);});
    connect(run_,&QPushButton::clicked,this,[this]{
        if (timer_.isActive()) {pause();return;}
        if (!ready()) return;
        if (!archive_->frames.isEmpty() && (cursor_>=archive_->frames.last().us || cursor_==0))
            showTime(archive_->frames.first().us);
        else if (cursor_>=archive_->summary.value("us").toInteger()) showTime(0);
        timer_.setTimerType(Qt::PreciseTimer);
        timer_.start(30);
        const int first=atTime(archive_->frames,cursor_);
        if (first>=0) pumpAudio(archive_->frames[first].pts);
        // Opening the output device can take tens of milliseconds. Do not count
        // that cold-start delay as elapsed media time.
        startUs_=cursor_;
        elapsed_.restart();
        run_->setText(QStringLiteral("暂停"));
    });
    connect(speed_,&QComboBox::currentIndexChanged,this,[this]{
        startUs_=cursor_;elapsed_.restart();resetAudio();
        sound_->setEnabled(ready() && !archive_->decodedAudio.isEmpty() && speed_->currentIndex()==2);
    });
    connect(&timer_,&QTimer::timeout,this,[this]{
        const auto duration = archive_->summary.value("us").toInteger();
        auto us = startUs_ + qint64(elapsed_.nsecsElapsed()/1000.0 * std::pow(2,speed_->currentIndex()-2));
#ifdef PSKLAB_QT_MULTIMEDIA
        // The device clock drives normal frame-linked playback. A recorded freeze,
        // a missing PCM section or the end of a track must not freeze the cursor.
        if (sync_->currentIndex()==3 && sink_ && audioOriginUs_>=0 && sink_->state()==QtAudio::ActiveState) {
            const auto pts=(audioOriginUs_+sink_->processedUSecs())/1000;
            const auto& frames=archive_->frames;
            const auto next=std::upper_bound(frames.cbegin(),frames.cend(),pts,[](qint64 t,const Row& r){return t<r.pts;});
            if (next!=frames.cbegin() && next!=frames.cend()) {
                const auto& previous=*(next-1);
                // A GUI stall during device shutdown can separate submissions
                // even when their media timestamps are contiguous. Only the
                // wall-clock view should repeat that pause.
                if (next->pts-previous.pts<=150 && pts<untilMs_) {
                    us=std::max(cursor_,previous.us);
                    startUs_=us;
                    elapsed_.restart();
                }
            }
        }
#endif
        showTime(std::min(us,duration));
        if (us>=duration) pause();
    });
    connect(apply_,&QPushButton::clicked,this,[this]{
        pause(); override_=alternative(); batchResult_={}; renderPacket(false);
    });
    connect(baseline_,&QPushButton::clicked,this,[this]{
        pause(); override_.reset(); batchResult_={}; renderPacket(false);
    });
    connect(batch_,&QPushButton::clicked,this,[this]{batch();});
    connect(&compare_,&QFutureWatcherBase::finished,this,[this]{
        batchResult_=compare_.result();
        batch_->setText(QStringLiteral("整段复算"));
        for (auto* b : {apply_,baseline_,load_,recent_}) b->setEnabled(true);
        if (batchResult_.contains("error")) {status_->setText(batchResult_.value("error").toString());return;}
        status_->setText(QStringLiteral("%1  ·  复算 %2 包  ·  原通过 %3 包  ·  复算通过 %4 包  ·  判决、统计与负载均一致 %5 包  ·  纠错前错位 %6")
            .arg(batchResult_.value("cancelled").toBool()?QStringLiteral("已停止"):QStringLiteral("对照完成"))
            .arg(batchResult_.value("checked").toInteger()).arg(batchResult_.value("recorded_accepted").toInteger())
            .arg(batchResult_.value("accepted").toInteger()).arg(batchResult_.value("same").toInteger())
            .arg(batchResult_.value("errors").toInteger()));
    });
    connect(save_,&QPushButton::clicked,this,[this]{exportData();});
}

bool Page::importFile(const QString& path,const QString& expectedRun)
{
    if (loading_.isRunning() || compare_.isRunning()) return false;
    pause();
    body_->setEnabled(false);
    save_->setEnabled(false);
    current_=-1;
    cursor_=0;
    archive_.reset();
    resources_->render({});
    resourceHistory_={};
    detailTabs_->setCurrentIndex(0);
    detailTabs_->setTabVisible(1,false);
    sound_->setChecked(false);
    override_.reset();
    selectedFocus_=-1;
    batchResult_={};
    packet_={};
    trial_={};
    vectors_->clear();
    symbols_->clearFeed("等待导入实验包");
    events_->clear();
    slider_->marks.clear();
    for (auto* w : {left_,right_}) { w->image={};w->caption.clear();w->note.clear();w->update(); }
    for (auto* l : {info_,clock_,counts_,detail_,iq_}) l->clear();
    for (auto* p : {tx_,rx_}) p->setPlot({}, {}, {}, {}, {});
    if (path.isEmpty()) {status_->setText(QStringLiteral("没有已完成的 M8 实验。请先在底部选择记录模式。"));return false;}
    expectedRun_=expectedRun;
    load_->setEnabled(false);
    recent_->setEnabled(false);
    status_->setText(QStringLiteral("正在校验实验包并建立时间索引…"));
    loading_.setFuture(QtConcurrent::run(&Archive::read,path));
    return true;
}

void Page::finishImport()
{
    load_->setEnabled(true);
    recent_->setEnabled(true);
    auto a = loading_.result();
    if (a->error.isEmpty() && !expectedRun_.isEmpty() && a->header.value("run_id").toString()!=expectedRun_) {
        status_->setText(QStringLiteral("实验与日志的运行编号不一致，已停止导入。"));return;
    }
    if (!a->error.isEmpty() || a->packets.isEmpty()) {
        status_->setText(a->error.isEmpty()?QStringLiteral("没有已交付判决的通信分组。"):a->error);
        return;
    }
    archive_=a;
    resourceIndex_=-2;
    detailTabs_->setCurrentIndex(0);
    detailTabs_->setTabVisible(1,!a->resources.isEmpty());
    detailTabs_->tabBar()->setVisible(!a->resources.isEmpty());
    const auto h=a->header, end=a->summary;
    const bool shortLive=end.value("realtime_failures").toArray().contains("live_duration");
    const bool partial = shortLive || end.value("live_source_damaged").toBool()
        || end.value("limited").toBool() || end.value("lost").toInt()
        || end.value("reference_failed").toBool() || end.value("original_failed").toBool() || end.value("live_decode_failed").toBool()
        || (h.value("source")!="file" && !end.value("mapping").toBool());
    info_->setText(QStringLiteral("%1  ·  %2  ·  %3 包  ·  %4 帧提交  ·  %5 组 I/Q")
        .arg(h.value("mode").toInt()==3?QStringLiteral("长时同步"):
             h.value("mode").toInt()==2?QStringLiteral("完整实验"):QStringLiteral("标准复现"),h.value("utc").toString().left(19))
        .arg(a->packets.size()).arg(a->frames.size()).arg(a->iq.size()));
    info_->setToolTip(QString::fromUtf8(QJsonDocument(h).toJson()));
    counts_->setText(QStringLiteral("编码 / 解码 / 提交  %1 / %2 / %3   ·   拒收 %4   ·   最大间隔 %5 ms")
        .arg(end.value("encoded").toInteger()).arg(end.value("decoded").toInteger())
        .arg(end.value("presented").toInteger()).arg(end.value("rejected").toInteger())
        .arg(end.value("max_gap_ms").toDouble(),0,'f',1));
    if (h.value("payload_format")=="m9-mux-1")
        counts_->setText(QStringLiteral("M9 无线多业务  ·  按分组复算  ·  拒收 %1  ·  分组时延含排队，累计空口不含空闲时间")
            .arg(end.value("rejected").toInteger()));
    counts_->setToolTip(QString::fromUtf8(QJsonDocument(end).toJson()));
    const QSignalBlocker sliderBlock(slider_),numberBlock(number_);
    slider_->setRange(0,int((end.value("us").toInteger()+999)/1000));
    number_->setRange(a->packets.first().id,a->packets.last().id);
    for (const auto& e : a->events) {
        const auto fields = a->load(e,false).fields;
        const auto name = fields.value("name").toString().left(52);
        events_->addItem(stamp(e.us)+"  "+name,e.us);
        if (fields.contains("vector")) {
            events_->setItemData(events_->count()-1,fields.value("id").toInt(),Qt::UserRole+1);
            events_->setItemData(events_->count()-1,fields.value("vector").toObject().value("focus").toInteger(-1),Qt::UserRole+2);
        }
        slider_->marks.append(int(e.us/1000));
    }
    const auto trigger=end.value("trigger_us").toInteger(-1);
    qint64 initial=trigger>=0?trigger:a->packets.first().us;
    if (trigger<0 && !a->frames.isEmpty()) {
        const auto it = std::find_if(a->frames.crbegin(),a->frames.crend(),[](const Row& r){return r.bytes>0;});
        if (it!=a->frames.crend()) initial=it->us;
    }
    if (trigger<0 && a->frames.isEmpty() && !a->iq.isEmpty()) initial=a->packets.last().us;
    body_->setEnabled(true);
    sound_->setEnabled(!a->decodedAudio.isEmpty() && speed_->currentIndex()==2);
    save_->setEnabled(true);
    const QSignalBlocker guardSync(sync_);
    sync_->setCurrentIndex(h.value("mode").toInt()==int(Mode::synchronized) && !a->frames.isEmpty()
                           ? 3 : a->original.isEmpty()?0:2);
    showTime(initial);
    if (partial) {
        const auto note = QStringLiteral("记录不完整  ·  达到限额 %1  ·  缺口 %2  ·  参考或原片解码失败 %3")
            .arg(end.value("limited").toBool()).arg(end.value("lost").toInt())
            .arg(end.value("reference_failed").toBool() || end.value("original_failed").toBool());
        const auto sourceStatus = end.value("live_decode_failed").toBool()
            ? QStringLiteral("原始直播流解码失败，仍可对照收发码流。")
            : end.value("live_source_damaged").toBool()
                ? QStringLiteral("直播源含损坏数据，已保留可核对时间戳的画面。")
                : shortLive ? QString{} : note;
        info_->setText((shortLive ? QStringLiteral("直播提前结束，未达到设定时长。") : QString{}) + sourceStatus);
        info_->setStyleSheet("color:#ffb15b");
    } else info_->setStyleSheet({});
}

void Page::pause()
{
    timer_.stop();
    resetAudio();
    run_->setText(QStringLiteral("播放"));
}

void Page::resetAudio()
{
#ifdef PSKLAB_QT_MULTIMEDIA
    if (sink_) sink_->reset();
    device_=nullptr;
    sink_.reset();
    audioIndex_=-1;
    untilMs_=-1;
    audioOriginUs_=audioPositionUs_=-1;
#endif
}

void Page::pumpAudio(qint64 pts)
{
#ifdef PSKLAB_QT_MULTIMEDIA
    if (!timer_.isActive() || !sound_->isEnabled() || !sound_->isChecked() || speed_->currentIndex()!=2) {
        if (sink_) resetAudio();
        return;
    }
    const auto& pcm=archive_->decodedAudio;
    if (pcm.isEmpty() || pts<pcm.first().pts || pts>pcm.last().pts+100) {
        if (sink_) resetAudio();
        return;
    }
    if (sink_) {
        audioPositionUs_=audioOriginUs_+sink_->processedUSecs();
        // Seeking and discontinuities must also drop bytes queued on the device.
        if (std::abs(audioPositionUs_-pts*1000)>150000 || pts>untilMs_+120) resetAudio();
    }
    if (!sink_) {
        QAudioFormat format;
        format.setSampleRate(playbackSampleRate);
        format.setChannelCount(playbackChannels);
        format.setSampleFormat(QAudioFormat::Int16);
        const auto output=QMediaDevices::defaultAudioOutput();
        if (!output.isNull() && output.isFormatSupported(format)) {
            sink_=std::make_unique<QAudioSink>(output,format);
            if (verifyAudio_) sink_->setVolume(0);
            sink_->setBufferFrameCount(playbackSampleRate/4);
            device_=sink_->start();
        }
        if (!device_) {
            sound_->setChecked(false);
            status_->setText(QStringLiteral("音频设备不支持 48 kHz 双声道，画面继续回放。"));
            return;
        }
    }
    if (audioIndex_<0) {
        // Include the part of a PCM block containing the requested video PTS.
        const auto it=std::upper_bound(pcm.cbegin(),pcm.cend(),pts,[](qint64 t,const Row& r){return t<r.pts;});
        audioIndex_=std::max(0,static_cast<int>(it-pcm.cbegin())-1);
        audioOriginUs_=pts*1000;
        untilMs_=pts;
        ++starts_;
    }
    while (audioIndex_<pcm.size() && pcm[audioIndex_].pts<pts+175) {
        const auto& row=pcm[audioIndex_];
        if (sink_->bytesFree()<row.bytes) break;
        if (row.pts>untilMs_+2) break;
        const auto bytes=archive_->load(row).bytes;
        const int skip=static_cast<int>(std::clamp<qint64>((untilMs_-row.pts)*playbackSampleRate/1000*playbackFrameBytes,0,row.bytes));
        if (bytes.size()!=row.bytes || (skip<row.bytes && device_->write(bytes.constData()+skip,row.bytes-skip)!=row.bytes-skip)) {
            sound_->setChecked(false);resetAudio();return;
        }
        untilMs_=row.pts+row.bytes*1000LL/(playbackFrameBytes*playbackSampleRate);
        ++audioIndex_;
    }
#else
    Q_UNUSED(pts);
#endif
}

void Page::step(bool packet,int delta)
{
    pause();
    if (!ready()) return;
    const auto& rows = packet ? archive_->packets : archive_->frames;
    if (rows.isEmpty()) return;
    const int index = std::clamp((packet?current_:atTime(rows,cursor_))+delta,0,int(rows.size())-1);
    if (packet) setPacket(index);
    else showTime(rows[index].us);
}

void Page::setPacket(int index)
{
    if (ready() && index>=0 && index<archive_->packets.size()) showTime(archive_->packets[index].us,index);
}

void Page::frame(Surface* panel,const QVector<Row>& rows,int index,const QString& title)
{
    panel->image={};
    panel->caption=title;
    panel->note=QStringLiteral("当前时刻无画面记录");
    if (index>=0 && index<rows.size()) {
        const auto& r=rows[index];
        panel->image=picture(archive_->load(r).bytes);
        panel->caption+=QStringLiteral("  ·  #%1  ·  %2").arg(r.id).arg(stamp(r.pts*1000));
        if (r.bytes && panel->image.isNull()) panel->note=QStringLiteral("画面损坏或超出允许尺寸");
    }
    panel->update();
}

void Page::showTime(qint64 us,int pinned)
{
    if (!ready()) return;
    const auto& a=*archive_;
    cursor_=std::clamp<qint64>(us,0,a.summary.value("us").toInteger());
    const QSignalBlocker guard(slider_);
    slider_->setValue(int(cursor_/1000));
    int i = pinned>=0?pinned:atTime(a.packets,cursor_);
    const int rx=atTime(a.frames,cursor_);
    const bool linked=sync_->currentIndex()==3;
    const bool original=sync_->currentIndex()==2 || (linked && !a.original.isEmpty());
    const auto& refs=original?a.original:a.sender;
    int tx=atTime(refs,cursor_);
    int mapped=-1;
    const bool inferred = !a.header.value("native").toBool() && !a.header.value("audio").toBool();
    if (rx>=0) {
        const auto pts=a.frames[rx].pts;
        mapped=a.packetForFrame(pts);
        if (linked && pinned<0 && mapped>=0) {
            const auto p=std::lower_bound(a.packets.cbegin(),a.packets.cend(),mapped,
                [](const Row& r,int n){return r.id<n;});
            i=p!=a.packets.cend() && p->id==mapped ? int(p-a.packets.cbegin()) : -1;
        }
        if (sync_->currentIndex()!=0) {
            const auto it=std::lower_bound(refs.cbegin(),refs.cend(),pts,[](const Row& r,qint64 t){return r.pts<t;});
            tx=original?a.referenceAt(pts):it==refs.cend() || it->pts!=pts ? -1 : int(it-refs.cbegin());
        }
    } else if (sync_->currentIndex()!=0) tx=-1;
    const bool camera=a.header.value("source")=="camera" || a.header.value("source")=="fixture";
    frame(left_,refs,tx,original?(!a.liveImages.isEmpty()?QStringLiteral("直播源 · 原始 PTS"):
                               camera?QStringLiteral("摄像头 · 编码前"):QStringLiteral("原片 · 按目标帧率采样"))
                               :QStringLiteral("发送端 · 调制前码流"));
    if (original && a.original.isEmpty() && !a.source.isEmpty() && rx>=0 && a.header.value("source")!="live") {
        const auto pts=a.frames[rx].pts;
        const auto it=std::lower_bound(a.source.cbegin(),a.source.cend(),pts,[](const Row& r,qint64 t){return r.pts<t;});
        if (it!=a.source.cend() && it->pts==pts) {
            const auto raw=a.load(*it);
            left_->image=cameraPicture(raw);
            left_->caption=(raw.fields.value("nv12").toBool()?QStringLiteral("摄像头 NV12 亮度"):QStringLiteral("摄像头 BGRA"))
                +QStringLiteral("  ·  ")+stamp(pts*1000);
        }
    }
    frame(right_,a.frames,rx,inferred?QStringLiteral("接收端 · 估算进度"):QStringLiteral("接收端 · 实际提交"));
    if (a.header.value("source")=="file") {
        left_->caption=QStringLiteral("发送分组 · 前 48 字节");
        right_->caption=QStringLiteral("接收分组 · 前 48 字节");
    }
    const auto event=atTime(a.events,cursor_);
    events_->setCurrentIndex(event);
    const auto stats=atTime(a.stats,cursor_);
    const auto currentResource=atTime(a.resources,cursor_);
    if (currentResource!=resourceIndex_) {
        const bool next=currentResource==resourceIndex_+1 && resourceIndex_>=0;
        if (!next) resourceHistory_={};
        if (resourceHistory_.size()>=60) resourceHistory_.removeFirst();
        for (int j=next?currentResource:std::max(0,currentResource-59);j<=currentResource;++j)
            resourceHistory_.append(a.load(a.resources[j],false).fields.value("resources"));
        resources_->render(resourceHistory_);
        resourceIndex_=currentResource;
    }
    const auto metrics=stats>=0?a.load(a.stats[stats],false).fields:QJsonObject{};
    QString text=QStringLiteral("实验时间  %1 / %2").arg(stamp(cursor_),stamp(a.summary.value("us").toInteger()));
    if (rx>=0) {
        const auto& r=a.frames[rx];
        text+=QStringLiteral("    ·    未更新 %1 ms").arg((cursor_-r.us)/1000);
        if (mapped>=0) text+=QStringLiteral("    ·    %1画面所在块的末包 #%2").arg(inferred?QStringLiteral("估算"):QString{}).arg(mapped);
        if (!a.decodedAudio.isEmpty()) {
            if (cursor_-r.us<150000) pumpAudio(r.pts);
            else resetAudio();
#ifdef PSKLAB_QT_MULTIMEDIA
            if (audioPositionUs_>=0)
                text+=QStringLiteral("    ·    音频相对画面 %1 ms").arg(audioPositionUs_/1000-r.pts);
#endif
        }
    }
    if (!metrics.isEmpty()) text+=QStringLiteral("    ·    最近统计  解码 %1 帧  ·  GPU 分配峰值 %2 MiB")
        .arg(metrics.value("decoded").toInteger()).arg(metrics.value("gpu_mib").toDouble(),0,'f',1);
    clock_->setText(text);
    clock_->setToolTip(text);
    const bool samePacket=i==current_ && i>=0 && a.header.value("source")!="file";
    for (auto* control : {baseline_,apply_,batch_,save_})
        control->setEnabled((i>=0 && !compare_.isRunning()) || (control==batch_ && compare_.isRunning()));
    if (samePacket) return;
    if(current_>=0 && current_!=i) selectedFocus_=-1;
    current_=i;
    if (i<0) {
        vectors_->clear();
        symbols_->clearFeed("等待首包");
        detail_->setText(QStringLiteral("尚无分组判决"));
        status_->setText(QStringLiteral("正在等待首包"));
        eyeStats_->hide();
        eyeAxis_->hide();
        for (auto* plot : {tx_,rx_}) plot->setPlot({}, {}, {}, {}, {});
        iq_->clear();
        return;
    }
    packet_=a.load(a.packets[i]);
    const QSignalBlocker spin(number_);
    number_->setValue(a.packets[i].id);
    renderPacket(timer_.isActive());
}

void Page::setControls(const psk::LinkConfig& c)
{
    carrier_->restore(c.carrier);
    mode_->setCurrentIndex(int(c.mode));
    psk_->setCurrentIndex(int(c.modulation)==2?0:int(c.modulation)==4?1:2);
    psk_->setEnabled(c.mode!=psk::PhysicalLink::adaptiveOfdm);
    snr_->setValue(c.sampleSnrDb);
    snr_->setEnabled(c.noise);
    echo_->setValue(c.echoGain);
    delay_->setValue(c.echoSamples);
    fec_->setChecked(c.fec);
    backend_->setCurrentIndex(int(c.backend));
}

psk::LinkConfig Page::alternative() const
{
    auto c=trial_.link;
    c.carrier=carrier_->settings();
    c.mode=static_cast<psk::PhysicalLink>(mode_->currentIndex());
    c.modulation=static_cast<psk::Psk>(2<<psk_->currentIndex());
    c.sampleSnrDb=snr_->value();
    c.echoGain=echo_->value();
    c.echoSamples=delay_->value();
    c.fec=fec_->isChecked();
    c.backend=static_cast<psk::Backend>(backend_->currentIndex());
    return c;
}

void Page::renderPacket(bool keepScale)
{
    if (!ready() || current_<0) return;
    const auto& r=archive_->packets[current_];
    const auto m=packet_.fields;
    const auto link=m.value("link").toObject();
    const auto result=m.value("result").toObject();
    const auto accepted=result.value("ok").toBool();
    const auto n=m.value("n").toInt();
    if (archive_->header.value("source")=="file" && n>=0 && n<=packet_.bytes.size()) {
        left_->note=QString::fromLatin1(packet_.bytes.left(std::min(48,n)).toHex(' '));
        right_->note=accepted ? QString::fromLatin1(packet_.bytes.mid(n,48).toHex(' ')) : QStringLiteral("校验未通过，负载未交付");
        if (archive_->header.value("payload_format")=="m9-mux-1") {
            left_->caption=QStringLiteral("无线多业务 · 发送");
            right_->caption=QStringLiteral("无线多业务 · 接收");
            left_->note=mux::describePayload(QByteArrayView(packet_.bytes).first(n));
            if (accepted) right_->note=mux::describePayload(QByteArrayView(packet_.bytes).sliced(n));
        }
        left_->update();right_->update();
    }
    const auto decision=accepted ? QStringLiteral("通过") : QStringLiteral("拒收 · ")+causes.value(result.value("failure").toInt());
    auto line=QStringLiteral("分组 #%1    %2\n%3  ·  %4  ·  %5 MS/s\n回波 %6  ·  延迟 %7 点  ·  FEC %8\n"
        "发送 / 接收   %9 / %10 B\n首次样点  %11\n累计空口  %12 ms\n通信延迟  %13 ms\n缓冲  %14 KiB\n纠错前错位  %15 / %16\n非零综合征  %17")
        .arg(r.id).arg(decision,modes.value(link.value("mode").toInt()))
        .arg(link.value("awgn").toBool(true)?QStringLiteral("%1 dB").arg(link.value("snr").toDouble()):QStringLiteral("不加噪"))
        .arg(link.value("fs").toDouble()/1e6).arg(link.value("echo").toDouble()).arg(link.value("delay").toInt())
        .arg(link.value("fec").toBool()?QStringLiteral("开"):QStringLiteral("关"))
        .arg(n).arg(r.bytes-n).arg(m.value("sample").toInteger()).arg(m.value("air").toDouble()/1000,0,'f',3)
        .arg(m.value("delay_ms").toDouble(),0,'f',2).arg(m.value("queued").toDouble()/1024,0,'f',1)
        .arg(result.value("errors").toInteger()).arg(result.value("bits").toInteger()).arg(result.value("corrections").toInteger());
    if (link.contains("timing_t") || link.contains("frame_offset_t"))
        line+=QStringLiteral("\n定时偏移 %1 T  ·  整帧偏移 %2 T")
            .arg(link.value("timing_t").toDouble()).arg(link.value("frame_offset_t").toInt());
    if (m.contains("retry_of"))
        line += QStringLiteral("\n补发分组 #%1  ·  原始字节偏移 %2").arg(m.value("retry_of").toInteger()).arg(m.value("tx").toInteger());
    if (link.contains("radio") && link.value("radio").toObject().value("model")!="none") {
        const auto radio = link.value("radio").toObject();
        line += QStringLiteral("\n%1  ·  %2 km/h  ·  %3 Hz  ·  t=%4 ms")
            .arg(radio.value("model") == "rayleigh" ? QStringLiteral("瑞利") : QStringLiteral("莱斯"))
            .arg(radio.value("speed_kmh").toDouble()).arg(radio.value("max_doppler_hz").toDouble(),0,'f',2)
            .arg(1000*radio.value("start_s").toDouble(),0,'f',3);
    }
    const auto vector=m.value("vector").toObject();
    if(!vector.isEmpty()) line+=QStringLiteral("\n录制整包 %1 点 · RMS EVM %2% · 峰值 %3% · 峰值索引 %4")
        .arg(vector.value("count").toInteger()).arg(vector.value("rms_pct").toDouble(),0,'f',2)
        .arg(vector.value("peak_pct").toDouble(),0,'f',2).arg(vector.value("peak_index").toInteger());
    detail_->setText(line);
    detail_->setToolTip(QString::fromUtf8(QJsonDocument(m).toJson()));
    trial_=calculate(*archive_,r,override_,true,selectedFocus_,plotMode_->currentIndex()==9);
    if (!trial_.error.isEmpty()) {
        vectors_->clear();
        symbols_->clearFeed(trial_.error);
        status_->setText(trial_.error);
        eyeStats_->hide();
        eyeAxis_->hide();
        for (auto* plot : {tx_,rx_}) plot->setPlot({}, {}, {}, {}, {});
        iq_->clear();
        return;
    }
    if (!override_) setControls(trial_.link);
    const auto& test=trial_.result;
    const auto status=QStringLiteral("%1    ·    %2    ·    原判决 %3    →    复算 %4    ·    纠错前错位 %5 → %6    ·    %7")
        .arg(override_?QStringLiteral("改参对照 · 画面保留原记录"):QStringLiteral("按原始参数复算"))
        .arg(modes.value(int(trial_.link.mode)),decision,test.value("ok").toBool()?QStringLiteral("通过"):QStringLiteral("拒收"))
        .arg(result.value("errors").toInteger()).arg(test.value("errors").toInteger())
        .arg(trial_.matches?QStringLiteral("判决、统计与交付字节一致"):QStringLiteral("结果有差异"));
    status_->setText(status);
    status_->setToolTip(status);
    iq_->setText(!trial_.hasIq?QStringLiteral("该包未保存 I/Q  ·  仪器按分组重算"):
        trial_.equalIq?QStringLiteral("已核对录制 I/Q  ·  逐样点一致"):QStringLiteral("录制 I/Q 与复算不同  ·  图示复算"));
    refreshPlots(keepScale);
}

void Page::refreshPlots(bool keepScale)
{
    if (!ready() || current_<0 || !trial_.error.isEmpty()) return;
    using N=psk::SignalNode;
    const auto& snap=trial_.snapshot;
    const auto& link=trial_.link;
    const bool single=link.mode==psk::PhysicalLink::singleCarrier;
    const bool eyes=single && (plotMode_->currentIndex()==5 || plotMode_->currentIndex()==7);
    eyeStats_->setVisible(eyes);
    eyeAxis_->setVisible(eyes);
    const bool vector=plotMode_->currentIndex()==8;
    const bool chain=plotMode_->currentIndex()==9;
    vectors_->setVisible(vector);
    symbols_->setVisible(chain);
    tx_->setVisible(!vector && !chain);rx_->setVisible(!vector && !chain);
    if (chain) {
        symbols_->receive({trial_.symbols,0,quint64(packet_.fields.value("revision").toInteger()),true,{},
            packet_.fields.value("air0").toDouble()*1.e-6,override_?"改参复算":"原参复算"},
            symbols_->following() && !timer_.isActive());
        return;
    }
    if (vector) {
        auto frame=std::make_shared<psk::SignalSnapshot>(snap);
        frame->captureId=frame->sequence+1;
        const bool marked=!override_ && packet_.fields.value("vector").toObject().contains("focus");
        const auto focus=marked && frame->focusDecision>=frame->firstDecision ? int(frame->focusDecision-frame->firstDecision) : -1;
        vectors_->accept(std::move(frame),focus);
        return;
    }
    for(auto* p : {tx_,rx_}) p->setToolTip({});
    const auto draw=[&](Plot* p,int view,N node,const QString& title){
        drawRecordedSignal(*p,snap,view,node,title,keepScale);
    };
    switch (plotMode_->currentIndex()) {
    case 0:
        draw(tx_,1,N::channel,QStringLiteral("信道输出频谱"));
        draw(rx_,3,N::decision,QStringLiteral("接收星座与参考"));
        break;
    case 1: case 2:
        draw(tx_,plotMode_->currentIndex()-1,N::transmitted,QStringLiteral("发送复基带"));
        draw(rx_,plotMode_->currentIndex()-1,N::channel,QStringLiteral("信道输出"));
        break;
    case 3:
        if (!single) draw(tx_,3,N::fftBefore,QStringLiteral("均衡前"));
        else draw(tx_,3,N::timedBeforeCarrier,QStringLiteral("载波校正前 · 定时抽样"));
        draw(rx_,3,N::decision,QStringLiteral("最终判决输入"));
        break;
    case 4: {
        Trace response{QStringLiteral("幅频响应"),QColor("#40dbca"),{}};
        for (int k=-256;k<=256;++k) {
            const double f=k/512.;
            const auto h=1.+std::polar(link.echoGain,.4-2*psk::pi*f*link.echoSamples);
            response.points.emplace_back(f*link.sampleRate/1e6,20*std::log10(std::abs(h)));
        }
        tx_->setPlot(QStringLiteral("双径相对频响"),QStringLiteral("依照回波模型计算 · 主径归一化"),"MHz","dB",{response},{},false,keepScale);
        if (single) draw(rx_,7,N::decision,QStringLiteral("符号 EVM"));
        else draw(rx_,6,N::dataTones,QStringLiteral("载波调制分配"));
        break;
    }
    case 6:
        draw(tx_,10,N::decision,QStringLiteral("锁相环状态"));
        draw(rx_,8,N::decision,QStringLiteral("鉴相误差"));
        break;
    default: {
        if (!single) {
            draw(tx_,4,N::dataTones,QStringLiteral("OFDM 子载波信噪比"));
            draw(rx_,7,N::decision,QStringLiteral("判决 EVM"));
            break;
        }
        const bool compare = plotMode_->currentIndex()==7;
        psk::EyeWindow eye;
        eye.update(snap,psk::EyeStage::decision,eyeAxis_->currentIndex()==1,true,false);
        drawEye(compare ? *rx_ : *tx_,eye,keepScale);
        QString summary = eyeSummary(eye);
        if (compare) {
            eye.update(snap,psk::EyeStage::timed,eyeAxis_->currentIndex()==1,true,false);
            drawEye(*tx_,eye,keepScale);
            summary = QStringLiteral("校正前   %1\n判决端   %2").arg(eyeSummary(eye),summary);
        } else draw(rx_,7,N::decision,QStringLiteral("判决 EVM"));
        eyeStats_->setText(summary);
        break;
    }
    }
}

void Page::batch()
{
    if (compare_.isRunning()) { *stop_=true;return; }
    pause();
    *stop_=false;
    batch_->setText(QStringLiteral("停止复算"));
    status_->setText(QStringLiteral("逐包复算中，实测时间和原画面保持不变…"));
    for (auto* b : {apply_,baseline_,load_,recent_}) b->setEnabled(false);
    compare_.setFuture(QtConcurrent::run(compareAll,archive_,override_,stop_));
}

void Page::exportData()
{
    if (!ready() || current_<0) return;
    pause();
    const int type=exports_->currentIndex();
    const auto& a=*archive_;
    const auto& packet=a.packets[current_];
    const auto target=QFileDialog::getSaveFileName(this,QStringLiteral("导出到新的 D 盘文件"),
        directory()+"/"+exports_->currentText().replace('/','-')+(type==0?".json":type==7?".jsonl":".bin"),
        "Files (*)",nullptr,QFileDialog::DontUseNativeDialog);
    if (target.isEmpty()) return;
    QFile out(target);
    if (!QFileInfo(target).absoluteDir().canonicalPath().startsWith("D:/",Qt::CaseInsensitive)
        || !out.open(QIODevice::WriteOnly|QIODevice::NewOnly)) {
        status_->setText(QStringLiteral("请使用 D 盘上尚不存在的文件名。"));return;
    }
    bool ok=true;
    auto write=[&](const QByteArray& bytes){ if (ok && out.write(bytes)!=bytes.size()) ok=false; };
    auto description=[&](QJsonObject row){ write(QJsonDocument(row).toJson(QJsonDocument::Compact)+'\n'); };
    if (type==0) {
        QJsonObject report{{"header",a.header},{"summary",a.summary},{"original",packet_.fields},
            {"cursor_us",cursor_},{"trial_config",configJson(trial_.link)},{"trial",trial_.result},
            {"same",trial_.matches},{"iq_present",trial_.hasIq},{"iq_equal",trial_.equalIq},{"batch",batchResult_}};
        if (a.iq.contains(packet.id)) report.insert("iq",a.load(a.iq.value(packet.id),false).fields);
        if (plotMode_->currentIndex()==8 && vectors_->current())
            report.insert("vector",vectors_->report());
        write(QJsonDocument(report).toJson());
    } else if (type==1 || type==2) {
        for (const auto& r : a.packets) {
            const auto part=a.load(r);
            const int n=part.fields.value("n").toInt(-1);
            if (n<0 || n>part.bytes.size()) {ok=false;break;}
            // Keep retransmissions in the RF timeline, not in the source file.
            if (type==1 && part.fields.contains("retry_of")) continue;
            write(type==1?part.bytes.left(n):part.bytes.sliced(n));
        }
    } else if (type==3) {
        if (a.iq.contains(packet.id)) write(a.load(a.iq.value(packet.id)).bytes);
    } else if (type==4 || type==5) {
        for (const auto& r : a.audio) {
            const auto part=a.load(r);
            if (part.fields.value("input").toBool()==(type==5)) write(part.bytes);
        }
    } else if (type==6) {
        for (const auto& r : a.source) write(a.load(r).bytes);
    } else {
        description(a.header);
        for (const auto* rows : {&a.packets,&a.blocks,&a.frames,&a.audio,&a.events,&a.stats,&a.resources,&a.source}) {
            for (const auto& r : *rows) {
                auto meta=a.load(r,false).fields;
                meta.insert("length",r.bytes);
                description(meta);
            }
        }
        description(a.summary);
    }
    if (!ok || !out.flush() || out.size()==0) {
        out.remove();
        status_->setText(QStringLiteral("没有对应记录或导出写入失败。"));
    } else status_->setText(QStringLiteral("已导出 %1 字节  ·  %2").arg(out.size()).arg(target));
}

Page* pageOf(QWidget& window)
{
    return dynamic_cast<Page*>(window.findChild<QWidget*>("experimentPage"));
}

} // namespace

QWidget* recordingControls(QWidget* parent)
{
    auto* widget=new QWidget(parent);
    auto* h=new QHBoxLayout(widget);
    h->setContentsMargins(0,0,0,0);
    h->addWidget(new QLabel(QStringLiteral("M8 记录")));
    auto* mode=combo({QStringLiteral("轻量诊断"),QStringLiteral("标准复现"),QStringLiteral("完整实验"),QStringLiteral("长时同步")},"m8Recording");
    auto* nodes=combo({QStringLiteral("全部 I/Q"),QStringLiteral("发送 I/Q"),QStringLiteral("信道 I/Q"),
                       QStringLiteral("接收 I/Q"),QStringLiteral("不存 I/Q")},"m8Nodes");
    auto* limit=new QSpinBox;
    auto* trigger=combo({"首次拒收","EVM 超限","码元误判","失锁","任一异常"},"m8VectorTrigger");
    auto* threshold=new QDoubleSpinBox;
    threshold->setObjectName("m8EvmLimit");
    threshold->setRange(.01,10000);
    threshold->setValue(15);
    threshold->setSuffix(" %");
    trigger->setToolTip(QStringLiteral("下一次记录逐包检查。首次命中保留前后原始窗口，各类首发事件可从时间轴跳转。误判在纠错前按映射码元比较，含末尾填充。"));
    threshold->setToolTip(QStringLiteral("整包 RMS EVM 超限阈值，相对本包实际发送符号 RMS。"));
    limit->setObjectName("m8Limit");
    limit->setRange(16,8192);
    limit->setValue(1024);
    limit->setSuffix(" MiB");
    mode->setToolTip(QStringLiteral("对下一次传输或新片段生效。长时同步连续记录收发分组、画面预览和音频，摄像头全尺寸像素只保留短窗口。实验包可能包含隐私。"));
    nodes->setToolTip(QStringLiteral("标准和长时同步保留首次触发前后各 100 ms 的 I/Q，无触发时保留末尾 100 ms。完整模式持续记录至容量限制。"));
    limit->setToolTip(QStringLiteral("单个实验包容量上限。达到上限后不再写入，收发继续。"));
    nodes->hide();limit->hide();trigger->hide();threshold->hide();
    QObject::connect(trigger,&QComboBox::currentIndexChanged,widget,[=](int i){
        threshold->setVisible(mode->currentIndex()!=0 && (i==1 || i==4));
    });
    QObject::connect(mode,&QComboBox::currentIndexChanged,widget,[=](int i){
        nodes->setVisible(i!=0);limit->setVisible(i!=0);
        trigger->setVisible(i!=0);
        threshold->setVisible(i!=0 && (trigger->currentIndex()==1 || trigger->currentIndex()==4));
        if (!limit->property("edited").toBool()) limit->setValue(i==3?6144:1024);
    });
    QObject::connect(limit,&QSpinBox::editingFinished,widget,[limit]{limit->setProperty("edited",true);});
    h->addWidget(mode);h->addWidget(nodes);h->addWidget(limit);h->addWidget(trigger);h->addWidget(threshold);
    return widget;
}

Options options(QWidget* parent)
{
    auto* mode=parent->findChild<QComboBox*>("m8Recording");
    if (!mode) return {};
    constexpr unsigned masks[]{7,1,2,4,0};
    const auto index=parent->findChild<QComboBox*>("m8Nodes")->currentIndex();
    constexpr unsigned flags[]{8,1,2,4,15};
    const auto trigger=parent->findChild<QComboBox*>("m8VectorTrigger")->currentIndex();
    return {static_cast<Mode>(mode->currentIndex()),masks[std::clamp(index,0,4)],parent->findChild<QSpinBox*>("m8Limit")->value(),
            flags[std::clamp(trigger,0,4)],parent->findChild<QDoubleSpinBox*>("m8EvmLimit")->value()};
}

QWidget* workspace(QWidget* parent) { return new Page(parent); }
bool applyChannel(QWidget& window,const ChannelProfile& profile)
{
    auto* page=pageOf(window);
    return page && page->applyChannel(profile);
}
bool open(QWidget& window,const QString& path,const QString& expectedRun)
{
    auto* page=pageOf(window);
    if(auto* tabs=window.findChild<QTabWidget*>("m8Workspaces")) tabs->setCurrentIndex(0);
    return page && page->importFile(path,expectedRun);
}

// Hardware acceptance uses the normal journal button, seek bar and player. Mute
// only this sink: real device progress is needed, audible microphone feedback isn't.
int Page::verifySync(const QString& report,const QString& sourceFile)
{
#ifdef PSKLAB_QT_MULTIMEDIA
    const auto& a=*archive_;
    if (a.frames.size()<2 || a.decodedAudio.isEmpty() || expectedRun_.isEmpty()) return 21;
    verifyAudio_=true;
    const bool camera=a.header.value("source")=="camera" || a.header.value("source")=="fixture";
    const bool fileSource=a.header.value("source")=="video";
    // Local recordings keep a digest and timestamped references. Only read the
    // explicit local file passed by the caller, never a path from an archive.
    bool sourceMatched=false;
    if (fileSource) {
        QFile input(sourceFile);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        sourceMatched=!sourceFile.isEmpty() && QFileInfo(input).isFile()
            && input.size()==a.header.value("source_size").toInteger(-1)
            && input.open(QIODevice::ReadOnly) && hash.addData(&input)
            && hash.result().toHex()==a.summary.value("source_sha256").toString().toLatin1();
    }
    if (!a.resources.isEmpty()) detailTabs_->setCurrentIndex(1);
    int resourceChecks=0;
    bool pass=!a.summary.value("limited").toBool() && !a.summary.value("lost").toInt()
        && !a.summary.value("live_source_damaged").toBool()
        && !a.summary.value("realtime_failures").toArray().contains("live_duration")
        && !a.summary.value("reference_failed").toBool() && !a.summary.value("original_failed").toBool()
        && a.summary.value("mapping").toBool() && (fileSource?sourceMatched:!a.source.isEmpty()) && !a.iq.isEmpty();
    if (a.summary.contains("resource_windows"))
        pass &= a.summary.value("resource_windows").toInt()==a.resources.size();
    int checkedIq=0;
    for (const auto& p:a.packets) {
        if (!a.iq.contains(p.id)) continue;
        const auto test=calculate(a,p,{});
        if (test.matches && test.equalIq) ++checkedIq;
    }
    pass &= checkedIq==a.iq.size();
    QSet<qint64> sender,original;
    for (const auto& r:a.sender) if (r.bytes) sender.insert(r.pts);
    for (const auto& r:a.original) if (r.bytes) original.insert(r.pts);
    int paired=0,mapped=0,rawPairs=0;
    qint64 maxSourceDelta=0;
    for (const auto& r:a.frames) {
        const int raw=a.referenceAt(r.pts);
        if (raw>=0) {
            ++rawPairs;
            maxSourceDelta=std::max(maxSourceDelta,std::abs(a.original[raw].pts-r.pts));
        }
        if (r.bytes && sender.contains(r.pts) && (!(camera || fileSource) || original.contains(r.pts))) ++paired;
        if (a.packetForFrame(r.pts)>=0) ++mapped;
    }
    pass &= paired==a.frames.size() && mapped==paired && rawPairs==paired;
    sync_->setCurrentIndex(3);
    sound_->setChecked(true);
    QJsonArray segments;
    const auto first=a.frames.first().us,last=a.frames.last().us;
    if (last-first<2000000) return 22;
    for (double fraction:{0.0,0.5,1.0,0.2}) {
        const auto from=first+qint64((last-first-1800000)*fraction);
        slider_->setValue(int((from+999)/1000));
        const int before=starts_;
        run_->click();
        QElapsedTimer wall;
        wall.start();
        QVector<qint64> deltas;
        int mismatches=0;
        qint64 prior=-1,processed=0;
        while (wall.elapsed()<1500 && timer_.isActive()) {
            QApplication::processEvents(QEventLoop::AllEvents,15);
            QThread::msleep(3);
            if (prior==cursor_ || wall.elapsed()<175) continue;
            prior=cursor_;
            const int rx=atTime(a.frames,cursor_);
            if (rx<0 || current_<0 || !bothImages() || !trial_.matches ||
                a.packetForFrame(a.frames[rx].pts)!=a.packets[current_].id) ++mismatches;
            const auto current=atTime(a.resources,cursor_);
            if (current>=0) {
                ++resourceChecks;
                if (resourceHistory_.isEmpty() ||
                    resourceHistory_.last().toObject().value("us").toInteger(-1)!=a.resources[current].us) ++mismatches;
            }
            if (rx>=0 && sink_ && audioPositionUs_>=0 && sink_->state()==QtAudio::ActiveState) {
                deltas.append(std::abs(audioPositionUs_-a.frames[rx].pts*1000));
                processed=std::max(processed,sink_->processedUSecs());
            }
        }
        pause();
        std::sort(deltas.begin(),deltas.end());
        const auto p95=deltas.isEmpty()?-1:deltas[(deltas.size()-1)*95/100];
        const auto maximum=deltas.isEmpty()?-1:deltas.last();
        segments.append(QJsonObject{{"from_us",from},{"samples",int(deltas.size())},{"starts",starts_-before},
            {"processed_us",processed},{"p95_us",p95},{"max_us",maximum},{"mismatches",mismatches}});
        pass &= deltas.size()>=15 && processed>=1000000 && p95>=0 && p95<=80000 && maximum<=150000
            && !mismatches && starts_-before==1;
    }
    if (!a.resources.isEmpty()) pass &= resourceChecks>0;
    QJsonObject result{{"pass",pass},{"frames",int(a.frames.size())},{"paired",paired},{"mapped",mapped},
        {"resource_windows",int(a.resources.size())},{"resource_checks",resourceChecks},
        {"iq",int(a.iq.size())},{"iq_checked",checkedIq},{"segments",segments},{"run_id",expectedRun_},
        {"source_frames",int(a.original.size())},{"source_paired",rawPairs},{"max_source_delta_ms",maxSourceDelta},
        {"source_damaged",a.summary.value("live_source_damaged").toBool()},
        {"sink","qt-default-muted"},{"archive",QFileInfo(a.path).fileName()}};
    if (fileSource) result.insert("source_sha256_match",sourceMatched);
    QFile out(report);
    const auto bytes=QJsonDocument(result).toJson();
    if (!QFileInfo(out).absoluteDir().canonicalPath().startsWith("D:/",Qt::CaseInsensitive)
        || !out.open(QIODevice::WriteOnly|QIODevice::NewOnly) || out.write(bytes)!=bytes.size() || !out.flush()) return 23;
    return pass?0:24;
#else
    Q_UNUSED(report);
    Q_UNUSED(sourceFile);
    return 25;
#endif
}

int checkSync(QWidget& window,const QString& log,const QString& report,const QString& sourceFile)
{
    auto& main=static_cast<Window&>(window);
    const auto wait=[](auto ready,int ms) {
        QElapsedTimer t;
        t.start();
        while (!ready() && t.elapsed()<ms) {
            QApplication::processEvents(QEventLoop::AllEvents,20);
            QThread::msleep(5);
        }
        return ready();
    };
    if (!wait([&]{return main.hasRun();},10000) || !diagnostics::openReplay(window,log)) return 17;
    auto* button=window.findChild<QPushButton*>("m8OpenRecording");
    if (!button || button->isHidden()) return 18;
    button->click();
    auto* page=pageOf(main);
    if (!page || !wait([&]{return page->importComplete();},120000) || !page->ready()) return 19;
    return page->verifySync(report,sourceFile);
}

// Import through the normal workspace, select the recorded event, and compare
// the regenerated taps with the original float32 samples in the archive.
int checkVectors(QWidget& window,const QString& path,const QString& report)
{
    auto& main=static_cast<Window&>(window);
    const auto wait=[](auto done,int ms) {
        QElapsedTimer t;t.start();
        while(!done() && t.elapsed()<ms) {
            QApplication::processEvents(QEventLoop::AllEvents,20);
            QThread::msleep(5);
        }
        return done();
    };
    if(!wait([&]{return main.hasRun();},10000)) return 2;
    main.selectPage(4);
    auto* page=pageOf(main);
    if(!page || !open(main,path) || !wait([&]{return page->importComplete();},120000) || !page->ready()) return 3;
    auto* events=page->findChild<QComboBox*>("m8Events");
    auto* scope=static_cast<VectorScope*>(page->findChild<QWidget*>("m8Vectors"));
    const auto& archive=page->archive();
    QJsonArray verified;
    for(int i=0;i<archive.events.size();++i) {
        const auto fields=archive.load(archive.events[i],false).fields;
        if(!fields.contains("vector")) continue;
        const auto expected=fields.value("vector").toObject().value("focus").toInteger(-1);
        events->setCurrentIndex(i);
        events->activated(i);
        QApplication::processEvents();
        const auto& trial=page->trial();
        const auto packet=fields.value("id").toInt(-1);
        if(page->current()<0 || archive.packets.at(page->current()).id!=packet || !trial.matches
            || !scope->isVisible() || !scope->current()) return 4;
        if((verified.isEmpty() && !trial.hasIq) || (trial.hasIq && !trial.equalIq)) return 5;
        const auto result=scope->report();
        const auto linked=result.value("linked").toObject();
        const auto decision=linked.value("decision").toInt(-1);
        const auto& s=trial.snapshot;
        if(expected<0 || linked.value("absolute_decision").toInteger(-1)!=expected || decision<0
            || decision>=int(s.decisions.size()) || linked.value("iq").toArray().isEmpty()) return 6;
        const auto& d=s.decisions[decision];
        const auto point=result.value("points").toArray().at(decision).toObject();
        if(!d.word || point.value("rx").toString().toUInt(nullptr,2)!=*d.word
            || point.value("tx").toString().toUInt(nullptr,2)!=psk::constellationWord(d.sent,point.value("order").toInt())) return 7;
        if(s.carrier.settings.mode!=psk::SyncMode::ideal && linked.value("pll_symbol").toInteger(-1)!=qint64(d.symbol+1)) return 8;
        if(!s.fftSize && !linked.contains("eye_center")) return 9;
        verified.append(QJsonObject{{"packet",packet},{"trigger",fields.value("name")},{"focus",expected},
            {"first",qint64(s.firstDecision)},{"iq_match",trial.hasIq && trial.equalIq},
            {"samples",linked.value("iq").toArray().size()},{"symbol",qint64(d.symbol)},{"tone",d.tone},
            {"pll",linked.contains("pll_symbol")},{"eye",linked.contains("eye_center")}});
    }
    if(verified.isEmpty()) return 10;
    QFile out(report);
    const auto json=QJsonDocument(verified).toJson();
    if(!QFileInfo(report).absoluteDir().canonicalPath().startsWith("D:/",Qt::CaseInsensitive)
        || !out.open(QIODevice::NewOnly|QIODevice::WriteOnly) || out.write(json)!=json.size()) return 11;
    return 0;
}

int checkWorkspace(QWidget& window,const QString& path,const QString& screenshot)
{
    const auto wait=[](auto ready,int ms) {
        QElapsedTimer timer;timer.start();
        while (!ready() && timer.elapsed()<ms) {
            QApplication::processEvents(QEventLoop::AllEvents,20);
            QThread::msleep(5);
        }
        return ready();
    };
    auto& main=static_cast<Window&>(window);
    const bool eyesOnly=screenshot.isEmpty();
    if (!wait([&]{return main.hasRun();},10000) || (!eyesOnly && QFileInfo::exists(screenshot))) return 2;
    main.selectPage(4);
    auto* page=pageOf(main);
    if (!open(main,path) || !wait([&]{return page->importComplete();},eyesOnly ? 120000 : 15000) || !page->ready()) return 3;
    const auto& a=page->archive();
    if (page->current()<0 || !page->trial().matches) return 4;
    // Exercise the real replay controls. An eye-only check never writes an
    // image, payload or I/Q file, including for camera and live recordings.
    auto* plot=page->findChild<QComboBox*>("m8Plot");
    const int startPacket=page->current();
    plot->setCurrentIndex(9);
    if (!page->trial().symbols || !page->findChild<QWidget*>("m8_symbolDiagram")
        || page->trial().symbols->sequence!=page->trial().snapshot.sequence) return 31;
    auto* modeBox=page->findChild<QComboBox*>("m8_symbolMode");
    auto* sample=page->findChild<QSlider*>("m8_frameSample");
    if (!modeBox || !sample || modeBox->currentIndex()!=int(SymbolMode::cycle)
        || !wait([&]{return sample->value()>0;},1500)) return 32;
    modeBox->setCurrentIndex(int(SymbolMode::frozen));
    const auto frozen=sample->value();
    page->setPacket(int(a.packets.size())-1);
    if (sample->value()!=frozen) return 33;
    modeBox->setCurrentIndex(int(SymbolMode::track));
    page->setPacket(startPacket);
    if (!page->trial().symbols || sample->maximum()!=int(page->trial().symbols->samples)-1) return 34;
    modeBox->setCurrentIndex(int(SymbolMode::cycle));
    if (sample->value()!=0) return 35;
    plot->setCurrentIndex(7);
    for (int mode=0; mode<3; ++mode) {
        const int position = mode * int(a.packets.size()-1) / 2;
        page->setPacket(position);
        page->findChild<QComboBox*>("m8Mode")->setCurrentIndex(0);
        page->findChild<QComboBox*>("m8Psk")->setCurrentIndex(mode);
        page->findChild<QComboBox*>("carrierMode")->setCurrentIndex(mode);
        page->findChild<QDoubleSpinBox*>("carrierPhase")->setValue(90);
        page->findChild<QPushButton*>("m8Apply")->click();
        const auto& trial=page->trial();
        auto* stats=page->findChild<QLabel*>("m8EyeStats");
        if (trial.link.mode!=psk::PhysicalLink::singleCarrier || int(trial.link.carrier.mode)!=mode
            || trial.snapshot.decisions.empty() || stats->isHidden()) return 26;
        for (int axis : {0,1}) {
            page->findChild<QComboBox*>("m8EyeAxis")->setCurrentIndex(axis);
            psk::EyeWindow eye;
            eye.update(trial.snapshot,psk::EyeStage::decision,axis==1,true,false);
            if (!eye.measure().windows || !stats->text().contains(eyeSummary(eye))) return 27;
            for (const auto& line:eye.traces()) if (!line.samples.empty()
                && std::abs(line.samples[eye.pointsPerSymbol()]-line.center)>1e-9) return 28;
        }
        page->findChild<QPushButton*>("m8Original")->click();
    }
    page->setPacket(startPacket);
    if (!page->trial().matches) return 29;
    if (eyesOnly) return 0;
    auto* tabs=page->findChild<QTabWidget*>("m8DetailsTabs");
    if (!tabs || tabs->isTabVisible(1)==a.resources.isEmpty()) return 14;
    if (!a.resources.isEmpty()) {
        auto* position=page->findChild<QSlider*>("m8Seek");
        auto* detail=page->findChild<QLabel*>("m8ResourceStatus");
        if (!detail || !position || (a.summary.contains("resource_windows") && a.summary.value("resource_windows").toInt()!=a.resources.size()
            && !a.summary.value("limited").toBool() && !a.summary.value("lost").toInt())) return 15;
        const int old=page->current();
        tabs->setCurrentIndex(1);
        position->setValue(position->maximum());
        if (!detail->text().startsWith(QString::number(a.resources.last().us/1e6,'f',1)+" s")) return 16;
        position->setValue(0);
        if (a.resources.first().us>0 && !detail->text().contains(QStringLiteral("尚无"))) return 17;
        page->setPacket(old);
    }
    const int initial=page->current();
    if (a.header.value("source")!="file" && (!page->bothImages() || a.videoBlocks.isEmpty())) return 5;
    if (page->trial().hasIq && !page->trial().equalIq) return 6;
    const auto carrier=page->trial().link.carrier;
    if (carrier.mode==psk::SyncMode::closed) {
        plot->setCurrentIndex(6);
        const auto& baseline=page->trial().snapshot.carrier;
        if (baseline.points.empty() || !(baseline.settings==carrier)) return 14;
        page->findChild<QComboBox*>("carrierMode")->setCurrentIndex(1);
        if (page->trial().snapshot.carrier.state!=psk::LockState::open) return 15;
        page->findChild<QPushButton*>("m8Original")->click();
        if (!(page->trial().link.carrier==carrier) || !page->trial().matches
            || (page->trial().hasIq && !page->trial().equalIq)) return 16;
    }
    for (int i=7;i>=0;--i) {plot->setCurrentIndex(i);QApplication::processEvents();}
    const auto original=page->trial().link.sampleSnrDb;
    if (page->trial().link.noise) {
        page->findChild<QDoubleSpinBox*>("m8Snr")->setValue(original<0?37:-8);
        page->findChild<QPushButton*>("m8Apply")->click();
    } else {
        // An SNR edit alone has no physical effect with AWGN disabled.
        ChannelProfile noisy;
        noisy.packetSnr=original==-25 ? -20 : -25;
        if (!page->applyChannel(noisy)) return 7;
    }
    if (page->trial().link.sampleSnrDb==original || page->trial().matches) return 7;
    page->findChild<QPushButton*>("m8Original")->click();
    if (!page->trial().matches || page->trial().link.sampleSnrDb!=original) return 8;
    page->setPacket(0);
    if (a.packets.size()>1) {
        page->findChild<QPushButton*>("m8NextPacket")->click();
        if (page->current()!=1 || !page->trial().matches || (page->trial().hasIq && !page->trial().equalIq)) return 9;
    }
    auto* seek=page->findChild<QSlider*>("m8Seek");
    seek->setValue(0);
    page->findChild<QPushButton*>("m8Play")->click();
    if (!wait([&]{return seek->value()>0;},2000)) return 10;
    if (page->findChild<QPushButton*>("m8Play")->text()==QStringLiteral("暂停"))
        page->findChild<QPushButton*>("m8Play")->click();
    page->setPacket(initial);
    page->findChild<QPushButton*>("m8Batch")->click();
    if (!wait([&]{return page->findChild<QPushButton*>("m8Apply")->isEnabled();},60000)) return 11;
    if (!page->findChild<QLabel*>("m8Status")->text().contains(QStringLiteral("均一致 %1 包").arg(a.packets.size()))) return 12;
    QApplication::processEvents();
    QFile file(screenshot);
    return file.open(QIODevice::WriteOnly|QIODevice::NewOnly) && page->grab().save(&file,"PNG")?0:13;
}

} // namespace m8
