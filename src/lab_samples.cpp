#include "lab_samples.hpp"
#include "lab_theme.hpp"

#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <QtEndian>

#include <algorithm>
#include <cmath>

namespace samples {
namespace {
enum class Group { radio=1, files, video, analysis };
struct Example {
    Id id;
    Group group;
    QString name, detail, setup, observation;
    QString file, poster;
};
const Example examples[] = {
    {Id::course,Group::radio,"学号 3199 的九路波形","指导书  ·  8 kHz / 128 阶",
     "运行原题 BPSK 等长链路，关闭噪声，用符号 s 到 w 逐级查看发送、信道与接收波形。",
     "核对 16 位 BCD、每码元 40 点和 640 点调制波形。再打开噪声，观察频谱变化。",{},{}},
    {Id::twoFrames,Group::radio,"连续两帧与频偏跟踪","连续 BPSK  ·  2 Hz / 23°",
     "连续发送 3199 和 0039，前置 317 个空闲点。8 kHz 采样，发射频偏 +2 Hz，初相 23°，接收端闭环跟踪。",
     "在事件表里找两次捕获和两次正确交付。试着切换到开环后再逐块验证。",{},{}},
    {Id::damaged,Group::radio,"坏帧之后重新捕获","独立电压 WAV  ·  8 kHz",
     "读取仿真生成的接收电压波形。首帧编码后翻转正文 14 位，下一帧保持完好。接收端只使用单声道 PCM16 电压。",
     "依次查找正文 CRC 失败、重新捕获和交付 0039。可改接收参数后重解样例。校验失败不等于载波失锁。","reacquire.wav",{}},
    {Id::nyquist,Group::radio,"采样落在载波零点","退化实验  ·  2 kHz / 90°",
     "载波 1 kHz，采样率 2 kHz，发射初相 90°，无频偏和噪声，关闭量化。此时每次采样恰逢余弦的零点。",
     "预期没有有效交付，BER 不可用。把采样率改为 8 kHz，保持其余参数不变再逐块验证。",{},{}},
    {Id::sweep,Group::radio,"四种采样率对照","误码率  ·  28 个扫描点",
     "用 BPSK 对照 8 000、6 400、4 000 和 2 000 Hz。每个采样率扫 7 档 Eb/N₀，每点 8 192 位，种子 3199。",
     "对照曲线和表格。零误码点显示 95% 单侧上界。单独分析载波处于奈奎斯特频率的 2 kHz 档。",{},{}},
    {Id::text,Group::files,"中文遥测记录","UTF-8 文本  ·  2 050 B",
     "传输一份模拟传感器记录。每包最多 1 024 字节，最后一包只剩两个字节。推荐使用单载波 BPSK。",
     "核对 3 帧通过、恢复 2 050 字节和中文预览。末尾应有 OK。可降低采样 SNR 后重试。","telemetry.txt",{}},
    {Id::image,Group::files,"色阶与细线测试卡","无损 PNG  ·  1280 × 720",
     "通过固定 PSK-OFDM 传输色块、灰阶与宽度为 1、2、4、8 像素的竖线。接收端校验原文件是否完整。",
     "先看预览，再按原尺寸打开接收文件核对细线。缩略图会重采样，不能只凭预览判断失真。","resolution.png","resolution.png"},
    {Id::pdf,Group::files,"码元与群延迟验算卡","PDF 文档  ·  2 页",
     "通过固定 PSK-OFDM 传输中文 PDF。第 1 页是 200 Bd 码元，第 2 页推算三段 128 阶滤波器的群延迟。",
     "接收后翻到第 2 页，检查中文和公式，核对 24 ms 总延迟与 211.5 点的名义中心。","receiver.pdf","receiver.png"},
    {Id::speech,Group::files,"听辨正负电平映射","普通话 WAV  ·  16 kHz 单声道",
     "传输约 6.4 秒的中文合成讲解，节选自 C++ 教学视频。单载波 BPSK，无音频转码。",
     "接收完成后播放并拖动进度条。听辨每码元四十点，以及比特与正负电平的对应关系。","speech.wav",{}},
    {Id::movie,Group::files,"视频文件完整恢复","原文件 MP4  ·  720p60 / 6 秒",
     "按原文件走自适应 PSK/QAM-OFDM，完整传输 360 帧的音画测试片。无需调用硬件编码器。",
     "等文件校验通过后播放。拖到末尾核对帧号 359，再与连续收发的实时画面对照。","pulse.mp4","poster.jpg"},
    {Id::live,Group::video,"边传边播与音画同步","连续音视频  ·  720p60 / 6 秒",
     "本地视频模拟实时输入。HEVC / NVENC，自动码率上限 1 800 kbit/s，开启音轨。需要可用的 FFmpeg、NVENC 和声音输出。",
     "每秒开始时圆点亮起并发出 880 Hz 短音，观察运动轨迹、帧号和接收统计。无硬件编码器时选「视频文件完整恢复」。","pulse.mp4","poster.jpg"},
    {Id::archive,Group::analysis,"从接收分组复现一次实验","M8 复现  ·  现场生成实验包",
     "发送 2 050 字节遥测文本，本次单独开启标准复现。接收完成后自动打开本次实验包，保留原来的全局记录选项。",
     "查看三包数据和采样记录，选中末包复算。实验包保存在本机实验目录，需至少 1 GiB 可用空间。","telemetry.txt",{}},
    {Id::services,Group::analysis,"四路业务争用同一条空口","无线多业务  ·  5 秒",
     "使用内置遥测、扫频音、运动测试图和文件流。0.5 MS/s，后台负载 6 000 kbit/s，优先调度遥测和音频。",
     "在统计表里比较到达时延、队列丢弃与信道拒收。切换到逐包轮转再次运行，注意哪些业务先受影响。",{},{}}
};
const Example& lookup(Id id)
{
    for (const auto& sample:examples) if (sample.id==id) return sample;
    Q_UNREACHABLE();
}
QString resource(const QString& file) { return ":/samples/"+file; }

class Row final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem&,const QModelIndex&) const override { return {264,61}; }
    void paint(QPainter* painter,const QStyleOptionViewItem& opt,const QModelIndex& index) const override
    {
        const auto& c=labtheme::colors();
        const auto& item=lookup(static_cast<Id>(index.data(Qt::UserRole).toInt()));
        auto& p=*painter;
        p.save();
        const QRect r=opt.rect.adjusted(5,3,-5,-2);
        const bool on=opt.state&QStyle::State_Selected;
        p.setRenderHint(QPainter::Antialiasing);
        if (on || opt.state&QStyle::State_MouseOver) {
            p.setPen(Qt::NoPen);
            p.setBrush(on?c.selected:c.raised);
            p.drawRoundedRect(r,7,7);
            if (on) { p.setBrush(c.accent);p.drawRoundedRect(r.left()+1,r.top()+10,4,36,2,2); }
        }
        QFont f=opt.font;
        f.setPixelSize(14);f.setBold(true);p.setFont(f);
        p.setPen(on?c.selectedText:c.text);
        p.drawText(r.left()+15,r.top()+23,item.name);
        f.setBold(false);f.setPixelSize(12);p.setFont(f);
        p.setPen(c.muted);p.drawText(r.left()+15,r.top()+43,item.detail);
        p.restore();
    }
};

// Waveforms come from the embedded PCM files. Other diagrams are parameter summaries.
class Preview final : public QWidget {
    const Example* item=nullptr;
    QPixmap image;
    QVector<double> samples;
    QString text;
public:
    Preview() {setMinimumHeight(155);setMaximumHeight(250);}
    void display(const Example& e)
    {
        item=&e;image={};samples.clear();text.clear();
        if (!e.poster.isEmpty()) image.load(resource(e.poster));
        else if (!e.file.isEmpty()) {
            QFile f(resource(e.file));
            if (f.open(QIODevice::ReadOnly)) {
                const auto bytes=f.readAll();
                if (e.file.endsWith(".wav")) {
                    const auto pos=bytes.indexOf("data",36);
                    if (pos>=0) for(qsizetype i=pos+8;i+1<bytes.size();i+=2)
                        samples.append(qFromLittleEndian<qint16>(bytes.constData()+i)/32768.);
                } else text=QString::fromUtf8(bytes.left(500)).section('\n',0,6);
            }
        }
        update();
    }
    void paintEvent(QPaintEvent*) override
    {
        if (!item) return;
        const auto& c=labtheme::colors();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);p.setBrush(c.field);p.drawRoundedRect(rect(),9,9);
        p.setPen(c.text);
        if (!image.isNull()) {
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            QRect target(QPoint(),image.size().scaled(size(),Qt::KeepAspectRatio));
            target.moveCenter(rect().center());p.drawPixmap(target,image);return;
        }
        if (!text.isEmpty()) {
            p.drawText(rect().adjusted(17,12,-15,-10),Qt::AlignVCenter|Qt::TextWordWrap,text);return;
        }
        const auto area=rect().adjusted(20,38,-20,-25);
        const int mid=area.center().y();
        p.setPen(c.grid);
        for(int k=0;k<=8;++k) {
            const int x=area.left()+k*area.width()/8;
            p.drawLine(x,area.top(),x,area.bottom());
        }
        p.drawLine(area.left(),mid,area.right(),mid);
        if (!samples.isEmpty()) {
            p.setPen(c.muted);p.drawText(20,24,item->file+"   /   PCM16");
            p.setPen(c.tx);
            double peak=.0001;
            for(double v:samples) peak=std::max(peak,std::abs(v));
            const auto scale=area.height()*.46/peak;
            for(int i=0;i<area.width();++i) {
                const auto first=samples.cbegin()+i*samples.size()/area.width();
                const auto last=samples.cbegin()+(i+1)*samples.size()/area.width();
                if (first==last) continue;
                const auto range=std::minmax_element(first,last);
                const auto x=area.left()+i;
                p.drawLine(x,mid-qRound(*range.first*scale),x,mid-qRound(*range.second*scale));
            }
            return;
        }
        QFont f=font();f.setBold(true);f.setPixelSize(20);p.setFont(f);
        QStringList lines;
        switch (item->id) {
        case Id::course:lines={"3          1          9          9","0011    0001    1001    1001"};break;
        case Id::twoFrames:lines={"前导   →   3199   →   前导   →   0039","40 点 / 码元    ·    274 码元 / 帧"};break;
        case Id::nyquist:lines={"cos(πn + π/2) = 0","I / Q 退化    ·    无有效观测"};break;
        case Id::sweep:lines={"8 000   /   6 400   /   4 000   /   2 000 Hz","4 种采样率    ×    7 档 Eb/N₀"};break;
        case Id::services:lines={"遥测    +    音频    +    视频    +    文件","共享空口    ·    0.5 MS/s"};break;
        default: return;
        }
        p.setPen(c.tx);p.drawText(area.translated(0,-23),Qt::AlignCenter,lines.first());
        f.setPixelSize(16);p.setFont(f);
        p.setPen(c.text);p.drawText(area.translated(0,23),Qt::AlignCenter,lines.last());
    }
};
} // namespace

bool choose(QWidget* parent,Selection& selection)
{
    QDialog dialog(parent);
    dialog.setObjectName("sampleDialog");
    dialog.setWindowTitle("测试样例");
    dialog.resize(885,618);
    auto* layout=new QVBoxLayout(&dialog);
    layout->setContentsMargins(20,18,20,16);layout->setSpacing(14);
    auto* header=new QHBoxLayout;
    auto* title=new QLabel("测试样例");
    title->setObjectName("title");header->addWidget(title);
    header->addStretch();
    auto* tip=new QLabel("本地运行  ·  不联网，不启动摄像头或麦克风");
    tip->setObjectName("muted");header->addWidget(tip);
    layout->addLayout(header);
    auto* row=new QHBoxLayout;row->setSpacing(18);layout->addLayout(row,1);
    auto* left=new QVBoxLayout;
    row->addLayout(left);
    auto* filter=new QComboBox;
    filter->setObjectName("sampleGroup");
    filter->addItems({"全部样例","通带与误码","文件传输","连续音视频","复现与多业务"});
    left->addWidget(filter);
    auto* list=new QListWidget;
    list->setObjectName("sampleList");
    list->setFixedWidth(288);
    list->setItemDelegate(new Row(list));
    list->setMouseTracking(true);
    list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    left->addWidget(list,1);
    auto* card=new QFrame;card->setObjectName("panel");
    row->addWidget(card,1);
    auto* details=new QVBoxLayout(card);
    details->setContentsMargins(18,17,18,16);details->setSpacing(9);
    const auto label=[&](const char* role) {
        auto* l=new QLabel;
        l->setObjectName(role);l->setWordWrap(true);
        l->setTextFormat(Qt::PlainText);
        details->addWidget(l);return l;
    };
    auto* headline=label("section");
    auto* format=label("muted");
    auto* preview=new Preview;details->addWidget(preview,1);
    auto* description=label("sampleDescription");
    auto* goal=label("sampleGoal");labtheme::tint(goal,labtheme::Tone::Success);
    auto* buttons=new QHBoxLayout;
    layout->addLayout(buttons);
    auto* note=new QLabel;note->setObjectName("muted");
    buttons->addWidget(note,1);
    auto* cancel=new QPushButton("取消");
    auto* load=new QPushButton("仅载入素材");load->setObjectName("sampleLoad");
    auto* start=new QPushButton("运行样例");start->setObjectName("sampleRun");
    start->setProperty("primary",true);start->setDefault(true);
    for(auto* b:{cancel,load,start}) {
        b->setCursor(Qt::PointingHandCursor);buttons->addWidget(b);
        b->setAutoDefault(false);
    }
    QObject::connect(list,&QListWidget::currentItemChanged,&dialog,[&](QListWidgetItem* entry){
        if (!entry) return;
        selection.id=static_cast<Id>(entry->data(Qt::UserRole).toInt());
        const auto& e=lookup(selection.id);
        headline->setText(e.name);
        format->setText(filter->itemText(int(e.group))+"    /    "+e.detail);
        preview->display(e);
        description->setText(e.setup);
        goal->setText("观察要点    "+e.observation);
        const bool media=e.group==Group::files || e.group==Group::video;
        load->setVisible(media);
        const bool independent=e.id==Id::twoFrames || e.id==Id::damaged || e.id==Id::nyquist;
        note->setText(media ? "运行将更新共享信道并新建接收文件。仅载入时保留当前链路。"
            :independent ? "使用独立的连续 BPSK 收发机，可在工程页调整参数。"
                         : "运行将应用推荐参数，包括各业务共用的信道设置。");
        start->setText(e.id==Id::damaged?"解调样例":e.id==Id::archive?"生成并复现":"运行样例");
    });
    QObject::connect(filter,&QComboBox::currentIndexChanged,&dialog,[&](int group){
        const auto previous=selection.id;
        list->clear();
        int current=0;
        for (const auto& e:examples) {
            if (group && int(e.group)!=group) continue;
            if (e.id==previous) current=list->count();
            auto* entry=new QListWidgetItem(e.name,list);
            entry->setData(Qt::UserRole,int(e.id));
            entry->setToolTip(e.detail);
        }
        list->setCurrentRow(current);
    });
    QObject::connect(cancel,&QPushButton::clicked,&dialog,&QDialog::reject);
    QObject::connect(start,&QPushButton::clicked,&dialog,[&]{selection.run=true;dialog.accept();});
    QObject::connect(load,&QPushButton::clicked,&dialog,[&]{selection.run=false;dialog.accept();});
    QObject::connect(list,&QListWidget::itemDoubleClicked,start,&QPushButton::click);
    filter->setCurrentIndex(-1);
    filter->setCurrentIndex(0);
    list->setFocus();
    return dialog.exec()==QDialog::Accepted;
}

QString materialize(Id id,const QString& root,QString& error)
{
    const auto name=lookup(id).file;
    if (name.isEmpty()) return {};
    QFile resourceFile(resource(name));
    if (!resourceFile.open(QIODevice::ReadOnly)) {error="缺少内置素材 "+name;return {};}
    const auto data=resourceFile.readAll();
    QDir folder(QDir(root).filePath("samples"));
    if (!folder.mkpath(".")) {error="无法创建样例目录 "+folder.path();return {};}
    const QFileInfo info(name);
    for (int n=0;n<1000;++n) {
        const auto candidate=n==0?name:info.baseName()+"-"+QString::number(n)+"."+info.suffix();
        QFile file(folder.filePath(candidate));
        if (file.exists()) {
            if (file.size()==data.size() && file.open(QIODevice::ReadOnly) && file.readAll()==data)
                return file.fileName();
            continue;
        }
        if (!file.open(QIODevice::NewOnly|QIODevice::WriteOnly)) {error=file.errorString();return {};}
        if (file.write(data)==data.size() && file.flush()) return file.fileName();
        error=file.errorString();file.remove();return {};
    }
    error="样例目录同名文件过多，请检查 "+folder.path();return {};
}

QString destination(const QString& input,const QString& root,bool stream)
{
    const QFileInfo file(input);
    const auto stem=QString("样例-%1-%2").arg(file.baseName(),QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss-zzz"));
    const auto suffix=stream?"mkv":file.suffix();
    for (int n=0;;++n) {
        const auto name=stem+(n?"-"+QString::number(n):QString())+"."+suffix;
        const auto path=QDir(root).filePath(name);
        if (!QFileInfo::exists(path)) return path;
    }
}
} // namespace samples
