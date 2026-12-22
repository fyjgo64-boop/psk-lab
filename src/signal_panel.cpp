#include "signal_panel.hpp"
#include "vector_scope.hpp"
#include "plot.hpp"
#include "signal_report.hpp"
#include "carrier_report.hpp"
#include "eye_plot.hpp"
#include "psklab/link.hpp"
#include "psklab/constellation.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <map>

namespace {

using psk::SignalNode;
using psk::SignalSnapshot;
using psk::SignalSource;

enum class View { time, spectrum, eye, constellation, snr, evm, modulation, decisionEvm, carrier, vector, state };
constexpr const char* viewCodes[]{"time", "spectrum", "eye", "constellation", "snr", "evm", "modulation", "decision-evm","pll","vector"};
const QStringList carrierFields{QStringLiteral("鉴相误差"),QStringLiteral("频偏估计"),QStringLiteral("NCO 相位"),
    QStringLiteral("相位观测质量"),QStringLiteral("定时偏移"),QStringLiteral("相对幅度")};
const QColor teal("#4addcd");
const QColor blue("#8aa9ff");
const QColor amber("#f1b777");

struct Chart {
    QString detail;
    QString xLabel;
    QString yLabel;
    QVector<Trace> traces;
    int measured = 0;
    std::optional<double> nominalEvm = {};
};

Chart timeChart(const psk::ObservedSignal& signal, double rate)
{
    const bool microseconds = rate >= 1e6;
    const double period = (microseconds ? 1e6 : 1e3) / rate;
    Chart chart{QStringLiteral("%1 个连续样点，从帧内样点 %2 开始").arg(signal.samples.size()).arg(signal.firstSample),
        microseconds ? QStringLiteral("帧内时间（µs）") : QStringLiteral("帧内时间（ms）"), QStringLiteral("幅度"),
        {{QStringLiteral("I"), teal, {}}, {QStringLiteral("Q"), blue, {}}}};
    for (std::size_t i = 0; i < signal.samples.size(); ++i) {
        const double time = (i + signal.firstSample) * period;
        chart.traces[0].points.emplace_back(time, signal.samples[i].real());
        chart.traces[1].points.emplace_back(time, signal.samples[i].imag());
    }
    return chart;
}

Chart spectrumChart(const psk::ObservedSignal& signal, double rate)
{
    auto windowed = signal.samples;
    double windowSum = 0;
    for (std::size_t i = 0; i < windowed.size(); ++i) {
        const double weight = windowed.size() > 2
            ? 0.5 - 0.5 * std::cos(2 * psk::pi * i / (windowed.size() - 1)) : 1;
        windowed[i] *= weight;
        windowSum += weight;
    }
    const auto spectrum = psk::spectrum(windowed, rate, true, psk::Backend::cpu);
    Chart chart{QStringLiteral("Hann 窗 · %1 个样点 · %2 点 FFT").arg(signal.samples.size()).arg(spectrum.hz.size()),
        QStringLiteral("频率（Hz）"), QStringLiteral("幅度（dB re 1）"), {{{}, teal, {}}}};
    for (std::size_t i = 0; i < spectrum.hz.size(); ++i) {
        const double amplitude = spectrum.amplitude[i] * windowed.size() / windowSum;
        chart.traces.front().points.emplace_back(spectrum.hz[i], 20 * std::log10(std::max(1e-8, amplitude)));
    }
    return chart;
}

QColor constellationColor(int order)
{
    switch (order) {
    case 2: return QColor("#ff8879");
    case 4: return blue;
    case 8: return QColor("#f292d5");
    case 64: return QColor("#b4dd79");
    case 256: return QColor("#7dd5ff");
    default: return teal;
    }
}

Chart constellationChart(const SignalSnapshot& data, SignalNode node, int order)
{
    const bool fft = node == SignalNode::fftBefore;
    const bool timed = node == SignalNode::timedBeforeCarrier;
    Chart chart{{}, QStringLiteral("同相 I"), QStringLiteral("正交 Q"), {}};
    const auto values = psk::measureConstellation(data,node,order);
    chart.measured = static_cast<int>(values.count);
    chart.nominalEvm = values.nominalEvmPercent;
    Trace reference{QStringLiteral("标称点"), amber, {}};
    reference.reference = true;
    for (const auto& [m, samples] : values.groups) {
        Trace trace;
        trace.name = m ? modulationOrderName(m) : QStringLiteral("观测");
        trace.modulationOrder = m;
        trace.color = data.mode == psk::SignalMode::adaptiveOfdm ? constellationColor(m) : teal;
        trace.points.reserve(samples.size());
        trace.probes.reserve(samples.size());
        for (const auto& sample : samples) {
            const auto& point = data.decisions[sample.decision];
            trace.points.emplace_back(sample.value.real(), sample.value.imag());
            Trace::Probe marker{sample.decision,point.symbol,point.tone,{}};
            if (node == SignalNode::decision || node == SignalNode::fftAfter)
                marker.sent = QPointF(point.sent.real(),point.sent.imag());
            trace.probes.append(marker);
        }
        chart.traces.append(std::move(trace));
        if (!fft) {
            // Use the transmitter's full alphabet, including words absent in short BCD bursts.
            for (const auto z : psk::constellationAlphabet(m)) reference.points.emplace_back(z.real(), z.imag());
        }
    }
    if (!reference.points.isEmpty()) chart.traces.append(std::move(reference));
    chart.detail = QStringLiteral("%1 点 · I/Q 等比例").arg(chart.measured);
    if (fft) chart.detail += QStringLiteral(" · 数据子载波原始 FFT 输出，尚未均衡");
    else if (timed) chart.detail += QStringLiteral(" · 与校正前眼图同一抽样时刻");
    else if (node == SignalNode::txNominal || node == SignalNode::rxNominal)
        chart.detail += QStringLiteral(" · 按标称码元中心抽样");
    else if (chart.nominalEvm) {
        chart.detail += QStringLiteral(" · 原始 EVM %1%").arg(*chart.nominalEvm,0,'f',2);
        if (data.mode == psk::SignalMode::passbandPsk) {
            const auto fitted = data.evm();
            if (fitted) chart.detail += QStringLiteral(" · 拟合后 %1%").arg(*fitted,0,'f',2);
        }
    }
    return chart;
}

Chart toneChart(const SignalSnapshot& data, View view)
{
    Chart chart{{}, QStringLiteral("子载波索引 k"), {}, {{{}, teal, {}, Qt::SolidLine, true, true}}};
    switch (view) {
    case View::snr:
        chart.detail = QStringLiteral("训练载波估计信道，空载波估计噪声");
        chart.yLabel = QStringLiteral("SNR（dB）");
        break;
    case View::evm:
        chart.detail = QStringLiteral("以同位置发送符号为参考，按均衡后的数据点计算 RMS EVM");
        chart.yLabel = QStringLiteral("EVM（%）");
        break;
    default:
        chart.detail = QStringLiteral("每个数据子载波实际装载的调制阶数");
        chart.yLabel = QStringLiteral("调制阶数 M");
        break;
    }
    for (const auto& tone : data.tones) {
        const auto value = view == View::evm ? data.evm(tone.index)
            : std::optional<double>{view == View::snr ? tone.snrDb : tone.modulationOrder};
        if (value) chart.traces.front().points.emplace_back(tone.index, *value);
    }
    return chart;
}

Chart decisionEvmChart(const SignalSnapshot& data)
{
    if (!data.evmReferenceGain) return {};
    const auto axis = data.fftSize ? QStringLiteral("帧内数据 OFDM 符号") : QStringLiteral("帧内数据码元");
    Chart chart{data.mode==psk::SignalMode::passbandPsk ? QStringLiteral("逐符号 EVM · 全帧事后拟合残差") : QStringLiteral("按符号计算 RMS EVM"), axis, QStringLiteral("EVM（%）"),
        {{{}, teal, {}, Qt::SolidLine, true, false}}};
    auto point = data.decisions.begin();
    while (point != data.decisions.end()) {
        const auto symbol = point->symbol;
        double error = 0;
        double power = 0;
        do {
            const auto ideal = point->sent * *data.evmReferenceGain;
            error += std::norm(point->received - ideal);
            power += std::norm(ideal);
            ++point;
        } while (point != data.decisions.end() && point->symbol == symbol);
        if (power > 0) chart.traces.front().points.emplace_back(symbol, 100 * std::sqrt(error / power));
    }
    return chart;
}

Chart carrierChart(const SignalSnapshot& data,int field)
{
    const auto& c=data.carrier;
    const QStringList units{QStringLiteral("相位误差 / °"),QStringLiteral("频偏 / Hz"),QStringLiteral("相位 / °"),
        QStringLiteral("质量"),QStringLiteral("偏移 / 样点"),QStringLiteral("相对幅度")};
    const bool state=field<0;
    Chart chart{state ? QStringLiteral("0 捕获中    1 跟踪    2 失锁    3 重新锁定    5 开环观测")
                      : QStringLiteral("训练相关 %1   粗估 %2 Hz   峰值误差 %3°").arg(c.correlation,0,'f',3)
                          .arg(c.coarseHz,0,'f',2).arg(c.peakErrorDeg,0,'f',2),
        data.fftSize ? QStringLiteral("包内 OFDM 符号") : QStringLiteral("包内码元（含跟踪导频）"),
        state ? QStringLiteral("环路状态") : units.value(field),{}};
    Trace line{{},state?blue:teal,{},Qt::SolidLine,c.points.size()<160};
    Trace lost{QStringLiteral("失锁"),QColor("#ff866b"),{},Qt::SolidLine,true,true};
    Trace back{QStringLiteral("重新锁定"),teal,{},Qt::SolidLine,true,true};
    auto prev=psk::LockState::acquiring;
    for(const auto& p:c.points) {
        if(!state && !p.symbol) continue;
        const double values[]{p.errorDeg,p.estimateHz,p.ncoDeg,p.quality,p.timingSamples,p.amplitude};
        const double v=state?int(p.state):values[field];
        const double x=double(p.symbol);
        if(state && !line.points.isEmpty() && p.state!=prev) line.points.emplace_back(x,int(prev));
        line.points.emplace_back(x,v);
        if(state && p.state!=prev) {
            if(p.state==psk::LockState::lost) lost.points.emplace_back(x,v);
            if(p.state==psk::LockState::relocked) back.points.emplace_back(x,v);
        }
        prev=p.state;
    }
    chart.traces.append(std::move(line));
    if(!lost.points.isEmpty()) chart.traces.append(std::move(lost));
    if(!back.points.isEmpty()) chart.traces.append(std::move(back));
    return chart;
}

Chart chartFor(const SignalSnapshot& data, View view, SignalNode node, int order = 0)
{
    if(view==View::state) return carrierChart(data,-1);
    if(view==View::carrier) return carrierChart(data,0);
    if (view == View::constellation) return constellationChart(data, node, order);
    if (view == View::decisionEvm) return decisionEvmChart(data);
    if (view >= View::snr) return toneChart(data, view);
    const auto* signal = data.waveform(node);
    if (!signal) return {};
    if (view == View::time) return timeChart(*signal, data.sampleRate);
    if (view == View::spectrum) return spectrumChart(*signal, data.sampleRate);
    return {};
}

QString eyeReason()
{
    return QStringLiteral("OFDM 将数据映射到并行子载波，时域样点叠加了多路符号。请查看 FFT 均衡前后星座或子载波 EVM。");
}

} // namespace

void drawConstellation(Plot& plot, const SignalSnapshot& signal, SignalNode node,
                       const QString& title, bool keepScale, int order)
{
    auto chart = constellationChart(signal,node,order);
    if (!chart.measured && order)
        chart.detail = QStringLiteral("本快照没有分配 %1 的数据子载波").arg(modulationOrderName(order));
    plot.setAccessibleDescription(chart.detail);
    plot.setPlot(title,chart.detail,chart.xLabel,chart.yLabel,std::move(chart.traces),{},false,keepScale,Plot::Axes::iq);
}

void drawRecordedSignal(Plot& plot, const psk::SignalSnapshot& signal, int view,
                        psk::SignalNode node, const QString& title, bool keepScale)
{
    if (view == int(View::constellation)) return drawConstellation(plot,signal,node,title,keepScale);
    auto chart = chartFor(signal,static_cast<View>(view),node);
    if (view == int(View::carrier) || view == int(View::state)) {
        if (signal.carrier.points.empty()) {
            plot.setPlot(title,QStringLiteral("理想同步旁路，无环路观测值"),{},{},{});
            return;
        }
        auto bounds=Plot::dataExtent(chart.traces);
        bounds.setLeft(0);
        bounds.setRight(std::max(1.,double(signal.carrier.points.back().symbol)));
        if (view == int(View::state)) {
            bounds.setTop(-.25);
            bounds.setBottom(signal.carrier.settings.mode == psk::SyncMode::open ? 5.35 : 3.3);
        }
        plot.setPlot(title,chart.detail,chart.xLabel,chart.yLabel,std::move(chart.traces),bounds,false,keepScale);
        return;
    }
    plot.setPlot(title, chart.detail, chart.xLabel, chart.yLabel, std::move(chart.traces), {}, false, keepScale);
}

SignalPanel::SignalPanel(std::shared_ptr<psk::SignalMonitor> monitor, QString outputRoot, QWidget* parent,
                         std::function<std::optional<SignalSource>()> activeSource)
    : QDialog(parent, Qt::Window), monitor_(std::move(monitor)), root_(std::move(outputRoot)),
      activeSource_(std::move(activeSource)),
      source_(new QComboBox(this)), view_(new QComboBox(this)), node_(new QComboBox(this)), order_(new QComboBox(this)),
      details_(new QLabel(this)), measurements_(new QLabel(this)), placeholder_(new QLabel(this)),
      contents_(new QStackedWidget(this)), plot_(new Plot(this)),
      freeze_(new QPushButton(QStringLiteral("冻结快照"), this)), export_(new QPushButton(QStringLiteral("导出 JSON"), this)),
      timer_(new QTimer(this))
{
    setObjectName(QStringLiteral("globalSignalPanel"));
    setWindowTitle(QStringLiteral("PSK Lab · 全局信号分析"));
    resize(1040, 660);
    setMinimumSize(790, 490);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 16, 20, 16);
    layout->setSpacing(12);
    auto* title = new QLabel(QStringLiteral("全局信号分析"));
    title->setObjectName(QStringLiteral("title"));
    layout->addWidget(title);

    source_->setObjectName(QStringLiteral("signalSource"));
    view_->setObjectName(QStringLiteral("signalView"));
    node_->setObjectName(QStringLiteral("signalNode"));
    order_->setObjectName(QStringLiteral("constellationOrder"));
    order_->setToolTip(QStringLiteral("按当前分组的数据子载波筛选。筛选不改变链路选阶和整帧统计。"));
    order_->addItem(QStringLiteral("全部阶数"), 0);
    for (int m : {2,4,8,16,64,256}) order_->addItem(modulationOrderName(m), m);
    source_->addItem(QStringLiteral("自动跟随"), -1);
    for (int i = 0; i < static_cast<int>(SignalSource::count); ++i)
        source_->addItem(signalSourceName(static_cast<SignalSource>(i)), i);
    view_->addItems({QStringLiteral("时域 I/Q"), QStringLiteral("FFT 频谱"), QStringLiteral("眼图"),
        QStringLiteral("判决星座"), QStringLiteral("子载波 SNR"), QStringLiteral("子载波 EVM"), QStringLiteral("子载波调制阶数"),
        QStringLiteral("判决 EVM"),QStringLiteral("锁相环 · PLL"),QStringLiteral("矢量诊断 · 联动")});
    auto* selectors = new QHBoxLayout;
    selectors->addWidget(new QLabel(QStringLiteral("业务")));
    selectors->addWidget(source_, 1);
    selectors->addWidget(new QLabel(QStringLiteral("视图")));
    selectors->addWidget(view_, 1);
    selectors->addWidget(new QLabel(QStringLiteral("节点")));
    selectors->addWidget(node_, 1);
    selectors->addWidget(order_);
    layout->addLayout(selectors);

    details_->setObjectName(QStringLiteral("signalDetails"));
    details_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    details_->setWordWrap(true);
    measurements_->setObjectName(QStringLiteral("muted"));
    measurements_->setWordWrap(true);
    layout->addWidget(details_);
    layout->addWidget(measurements_);
    eyeBar_ = new QWidget;
    auto* eyes = new QHBoxLayout(eyeBar_);
    eyes->setContentsMargins(0,0,0,0);
    eyeAxis_ = new QComboBox;
    eyeAxis_->setObjectName("eyeAxis");
    eyeAxis_->addItems({"I","Q"});
    eyeReconstruct_ = new QCheckBox(QStringLiteral("窗化 sinc 重建"));
    eyeReconstruct_->setObjectName("eyeReconstruct");
    eyeReconstruct_->setChecked(true);
    eyeReconstruct_->setToolTip(QStringLiteral("关闭后显示接收机定时网格上的 2 点/T。重建保留全部网格值。"));
    eyePersist_ = new QCheckBox(QStringLiteral("余辉累积"));
    eyePersist_->setObjectName("eyePersist");
    eyePersist_->setChecked(true);
    eyeCompare_ = new QCheckBox(QStringLiteral("同步前后对照"));
    eyeCompare_->setObjectName("eyeCompare");
    eyeCompare_->setChecked(true);
    auto* clearEye = new QPushButton(QStringLiteral("清除余辉"));
    clearEye->setObjectName("eyeClear");
    clearEye->setAutoDefault(false);
    eyes->addWidget(new QLabel(QStringLiteral("分量")));
    eyes->addWidget(eyeAxis_);
    eyes->addWidget(eyeCompare_);
    eyes->addWidget(eyeReconstruct_);
    eyes->addWidget(eyePersist_);
    eyes->addWidget(clearEye);
    eyes->addStretch();
    auto* help = new QLabel(QStringLiteral("橙点为中心值 · 悬停看测量定义"));
    help->setObjectName("muted");
    help->setToolTip(eyeHelp());
    eyes->addWidget(help);
    layout->addWidget(eyeBar_);
    eyeStats_ = new QLabel;
    eyeStats_->setObjectName("eyeStats");
    eyeStats_->setToolTip(eyeHelp());
    eyeStats_->setWordWrap(true);
    eyeStats_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(eyeStats_);
    lockEvents_=new QLabel;
    lockEvents_->setObjectName("pllEvents");
    lockEvents_->setWordWrap(true);
    lockEvents_->setMinimumHeight(2*lockEvents_->fontMetrics().lineSpacing()+4);
    lockEvents_->hide();
    layout->addWidget(lockEvents_);
    lockPlot_=new Plot;
    lockPlot_->setObjectName("pllStates");
    lockPlot_->setMinimumHeight(180);
    lockPlot_->setMaximumHeight(260);
    lockPlot_->enableRealtimeDrawing();
    lockPlot_->hide();
    layout->addWidget(lockPlot_, 1);
    placeholder_->setAlignment(Qt::AlignCenter);
    placeholder_->setWordWrap(true);
    placeholder_->setMargin(28);
    placeholder_->setObjectName(QStringLiteral("signalPlaceholder"));
    placeholder_->setStyleSheet(QStringLiteral("background: #112134; border: 1px solid #263c55; border-radius: 12px; color: #9cb0c8;"));
    contents_->addWidget(placeholder_);
    plot_->setObjectName(QStringLiteral("signalPlot"));
    plot_->enableRealtimeDrawing();
    contents_->addWidget(plot_);
    vectors_=new VectorScope(contents_,true);
    vectors_->setObjectName("signalVectors");
    contents_->addWidget(vectors_);
    vectors_->pause=[this]{freeze_->setChecked(true);};
    vectors_->freezeEvent=[this](VectorScope::Frame event) {
        freeze_->setChecked(true);
        snapshot_=std::move(event);
        history_=snapshot_->carrierHistory;
        updateNodes();
        redraw(false);
    };
    auto* graphs = new QHBoxLayout;
    beforePlot_ = new Plot;
    beforePlot_->setObjectName("eyeBeforePlot");
    beforePlot_->enableRealtimeDrawing();
    graphs->addWidget(beforePlot_,1);
    graphs->addWidget(contents_,1);
    layout->addLayout(graphs, 1);

    auto* controls = new QHBoxLayout;
    auto* scaleHint = new QLabel(QStringLiteral("滚轮缩放，双击复位，单击星座点联动"));
    scaleHint->setObjectName("signalHint");
    controls->addWidget(scaleHint);
    controls->addStretch();
    auto* vectorButton=new QPushButton("矢量诊断");
    vectorButton->setObjectName("vectorButton");
    vectorButton->setAutoDefault(false);
    controls->addWidget(vectorButton);
    connect(vectorButton,&QPushButton::clicked,this,[this]{view_->setCurrentIndex(int(View::vector));});
    plot_->probeSelected=[this](std::size_t index){
        freeze_->setChecked(true);
        view_->setCurrentIndex(int(View::vector));
        vectors_->selectDecision(int(index));
    };
    auto* reset = new QPushButton(QStringLiteral("复位尺度"));
    reset->setObjectName(QStringLiteral("signalResetScale"));
    controls->addWidget(reset);
    freeze_->setObjectName(QStringLiteral("signalFreeze"));
    freeze_->setCheckable(true);
    controls->addWidget(freeze_);
    export_->setObjectName(QStringLiteral("signalExport"));
    controls->addWidget(export_);
    layout->addLayout(controls);
    for (auto* control : {reset, freeze_, export_}) control->setAutoDefault(false);

    timer_->setInterval(static_cast<int>(psk::observationInterval.count()));
    connect(timer_, &QTimer::timeout, this, &SignalPanel::refresh);
    connect(source_, &QComboBox::currentIndexChanged, this, &SignalPanel::refresh);
    connect(view_, &QComboBox::currentIndexChanged, this, [this] {
        if (view_->currentIndex() == int(View::carrier) && !isMaximized()) {
            const auto area = screen()->availableGeometry();
            const int target = std::min(820, area.height() - 64);
            if (height() < target) {
                resize(width(), target);
                if (frameGeometry().bottom() > area.bottom())
                    move(x(), std::max(area.top(), area.bottom() - frameGeometry().height()));
            }
        }
        updateNodes();
        redraw(false);
    });
    connect(view_,&QComboBox::currentIndexChanged,this,[=](int index){
        const bool vectors=index==int(View::vector);
        reset->setVisible(!vectors);
        vectorButton->setVisible(!vectors);
        scaleHint->setText(vectors?"单击选点并冻结，右侧跟随同一符号":"滚轮缩放，双击复位，单击星座点联动");
    });
    connect(node_, &QComboBox::currentIndexChanged, this, [this] { redraw(false); });
    connect(order_, &QComboBox::currentIndexChanged, this, [this] { redraw(false); });
    connect(reset, &QPushButton::clicked, plot_, &Plot::resetScale);
    connect(reset, &QPushButton::clicked, lockPlot_, &Plot::resetScale);
    connect(reset, &QPushButton::clicked, beforePlot_, &Plot::resetScale);
    connect(eyeAxis_, &QComboBox::currentIndexChanged, this, [this] { redraw(false); });
    for (auto* toggle : {eyeReconstruct_, eyePersist_, eyeCompare_})
        connect(toggle, &QCheckBox::toggled, this, [this] { redraw(false); });
    connect(clearEye, &QPushButton::clicked, this, [this] {
        eye_.clear(); before_.clear(); redraw(false);
    });
    connect(freeze_, &QPushButton::toggled, this, &SignalPanel::setFrozen);
    connect(export_, &QPushButton::clicked, this, [this] {
        const auto name = QStringLiteral("signal-%1-%2.json").arg(signalSourceCode(snapshot_->source)).arg(snapshot_->captureId);
        const auto file = QFileDialog::getSaveFileName(this, QStringLiteral("导出信号快照"), QDir(root_).filePath(name),
            QStringLiteral("信号快照 (*.json)"), nullptr, QFileDialog::DontUseNativeDialog);
        if (!file.isEmpty() && !exportSnapshot(file)) measurements_->setText(QStringLiteral("写入快照失败，请检查保存路径。"));
    });
    updateNodes();
    redraw(false);
}

void SignalPanel::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    setFrozen(freeze_->isChecked());
}

void SignalPanel::hideEvent(QHideEvent* event)
{
    timer_->stop();
    if (!freeze_->isChecked()) {
        eye_.clear();
        before_.clear();
        snapshot_.reset();
        updateNodes();
        redraw(false);
    }
    monitor_->setActive(false);
    QDialog::hideEvent(event);
}

void SignalPanel::setFrozen(bool frozen)
{
    freeze_->setText(frozen ? QStringLiteral("继续采样") : QStringLiteral("冻结快照"));
    source_->setEnabled(!frozen);
    const bool active = isVisible() && !frozen;
    monitor_->setActive(active);
    if (active) {
        timer_->start();
        refresh();
    } else {
        timer_->stop();
    }
}

void SignalPanel::inspectDecision(psk::SignalSource source,std::uint64_t sequence,std::size_t index)
{
    const auto frame=monitor_->latest(source);
    if(!frame || frame->sequence!=sequence || index>=frame->decisions.size()) return;
    freeze_->setChecked(true);
    source_->setCurrentIndex(source_->findData(int(source)));
    snapshot_=frame;
    history_=frame->carrierHistory;
    view_->setCurrentIndex(int(View::vector));
    updateNodes();
    redraw(false);
    vectors_->selectDecision(int(index));
}

void SignalPanel::refresh()
{
    if (!isVisible() || freeze_->isChecked()) return;
    const int selected = source_->currentData().toInt();
    const auto source = selected >= 0 ? std::optional{static_cast<SignalSource>(selected)}
        : activeSource_ ? activeSource_() : std::nullopt;
    auto next = monitor_->latest(source);
    auto history=next && next->mode!=psk::SignalMode::passbandPsk
        ? monitor_->carrierHistory(next->source) : next ? next->carrierHistory : psk::CarrierHistory{};
    const bool sameSnapshot = next == snapshot_;
    if (sameSnapshot && (view_->currentIndex() != int(View::carrier) || history.packets==history_.packets)) return;
    history_=std::move(history);
    const bool sameLink = next && snapshot_ && next->source == snapshot_->source && next->mode == snapshot_->mode
        && next->sampleRate == snapshot_->sampleRate;
    const auto previousNode = node_->currentData();
    snapshot_ = std::move(next);
    if (snapshot_ && !sameSnapshot) ++rendered_;
    if (!sameLink) {
        eye_.clear();
        before_.clear();
        updateNodes();
    }
    redraw(sameLink && node_->currentData() == previousNode);
}

void SignalPanel::updateNodes()
{
    const QSignalBlocker block(node_);
    const auto previous = node_->currentData();
    const auto previousEye = node_->currentData(Qt::UserRole+1);
    node_->clear();
    node_->setEnabled(false);
    if (!snapshot_) return;
    const auto view = static_cast<View>(view_->currentIndex());
    if (view==View::vector) {
        node_->addItem("判决输入 · 同点联动",int(SignalNode::decision));
        return;
    }
    if(view==View::carrier) {
        for(int i=0;i<carrierFields.size();++i) node_->addItem(carrierFields[i],100+i);
        node_->setCurrentIndex(std::max(0,node_->findData(previous)));
        node_->setEnabled(true);
        return;
    }
    const auto add = [this](SignalNode node) {
        node_->addItem(signalNodeName(node, snapshot_->mode), static_cast<int>(node));
    };
    int preferred = static_cast<int>(SignalNode::channel);
    if (view == View::time || view == View::spectrum) {
        for (const auto& signal : snapshot_->waveforms) add(signal.node);
    } else if (view == View::eye && snapshot_->samplesPerSymbol) {
        addEyeStages(*node_);
        node_->setCurrentIndex(previousEye.toInt());
        node_->setEnabled(true);
        return;
    } else if (view == View::constellation) {
        if (snapshot_->fftSize) {
            add(SignalNode::fftBefore);
            add(SignalNode::fftAfter);
            preferred = static_cast<int>(SignalNode::fftAfter);
        } else {
            add(SignalNode::txNominal);
            add(SignalNode::rxNominal);
            add(SignalNode::timedBeforeCarrier);
            add(SignalNode::decision);
            preferred = static_cast<int>(SignalNode::decision);
        }
    } else if (view == View::decisionEvm) {
        add(snapshot_->fftSize ? SignalNode::fftAfter : SignalNode::decision);
    } else if (view >= View::snr && snapshot_->fftSize) add(SignalNode::dataTones);

    int index = previous.isValid() ? node_->findData(previous) : -1;
    if (index < 0) index = node_->findData(preferred);
    if (index >= 0) node_->setCurrentIndex(index);
    node_->setEnabled(node_->count() > 1);
}

void SignalPanel::redraw(bool keepScale)
{
    const auto view = static_cast<View>(view_->currentIndex());
    const bool adaptive = snapshot_ && snapshot_->mode == psk::SignalMode::adaptiveOfdm;
    order_->setVisible(view == View::constellation && adaptive);
    const bool eye = snapshot_ && view_->currentIndex()==int(View::eye)
        && snapshot_->samplesPerSymbol>0 && node_->currentIndex()>=0;
    plot_->setToolTip({});
    const bool decision = eye && node_->currentIndex()==int(psk::EyeStage::decision);
    const bool compare = decision && eyeCompare_->isChecked();
    eyeBar_->setVisible(eye);
    eyeStats_->setVisible(eye);
    beforePlot_->setVisible(compare);
    eyeCompare_->setEnabled(decision);
    eyeReconstruct_->setVisible(eye && snapshot_->samplesPerSymbol==2);
    if (!eye) { eye_.clear(); before_.clear(); }
    const bool pll=snapshot_ && view_->currentIndex()==int(View::carrier);
    lockPlot_->setVisible(pll && !snapshot_->carrier.points.empty());
    lockEvents_->setVisible(pll);
    export_->setEnabled(static_cast<bool>(snapshot_));
    if (!snapshot_) {
        vectors_->clear();
        details_->setText(QStringLiteral("等待所选业务采样"));
        measurements_->clear();
        placeholder_->setText(QStringLiteral("打开仪器后运行仿真、发送文件或开始连续传输。"));
        contents_->setCurrentWidget(placeholder_);
        return;
    }
    const auto& snapshot = *snapshot_;
    details_->setText(QStringLiteral("%1 / %2 / %3 %4 / 采样率 %5 Hz / %6")
        .arg(signalSourceName(snapshot.source), signalModeName(snapshot.mode),
             snapshot.frameValid ? QStringLiteral("通信帧") : QStringLiteral("仿真轮次"))
        .arg(snapshot.sequence).arg(snapshot.sampleRate, 0, 'g', 9).arg(signalTimestamp(snapshot)));
    const auto evm = snapshot.evm();
    const auto metric = snapshot.mode == psk::SignalMode::passbandPsk
        ? QStringLiteral("判决端拟合 EVM") : QStringLiteral("判决端 RMS EVM");
    QStringList stats{evm ? QStringLiteral("%1 %2%").arg(metric).arg(*evm, 0, 'f', 2) : QStringLiteral("EVM 无有效参考"),
        QStringLiteral("快照共 %1 个判决点").arg(snapshot.decisions.size()),
        snapshot.comparedBits==0 ? QStringLiteral("无可比判决") :
            QStringLiteral("误码 %1 / %2").arg(snapshot.bitErrors).arg(snapshot.comparedBits.value_or(snapshot.wireBits))};
    if (snapshot.frameValid) stats.append(*snapshot.frameValid ? QStringLiteral("帧校验通过") : QStringLiteral("帧校验失败"));
    if (snapshot.modulationOrder) stats.append(modulationOrderName(snapshot.modulationOrder));
    if (snapshot.fftSize) {
        if (!snapshot.modulationOrder) {
            std::map<int, int> allocation;
            if (snapshot.mobileMarginDb>0) stats.append(QStringLiteral("移动余量 %1 dB").arg(snapshot.mobileMarginDb,0,'f',2));
            for (const auto& tone : snapshot.tones) ++allocation[tone.modulationOrder];
            for (const auto& [order, count] : allocation) stats.append(QStringLiteral("%1 × %2").arg(modulationOrderName(order)).arg(count));
        }
        stats.append(QStringLiteral("FFT %1 / CP %2").arg(snapshot.fftSize).arg(snapshot.cyclicPrefix));
    }
    measurements_->setText(stats.join(QStringLiteral("   /   ")));

    if (view==View::vector || vectors_->armed()) vectors_->accept(snapshot_);
    if (view==View::vector) {
        contents_->setCurrentWidget(vectors_);
        return;
    }

    if (eye) {
        const auto stage = static_cast<psk::EyeStage>(node_->currentIndex());
        const auto observe = [&](psk::EyeWindow& window, psk::EyeStage point) {
            window.update(snapshot,point,eyeAxis_->currentIndex()==1,eyeReconstruct_->isChecked(),eyePersist_->isChecked());
        };
        observe(eye_, stage);
        contents_->setCurrentWidget(plot_);
        drawEye(*plot_,eye_,keepScale,eyePersist_->isChecked());
        QString summary = eyeSummary(eye_);
        if (decision) {
            observe(before_,psk::EyeStage::timed);
            if (compare) {
                drawEye(*beforePlot_,before_,keepScale,eyePersist_->isChecked());
                summary = QStringLiteral("校正前   %1\n判决端   %2").arg(eyeSummary(before_),summary);
            }
        } else before_.clear();
        eyeStats_->setText(summary);
        return;
    }

    if(pll) {
        const auto& c=snapshot.carrier;
        QStringList tail;
        for(auto i=history_.events.size()>5 ? history_.events.size()-5 : 0;i<history_.events.size();++i) {
            const auto& ev=history_.events[i];
            tail<<QStringLiteral("%1/%2 %3").arg(ev.packet).arg(ev.symbol).arg(carrierStateLabel(ev.state));
        }
        lockEvents_->setText(QStringLiteral("%1 · %2   |   累计失锁 %3 次   重新锁定 %4 次   |   快照频偏估计 %5 Hz\n低幅度符号 %6 / %7   |   最近事件（分组/符号）   %8")
            .arg(carrierModeLabel(c.settings.mode),carrierStateLabel(c.state)).arg(history_.losses).arg(history_.relocks)
            .arg(c.lastHz,0,'f',2).arg(history_.lowAmplitude).arg(history_.observations).arg(tail.join(QStringLiteral(" → "))));
        lockEvents_->setToolTip(QStringLiteral("相对幅度低于 0.5 单独统计。单载波取判决输入模长，OFDM 取导频相对训练的均方根幅度。锁相环依据训练相关、相位误差和相位观测质量判断。"));
        if(c.points.empty()) {
            placeholder_->setText(QStringLiteral("理想同步旁路。选择非理想模式并收发，查看真实的鉴相与反馈记录。"));
            contents_->setCurrentWidget(placeholder_);
            return;
        }
        contents_->setCurrentWidget(plot_);
        const auto field=std::max(0,node_->currentIndex());
        auto state=carrierChart(snapshot,-1);
        auto track=carrierChart(snapshot,field);
        auto bounds=Plot::dataExtent(track.traces);
        bounds.setLeft(0);
        bounds.setRight(std::max(1.,double(c.points.back().symbol)));
        lockPlot_->setPlot(QStringLiteral("锁相环状态"),state.detail,state.xLabel,state.yLabel,std::move(state.traces),
                           QRectF(0,-.25,bounds.width(),c.settings.mode==psk::SyncMode::open?5.6:3.55),false,keepScale);
        plot_->setPlot(carrierFields[field],track.detail,track.xLabel,track.yLabel,std::move(track.traces),bounds,false,keepScale);
        return;
    }

    if (node_->currentIndex() < 0) {
        placeholder_->setText(view == View::eye ? eyeReason()
            : QStringLiteral("当前业务使用单载波。子载波参数适用于固定或自适应 OFDM。"));
        contents_->setCurrentWidget(placeholder_);
        return;
    }
    const auto node = static_cast<SignalNode>(node_->currentData().toInt());
    if (view == View::constellation) {
        contents_->setCurrentWidget(plot_);
        return drawConstellation(*plot_,snapshot,node,signalNodeName(node,snapshot.mode),keepScale,
                                 adaptive ? order_->currentData().toInt() : 0);
    }
    auto chart = chartFor(snapshot, view, node);
    if (chart.traces.isEmpty() || chart.traces.front().points.isEmpty()) {
        placeholder_->setText(QStringLiteral("采样窗口内没有完整的绘图数据。"));
        contents_->setCurrentWidget(placeholder_);
        return;
    }
    contents_->setCurrentWidget(plot_);
    plot_->setPlot(signalNodeName(node, snapshot.mode), chart.detail, chart.xLabel, chart.yLabel,
                   std::move(chart.traces), {}, false, keepScale);
}

bool SignalPanel::exportSnapshot(const QString& filename) const
{
    if (!snapshot_) return false;
    const auto view = static_cast<View>(view_->currentIndex());
    QJsonObject display{{"kind", QString::fromLatin1(viewCodes[view_->currentIndex()])}, {"frozen", freeze_->isChecked()}};
    if(view==View::vector) {
        display.insert("vector",vectors_->report());
    } else if(view==View::carrier) {
        display.insert("field",node_->currentText());
    } else if (view==View::eye && snapshot_->samplesPerSymbol && node_->currentIndex()>=0) {
        const auto details=exportEye(eye_);
        for (auto it=details.begin(); it!=details.end(); ++it) display.insert(it.key(),it.value());
        display.insert("persistence",eyePersist_->isChecked());
        if (eye_.stage()==psk::EyeStage::decision && eyeCompare_->isChecked())
            display.insert("before_carrier",exportEye(before_));
        display.insert("graph_paint_peak_ms",std::max(plot_->peakPaintMs(),beforePlot_->peakPaintMs()));
        const auto domain=plot_->visibleDomain();
        display.insert("visible_domain",QJsonArray{domain.left(),domain.right(),domain.top(),domain.bottom()});
    } else if (node_->currentIndex() >= 0) {
        const auto node = static_cast<SignalNode>(node_->currentData().toInt());
        const int order = snapshot_->mode == psk::SignalMode::adaptiveOfdm ? order_->currentData().toInt() : 0;
        const auto chart = chartFor(*snapshot_, view, node, order);
        if (view == View::constellation) {
            display.insert("equal_iq_scale",true);
            display.insert("order_filter",order);
            display.insert("observed_count",chart.measured);
            display.insert("nominal_evm_percent",chart.nominalEvm ? QJsonValue(*chart.nominalEvm) : QJsonValue(QJsonValue::Null));
            if (node == SignalNode::timedBeforeCarrier || node == SignalNode::rxNominal)
                display.insert("sample_source",signalNodeCode(snapshot_->preCarrierNode()));
            if (node == SignalNode::txNominal)
                display.insert("sample_source",signalNodeCode(snapshot_->shapedNode()));
        }
        display.insert(QStringLiteral("node"), signalNodeCode(node));
        display.insert(QStringLiteral("x_label"), chart.xLabel);
        display.insert(QStringLiteral("y_label"), chart.yLabel);
        QJsonArray traces;
        for (const auto& trace : chart.traces) {
            QJsonArray points;
            for (const auto& point : trace.points) points.append(QJsonArray{point.x(), point.y()});
            QJsonObject row{{"name", trace.name}, {"xy", points}};
            if (view == View::constellation) {
                row.insert("role",trace.reference ? "nominal" : "observed");
                if (!trace.reference) {
                    row.insert("modulation_order",trace.modulationOrder);
                    QJsonArray indices;
                    for (const auto& probe : trace.probes) indices.append(static_cast<qint64>(probe.decision));
                    row.insert("decision_indices",indices);
                }
            }
            traces.append(row);
        }
        display.insert(QStringLiteral("traces"), traces);
        if (contents_->currentWidget() == plot_) {
            const auto domain = plot_->visibleDomain();
            display.insert(QStringLiteral("visible_domain"), QJsonArray{domain.left(), domain.right(), domain.top(), domain.bottom()});
            display.insert(QStringLiteral("graph_paint_peak_ms"), plot_->peakPaintMs());
        }
    } else display.insert(QStringLiteral("unavailable_reason"), placeholder_->text());
    auto copy=*snapshot_;
    copy.carrierHistory=history_;
    return writeSignalSnapshot(filename,copy,rendered_,display);
}
