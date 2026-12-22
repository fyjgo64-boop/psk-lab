#include "lab_theme.hpp"
#include "window.hpp"
#include "course_symbols.hpp"
#include "carrier_report.hpp"
#include "diagnostics.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSaveFile>
#include <QStackedWidget>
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

    void updateTheme()
    {
        if (auto* theme=graph->activeTheme()) {
            const auto& palette=labtheme::colors();
            theme->setColorScheme(palette.light ? QGraphsTheme::ColorScheme::Light : QGraphsTheme::ColorScheme::Dark);
            theme->setSeriesColors({palette.tx});
        }
    }
    void changeEvent(QEvent* event) override
    {
        QQuickWidget::changeEvent(event);
        if (event->type()==QEvent::StyleChange && graph) updateTheme();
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
    auto* symbols=new QPushButton("码元链路");
    symbols->setCheckable(true);
    symbols->setObjectName("berSymbols");
    symbols->setToolTip("选择扫描点查看完整帧，按原参数和种子复算并核对错误数");
    header->addWidget(symbols);
    auto* exportButton = new QPushButton(QStringLiteral("导出 CSV"));
    header->addWidget(exportButton);
    stack->addLayout(header);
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
    auto* charts = new QHBoxLayout;
    charts->setSpacing(10);
    charts->addWidget(berPlot_, 3);
#ifdef PSKLAB_QT_GRAPHS
    berSurface_ = new QWidget;
    berSurface_->setObjectName(QStringLiteral("berSurface"));
    berSurface_->hide();
    charts->addWidget(berSurface_, 2);
#endif
    auto* comparison=new QWidget;
    comparison->setLayout(charts);
    charts->setContentsMargins(0,0,0,0);
    stack->addWidget(comparison,3);
    berSymbols_=new CourseSymbols("ber");
    stack->addWidget(berSymbols_,3);
    berSymbols_->hide();
    connect(symbols,&QPushButton::toggled,comparison,&QWidget::setHidden);
    connect(symbols,&QPushButton::toggled,berSymbols_,&QWidget::setVisible);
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
    berTable_->setObjectName("berPoints");
    connect(berTable_,&QTableWidget::currentCellChanged,this,[this](int row) {
        if (row<0 || row>=int(sweep_.points.size())) return;
        if (row==sweep_.capturedRow) berSymbols_->showCapture(sweep_.capture);
        else berSymbols_->selectPoint(sweep_.config,sweep_.points[row]);
    });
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
    sweepNote_->setText(QStringLiteral("正在计算 %1 个参数组合…").arg(rates.size() * levels.size()));
    setStatus(QStringLiteral("正在扫描 Eb/N₀…"));
    repeatSweep_ = std::make_shared<std::atomic_bool>(false);
    instrument_->clear(psk::SignalSource::ber);
    const int selected=std::clamp(berTable_->currentRow(),0,int(rates.size()*levels.size())-1);
    sweepWatcher_.setFuture(QtConcurrent::run([selected,config, rates, count, monitor=instrument_, repeat=repeatSweep_] {
        SweepResult result;
        result.capturedRow=selected;
        result.config = config;
        result.config.channel.noise = true;
        try {
            std::uint64_t point = 0;
            result.points = psk::sweep(config, rates, levels, count, [&](const psk::Run& run) {
                if (repeat->load()) return false;
                if (int(point)==selected) result.capture=std::make_shared<CourseCapture>(run);
                monitor->observeRun(run, ++point, std::chrono::system_clock::now(), true);
                return true;
            });
        } catch (const std::exception& error) {
            result.error = QString::fromUtf8(error.what());
            diagnostics::simulationFailure("ber", result.error, result.config, static_cast<int>(count), rates.size() > 1);
        }
        return result;
    }));
}

void Window::showSweep()
{
    sweepButton_->setEnabled(true);
    const bool restart = repeatSweep_ && repeatSweep_->load();
    repeatSweep_.reset();
    if (restart) { startSweep(); return; }
    auto result = sweepWatcher_.result();
    if (!result.error.isEmpty()) {
        sweepNote_->setText(result.error);
        setStatus(QStringLiteral("扫描失败"));
        return;
    }
    sweep_ = std::move(result);
    const auto& points = sweep_.points;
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
            if (!point.compared || point.sampleRate != psk::sampleRates[i]) continue;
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
    updateBerSurface();
    berTable_->setRowCount(static_cast<int>(points.size()));
    for (int i = 0; i < static_cast<int>(points.size()); ++i) {
        const auto& point = points[i];
        const QStringList cells{QString::number(point.sampleRate), pretty(point.ebN0Db), QString::number(point.bits),
            point.compared ? QString::number(point.errors) : "—", point.compared ? pretty(point.ber) : "未判决", point.compared && point.errors == 0 ? pretty(point.zeroErrorUpper95) : QStringLiteral("—"),
            QString::number(point.milliseconds, 'f', 2)};
        for (int j = 0; j < cells.size(); ++j) {
            auto* item = new QTableWidgetItem(cells.at(j));
            item->setTextAlignment(Qt::AlignCenter);
            berTable_->setItem(i, j, item);
        }
    }
    if (sweep_.capture) {
        const QSignalBlocker block(berTable_);
        berTable_->setCurrentCell(sweep_.capturedRow,0);
        berSymbols_->showCapture(sweep_.capture);
    }
    sweepNote_->setText(QStringLiteral("种子 %1 · 空心点为零次误码的 95% 单侧上限 · 点选下表查看该行完整码元帧")
        .arg(sweep_.config.channel.seed));
    setStatus(QStringLiteral("扫描完成   %1 个实验点   /   链路耗时 %2 ms").arg(points.size()).arg(totalMs, 0, 'f', 1));
}

void Window::updateBerSurface()
{
#ifdef PSKLAB_QT_GRAPHS
    if (sweep_.points.size() <= levels.size() ||
        std::any_of(sweep_.points.begin(),sweep_.points.end(),[](const auto& p){return !p.compared;})) {
        berSurface_->hide();
        return;
    }
    if (!berSurfaceSeries_) {
        auto* layout = new QVBoxLayout(berSurface_);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(4);
        layout->addWidget(new QLabel(QStringLiteral("采样率与 BER 三维对照")));
        auto* widget = new SurfaceWidget;
        layout->addWidget(widget, 1);
        auto* graph = widget->graph.get();
        berSurfaceSeries_ = new QSurface3DSeries;
        berSurfaceSeries_->setDrawMode(QSurface3DSeries::DrawSurfaceAndWireframe);
        graph->addSeries(berSurfaceSeries_);
        widget->updateTheme();
        graph->axisX()->setTitle(QStringLiteral("Eb/N₀ (dB)"));
        graph->axisY()->setTitle(QStringLiteral("log₁₀(BER)"));
        graph->axisZ()->setTitle(QStringLiteral("采样率 (kHz)"));
        for (auto* axis : {graph->axisX(), graph->axisY(), graph->axisZ()}) axis->setTitleVisible(true);
        graph->setCameraPosition(42, 22, 123);
    }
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
    berSurfaceSeries_->dataProxy()->resetArray(std::move(grid));
    berSurface_->show();
#endif
}

void Window::exportCsv()
{
    if ((page_ == 0 && !hasRun()) || (page_ == 1 && sweep_.points.empty())) {
        setStatus(QStringLiteral("请先运行当前实验。"));
        return;
    }
    const bool spectrumStudy = page_ == 0 && labViews_->currentWidget() == spectrumStudyView_;
    const auto name = page_ == 1 ? QStringLiteral("BER.csv")
        : spectrumStudy ? QStringLiteral("PSK-spectral-models.csv") : QStringLiteral("PSK-nodes.csv");
    const auto filename = QFileDialog::getSaveFileName(this, QStringLiteral("导出实验数据"), QDir(outputRoot_).filePath(name),
        QStringLiteral("CSV 文件 (*.csv)"), nullptr, QFileDialog::DontUseNativeDialog);
    if (filename.isEmpty()) return;
    QSaveFile file(filename);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        setStatus(file.errorString());
        return;
    }
    QTextStream out(&file);
    out.setRealNumberPrecision(17);
    const auto radioFields=[](const psk::Radio& radio) {
        return QStringLiteral(",%1,%2,%3,%4,%5")
            .arg(radio.model==psk::Fading::none?"none":radio.model==psk::Fading::rician?"rician":"rayleigh")
            .arg(radio.carrierMHz).arg(radio.speedKmh).arg(radio.kDb).arg(radio.dopplerHz(),0,'g',12);
    };
    const auto firFields=[](const psk::Configuration& cfg) {
        return QString(",%1,%2").arg(cfg.firPath==psk::FirPath::aligned ? "aligned" :
            cfg.firPath==psk::FirPath::causal ? "causal" : "blocked").arg(cfg.firPath==psk::FirPath::blocked ? cfg.blockSize : 0);
    };
    if (spectrumStudy) {
        const auto& run = observations_.run;
        const auto& study = observations_.spectrumStudy;
        const auto sampleCount = run.nodes[static_cast<std::size_t>(psk::Node::modulated)].size();
        const auto write = [&](const char* model, const char* unit, const psk::FrequencySeries& series, int order) {
            for (std::size_t i = 0; i < series.hz.size(); ++i) {
                out << model << ',' << series.hz[i] << ',' << series.value[i] << ',' << unit << ','
                    << run.config.sampleRate << ',' << sampleCount << ',' << run.config.filterOrder << ',' << order << firFields(run.config) << '\n';
            }
        };
        out << "model,frequency_hz,value,unit,fs_hz,frame_samples,fir_order,psk_order,fir_path,fir_block_samples\n";
        write("finite_frame_fft", "normalized_amplitude", study.finiteFrame, static_cast<int>(run.config.modulation));
        write("periodic_extension", "fourier_coefficient_magnitude", study.periodicLines, static_cast<int>(run.config.modulation));
        write("equiprobable_bpsk", "normalized_power_per_hz", study.randomBpskPsd, static_cast<int>(psk::Psk::bpsk));
    } else if (page_ == 1) {
        const auto& cfg = sweep_.config;
        out << "fs_hz,eb_n0_db,bits,errors,ber,zero_error_upper95,ideal_bpsk,elapsed_ms,seed,psk_order,fir_order,filter_method,bandwidth,phase_deg,cfo_hz,delay_symbols,clock_ppm,echo_gain,echo_samples,fade_depth,sync,backend,frame_delay_symbols,course_window_target,sync_mode,step_deg,drift_hz_s,noise_deg_sqrt_ms,pll_kp,pll_ki,fading,rf_mhz,speed_kmh,k_db,doppler_hz,fir_path,fir_block_samples\n";
        for (const auto& p : sweep_.points) {
            out << p.sampleRate << ',' << p.ebN0Db << ',' << p.compared << ',';
            if (p.compared) out << p.errors << ',' << p.ber;
            else out << ',';
            out << ',';
            if (p.compared && p.errors == 0) out << p.zeroErrorUpper95;
            out << ',';
            if (cfg.modulation == psk::Psk::bpsk) out << p.idealBpsk;
            out << ',' << p.milliseconds << ',' << cfg.channel.seed << ',' << static_cast<int>(cfg.modulation)
                << ',' << cfg.filterOrder << ',' << static_cast<int>(cfg.filterMethod) << ',' << cfg.bandwidth
                << ',' << cfg.channel.phaseDegrees << ',' << cfg.channel.frequencyHz << ',' << cfg.channel.delaySymbols
                << ',' << cfg.channel.clockPpm << ',' << cfg.channel.echoGain << ',' << cfg.channel.echoSamples << ','
                << cfg.channel.fadeDepth << ',' << cfg.recoverSync << ',' << (cfg.backend == psk::Backend::cuda ? "CUDA" : "CPU")
                << ',' << cfg.channel.frameDelaySymbols << ',' << cfg.courseWindowTarget
                << ',' << carrierJson(cfg.carrier).value("mode").toString() << ',' << cfg.carrier.jumpDeg
                << ',' << cfg.carrier.driftHzPerS << ',' << cfg.carrier.noiseDeg
                << ',' << cfg.carrier.kp << ',' << cfg.carrier.ki << radioFields(cfg.channel.radio) << firFields(cfg) << '\n';
        }
    } else {
        const auto& run = observations_.run;
        const auto& cfg = run.config;
        const auto settings = QStringLiteral(",%1,%2,%3,%4,%5,%6,%7,%8,%9,%10,%11,%12,%13,%14,%15,%16,%17,%18,%19,%20,%21,%22,%23,%24,%25%26\n")
            .arg(cfg.sampleRate).arg(cfg.filterOrder).arg(static_cast<int>(cfg.filterMethod)).arg(cfg.bandwidth)
            .arg(cfg.courseWindowTarget).arg(static_cast<int>(cfg.modulation)).arg(cfg.channel.noise)
            .arg(cfg.channel.ebN0Db).arg(cfg.channel.seed).arg(cfg.channel.phaseDegrees).arg(cfg.channel.frequencyHz)
            .arg(cfg.channel.delaySymbols).arg(cfg.channel.clockPpm).arg(cfg.channel.echoGain).arg(cfg.channel.echoSamples)
            .arg(cfg.channel.fadeDepth).arg(cfg.recoverSync).arg(cfg.backend == psk::Backend::cuda ? "CUDA" : "CPU")
            .arg(cfg.channel.frameDelaySymbols).arg(carrierJson(cfg.carrier).value("mode").toString())
            .arg(cfg.carrier.jumpDeg).arg(cfg.carrier.driftHzPerS).arg(cfg.carrier.noiseDeg)
            .arg(cfg.carrier.kp).arg(cfg.carrier.ki).arg(radioFields(cfg.channel.radio)+firFields(cfg));
        out << "domain,node,index,x,x_unit,i,q,magnitude,phase_deg,target,fs_hz,fir_order,filter_method,bandwidth,course_window_target,psk_order,awgn,eb_n0_db,seed,phase_deg_tx,cfo_hz,delay_symbols,clock_ppm,echo_gain,echo_samples,fade_depth,sync,backend,frame_delay_symbols,sync_mode,step_deg,drift_hz_s,noise_deg_sqrt_ms,pll_kp,pll_ki,fading,rf_mhz,speed_kmh,k_db,doppler_hz,fir_path,fir_block_samples\n";
        for (std::size_t node = 0; node < psk::courseNodeCodes.size(); ++node) {
            const auto& waveform = observations_.waveform(node);
            const auto code = psk::courseNodeCodes[node];
            for (std::size_t i = 0; i < waveform.size(); ++i) {
                out << "time," << code << ',' << i << ',' << 1000.0 * i / cfg.sampleRate << ",ms,"
                    << waveform[i].real() << ',' << waveform[i].imag() << ",,," << settings;
            }
            const auto& bins = observations_.spectrum[node];
            for (std::size_t i = 0; i < bins.hz.size(); ++i) {
                out << "spectrum," << code << ',' << i << ',' << bins.hz[i] << ",Hz,,,"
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
        if (run.erasure!=psk::Erasure::none) {
            out << "erasure,d,0,0,ms," << run.inputRms << ",,,,"
                << (run.erasure==psk::Erasure::noEnergy ? "no_energy" : "no_lock") << settings;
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
