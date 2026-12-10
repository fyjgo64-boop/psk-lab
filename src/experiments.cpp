#include "window.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSaveFile>
#include <QTableWidget>
#include <QTextStream>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#ifdef PSKLAB_QT_GRAPHS
#include <Q3DSurfaceWidgetItem>
#include <QGraphsTheme>
#include <QQuickWidget>
#include <QSurface3DSeries>
#include <QSurfaceDataProxy>
#include <QValue3DAxis>
#endif

#include <algorithm>
#include <cmath>
#include <iterator>
#include <memory>

namespace {

const std::array<QColor, 4> colors{QColor("#4addcd"), QColor("#96adff"), QColor("#f1b777"), QColor("#e386bb")};
const std::vector<double> levels{-8, -4, 0, 4, 8, 12, 16};

QString pretty(double value)
{
    return QString::number(value, 'g', 4);
}

double logBer(const psk::ErrorPoint& point)
{
    return std::log10(point.errors == 0 ? point.zeroErrorUpper95 : point.ber);
}

#ifdef PSKLAB_QT_GRAPHS
class SurfaceWidget final : public QQuickWidget {
public:
    SurfaceWidget() : graph(std::make_unique<Q3DSurfaceWidgetItem>())
    {
        setResizeMode(QQuickWidget::SizeRootObjectToView);
        graph->setWidget(this);
    }

    // Destroy the item before the QQuickWidget tears down its scene and engine.
    std::unique_ptr<Q3DSurfaceWidgetItem> graph;
};
#endif

} // namespace

QWidget* Window::buildBer()
{
    auto* page = new QWidget;
    auto* stack = new QVBoxLayout(page);
    stack->setContentsMargins(0, 0, 0, 0);
    stack->setSpacing(10);
    auto* header = new QHBoxLayout;
    auto* title = new QLabel(QStringLiteral("误码率实验"));
    title->setObjectName(QStringLiteral("title"));
    header->addWidget(title, 1);
    surfaceButton_ = new QPushButton(QStringLiteral("三维对照"));
    surfaceButton_->setObjectName(QStringLiteral("surfaceButton"));
    surfaceButton_->setEnabled(false);
#ifndef PSKLAB_QT_GRAPHS
    surfaceButton_->hide();
#endif
    auto* exportButton = new QPushButton(QStringLiteral("导出 CSV"));
    header->addWidget(surfaceButton_);
    header->addWidget(exportButton);
    stack->addLayout(header);
    connect(surfaceButton_, &QPushButton::clicked, this, &Window::showSurface);
    connect(exportButton, &QPushButton::clicked, this, &Window::exportCsv);

    auto* controls = new QHBoxLayout;
    controls->addWidget(new QLabel(QStringLiteral("每点比特数")));
    sweepBits_ = new QComboBox;
    for (int count : {2048, 8192, 32768}) sweepBits_->addItem(QString::number(count), count);
    sweepBits_->setCurrentIndex(1);
    controls->addWidget(sweepBits_);
    allRates_ = new QCheckBox(QStringLiteral("对照四种采样率"));
    allRates_->setChecked(true);
    controls->addSpacing(8);
    controls->addWidget(allRates_);
    controls->addStretch();
    sweepButton_ = new QPushButton(QStringLiteral("扫描 Eb/N₀"));
    sweepButton_->setObjectName(QStringLiteral("sweepButton"));
    sweepButton_->setProperty("primary", true);
    controls->addWidget(sweepButton_);
    stack->addLayout(controls);
    connect(sweepButton_, &QPushButton::clicked, this, &Window::startSweep);

    berPlot_ = new Plot;
    berPlot_->setPlot(QStringLiteral("BER 与 Eb/N₀"), QStringLiteral("−8 至 16 dB，间隔 4 dB"), {}, {}, {});
    stack->addWidget(berPlot_, 3);
    sweepNote_ = new QLabel(QStringLiteral("每个采样率使用同一随机比特序列。空心点表示零次误码的 95% 单侧上限。"));
    sweepNote_->setObjectName(QStringLiteral("muted"));
    sweepNote_->setWordWrap(true);
    stack->addWidget(sweepNote_);
    berTable_ = new QTableWidget;
    berTable_->setColumnCount(7);
    berTable_->setHorizontalHeaderLabels({QStringLiteral("采样率 / Hz"), QStringLiteral("Eb/N₀ / dB"),
        QStringLiteral("总位数"), QStringLiteral("错误数"), QStringLiteral("BER"), QStringLiteral("零错误上限"), QStringLiteral("耗时 / ms")});
    berTable_->verticalHeader()->hide();
    berTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    berTable_->setMinimumHeight(145);
    berTable_->setShowGrid(false);
    berTable_->setAlternatingRowColors(true);
    berTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    berTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    stack->addWidget(berTable_, 2);
    return page;
}

void Window::startSweep()
{
    if (sweepWatcher_.isRunning()) return;
    const auto config = configuration();
    const std::vector<int> rates = allRates_->isChecked()
        ? std::vector<int>(psk::sampleRates.begin(), psk::sampleRates.end()) : std::vector<int>{config.sampleRate};
    const auto count = static_cast<std::size_t>(sweepBits_->currentData().toInt());
    sweepButton_->setEnabled(false);
    surfaceButton_->setEnabled(false);
    sweepNote_->setText(QStringLiteral("正在计算 %1 个参数组合…").arg(rates.size() * levels.size()));
    setStatus(QStringLiteral("正在扫描 Eb/N₀…"));
    sweepWatcher_.setFuture(QtConcurrent::run([config, rates, count] {
        SweepResult result;
        result.config = config;
        result.config.channel.noise = true;
        try {
            result.points = psk::sweep(config, rates, levels, count);
        } catch (const std::exception& error) {
            result.error = QString::fromUtf8(error.what());
        }
        return result;
    }));
}

void Window::showSweep()
{
    sweepButton_->setEnabled(true);
    auto result = sweepWatcher_.result();
    if (!result.error.isEmpty()) {
        sweepNote_->setText(result.error);
        setStatus(QStringLiteral("扫描失败"));
        return;
    }
    sweep_ = std::move(result);
    const auto& points = sweep_.points;
    surfaceButton_->setEnabled(points.size() > levels.size());
    QVector<Trace> traces;
    double floor = -1;
    double totalMs = 0;
    for (const auto& point : points) {
        floor = std::min(floor, logBer(point));
        totalMs += point.milliseconds;
    }
    for (std::size_t i = 0; i < psk::sampleRates.size(); ++i) {
        QVector<QPointF> curve;
        QVector<QPointF> bounds;
        for (const auto& point : points) {
            if (point.sampleRate != psk::sampleRates[i]) continue;
            curve.emplace_back(point.ebN0Db, logBer(point));
            if (point.errors == 0) bounds.emplace_back(point.ebN0Db, logBer(point));
        }
        if (!curve.isEmpty()) {
            traces.push_back({QStringLiteral("%1 Hz").arg(psk::sampleRates[i]), colors[i], curve, Qt::SolidLine, true});
            if (!bounds.isEmpty()) traces.push_back({{}, colors[i], bounds, Qt::DashLine, true, true});
        }
    }
    if (sweep_.config.modulation == psk::Psk::bpsk) {
        QVector<QPointF> reference;
        for (double db = levels.front(); db <= levels.back(); db += 0.25) {
            reference.emplace_back(db, std::log10(0.5 * std::erfc(std::sqrt(std::pow(10.0, db / 10)))));
        }
        traces.push_back({QStringLiteral("理想 BPSK"), QColor("#8195ad"), reference, Qt::DashLine});
    }
    floor = std::min(-4.0, std::floor(floor));
    berPlot_->setPlot(QStringLiteral("BER 与 Eb/N₀"), QStringLiteral("%1 个参数组合 · 每点 %2 位")
        .arg(points.size()).arg(points.front().bits), QStringLiteral("Eb/N₀ / dB"), QStringLiteral("BER"),
        std::move(traces), QRectF(levels.front() - 0.6, floor, levels.back() - levels.front() + 1.2, -floor), true);
    berTable_->setRowCount(static_cast<int>(points.size()));
    for (int i = 0; i < static_cast<int>(points.size()); ++i) {
        const auto& point = points[i];
        const QStringList cells{QString::number(point.sampleRate), pretty(point.ebN0Db), QString::number(point.bits),
            QString::number(point.errors), pretty(point.ber), point.errors == 0 ? pretty(point.zeroErrorUpper95) : QStringLiteral("—"),
            QString::number(point.milliseconds, 'f', 2)};
        for (int j = 0; j < cells.size(); ++j) {
            auto* item = new QTableWidgetItem(cells.at(j));
            item->setTextAlignment(Qt::AlignCenter);
            berTable_->setItem(i, j, item);
        }
    }
    sweepNote_->setText(QStringLiteral("种子 %1 · 空心点为零次误码的 95% 单侧上限 · 各行使用同一随机比特序列")
        .arg(sweep_.config.channel.seed));
    setStatus(QStringLiteral("扫描完成   %1 个实验点   /   链路耗时 %2 ms").arg(points.size()).arg(totalMs, 0, 'f', 1));
}

void Window::showSurface()
{
#ifdef PSKLAB_QT_GRAPHS
    if (sweep_.points.size() <= levels.size()) return;
    auto* popup = new QDialog(this);
    popup->setObjectName(QStringLiteral("berSurface"));
    popup->setAttribute(Qt::WA_DeleteOnClose);
    popup->setWindowTitle(QStringLiteral("采样率与 BER 三维对照"));
    popup->resize(840, 580);
    auto* layout = new QVBoxLayout(popup);
    auto* info = new QLabel(QStringLiteral("四条网格对应四种离散采样率。纵轴为 log₁₀(BER)，零误码点显示 95% 上限。"));
    info->setWordWrap(true);
    layout->addWidget(info);
    auto* widget = new SurfaceWidget;
    layout->addWidget(widget, 1);
    auto* graph = widget->graph.get();
    auto* series = new QSurface3DSeries;
    QSurfaceDataArray grid;
    for (auto rate = psk::sampleRates.crbegin(); rate != psk::sampleRates.crend(); ++rate) {
        QSurfaceDataRow samples;
        for (const auto& point : sweep_.points) {
            if (point.sampleRate == *rate) {
                QSurfaceDataItem sample;
                sample.setPosition(QVector3D(static_cast<float>(point.ebN0Db), static_cast<float>(logBer(point)),
                                             static_cast<float>(*rate) / 1000));
                samples.append(sample);
            }
        }
        if (!samples.isEmpty()) grid.append(samples);
    }
    series->dataProxy()->resetArray(std::move(grid));
    series->setDrawMode(QSurface3DSeries::DrawSurfaceAndWireframe);
    graph->addSeries(series);
    if (auto* theme = graph->activeTheme()) {
        theme->setColorScheme(QGraphsTheme::ColorScheme::Dark);
        theme->setSeriesColors({QColor("#49bdba")});
    }
    graph->axisX()->setTitle(QStringLiteral("Eb/N₀ (dB)"));
    graph->axisY()->setTitle(QStringLiteral("log₁₀(BER)"));
    graph->axisZ()->setTitle(QStringLiteral("采样率 (kHz)"));
    for (auto* axis : {graph->axisX(), graph->axisY(), graph->axisZ()}) axis->setTitleVisible(true);
    graph->setCameraPosition(42, 22, 123);
    popup->show();
#endif
}

void Window::exportCsv()
{
    if ((page_ == 0 && !hasRun()) || (page_ == 1 && sweep_.points.empty())) {
        setStatus(QStringLiteral("请先运行当前实验。"));
        return;
    }
    const auto name = page_ == 1 ? QStringLiteral("BER.csv") : QStringLiteral("PSK-nodes.csv");
    const auto filename = QFileDialog::getSaveFileName(this, QStringLiteral("导出实验数据"), QDir(outputRoot_).filePath(name),
        QStringLiteral("CSV 文件 (*.csv)"), nullptr, QFileDialog::DontUseNativeDialog);
    if (filename.isEmpty()) return;
    QSaveFile file(filename);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        setStatus(file.errorString());
        return;
    }
    QTextStream out(&file);
    out.setRealNumberPrecision(12);
    if (page_ == 1) {
        const auto& cfg = sweep_.config;
        out << "fs_hz,eb_n0_db,bits,errors,ber,zero_error_upper95,ideal_bpsk,elapsed_ms,seed,psk_order,fir_order,filter_method,bandwidth,phase_deg,cfo_hz,delay_symbols,clock_ppm,echo_gain,echo_samples,fade_depth,sync,backend,frame_delay_symbols\n";
        for (const auto& p : sweep_.points) {
            out << p.sampleRate << ',' << p.ebN0Db << ',' << p.bits << ',' << p.errors << ',' << p.ber << ',';
            if (p.errors == 0) out << p.zeroErrorUpper95;
            out << ',';
            if (cfg.modulation == psk::Psk::bpsk) out << p.idealBpsk;
            out << ',' << p.milliseconds << ',' << cfg.channel.seed << ',' << static_cast<int>(cfg.modulation)
                << ',' << cfg.filterOrder << ',' << static_cast<int>(cfg.filterMethod) << ',' << cfg.bandwidth
                << ',' << cfg.channel.phaseDegrees << ',' << cfg.channel.frequencyHz << ',' << cfg.channel.delaySymbols
                << ',' << cfg.channel.clockPpm << ',' << cfg.channel.echoGain << ',' << cfg.channel.echoSamples << ','
                << cfg.channel.fadeDepth << ',' << cfg.recoverSync << ',' << (cfg.backend == psk::Backend::cuda ? "CUDA" : "CPU")
                << ',' << cfg.channel.frameDelaySymbols << '\n';
        }
    } else {
        const auto& run = observations_.run;
        const auto& cfg = run.config;
        const auto settings = QStringLiteral(",%1,%2,%3,%4,%5,%6,%7,%8,%9,%10,%11,%12,%13,%14,%15,%16,%17,%18,%19\n")
            .arg(cfg.sampleRate).arg(cfg.filterOrder).arg(static_cast<int>(cfg.filterMethod)).arg(cfg.bandwidth)
            .arg(cfg.courseWindowTarget).arg(static_cast<int>(cfg.modulation)).arg(cfg.channel.noise)
            .arg(cfg.channel.ebN0Db).arg(cfg.channel.seed).arg(cfg.channel.phaseDegrees).arg(cfg.channel.frequencyHz)
            .arg(cfg.channel.delaySymbols).arg(cfg.channel.clockPpm).arg(cfg.channel.echoGain).arg(cfg.channel.echoSamples)
            .arg(cfg.channel.fadeDepth).arg(cfg.recoverSync).arg(cfg.backend == psk::Backend::cuda ? "CUDA" : "CPU")
            .arg(cfg.channel.frameDelaySymbols);
        out << "domain,node,index,x,x_unit,i,q,magnitude,phase_deg,target,fs_hz,fir_order,filter_method,bandwidth,course_window_target,psk_order,awgn,eb_n0_db,seed,phase_deg_tx,cfo_hz,delay_symbols,clock_ppm,echo_gain,echo_samples,fade_depth,sync,backend,frame_delay_symbols\n";
        constexpr char nodes[] = "sbcdefg";
        for (std::size_t node = 0; node < run.nodes.size(); ++node) {
            for (std::size_t i = 0; i < run.nodes[node].size(); ++i) {
                out << "time," << nodes[node] << ',' << i << ',' << 1000.0 * i / cfg.sampleRate << ",ms,"
                    << run.nodes[node][i].real() << ',' << run.nodes[node][i].imag() << ",,," << settings;
            }
            const auto& bins = observations_.spectrum[node];
            for (std::size_t i = 0; i < bins.hz.size(); ++i) {
                out << "spectrum," << nodes[node] << ',' << i << ',' << bins.hz[i] << ",Hz,,,"
                    << bins.amplitude[i] << ',' << bins.phase[i] << ',' << settings;
            }
        }
        for (int index = 0; index < 2; ++index) {
            const auto filterName = index == 0 ? "LPF" : "BPF";
            const auto& taps = index == 0 ? run.lpf : run.bpf;
            const auto& filter = index == 0 ? run.lpfSpec : run.bpfSpec;
            for (std::size_t i = 0; i < taps.size(); ++i) {
                out << "impulse," << filterName << ',' << i << ',' << i << ",sample," << taps[i] << ",,,," << settings;
            }
            const auto& bins = observations_.filters[index];
            for (std::size_t i = 0; i < bins.hz.size(); ++i) {
                out << "response," << filterName << ',' << i << ',' << bins.hz[i] << ",Hz,,," << bins.amplitude[i]
                    << ',' << bins.phase[i] << ',' << psk::targetAmplitude(filter, bins.hz[i]) << settings;
            }
        }
        for (std::size_t i = 0; i < run.constellation.size(); ++i) {
            out << "decision,g," << i << ',' << 1000.0 * run.decisionSample[i] / cfg.sampleRate << ",ms,"
                << run.constellation[i].real() << ',' << run.constellation[i].imag() << ",,," << settings;
        }
        const auto& sync = run.sync;
        for (std::size_t i = 0; i < sync.acquisitionCorrelation.size(); ++i) {
            out << "acquisition,preamble," << i << ',' << i + 20 << ",symbol,,," << sync.acquisitionCorrelation[i]
                << ",,0.68" << settings;
        }
        for (std::size_t i = 0; i < sync.phaseErrorDegrees.size(); ++i) {
            out << "sync_tracking,g," << i << ',' << i + 1 << ",symbol,," << sync.timingOffsetSymbols[i]
                << ",," << sync.phaseErrorDegrees[i] << ',' << settings;
        }
    }
    out.flush();
    setStatus(out.status() == QTextStream::Ok && file.commit() ? QStringLiteral("已导出  %1").arg(filename)
                                                               : QStringLiteral("导出失败  %1").arg(file.errorString()));
}
