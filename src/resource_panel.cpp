#include "lab_theme.hpp"
#include "resource_trace.hpp"
#include "system_probe.hpp"

#include <QCheckBox>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace {
QString number(const QJsonObject& row, const char* key, const QString& suffix={}, int digits=1, double scale=1)
{
    const auto value=row.value(QLatin1String(key));
    return value.isDouble()?QString::number(value.toDouble()*scale,'f',digits)+suffix:QStringLiteral("—");
}

QString percent(const QJsonObject& row,const char* key) { return number(row,key," %",0); }

QString gatewayState(const QJsonObject& row)
{
    const auto state=row.value("gateway_state").toString();
    if (state=="ok") return number(row,"gateway_ms"," ms",0);
    if (state=="slow") return number(row,"gateway_ms",QStringLiteral(" ms 慢"),0);
    if (state=="warming") return QStringLiteral("建立基线");
    if (state=="off") return QStringLiteral("未开启");
    if (state=="timeout") return QStringLiteral("应答超时");
    if (state=="error") return QStringLiteral("探测失败");
    if (state=="unavailable") return QStringLiteral("无私网网关");
    return QStringLiteral("—");
}
} // namespace

// The two traces share a fixed 0–100% scale. Amber ticks mark observed incidents.
class LoadGraph final : public QWidget {
public:
    QJsonArray samples;
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.fillRect(rect(),labtheme::colors().surface);
        const QRectF plot=QRectF(rect()).adjusted(10,26,-10,-7);
        if (plot.width()<=0 || plot.height()<=0) return;
        p.setPen(labtheme::colors().grid);
        for (int i=0;i<=2;i++) {
            const auto y=plot.top()+i*plot.height()/2;
            p.drawLine(QPointF(plot.left(),y),QPointF(plot.right(),y));
        }
        p.setRenderHint(QPainter::Antialiasing);
        const auto& palette=labtheme::colors();
        const auto &cpu=palette.tx, &gpu=palette.rx, &incident=palette.warning;
        p.setPen(cpu); p.drawText(10,17,"CPU");
        p.setPen(gpu); p.drawText(55,17,"GPU");
        p.setPen(incident); p.drawText(100,17,QStringLiteral("异常"));
        p.setPen(palette.muted);
        p.drawText(rect().adjusted(0,2,-10,0),Qt::AlignRight|Qt::AlignTop,QStringLiteral("0–100%"));
        if (samples.isEmpty()) return;
        const double end=samples.last().toObject().value("us").toDouble();
        const double start=std::max(0.0,end-60e6);
        const double span=std::max(1e6,end-start);
        QPointF previous[2];
        bool hasPrevious[2]{};
        for (const auto& entry : samples) {
            const auto r=entry.toObject();
            const double us=r.value("us").toDouble();
            if (us<start) continue;
            const double x=plot.left()+plot.width()*(us-start)/span;
            if (r.contains("incident")) {
                p.setPen(QPen(incident,2));
                p.drawLine(QPointF(x,plot.top()),QPointF(x,plot.bottom()));
            }
            for (int i=0;i<2;i++) {
                const auto value=r.value(i?"gpu_active_percent":"cpu_pct");
                if (!value.isDouble()) { hasPrevious[i]=false; continue; }
                QPointF pt(x,plot.bottom()-plot.height()*std::clamp(value.toDouble(),0.,100.)/100);
                p.setPen(QPen(i?gpu:cpu,1.8));
                if (hasPrevious[i]) p.drawLine(previous[i],pt);
                else p.drawPoint(pt);
                previous[i]=pt;
                hasPrevious[i]=true;
            }
        }
    }
};

namespace resources {
Panel::Panel(bool live)
{
    setObjectName(live?"liveResources":"m8Resources");
    auto* column=new QVBoxLayout(this);
    column->setContentsMargins(4,4,4,4);
    column->setSpacing(4);
    if (live) {
        auto* top=new QHBoxLayout;
        probe_=new QCheckBox(QStringLiteral("探测网关"));
        probe_->setObjectName("probeGateway");
        probe_->setToolTip(QStringLiteral("收发期间约每秒向默认 IPv4 私网网关发送一次 ICMP 请求。达到 %1 ms 标记慢应答，超时设置为 %2 ms。网关可能限速或拒绝应答。")
            .arg(SystemProbe::slowGatewayMs).arg(SystemProbe::gatewayTimeoutMs));
        protect_=new QCheckBox(QStringLiteral("繁忙时降低仪表刷新率"));
        protect_->setObjectName("lightMetrics");
        protect_->setChecked(true);
        protect_->setToolTip(QStringLiteral("负载过高或播放异常时，链路测量表从每秒 5 次降为 1 次，连续 3 个正常采样窗后恢复。保持视频质量和播放节奏。"));
        top->addWidget(probe_);
        top->addWidget(protect_);
        top->addStretch();
        column->addLayout(top);
    }
    line_=new QLabel;
    line_->setObjectName(live?"liveResourceStatus":"m8ResourceStatus");
    line_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    line_->setTextFormat(Qt::PlainText);
    column->addWidget(line_);
    graph_=new LoadGraph;
    graph_->setFixedHeight(live?86:62);
    graph_->setToolTip(QStringLiteral("最近 60 秒内的系统 CPU、NVIDIA GPU 活跃比例。橙线标出提交长间隔、音频欠载、预览丢帧、采集覆盖或网关异常。"));
    column->addWidget(graph_);
    table_=new QTableWidget;
    table_->setObjectName(live?"liveResourceTable":"m8ResourceTable");
    table_->setColumnCount(2);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setDefaultSectionSize(25);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table_->horizontalHeader()->hide();
    table_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
    column->addWidget(table_,1);
    render({});
}

bool Panel::pingEnabled() const { return probe_ && probe_->isChecked(); }
bool Panel::reduceRefresh() const { return protect_ && protect_->isChecked(); }

void Panel::render(const QJsonArray& recent)
{
    graph_->samples=recent;
    graph_->update();
    const auto r=recent.isEmpty()?QJsonObject{}:recent.last().toObject();
    const auto issue=r.value("incident").toString().left(100);
    const auto banner=recent.isEmpty() ? (probe_?QStringLiteral("开始收发后自动采样  ·  每秒一次"):QStringLiteral("此时尚无资源采样"))
        : QStringLiteral("%1 s  ·  %2").arg(number(r,"us",{},1,1e-6),
              issue.isEmpty()?QStringLiteral("累计长间隔 %1 次").arg(number(r,"total_stalls",{},0)):issue);
    line_->setText(banner);
    line_->setToolTip(banner);
    labtheme::tint(line_,issue.isEmpty()?labtheme::Tone::Muted:labtheme::Tone::Warning);
    int row=0;
    const auto put=[&](const QString& label,const QString& text,const QString& tip=QString()) {
        if (table_->rowCount()<=row) {
            table_->insertRow(row);
            for (int i=0;i<2;i++) table_->setItem(row,i,new QTableWidgetItem);
        }
        table_->item(row,0)->setText(label);
        table_->item(row,1)->setText(text);
        for (int i=0;i<2;i++) table_->item(row,i)->setToolTip(label+"   "+text+(tip.isEmpty()?QString{}:u'\n'+tip));
        row++;
    };
    const auto pair=[&](const char* a,const char* b,const QString& suffix){
        return number(r,a)+" / "+number(r,b)+suffix;
    };
    put(QStringLiteral("提交间隔峰值"),number(r,"frame_gap_ms"," ms"),QStringLiteral("当前采样窗。相邻提交超过阈值会留下标记，显示器物理刷新另行测量。"));
    put(QStringLiteral("提交帧率 / 预览队列"),number(r,"submission_fps"," fps")+" / "+number(r,"video_queue",QStringLiteral(" 帧"),0));
    put(QStringLiteral("UI 轮询间隔峰值"),number(r,"ui_poll_gap_ms"," ms"),QStringLiteral("两次播放轮询之间的时间，包含定时器等待。"));
    put(QStringLiteral("UI 迟到 / 采样等待"),pair("ui_timer_late_ms","worker_wait_ms"," ms"),
        QStringLiteral("100 ms 界面定时器的延迟峰值，以及本次采样任务从入队到获得线程的等待时间。"));
    put(QStringLiteral("音频欠载 / PCM 排队"),number(r,"underruns",QStringLiteral(" 次"),0)+" / "+number(r,"pcm_queue_ms"," ms",0));
    put(QStringLiteral("系统 / 本程序 CPU"),percent(r,"cpu_pct")+" / "+number(r,"app_cpu_pct"," %"),QStringLiteral("按全部逻辑处理器归一化。本程序一项只计 PSK Lab 主进程。"));
    put(QStringLiteral("含编解码进程 CPU"),number(r,"pipeline_cpu_pct"," %"));
    put(QStringLiteral("GPU 总活跃 / 显存"),percent(r,"gpu_active_percent")+" / "+number(r,"device_vram_bytes"," MiB",0,1/1048576.0),QStringLiteral("NVML 的第 0 块 NVIDIA 设备，包含桌面及其他进程。"));
    put(QStringLiteral("NVENC / NVDEC"),percent(r,"nvenc_percent")+" / "+percent(r,"nvdec_percent"));
    put(QStringLiteral("计算引擎 / 3D"),percent(r,"engine_compute_pct")+" / "+percent(r,"engine_3d_pct"),
        QStringLiteral("Windows 各 GPU 同类引擎最大值。计算含 Compute 或 CUDA，驱动可能合并统计，缺失显示横线。"));
    const auto type=r.value("network_type").toString();
    put((type=="wifi"?QStringLiteral("Wi-Fi"):type=="ethernet"?QStringLiteral("以太网"):QStringLiteral("默认网卡"))+QStringLiteral(" 收 / 发"),
        pair("rx_mbps","tx_mbps"," Mb/s"),QStringLiteral("整个默认 IPv4 接口的实际吞吐，包括其他应用。"));
    put(QStringLiteral("网关往返 / 超时率"),gatewayState(r)+" / "+percent(r,"gateway_timeout_pct"),
        QStringLiteral("最近 %1 次有效探测，超时 %2 次。网关可能不应答，无法据此判断互联网丢包率。")
        .arg(number(r,"gateway_probes",{},0),number(r,"gateway_timeouts",{},0)));
    put(QStringLiteral("内存使用 / 可用"),percent(r,"ram_pct")+" / "+number(r,"ram_free_gib"," GiB"));
    put(QStringLiteral("收发进程工作集"),number(r,"host_working_set_bytes"," MiB",0,1/1048576.0));
    put(QStringLiteral("D 盘读 / 写"),pair("d_read_mib_s","d_write_mib_s"," MiB/s"));
    put(QStringLiteral("D 盘可用"),number(r,"d_free_gib"," GiB",2));
    put(QStringLiteral("采集格式"),r.contains("input_width")?QStringLiteral("%1×%2  %3").arg(r.value("input_width").toInt()).arg(r.value("input_height").toInt()).arg(r.value("capture_format").toString().left(20)):QStringLiteral("—"));
    put(QStringLiteral("采集帧率 / 回调峰值"),number(r,"capture_fps"," fps")+" / "+number(r,"callback_gap_ms"," ms"));
    put(QStringLiteral("采集像素量估算"),number(r,"pixel_mb_s"," MB/s"),QStringLiteral("仅估算已知未压缩像素格式的负载。USB 总线实际带宽需要另测。"));
    put(QStringLiteral("压缩队列"),number(r,"compressed_bytes"," KiB",1,1/1024.0));
    put(QStringLiteral("起播缓存 音 / 画"),pair("startup_pcm_ms","startup_video_ms"," ms"));
    put(QStringLiteral("采集覆盖 / 预览丢帧"),number(r,"capture_overwrites",{},0)+" / "+number(r,"preview_drops",{},0));
    put(QStringLiteral("长间隔阈值"),number(r,"gap_threshold_ms"," ms"),QStringLiteral("取 50 ms 与 2.5 倍目标帧周期中的较大值。"));
    put(QStringLiteral("系统采样距当前"),number(r,"host_age_ms"," ms",0));
    const auto cores=r.value("logical_cpu_pct").toArray();
    for (int i=0;i<std::min(256,int(cores.size()));i+=2) {
        const auto val=[&](int j){return j<cores.size() && cores[j].isDouble()?QString::number(cores[j].toDouble(),'f',0)+" %":QStringLiteral("—");};
        put(QStringLiteral("逻辑 CPU %1").arg(i)+(i+1<cores.size()?QStringLiteral(" / %1").arg(i+1):QString{}),
            val(i)+(i+1<cores.size()?" / "+val(i+1):QString{}));
    }
    table_->setRowCount(row);
}

QString describe(const QJsonObject& sample)
{
    return QStringLiteral("最长间隔所在采样窗  %1 s  ·  CPU %2  ·  GPU %3  ·  UI 轮询峰值 %4 ms  ·  网关 %5")
        .arg(number(sample,"us",{},2,1e-6),percent(sample,"cpu_pct"),percent(sample,"gpu_active_percent"),
             number(sample,"ui_poll_gap_ms"),gatewayState(sample));
}
} // namespace resources
