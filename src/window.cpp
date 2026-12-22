#include "window.hpp"
#include "continuous_page.hpp"
#include "course_symbols.hpp"
#include "fir_inspector.hpp"
#include "passband_wav.hpp"
#include "services.hpp"
#include "experiment.hpp"
#include "diagnostics.hpp"
#include "live_page.hpp"
#include "signal_panel.hpp"
#include "vector_scope.hpp"
#include <QTabWidget>
#include "signal_report.hpp"
#include "eye_plot.hpp"

#include <QButtonGroup>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QIntValidator>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QSaveFile>
#include <QScrollArea>
#include <QShortcut>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace {

const QColor teal("#4addcd");
const QColor blue("#8aa9ff");
const QColor amber("#f1b777");

const QStringList nodeNames{QStringLiteral("数字基带"), QStringLiteral("发送低通"), QStringLiteral("PSK 调制"),
    QStringLiteral("信道输出"), QStringLiteral("接收带通"), QStringLiteral("相干解调"), QStringLiteral("接收低通"),
    QStringLiteral("判决重建"), QStringLiteral("白噪声")};

QLabel* label(const QString& name, const char* role = "")
{
    auto* item = new QLabel(name);
    item->setObjectName(QString::fromLatin1(role));
    return item;
}

QPushButton* button(const QString& name, const char* role = "")
{
    auto* item = new QPushButton(name);
    item->setObjectName(QString::fromLatin1(role));
    item->setCursor(Qt::PointingHandCursor);
    return item;
}

QWidget* panel(const char* role = "panel")
{
    auto* widget = new QFrame;
    widget->setObjectName(QString::fromLatin1(role));
    return widget;
}

QHBoxLayout* row(int gap = 8)
{
    auto* layout = new QHBoxLayout;
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(gap);
    return layout;
}

QDoubleSpinBox* number(double minimum, double maximum, double step, double value, const QString& suffix = {}, int decimals = 2)
{
    auto* spin = new QDoubleSpinBox;
    spin->setRange(minimum, maximum);
    spin->setDecimals(decimals);
    spin->setSingleStep(step);
    spin->setValue(value);
    spin->setSuffix(suffix);
    spin->setKeyboardTracking(false);
    return spin;
}

QPushButton* choice(QButtonGroup* group, const QString& title, int index, const char* role = "select")
{
    auto* item = button(title, role);
    item->setCheckable(true);
    group->addButton(item, index);
    if (index == 0) item->setChecked(true);
    return item;
}

QString modulationName(psk::Psk modulation)
{
    switch (modulation) {
    case psk::Psk::bpsk: return QStringLiteral("BPSK");
    case psk::Psk::qpsk: return QStringLiteral("QPSK");
    case psk::Psk::psk8: return QStringLiteral("8PSK");
    }
    return {};
}

QString asBits(const psk::Bits& bits)
{
    QString text;
    for (std::size_t i = 0; i < bits.size(); ++i) {
        if (i > 0 && i % 4 == 0) text += QStringLiteral("   ");
        text += bits[i] ? QLatin1Char('1') : QLatin1Char('0');
    }
    return text;
}

QVector<QPointF> xy(const std::vector<double>& x, const std::vector<double>& y)
{
    QVector<QPointF> points;
    points.reserve(static_cast<qsizetype>(y.size()));
    for (std::size_t i = 0; i < y.size(); ++i) points.emplace_back(x[i], y[i]);
    return points;
}

QVector<QPointF> waveform(const psk::Signal& signal, double milliseconds, bool quadrature = false)
{
    QVector<QPointF> points;
    points.reserve(static_cast<qsizetype>(signal.size()));
    for (std::size_t i = 0; i < signal.size(); ++i) {
        points.emplace_back(i * milliseconds, quadrature ? signal[i].imag() : signal[i].real());
    }
    return points;
}

bool iqPlot(const psk::Configuration& config, int node)
{
    const auto code = psk::courseNodeCodes[node];
    const bool baseband = code == 's' || code == 'b' || code == 'r';
    const bool mixed = code == 'f' || code == 'g';
    return (baseband && config.modulation != psk::Psk::bpsk)
        || (mixed && (config.modulation != psk::Psk::bpsk || config.recoverSync));
}

QPixmap mark()
{
    QPixmap badge(42, 42);
    badge.fill(Qt::transparent);
    QPainter p(&badge);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor("#143841"));
    p.drawRoundedRect(badge.rect(), 10, 10);
    p.setPen(QPen(teal, 2.25, Qt::SolidLine, Qt::RoundCap));
    QPainterPath sine;
    sine.moveTo(7, 21);
    sine.cubicTo(12, 21, 13, 11, 17, 11);
    sine.cubicTo(23, 11, 21, 31, 27, 31);
    sine.cubicTo(31, 31, 31, 21, 35, 21);
    p.drawPath(sine);
    return badge;
}

} // namespace

Window::Window(QWidget* parent) : QMainWindow(parent), gpuName_(QString::fromStdString(psk::cudaDevice()))
{
    setWindowTitle(QStringLiteral("PSK Lab · 数字通信系统仿真平台"));
    setWindowIcon(QIcon(mark()));
    resize(1430, 940);
    setMinimumSize(1050, 735);
    outputRoot_ = QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(QStringLiteral("results"));
    QDir().mkpath(outputRoot_);

    auto* central = new QWidget;
    central->setObjectName(QStringLiteral("shell"));
    auto* outer = new QVBoxLayout(central);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    setCentralWidget(central);

    auto* top = panel("top");
    auto* topLine = new QHBoxLayout(top);
    topLine->setContentsMargins(21, 13, 24, 13);
    topLine->setSpacing(12);
    auto* logo = label({});
    logo->setPixmap(mark());
    topLine->addWidget(logo);
    auto* brand = new QVBoxLayout;
    brand->setSpacing(1);
    brand->addWidget(label(QStringLiteral("PSK Lab"), "brand"));
    brand->addWidget(label(QStringLiteral("数字通信系统仿真平台"), "muted"));
    topLine->addLayout(brand);
    topLine->addSpacing(27);
    pages_ = new QButtonGroup(this);
    topLine->addWidget(choice(pages_, QStringLiteral("通带链路"), 0, "nav"));
    topLine->addWidget(choice(pages_, QStringLiteral("误码实验"), 1, "nav"));
    topLine->addWidget(choice(pages_, QStringLiteral("文件传输"), 2, "nav"));
    topLine->addWidget(choice(pages_, QStringLiteral("连续音视频"), 3, "nav"));
    topLine->addWidget(choice(pages_, QStringLiteral("实验复现"), 4, "nav"));
    topLine->addWidget(choice(pages_, QStringLiteral("无线多业务"), 5, "nav"));
    topLine->addStretch();
    auto* instrumentButton = button(QStringLiteral("信号分析"), "signalPanelButton");
    instrumentButton->setCheckable(true);
    instrumentButton->setToolTip(QStringLiteral("显示或收起信号分析（Ctrl+I）"));
    topLine->addWidget(instrumentButton);
    auto* pllButton=button(QStringLiteral("锁相环"),"pllButton");
    pllButton->setToolTip(QStringLiteral("查看载波同步状态与鉴相误差（Ctrl+L）"));
    topLine->addWidget(pllButton);
    signalPanel_ = new SignalPanel(instrument_, outputRoot_, this, [this]() -> std::optional<psk::SignalSource> {
        if (livePage_ && page_==3) return livePage_->signalSource();
        if (page_ == 1) return psk::SignalSource::ber;
        if (page_ == 0 && hasRun()) return observations_.run.carrier.settings.mode == psk::SyncMode::closed
            ? psk::SignalSource::professionalPsk : psk::SignalSource::basicPsk;
        if (page_ == 5) return psk::SignalSource::multiplex;
        return std::nullopt;
    });
    connect(instrumentButton, &QPushButton::toggled, this, &Window::setSignalPanelVisible);
    connect(pllButton,&QPushButton::clicked,this,[this,instrumentButton]{
        if(page_==4) {
            if(auto* tabs=findChild<QTabWidget*>("m8Workspaces")) tabs->setCurrentIndex(0);
            if(auto* plot=workspaces_->currentWidget()->findChild<QComboBox*>("m8Plot")) plot->setCurrentIndex(6);
            return;
        }
        if(!instrumentButton->isChecked()) instrumentButton->click();
        signalPanel_->findChild<QComboBox*>("signalView")->setCurrentIndex(8);
        signalPanel_->raise();
        signalPanel_->activateWindow();
    });
    auto* pllShortcut=new QShortcut(QKeySequence(QStringLiteral("Ctrl+L")),this);
    pllShortcut->setContext(Qt::ApplicationShortcut);
    connect(pllShortcut,&QShortcut::activated,pllButton,&QPushButton::click);
    connect(signalPanel_, &QDialog::finished, instrumentButton, [instrumentButton] { instrumentButton->setChecked(false); });
    auto* instrumentShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+I")), this);
    instrumentShortcut->setContext(Qt::ApplicationShortcut);
    connect(instrumentShortcut, &QShortcut::activated, instrumentButton, &QPushButton::click);
    engine_ = label(gpuName_.isEmpty() ? QStringLiteral("CPU 后端") : QStringLiteral("CPU / CUDA 可用"), "engine");
    engine_->setToolTip(gpuName_);
    topLine->addWidget(engine_);
    outer->addWidget(top);

    auto* body = row(18);
    body->setContentsMargins(18, 16, 18, 10);
    sidebar_ = buildParameters();
    body->addWidget(sidebar_);
    workspaces_ = new QStackedWidget;
    passbandTabs_=new QTabWidget;
    passbandTabs_->setObjectName("passbandWorkspaces");
    passbandTabs_->addTab(buildLab(),"指导书与单帧对照");
    passbandTabs_->addTab(continuousPage(outputRoot_),"工程模式 · 连续 BPSK");
    workspaces_->addWidget(passbandTabs_);
    workspaces_->addWidget(buildBer());
    workspaces_->addWidget(buildMedia());
    livePage_ = new LivePage(outputRoot_, [this] { return configuration(); }, [this](const QString& message) {
        setStatus(message);
        if (closeWhenIdle_) close();
    }, instrument_);
    auto* liveScroll=new QScrollArea;
    liveScroll->setFrameShape(QFrame::NoFrame);
    liveScroll->setWidgetResizable(true);
    liveScroll->setWidget(livePage_);
    workspaces_->addWidget(liveScroll);
    auto* replay=new QTabWidget;
    replay->setObjectName("m8Workspaces");
    replay->addTab(m8::workspace(replay),"分组与媒体");
    replay->addTab(vectorReplayPage(replay,*signalPanel_->vectors(),[this,replay]{
        signalPanel_->close();
        selectPage(4);
        replay->setCurrentIndex(1);
    }),"仪器快照");
    workspaces_->addWidget(replay);
    auto* services=mux::workspace(outputRoot_,instrument_);
    workspaces_->addWidget(services);
    connect(services->findChild<QPushButton*>("serviceChannelSettings"),&QPushButton::clicked,this,&Window::editChannel);
    body->addWidget(workspaces_, 1);
    outer->addLayout(body, 1);

    auto* bottom = panel("bottom");
    auto* bottomLine = new QHBoxLayout(bottom);
    bottomLine->setContentsMargins(19, 5, 19, 5);
    status_ = label(QStringLiteral("就绪"), "muted");
    bottomLine->addWidget(status_, 1);
    bottomLine->addWidget(m8::recordingControls(this));
    bottomLine->addWidget(diagnostics::logButton(this));
    bottomLine->addWidget(label(QStringLiteral("Qt %1   /   本机仿真").arg(QString::fromLatin1(qVersion())), "muted"));
    outer->addWidget(bottom);

    connect(pages_, &QButtonGroup::idClicked, this, &Window::selectPage);
    connect(&runWatcher_, &QFutureWatcher<Observations>::finished, this, &Window::showRun);
    connect(&sweepWatcher_, &QFutureWatcher<SweepResult>::finished, this, &Window::showSweep);
    connect(&mediaWatcher_, &QFutureWatcher<MediaResult>::finished, this, &Window::showMedia);
    connect(passbandTabs_,&QTabWidget::currentChanged,this,[this](int i){
        selectPage(0);
        if(i) {
            signalPanel_->hide();
            findChild<QPushButton*>("signalPanelButton")->setChecked(false);
            auto* engineering=passbandTabs_->widget(1);
            if(!engineering->property("initialized").toBool()) {
                engineering->setProperty("initialized",true);
                engineering->findChild<QPushButton*>("continuousVerify")->click();
            }
            setStatus("连续 BPSK 使用独立的采样与载波时钟。指导书与单帧对照保留原有参数和九路波形。");
        } else if(!hasRun() && !runWatcher_.isRunning()) startRun();
    });
    QTimer::singleShot(0, this, [this]{if (!passbandTabs_->currentIndex()) startRun();});
}

QWidget* Window::buildParameters()
{
    auto* side = panel("sidebar");
    side->setFixedWidth(266);
    auto* sections = new QVBoxLayout(side);
    sections->setContentsMargins(16, 14, 16, 15);
    sections->setSpacing(10);
    sections->addWidget(label(QStringLiteral("实验参数"), "section"));

    auto* scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* scrolled = new QWidget;
    auto* stack = new QVBoxLayout(scrolled);
    stack->setContentsMargins(0, 0, 2, 0);
    stack->setSpacing(9);

    auto* form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(7);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    source_=new QComboBox;
    source_->setObjectName("courseSource");
    source_->addItems({"学号 · BCD","报文 · UTF-8","报文 · 十六进制"});
    form->addRow("通带信源",source_);
    id_ = new QLineEdit(QStringLiteral("3199"));
    id_->setObjectName(QStringLiteral("studentId"));
    id_->setMaxLength(4);
    id_->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("[0-9]{4}")), id_));
    id_->setAlignment(Qt::AlignLeft);
    form->addRow(QStringLiteral("学号后四位"), id_);
    message_=new QLineEdit("PSK Lab 你好");
    message_->setObjectName("courseMessage");
    message_->setMaxLength(512);
    message_->setToolTip("输入 1–128 字节。十六进制按两个字符一字节，允许空格。");
    form->addRow("发送报文",message_);
    form->setRowVisible(message_,false);
    modulation_ = new QComboBox;
    modulation_->setObjectName(QStringLiteral("courseModulation"));
    for (const auto modulation : {psk::Psk::bpsk, psk::Psk::qpsk, psk::Psk::psk8}) {
        modulation_->addItem(modulationName(modulation), static_cast<int>(modulation));
    }
    form->addRow(QStringLiteral("调制方式"), modulation_);
    rate_ = new QComboBox;
    rate_->setObjectName(QStringLiteral("courseSampleRate"));
    for (const int fs : psk::sampleRates) rate_->addItem(QStringLiteral("%1 Hz").arg(fs), fs);
    form->addRow(QStringLiteral("采样率"), rate_);
    method_ = new QComboBox;
    method_->addItems({QStringLiteral("频率采样法"), QStringLiteral("Hann 窗"), QStringLiteral("Hamming 窗"),
                       QStringLiteral("Blackman 窗")});
    form->addRow(QStringLiteral("FIR 设计"), method_);
    order_ = new QComboBox;
    for (const int order : psk::filterOrders) order_->addItem(QString::number(order), order);
    order_->setCurrentIndex(order_->count() - 1);
    form->addRow(QStringLiteral("滤波阶数"), order_);
    order_->setObjectName("courseFirOrder");
    firPath_=new QComboBox;
    firPath_->setObjectName("courseFirPath");
    firPath_->addItems({"原题 · 对齐等长","因果 · 全卷积","分块 · 64 点","分块 · 257 点","分块 · 1024 点"});
    firPath_->setToolTip("分块使用重叠相加，块间保留卷积状态，帧尾一次排空。报文使用因果全卷积或分块。");
    form->addRow("FIR 输出",firPath_);
    bandwidth_ = number(0.4, 2, 0.1, 1, QStringLiteral(" ×"));
    form->addRow(QStringLiteral("带宽倍率"), bandwidth_);
    stack->addLayout(form);

    windowTarget_ = new QCheckBox(QStringLiteral("采用指导书窗函数频响"));
    windowTarget_->setChecked(true);
    windowTarget_->hide();
    stack->addWidget(windowTarget_);
    auto* divider = panel("rule");
    divider->setFixedHeight(1);
    stack->addWidget(divider);
    noise_ = new QCheckBox(QStringLiteral("高斯白噪声"));
    noise_->setObjectName("courseNoise");
    noise_->setChecked(true);
    stack->addWidget(noise_);
    auto* channelForm = new QFormLayout;
    channelForm->setContentsMargins(0, 0, 0, 0);
    channelForm->setSpacing(7);
    channelForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    ebN0_ = number(-30, 60, 1, 12, QStringLiteral(" dB"), 1);
    ebN0_->setObjectName("courseEbN0");
    channelForm->addRow(QStringLiteral("Eb/N₀"), ebN0_);
    seed_ = new QSpinBox;
    seed_->setRange(0, 2147483647);
    seed_->setValue(3199);
    seed_->setKeyboardTracking(false);
    channelForm->addRow(QStringLiteral("随机种子"), seed_);
    backend_ = new QComboBox;
    backend_->setObjectName("courseBackend");
    backend_->addItem(QStringLiteral("CPU"));
    if (!gpuName_.isEmpty()) backend_->addItem(QStringLiteral("CUDA"));
    backend_->setToolTip(gpuName_);
    channelForm->addRow(QStringLiteral("计算后端"), backend_);
    courseMode_=new QComboBox;
    courseMode_->setObjectName("courseSyncMode");
    for(auto mode:{psk::SyncMode::ideal,psk::SyncMode::open,psk::SyncMode::closed})
        courseMode_->addItem(carrierModeLabel(mode));
    channelForm->addRow(QStringLiteral("载波同步"),courseMode_);
    connect(courseMode_,&QComboBox::currentIndexChanged,this,[this](int index) {
        courseCarrier_.mode=static_cast<psk::SyncMode>(index);
        publishChannel(ChannelProfile::Change::mode);
        syncChanged();
    });
    stack->addLayout(channelForm);
    channelButton_ = button(QStringLiteral("信道与同步设置"));
    channelButton_->setObjectName(QStringLiteral("channelSettings"));
    channelButton_->setToolTip(QStringLiteral("通带、误码扫描、文件、连续音视频、M8 对照复算和无线多业务共用信道设置。"));
    stack->addWidget(channelButton_);
    stack->addStretch();
    scroll->setWidget(scrolled);
    sections->addWidget(scroll, 1);
    runButton_ = button(QStringLiteral("运行仿真"), "primary");
    runButton_->setObjectName(QStringLiteral("run"));
    runButton_->setProperty("primary", true);
    runButton_->setMinimumHeight(40);
    sections->addWidget(runButton_);
    note_ = label(QStringLiteral("200 Baud / 1000 Hz 载波"), "muted");
    note_->setWordWrap(true);
    sections->addWidget(note_);

    connect(id_, &QLineEdit::textChanged, this, &Window::markChanged);
    connect(id_, &QLineEdit::returnPressed, this, &Window::startRun);
    connect(source_,&QComboBox::currentIndexChanged,this,[this,form](int i){
        form->setRowVisible(id_,i==0);
        form->setRowVisible(message_,i!=0);
        if (i==2 && message_->text()=="PSK Lab 你好") message_->setText("00 50 53 4B FF");
        if (i==1 && message_->text()=="00 50 53 4B FF") message_->setText("PSK Lab 你好");
        if (i && firPath_->currentIndex()==0) {
            QSignalBlocker block(firPath_);
            firPath_->setCurrentIndex(1);
        }
        messageBar_->setVisible(i!=0);
        if (i && randomEye_->isChecked()) randomEye_->setChecked(false);
        randomEye_->setEnabled(!i);
        syncChanged();
    });
    connect(message_,&QLineEdit::textChanged,this,&Window::markChanged);
    connect(message_,&QLineEdit::returnPressed,this,&Window::startRun);
    connect(firPath_,&QComboBox::currentIndexChanged,this,[this](int i){
        if (source_->currentIndex() && !i) {
            firPath_->setCurrentIndex(1);
            setStatus("报文保留完整滤波拖尾。选择学号信源可比较原题的对齐输出。");
            return;
        }
        syncChanged();
    });
    for (auto* combo : {modulation_, rate_, order_, method_, backend_}) {
        connect(combo, &QComboBox::currentIndexChanged, this, &Window::markChanged);
    }
    connect(rate_, &QComboBox::currentIndexChanged, this, [this] {
        note_->setText(rate_->currentData().toInt() == 2000
            ? QStringLiteral("载波位于奈奎斯特频率，通带发生混叠。") : QStringLiteral("200 Baud / 1000 Hz 载波"));
    });
    connect(method_, &QComboBox::currentIndexChanged, this, [this](int index) { windowTarget_->setVisible(index != 0); });
    connect(bandwidth_, &QDoubleSpinBox::valueChanged, this, &Window::markChanged);
    connect(ebN0_, &QDoubleSpinBox::valueChanged, this, [this] {
        if (page_==0 && labViews_->currentWidget()==labSymbols_) syncChanged();
        else markChanged();
    });
    connect(seed_, &QSpinBox::valueChanged, this, [this] {
        publishChannel(ChannelProfile::Change::seed);
        syncChanged();
    });
    connect(noise_, &QCheckBox::toggled, ebN0_, &QDoubleSpinBox::setEnabled);
    connect(noise_, &QCheckBox::toggled, this, [this] {
        publishChannel(ChannelProfile::Change::noise);
        syncChanged();
    });
    connect(windowTarget_, &QCheckBox::toggled, this, &Window::markChanged);
    connect(channelButton_, &QPushButton::clicked, this, &Window::editChannel);
    connect(runButton_, &QPushButton::clicked, this, &Window::startRun);
    return side;
}

QWidget* Window::buildLab()
{
    auto* page = new QWidget;
    auto* column = new QVBoxLayout(page);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(11);
    auto* header = row();
    auto* title = new QVBoxLayout;
    title->setSpacing(2);
    title->addWidget(label(QStringLiteral("通带链路"), "title"));
    subtitle_ = label(QStringLiteral("BPSK  /  频率采样 FIR  /  200 Baud"), "muted");
    title->addWidget(subtitle_);
    header->addLayout(title, 1);
    auto* exportButton = button(QStringLiteral("导出 CSV"));
    exportButton->setObjectName(QStringLiteral("courseExportCsv"));
    auto* snapshot = button(QStringLiteral("保存图表"));
    header->addWidget(exportButton, 0, Qt::AlignVCenter);
    header->addWidget(snapshot, 0, Qt::AlignVCenter);
    column->addLayout(header);
    connect(exportButton, &QPushButton::clicked, this, &Window::exportCsv);
    connect(snapshot, &QPushButton::clicked, this, &Window::saveCharts);

    auto* metrics = row(10);
    const QStringList metricNames{QStringLiteral("发送内容"), QStringLiteral("恢复内容"),
                                  QStringLiteral("位错误 / 总位数"), QStringLiteral("每码元采样数")};
    const std::array<QLabel**, 4> values{&txMetric_, &rxMetric_, &errorMetric_, &lengthMetric_};
    for (std::size_t i = 0; i < values.size(); ++i) {
        auto* tile = panel();
        auto* layout = new QVBoxLayout(tile);
        layout->setContentsMargins(14, 8, 14, 9);
        layout->setSpacing(3);
        layout->addWidget(label(metricNames.at(static_cast<qsizetype>(i)), "muted"));
        auto* value = label(QStringLiteral("—"), i == 1 ? "metricAccent" : "metric");
        *values[i] = value;
        layout->addWidget(value);
        metrics->addWidget(tile, 1);
    }
    column->addLayout(metrics);
    messageBar_=new QWidget;
    auto* detail=new QVBoxLayout(messageBar_);
    detail->setContentsMargins(0,0,0,0);
    auto* bar=row();
    bar->addWidget(new QLabel("报文接收"));
    delivery_=new QLineEdit;
    delivery_->setReadOnly(true);
    delivery_->setObjectName("courseDelivery");
    bar->addWidget(delivery_,1);
    exportWave_=button("保存 d[n] WAV");
    exportWave_->setObjectName("courseWavSave");
    exportWave_->setEnabled(false);
    bar->addWidget(exportWave_);
    auto* decode=button("独立解调 WAV");
    decode->setObjectName("courseWavOpen");
    bar->addWidget(decode);
    detail->addLayout(bar);
    recording_=new QLineEdit;
    recording_->setObjectName("courseRecording");
    recording_->setReadOnly(true);
    recording_->hide();
    detail->addWidget(recording_);
    messageBar_->hide();
    column->addWidget(messageBar_);
    connect(exportWave_,&QPushButton::clicked,this,[this]{
        const auto path=QFileDialog::getSaveFileName(this,"导出本次信道实样点",
            QDir(outputRoot_).filePath("passband.wav"),"单声道 PCM16 (*.wav)",nullptr,QFileDialog::DontUseNativeDialog);
        if (!path.isEmpty()) setStatus(passband::writeWav(path,observations_.run)?
            "已保存信道实样点，按全帧峰值缩放到 PCM16   "+path : "无法保存当前波形");
    });
    connect(decode,&QPushButton::clicked,this,&Window::importRecording);
    connect(&recordingWatcher_,&QFutureWatcher<QString>::finished,this,[this,decode]{
        decode->setEnabled(true);
        recording_->setText(recordingWatcher_.result());
        recording_->setCursorPosition(0);
    });

    auto* selectors = row(6);
    auto* views = new QButtonGroup(this);
    selectors->addWidget(choice(views, QStringLiteral("信号节点"), 0));
    auto* filterView = choice(views, QStringLiteral("滤波器响应"), 1);
    filterView->setProperty("view", QStringLiteral("filters"));
    selectors->addWidget(filterView);
    auto* inspect=choice(views,"FIR 验算",5);
    inspect->setObjectName("courseFirInspector");
    selectors->addWidget(inspect);
    auto* syncView = choice(views, QStringLiteral("星座与同步"), 2);
    syncView->setObjectName("courseSyncView");
    selectors->addWidget(syncView);
    auto* spectrumView = choice(views, QStringLiteral("频谱辨析"), 3);
    spectrumView->setObjectName(QStringLiteral("courseSpectrumStudy"));
    selectors->addWidget(spectrumView);
    auto* chainView=choice(views,QStringLiteral("码元链路"),4);
    chainView->setObjectName("courseSymbols");
    selectors->addWidget(chainView);
    selectors->addStretch();
    selectors->addWidget(label(QStringLiteral("滚轮缩放 · 双击复位"), "muted"));
    column->addLayout(selectors);

    labViews_ = new QStackedWidget;
    labCharts_ = new QWidget;
    auto* charts = new QVBoxLayout(labCharts_);
    charts->setContentsMargins(0, 0, 0, 0);
    charts->setSpacing(8);
    auto* nodes = row(5);
    auto* chain = new QButtonGroup(this);
    for (int i = 0; i < static_cast<int>(psk::courseNodeCodes.size()); ++i) {
        const QString code = QString(QLatin1Char(psk::courseNodeCodes[i]));
        auto* item = choice(chain, QStringLiteral("%1  %2").arg(code, nodeNames.at(i)), i, "node");
        item->setAccessibleName(nodeNames.at(i));
        item->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        nodes->addWidget(item, 1);
        if (i < 7) nodes->addWidget(label(QStringLiteral("›"), "arrow"));
        if (i == 7) nodes->addSpacing(8);
    }
    chain->button(selectedNode_)->setChecked(true);
    charts->addLayout(nodes);
    wave_ = new Plot;
    spectrum_ = new Plot;
    charts->addWidget(wave_, 1);
    charts->addWidget(spectrum_, 1);
    labViews_->addWidget(labCharts_);
    connect(chain, &QButtonGroup::idClicked, this, [this](int node) { selectedNode_ = node; updateWave(); });

    auto* filters = new QWidget;
    auto* filterLayout = new QVBoxLayout(filters);
    filterLayout->setContentsMargins(0, 0, 0, 0);
    filterLayout->setSpacing(8);
    auto* filterBar = row();
    auto* filterGroup = new QButtonGroup(this);
    filterBar->addWidget(choice(filterGroup, QStringLiteral("LPF 低通"), 0));
    filterBar->addWidget(choice(filterGroup, QStringLiteral("BPF 带通"), 1));
    filterBar->addStretch();
    auto* phase = new QCheckBox(QStringLiteral("显示相频响应"));
    filterBar->addWidget(phase);
    filterLayout->addLayout(filterBar);
    impulse_ = new Plot;
    response_ = new Plot;
    filterLayout->addWidget(impulse_, 1);
    filterLayout->addWidget(response_, 1);
    labViews_->addWidget(filters);
    connect(filterGroup, &QButtonGroup::idClicked, this, [this](int filter) { selectedFilter_ = filter; updateFilter(); });
    connect(phase, &QCheckBox::toggled, this, [this](bool visible) { phaseView_ = visible; updateFilter(); });

    auto* sync = new QWidget;
    auto* syncLayout = new QVBoxLayout(sync);
    syncLayout->setContentsMargins(0, 0, 0, 0);
    syncLayout->setSpacing(8);
    syncStatus_ = label({}, "muted");
    syncStatus_->setWordWrap(true);
    auto* syncControls = row(12);
    syncControls->addWidget(syncStatus_, 1);
    randomEye_ = new QCheckBox(QStringLiteral("连续随机码"));
    randomEye_->setObjectName("courseRandomEye");
    randomEye_->setToolTip(QStringLiteral("每 250 ms 仿真一帧 48 个随机码元，逐帧更新噪声。取消后恢复学号。"));
    syncControls->addWidget(randomEye_);
    eyeStage_ = new QComboBox;
    eyeStage_->setObjectName("courseEyeStage");
    addEyeStages(*eyeStage_);
    syncControls->addWidget(eyeStage_);
    eyeAxis_ = new QComboBox;
    eyeAxis_->setObjectName("courseEyeAxis");
    eyeAxis_->addItems({"I","Q"});
    syncControls->addWidget(eyeAxis_);
    acquisitionView_ = new QCheckBox(QStringLiteral("显示前导相关曲线"));
    syncControls->addWidget(acquisitionView_);
    syncLayout->addLayout(syncControls);
    connect(acquisitionView_, &QCheckBox::toggled, this, &Window::updateSync);
    connect(eyeStage_, &QComboBox::currentIndexChanged, this, &Window::updateSync);
    connect(eyeAxis_, &QComboBox::currentIndexChanged, this, &Window::updateSync);
    auto* timer = new QTimer(this);
    timer->setInterval(int(psk::observationInterval.count()));
    connect(timer, &QTimer::timeout, this, [this] {
        if (page_==0 && !runWatcher_.isRunning() && runButton_->isEnabled()) startRun();
    });
    connect(randomEye_, &QCheckBox::toggled, this, [this,timer](bool on) {
        eyeRound_ = 0;
        courseEye_.clear();
        id_->setEnabled(!on);
        if (on) timer->start(); else timer->stop();
        syncChanged();
    });
    connect(labViews_, &QStackedWidget::currentChanged, this, [this](int i) {
        if (i!=2) randomEye_->setChecked(false);
    });
    auto* paired = row();
    constellation_ = new Plot;
    constellation_->setObjectName(QStringLiteral("courseConstellation"));
    constellation_->setToolTip(QStringLiteral("单击实测点，在矢量诊断中查看同一符号的判决、波形和同步。"));
    constellation_->probeSelected=[this](std::size_t i){
        if(!hasRun()) return;
        const auto source=observations_.run.carrier.settings.mode==psk::SyncMode::closed
            ? psk::SignalSource::professionalPsk : psk::SignalSource::basicPsk;
        signalPanel_->findChild<QPushButton*>("signalFreeze")->setChecked(false);
        findChild<QPushButton*>("signalPanelButton")->setChecked(true);
        instrument_->observeRun(observations_.run,runSequence_,lastRunCompleted_);
        signalPanel_->inspectDecision(source,runSequence_,i);
        signalPanel_->raise();
    };
    eye_ = new Plot;
    eye_->setObjectName("courseEye");
    paired->addWidget(constellation_, 1);
    paired->addWidget(eye_, 1);
    syncLayout->addLayout(paired, 3);
    eyeStats_ = label({}, "muted");
    eyeStats_->setWordWrap(true);
    eyeStats_->setToolTip(eyeHelp());
    syncLayout->addWidget(eyeStats_);
    tracking_ = new Plot;
    tracking_->setMinimumHeight(176);
    syncLayout->addWidget(tracking_, 2);
    labViews_->addWidget(sync);

    spectrumStudyView_ = new QWidget;
    auto* study = new QVBoxLayout(spectrumStudyView_);
    study->setContentsMargins(0, 0, 0, 0);
    auto* studyControls = row();
    spectrumModel_ = new QComboBox;
    spectrumModel_->setObjectName(QStringLiteral("courseSpectrumModel"));
    spectrumModel_->addItems({QStringLiteral("单帧 FFT 幅度"), QStringLiteral("周期延拓谱线"), QStringLiteral("等概率随机 BPSK 功率谱")});
    studyControls->addWidget(spectrumModel_);
    studyControls->addStretch();
    study->addLayout(studyControls);
    spectrumStudyPlot_ = new Plot;
    spectrumStudyPlot_->setObjectName(QStringLiteral("courseSpectrumPlot"));
    study->addWidget(spectrumStudyPlot_, 1);
    spectrumExplanation_ = label({}, "muted");
    spectrumExplanation_->setObjectName(QStringLiteral("courseSpectrumExplanation"));
    spectrumExplanation_->setWordWrap(true);
    study->addWidget(spectrumExplanation_);
    connect(spectrumModel_, &QComboBox::currentIndexChanged, this, &Window::updateSpectrumStudy);
    labViews_->addWidget(spectrumStudyView_);
    labSymbols_=new CourseSymbols("course");
    labViews_->addWidget(labSymbols_);
    firInspector_=new FirInspector(outputRoot_);
    labViews_->addWidget(firInspector_);

    column->addWidget(labViews_, 1);
    connect(views, &QButtonGroup::idClicked, labViews_, &QStackedWidget::setCurrentIndex);

    auto* bitBar = panel();
    auto* bits = new QHBoxLayout(bitBar);
    bits->setContentsMargins(13, 7, 13, 7);
    bits->setSpacing(11);
    bits->addWidget(label(QStringLiteral("发送位"), "muted"));
    txBits_ = label(QStringLiteral("—"), "bits");
    bits->addWidget(txBits_, 1);
    bits->addWidget(label(QStringLiteral("接收位"), "muted"));
    rxBits_ = label(QStringLiteral("—"), "bits");
    bits->addWidget(rxBits_, 1);
    column->addWidget(bitBar);
    return page;
}

void Window::publishChannel(ChannelProfile::Change change)
{
    const auto cfg=configuration();
    ChannelProfile profile{cfg.channel,cfg.carrier,commonSnr_,change};
    // Remember inactive offsets so that switching away from ideal restores them.
    profile.path.delaySymbols=channel_.delaySymbols;
    profile.path.frameDelaySymbols=channel_.frameDelaySymbols;
    profile.carrier.hz=channel_.frequencyHz;
    profile.carrier.phaseDeg=channel_.phaseDegrees;
    profile.carrier.clockPpm=channel_.clockPpm;
    const QSignalBlocker snr(packetSnr_),echo(packetEcho_);
    if (profile.full()) {
        packetSnr_->setValue(profile.packetSnr);
        packetEcho_->setValue(profile.path.echoGain);
    }
    packetSnr_->setEnabled(profile.path.noise);
    packetRadio_->restore(profile);
    updateFileLink();
    livePage_->applyChannel(profile);
    mux::applyChannel(*this,profile);
    if (profile.full() && page_==4) m8::applyChannel(*this,profile);
}

void Window::editChannel()
{
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("dialog"));
    dialog.setWindowTitle(QStringLiteral("信道与同步设置 · 全部业务"));
    auto* content = new QVBoxLayout(&dialog);
    content->setContentsMargins(17,17,17,17);
    content->setSpacing(12);
    content->addWidget(label(QStringLiteral("无线传播与载波同步"),"title"));
    auto* fading=new FadingControls;
    fading->restore(channel_.radio);
    content->addWidget(fading);
    auto* columns=new QHBoxLayout;
    columns->setSpacing(24);
    auto* path=new QFormLayout;
    auto* sync=new QFormLayout;
    for (auto* form:{path,sync}) {
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setVerticalSpacing(7);
        columns->addLayout(form,1);
    }
    content->addLayout(columns);
    auto* awgn=new QCheckBox(QStringLiteral("高斯白噪声"));
    awgn->setObjectName("channelNoise");
    awgn->setChecked(noise_->isChecked());
    auto* eb=number(-30,60,1,ebN0_->value()," dB",1);
    auto* snr=number(-30,60,1,commonSnr_," dB");
    snr->setObjectName("channelPacketSnr");
    for (auto* field:{eb,snr}) {
        field->setEnabled(awgn->isChecked());
        connect(awgn,&QCheckBox::toggled,field,&QWidget::setEnabled);
    }
    auto* seed=new QSpinBox;
    seed->setRange(0,2147483647);
    seed->setValue(seed_->value());
    seed->setObjectName("channelSeed");
    auto* echo=number(0,.95,.05,channel_.echoGain);
    echo->setObjectName("channelEcho");
    auto* taps=new QSpinBox;
    taps->setRange(1,80);
    taps->setValue(channel_.echoSamples);
    taps->setSuffix(QStringLiteral(" 样点"));
    taps->setObjectName("channelTaps");
    auto* fade=number(0,.9,.05,channel_.fadeDepth);
    fade->setObjectName("channelFade");
    auto* delay=number(-.48,.48,.05,channel_.delaySymbols," T");
    delay->setObjectName("channelTiming");
    auto* frame=new QSpinBox;
    frame->setObjectName("channelFrameDelay");
    frame->setRange(0,psk::maxFrameDelaySymbols);
    frame->setSuffix(" T");
    frame->setValue(channel_.frameDelaySymbols);
    path->addRow(awgn);
    path->addRow(QStringLiteral("通带 Eb/N₀"),eb);
    path->addRow(QStringLiteral("分组采样 SNR"),snr);
    path->addRow(QStringLiteral("随机种子"),seed);
    path->addRow(QStringLiteral("回波增益"),echo);
    path->addRow(QStringLiteral("回波延时"),taps);
    path->addRow(QStringLiteral("周期衰落深度"),fade);
    path->addRow(QStringLiteral("定时偏移"),delay);
    path->addRow(QStringLiteral("整帧起点偏移"),frame);
    auto* mode=new QComboBox;
    mode->setObjectName("channelMode");
    for(int i=0;i<courseMode_->count();++i) mode->addItem(courseMode_->itemText(i));
    mode->setCurrentIndex(courseMode_->currentIndex());
    auto* phase=number(-360,360,5,channel_.phaseDegrees," °",1);
    phase->setObjectName("channelPhase");
    auto* offset=number(-40,40,1,channel_.frequencyHz," Hz",1);
    offset->setObjectName("channelHz");
    auto* ppm=number(-1000,1000,5,channel_.clockPpm," ppm",1);
    auto* jump=number(-180,180,5,courseCarrier_.jumpDeg," °",1);
    auto* drift=number(-1e6,1e6,1,courseCarrier_.driftHzPerS," Hz/s",1);
    auto* noise=number(0,180,.1,courseCarrier_.noiseDeg," °/√ms",2);
    auto* kp=number(0,1,.01,courseCarrier_.kp,"",3);
    auto* ki=number(0,.25,.001,courseCarrier_.ki,"",4);
    sync->addRow(QStringLiteral("载波同步"),mode);
    sync->addRow(QStringLiteral("载波初相"),phase);
    sync->addRow(QStringLiteral("载波频偏"),offset);
    sync->addRow(QStringLiteral("接收时钟偏差"),ppm);
    sync->addRow(QStringLiteral("第 8 个数据码元后相跳"),jump);
    sync->addRow(QStringLiteral("载波频漂"),drift);
    sync->addRow(QStringLiteral("相位噪声"),noise);
    sync->addRow(QStringLiteral("比例增益 Kp"),kp);
    sync->addRow(QStringLiteral("积分增益 Ki"),ki);
    const auto enable=[=](int index){
        for(auto* field:{phase,offset,ppm,jump,drift,noise,delay}) field->setEnabled(index!=0);
        frame->setEnabled(index!=0);
        kp->setEnabled(index==2);
        ki->setEnabled(index==2);
    };
    connect(mode,&QComboBox::currentIndexChanged,&dialog,enable);
    enable(mode->currentIndex());
    auto* hint=label(QStringLiteral("T 表示本链路的码元周期，OFDM 包含循环前缀。回波延时按各业务采样率换算。\n"
        "误码扫描始终按扫描点加噪。文件、连续音视频和无线多业务从下一未发分组生效。\n"
        "在实验复现页应用时，只修改当前对照复算，原始记录保持不变。"),"muted");
    hint->setWordWrap(true);
    content->addWidget(hint);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("应用到全部业务"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    content->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    if (dialog.exec()!=QDialog::Accepted) return;

    channel_.phaseDegrees=phase->value();
    channel_.frequencyHz=offset->value();
    channel_.delaySymbols=delay->value();
    channel_.frameDelaySymbols=frame->value();
    channel_.clockPpm=ppm->value();
    channel_.echoGain=echo->value();
    channel_.echoSamples=taps->value();
    channel_.fadeDepth=fade->value();
    channel_.radio=fading->settings();
    courseCarrier_={static_cast<psk::SyncMode>(mode->currentIndex()),offset->value(),phase->value(),
        ppm->value(),noise->value(),drift->value(),jump->value(),kp->value(),ki->value()};
    commonSnr_=snr->value();
    const QSignalBlocker a(courseMode_),b(noise_),c(ebN0_),d(seed_);
    courseMode_->setCurrentIndex(mode->currentIndex());
    noise_->setChecked(awgn->isChecked());
    ebN0_->setEnabled(awgn->isChecked());
    ebN0_->setValue(eb->value());
    seed_->setValue(seed->value());
    publishChannel(ChannelProfile::Change::all);
    syncChanged();
    if (page_>=2) setStatus(QStringLiteral("公共信道已应用 · 已提交的分组保留原参数"));
}

psk::Configuration Window::configuration() const
{
    psk::Configuration config;
    config.studentId = id_->text().toStdString();
    config.modulation = static_cast<psk::Psk>(modulation_->currentData().toInt());
    config.sampleRate = rate_->currentData().toInt();
    config.filterOrder = order_->currentData().toInt();
    config.filterMethod = static_cast<psk::FilterMethod>(method_->currentIndex());
    config.bandwidth = bandwidth_->value();
    config.backend = backend_->currentIndex() == 0 ? psk::Backend::cpu : psk::Backend::cuda;
    config.courseWindowTarget = windowTarget_->isChecked();
    const auto path=firPath_->currentIndex();
    config.firPath=path==0 ? psk::FirPath::aligned : path==1 ? psk::FirPath::causal : psk::FirPath::blocked;
    if (path>=2) config.blockSize=std::array<int,3>{64,257,1024}[path-2];
    config.carrier=courseCarrier_;
    config.recoverSync = courseCarrier_.mode==psk::SyncMode::closed;
    config.channel = channel_;
    if(courseCarrier_.mode==psk::SyncMode::ideal) {
        config.channel.phaseDegrees=config.channel.frequencyHz=config.channel.clockPpm=0;
        config.channel.frameDelaySymbols=0;
        config.channel.delaySymbols=0;
    }
    config.carrier.hz = config.channel.frequencyHz;
    config.carrier.phaseDeg = config.channel.phaseDegrees;
    config.carrier.clockPpm = config.channel.clockPpm;
    config.channel.noise = noise_->isChecked();
    config.channel.ebN0Db = ebN0_->value();
    config.channel.seed = static_cast<std::uint64_t>(seed_->value());
    return config;
}

void Window::syncChanged()
{
    markChanged();
    if (repeatSweep_) repeatSweep_->store(true);
    channelSweepPending_=page_!=1 && !repeatSweep_ && !sweep_.points.empty();
    if (page_ == 0 && sourceReady()) {
        if (!runButton_->isEnabled()) repeatRun_ = true;
        else startRun();
    } else if (page_ == 1) {
        // A BER curve must not mix two oscillator settings. Abandon the old
        // scan at a point boundary, and recompute using the latest controls.
        if (!repeatSweep_ && !sweep_.points.empty()) startSweep();
    }
}

void Window::markChanged()
{
    dirty_ = true;
    setStatus(QStringLiteral("参数已修改，图表仍对应上一轮仿真。"));
}

bool Window::sourceReady() const
{
    if (!source_->currentIndex()) return randomEye_->isChecked() || id_->hasAcceptableInput();
    if (source_->currentIndex()==1) {
        const auto bytes=message_->text().toUtf8();
        return !bytes.isEmpty() && bytes.size()<=qsizetype(psk::maxTelegramBytes);
    }
    static const QRegularExpression hex("^[0-9a-fA-F ]+$");
    const auto text=message_->text().remove(' ');
    return hex.match(text).hasMatch() && text.size()%2==0 && text.size()<=qsizetype(2*psk::maxTelegramBytes);
}

void Window::importRecording()
{
    if (recordingWatcher_.isRunning()) return;
    const auto path=QFileDialog::getOpenFileName(this,"仅用录音和当前接收参数解调",outputRoot_,
        "单声道 PCM16 (*.wav)",nullptr,QFileDialog::DontUseNativeDialog);
    if (path.isEmpty()) return;
    auto preset=psk::receiverPreset(configuration());
    findChild<QPushButton*>("courseWavOpen")->setEnabled(false);
    recording_->show();
    recording_->setText("正在独立解调…");
    recordingWatcher_.setFuture(QtConcurrent::run([path,preset]{
        return QString("独立接收 %1 · %2 · %3").arg(QFileInfo(path).fileName(),carrierModeLabel(preset.mode),
                                                   passband::decodeWav(path,preset));
    }));
}

void Window::startRun()
{
    if (runWatcher_.isRunning()) return;
    if (passbandTabs_->currentIndex()==1 && page_==0) return;
    if (passbandTabs_->currentIndex()==1) {
        const QSignalBlocker block(passbandTabs_);
        passbandTabs_->setCurrentIndex(0);
    }
    const bool random = randomEye_->isChecked();
    if (!sourceReady() && source_->currentIndex()) {
        setStatus("请输入 1–128 字节。十六进制请按两个字符一字节输入，允许空格。");
        message_->setFocus();
        return;
    }
    if (!sourceReady()) {
        setStatus(QStringLiteral("请输入四位数字作为学号。"));
        id_->setFocus();
        return;
    }
    // selectPage also refreshes stale course results when returning from a business.
    dirty_ = false;
    selectPage(0);
    runButton_->setEnabled(false);
    setStatus(QStringLiteral("正在运行通带链路…"));
    auto config = configuration();
    config.captureFir=true;
    const auto type=source_->currentIndex();
    const auto bytes=type==2 ? QByteArray::fromHex(message_->text().toLatin1()) : message_->text().toUtf8();
    exportWave_->setEnabled(false);
    delivery_->clear();
    if (random) config.channel.seed += eyeRound_++;
    runWatcher_.setFuture(QtConcurrent::run([config,random,type,bytes] {
        Observations result;
        try {
            const auto payload = random ? psk::randomBits(48 * psk::bitsPerSymbol(config.modulation),
                                                           config.channel.seed ^ 0x1a0427) : psk::Bits{};
            result.run = type ? psk::simulateTelegram(config,std::vector<std::uint8_t>(bytes.begin(),bytes.end()),type==2)
                              : psk::simulate(config,payload);
            result.courseWaveforms = {psk::reconstructedSymbols(result.run), psk::channelNoise(result.run)};
            for (int i = 0; i < static_cast<int>(result.spectrum.size()); ++i) {
                result.spectrum[i] = psk::spectrum(result.waveform(i), config.sampleRate, iqPlot(config, i), config.backend);
            }
            const auto spectrumOfFilter = [&](const std::vector<double>& taps) {
                return psk::spectrum(psk::Signal(taps.begin(), taps.end()), config.sampleRate, false, config.backend, true);
            };
            result.filters[0] = spectrumOfFilter(result.run.lpf);
            result.filters[1] = spectrumOfFilter(result.run.bpf);
            result.spectrumStudy = psk::studyPassbandSpectra(result.run);
        } catch (const std::exception& error) {
            result.error = QString::fromUtf8(error.what());
            diagnostics::simulationFailure("simulation", result.error, config);
        }
        return result;
    }));
}

void Window::showRun()
{
    runButton_->setEnabled(true);
    if (repeatRun_) {
        repeatRun_ = false;
        if (page_ == 0) { startRun(); return; }
    }
    auto result = runWatcher_.result();
    if (!result.error.isEmpty()) {
        setStatus(QStringLiteral("仿真失败  %1").arg(result.error));
        return;
    }
    observations_ = std::move(result);
    const auto& run = observations_.run;
    firInspector_->inspect(run);
    labSymbols_->showCapture(std::make_shared<CourseCapture>(run));
    lastRunCompleted_ = std::chrono::system_clock::now();
    instrument_->observeRun(run, ++runSequence_, lastRunCompleted_);
    const auto& config = run.config;
    const bool random = !run.bcd && !run.telegram;
    txMetric_->setText(random ? QStringLiteral("随机 %1 位").arg(run.sent.size()) : QString::fromStdString(config.studentId));
    rxMetric_->setText(random ? QStringLiteral("判决 %1 位").arg(run.received.size()) : QString::fromStdString(run.recoveredId));
    errorMetric_->setText(QStringLiteral("%1 / %2").arg(run.bitErrors).arg(run.sent.size()));
    if (run.erasure!=psk::Erasure::none) {
        rxMetric_->setText("不可判决");
        errorMetric_->setText("— / 0");
    }
    if (run.telegram) {
        const auto& msg=*run.telegram;
        const auto count=std::min(run.sent.size(),run.received.size());
        const auto bytes=(run.sent.size()-psk::telegramHeaderBits)/14-4;
        txMetric_->setText(QString("%1 B").arg(bytes));
        rxMetric_->setText(msg.status==psk::TelegramStatus::delivered ? QString("%1 B").arg(msg.payload.size()) : "未交付");
        errorMetric_->setText(count ? QString("%1 / %2").arg(run.bitErrors).arg(count) : "无判决");
        auto note=QString("%1 · 修正 %2 码字 · 已判 %3/%4 位")
            .arg(passband::status(msg)).arg(msg.corrected).arg(run.received.size()).arg(run.sent.size());
        if (!msg.payload.empty()) note+=" · "+passband::payloadText(msg);
        delivery_->setText(note);
        delivery_->setToolTip(note);
        delivery_->setCursorPosition(0);
        exportWave_->setEnabled(true);
    } else delivery_->clear();
    lengthMetric_->setText(QString::number(run.samplesPerSymbol));
    const auto displayBits = [](QLabel* dest,const psk::Bits& bits) {
        const auto full = asBits(bits);
        dest->setToolTip(full);
        dest->setText(bits.size() > 16 ? full.left(20) + QStringLiteral("…") : full);
    };
    displayBits(txBits_,run.sent);
    displayBits(rxBits_,run.received);
    subtitle_->setText(QStringLiteral("%1   /   %2 Hz 采样   /   %3 阶 FIR   /   %4")
        .arg(modulationName(config.modulation)).arg(config.sampleRate).arg(config.filterOrder)
        .arg(config.backend == psk::Backend::cuda ? QStringLiteral("CUDA") : QStringLiteral("CPU")));
    updateWave();
    updateFilter();
    updateSync();
    updateSpectrumStudy();
    QString message = QStringLiteral("计算 %1 ms   /   发射 %2 点 · %3 ms   /   种子 %4")
        .arg(run.milliseconds, 0, 'f', 2).arg(run.nodes[2].size()).arg(1000.*run.nodes[2].size()/config.sampleRate,0,'f',2).arg(config.channel.seed);
    if (config.firPath!=psk::FirPath::aligned)
        message+=QString("   /   三级 FIR %1 点 · %2 ms").arg(1.5*config.filterOrder).arg(1500.*config.filterOrder/config.sampleRate,0,'f',4);
    if (config.backend == psk::Backend::cuda) message += QStringLiteral("   /   设备缓冲 %1 KiB").arg(run.gpuBytes / 1024.0, 0, 'f', 1);
    if (config.sampleRate == 2000) {
        message += QStringLiteral("   /   奈奎斯特频率退化");
        if (config.filterOrder % 2 != 0) message += QStringLiteral("，II 型 FIR 在 Nyquist 为零");
    }
    if (run.erasure!=psk::Erasure::none)
        message.prepend(run.erasure==psk::Erasure::noEnergy ? "接收或判决轴能量不足，已擦除，BER 不可用   /   " : "未捕获，BER 不可用   /   ");
    if (dirty_) message += QStringLiteral("   /   参数有待运行的修改");
    setStatus(message);
}

void Window::updateWave()
{
    if (!hasRun()) return;
    const auto& run = observations_.run;
    const auto& signal = observations_.waveform(selectedNode_);
    const auto& bins = observations_.spectrum[selectedNode_];
    if (signal.empty() || bins.hz.size()<2) {
        wave_->setPlot("时域波形","没有可用的接收判决",{}, {}, {});
        spectrum_->setPlot("幅度谱","没有可用的接收判决",{}, {}, {});
        return;
    }
    const bool iq = iqPlot(run.config, selectedNode_);
    const auto code = psk::courseNodeCodes[selectedNode_];
    const auto tag = QStringLiteral("%1[n]  %2").arg(QChar::fromLatin1(code), nodeNames.at(selectedNode_));
    const double step = 1000.0 / run.config.sampleRate;
    QVector<Trace> series{{iq ? QStringLiteral("同相 I") : QStringLiteral("实信号"), teal, waveform(signal, step)}};
    if (iq) series.push_back({QStringLiteral("正交 Q"), blue, waveform(signal, step, true)});
    QString sampleDetail = QStringLiteral("%1   ·   %2 样点   ·   %3 ms")
        .arg(tag).arg(signal.size()).arg(step * signal.size(), 0, 'f', 1);
    if ((code == 'd' || code == 'w') && run.config.channel.noise) {
        sampleDetail += QStringLiteral("   ·   Eb/N₀ %1 dB").arg(run.config.channel.ebN0Db, 0, 'f', 1);
    }
    wave_->setPlot(QStringLiteral("时域波形"), sampleDetail, QStringLiteral("时间 / ms"), QStringLiteral("幅度"), std::move(series));
    QVector<QPointF> points = xy(bins.hz, bins.amplitude);
    const double maximum = *std::max_element(bins.amplitude.begin(), bins.amplitude.end());
    const QRectF bounds(bins.hz.front(), 0, bins.hz.back() - bins.hz.front(), std::max(1e-5, maximum * 1.2));
    spectrum_->setPlot(QStringLiteral("有限记录的幅度谱"), iq ? QStringLiteral("双边 FFT · 复基带")
        : QStringLiteral("单边 FFT · 栅格间隔 %1 Hz").arg(bins.hz[1] - bins.hz[0], 0, 'f', 2),
        QStringLiteral("频率 / Hz"), QStringLiteral("幅度"), {{QStringLiteral("|X(f)|"), blue, std::move(points)}}, bounds);
}

void Window::updateSpectrumStudy()
{
    if (!hasRun()) return;
    const auto& run = observations_.run;
    const auto& study = observations_.spectrumStudy;
    const double rate = run.config.sampleRate;
    const auto samples = run.nodes[static_cast<std::size_t>(psk::Node::modulated)].size();
    const double durationMs = 1000.0 * samples / rate;
    const psk::FrequencySeries* series = &study.finiteFrame;
    QString title = QStringLiteral("单帧调制信号的 FFT 幅度");
    QString summary = QStringLiteral("%1 个样点 · %2 ms · FFT 频点间隔 %3 Hz")
        .arg(samples).arg(durationMs, 0, 'f', 1).arg(rate / study.finiteFrame.hz.size(), 0, 'f', 4);
    QString yLabel = QStringLiteral("归一化幅度");
    QString explanation = QStringLiteral("显示本次发送帧的双边 FFT 幅度（除以原始样点数）。折线连接有限帧 DTFT 的频率采样点，局部尖峰表示有限记录中的频率成分。");
    const int mode = spectrumModel_->currentIndex();
    if (mode == 1) {
        series = &study.periodicLines;
        title = QStringLiteral("同一帧周期延拓的谱线");
        summary = QStringLiteral("重复周期 %1 ms · 谱线间隔 %2 Hz")
            .arg(durationMs, 0, 'f', 1).arg(rate / samples, 0, 'f', 4);
        yLabel = QStringLiteral("级数系数幅度");
        explanation = QStringLiteral("把本次发送帧首尾相接、无限重复。每条竖线是一个傅里叶级数系数的幅度，频率落在重复频率的整数倍处。");
    } else if (mode == 2) {
        series = &study.randomBpskPsd;
        title = QStringLiteral("等概率随机 BPSK 的理论功率谱密度");
        summary = QStringLiteral("独立等概率 ±1 · %1 Hz 采样 · %2 阶发送 FIR")
            .arg(run.config.sampleRate).arg(run.config.filterOrder);
        yLabel = QStringLiteral("归一化功率 / Hz");
        explanation = QStringLiteral("采用当前采样率和发送滤波器，对无限、独立等概率的 BPSK 码流计算时间平均 PSD。曲线给出单位带宽的平均功率，单个频率值有限。");
    }
    if (run.config.sampleRate == 2000) {
        explanation += QStringLiteral(" 此时 ±1000 Hz 载波在奈奎斯特频率重合，双边带折叠。");
        if (mode != 2 && run.config.modulation != psk::Psk::bpsk)
            explanation += QStringLiteral(" 零初相发送时，Q 分量在这些采样点上消失。");
    }
    const double top = std::max(1e-12, 1.12 * *std::max_element(series->value.begin(), series->value.end()));
    Trace trace{{}, mode == 1 ? amber : teal, xy(series->hz, series->value)};
    trace.stems = mode == 1;
    spectrumStudyPlot_->setAccessibleName(title);
    spectrumStudyPlot_->setAccessibleDescription(summary);
    spectrumStudyPlot_->setPlot(title, summary, QStringLiteral("频率 / Hz"), yLabel,
        {std::move(trace)}, QRectF(-rate / 2, 0, rate, top));
    spectrumExplanation_->setText(explanation);
}

void Window::updateFilter()
{
    if (!hasRun()) return;
    const auto& run = observations_.run;
    const bool low = selectedFilter_ == 0;
    const auto& taps = low ? run.lpf : run.bpf;
    const auto& filter = low ? run.lpfSpec : run.bpfSpec;
    const auto& bins = observations_.filters[selectedFilter_];
    const QString name = low ? QStringLiteral("LPF 低通") : QStringLiteral("BPF 带通");
    impulse_->setPlot(QStringLiteral("单位冲激响应"), QStringLiteral("%1   ·   %2 个抽头   ·   群延时 %3 样点")
        .arg(name).arg(taps.size()).arg(filter.order * 0.5, 0, 'f', 1),
        QStringLiteral("抽头序号 n"), QStringLiteral("h[n]"),
        {{QStringLiteral("FIR 系数"), teal, waveform(psk::Signal(taps.begin(), taps.end()), 1), Qt::SolidLine, true}});
    if (phaseView_) {
        auto phase = bins.phase;
        for (std::size_t i = 0; i < bins.amplitude.size(); ++i) {
            if (bins.amplitude[i] < 1e-5) phase[i] = std::numeric_limits<double>::quiet_NaN();
        }
        response_->setPlot(QStringLiteral("相频响应"), QStringLiteral("%1   ·   包裹相位").arg(name),
            QStringLiteral("频率 / Hz"), QStringLiteral("相位 / °"), {{QStringLiteral("∠H(f)"), blue, xy(bins.hz, phase)}},
            QRectF(0, -180, bins.hz.back(), 360));
        return;
    }
    std::vector<double> target;
    for (const auto hz : bins.hz) target.push_back(psk::targetAmplitude(filter, hz));
    const double top = std::max(1.0, *std::max_element(bins.amplitude.begin(), bins.amplitude.end()));
    const auto measured = psk::measureFilter(filter, bins);
    const auto value = [](double number) { return std::isfinite(number) ? QString::number(number, 'f', 1) : QStringLiteral("—"); };
    const QString transitions = low ? value(measured.upperTransitionHz)
        : value(measured.lowerTransitionHz) + QStringLiteral(" / ") + value(measured.upperTransitionHz);
    response_->setPlot(QStringLiteral("幅频响应"), QStringLiteral("%1   ·   通带起伏 %2 dB   ·   阻带衰减 %3 dB   ·   90–10%% 过渡 %4 Hz")
        .arg(name, value(measured.passRippleDb), value(measured.stopRejectionDb), transitions).replace(QStringLiteral("%%"), QStringLiteral("%")),
        QStringLiteral("频率 / Hz"), QStringLiteral("|H(f)|"), {{QStringLiteral("实际"), teal, xy(bins.hz, bins.amplitude)},
            {QStringLiteral("目标"), amber, xy(bins.hz, target), Qt::DashLine}}, QRectF(0, 0, bins.hz.back(), 1.15 * top));
}

void Window::updateSync()
{
    if (!hasRun()) return;
    const auto& run = observations_.run;
    psk::SignalSnapshot snapshot;
    snapshot.captureId = snapshot.sequence = runSequence_;
    psk::observePassband(snapshot, run);
    const bool live = !run.bcd && !run.telegram;
    const auto stage = static_cast<psk::EyeStage>(eyeStage_->currentIndex());
    const auto node = stage == psk::EyeStage::transmit ? psk::SignalNode::txNominal
                    : stage == psk::EyeStage::input ? psk::SignalNode::rxNominal
                    : stage == psk::EyeStage::timed ? psk::SignalNode::timedBeforeCarrier
                    : psk::SignalNode::decision;
    drawConstellation(*constellation_,snapshot,node,QStringLiteral("星座图 · ")+signalNodeName(node,snapshot.mode),live);
    courseEye_.update(snapshot,stage,
                      eyeAxis_->currentIndex()==1,false,live);
    drawEye(*eye_,courseEye_,live);
    const auto metric=[](std::optional<double> v) {
        return v && std::isfinite(*v) ? QString::number(*v,'f',2)+"%" : QString("—");
    };
    const auto evm=QString("判决 EVM    未校正 %1    前导与环路 %2    全帧事后拟合残差 %3")
        .arg(metric(run.rawEvm),metric(run.trainedEvm),metric(run.evmPercent));
    eyeStats_->setText(eyeSummary(courseEye_)+"\n"+evm);
    const auto& lock = run.sync;
    if (run.config.recoverSync) {
        syncStatus_->setText(QStringLiteral("%1   /   相关 %2   /   门限时刻 %3 ms   /   帧偏移 %4 T   /   频偏 %5 Hz   /   定时 %6 T")
            .arg(lock.locked ? QStringLiteral("已捕获") : QStringLiteral("未捕获，未判决"))
            .arg(lock.pilotCorrelation, 0, 'f', 3).arg(lock.locked ? QString::number(lock.acquisitionMs, 'f', 1) : QStringLiteral("—"))
            .arg(lock.frameStartSymbols)
            .arg(lock.frequencyHz, 0, 'f', 2).arg(lock.delaySymbols, 0, 'f', 3));
        if (acquisitionView_->isChecked()) {
            QVector<QPointF> points;
            for (std::size_t i = 0; i < lock.acquisitionCorrelation.size(); ++i) {
                points.emplace_back(i + 20.0, lock.acquisitionCorrelation[i]);
            }
            tracking_->setPlot(QStringLiteral("前导相关度"), QStringLiteral("按捕获位置复算前导累积相关 · 门限 0.68"),
                QStringLiteral("观测至第几个前导码元"), QStringLiteral("归一化相关"),
                {{QStringLiteral("相关"), teal, points}, {QStringLiteral("门限"), amber, {{20, 0.68}, {60, 0.68}}, Qt::DashLine}},
                QRectF(19, 0, 42, 1.05));
            return;
        }
        QVector<QPointF> phase;
        QVector<QPointF> time;
        for (std::size_t i = 0; i < lock.phaseErrorDegrees.size(); ++i) {
            phase.emplace_back(i + 1.0, lock.phaseErrorDegrees[i]);
            time.emplace_back(i + 1.0, lock.timingOffsetSymbols[i] * 100.0);
        }
        tracking_->setPlot(QStringLiteral("同步跟踪"), QStringLiteral("判决导向相位误差与定时环偏移"), QStringLiteral("数据码元"),
            QStringLiteral("° / %T"), {{QStringLiteral("相位误差 °"), blue, phase}, {QStringLiteral("定时偏移 %T"), teal, time}});
    } else {
        syncStatus_->setText(carrierModeLabel(run.carrier.settings.mode)+QStringLiteral(" · 可在信道与同步设置中启用恢复环路"));
        tracking_->setPlot(QStringLiteral("同步跟踪"), QStringLiteral("启用同步恢复后显示跟踪轨迹"), {}, {}, {});
    }
}

bool Window::hasRun() const { return !observations_.run.sent.empty(); }

void Window::openEngineering()
{
    passbandTabs_->setCurrentIndex(1);
}

void Window::selectPage(int page)
{
    page_ = page;
    const bool engineering=page==0 && passbandTabs_->currentIndex()==1;
    sidebar_->setVisible(page != 5 && !engineering);
    for (auto* name:{"signalPanelButton","pllButton"}) {
        auto* control=findChild<QPushButton*>(name);
        control->setVisible(!engineering);
        control->setEnabled(!engineering);
    }
    if (auto* selected = pages_->button(page)) selected->setChecked(true);
    workspaces_->setCurrentIndex(page);
    if (page==0 && !engineering && dirty_ && sourceReady()) {
        if (runButton_->isEnabled()) startRun();
        else repeatRun_=true;
    }
    if (page==1 && channelSweepPending_) {
        channelSweepPending_=false;
        startSweep();
    }
}

void Window::setSignalPanelVisible(bool visible)
{
    if (!visible) {
        signalPanel_->hide();
        return;
    }
    signalPanel_->show();
    signalPanel_->raise();
    signalPanel_->activateWindow();
    if (page_ == 0 && hasRun())
        instrument_->observeRun(observations_.run, runSequence_, lastRunCompleted_);
    signalPanel_->refresh();
}

void Window::setStatus(const QString& message)
{
    status_->setText(status_->fontMetrics().elidedText(message, Qt::ElideRight, std::max(350, width() - 230)));
    status_->setToolTip(message);
}

void Window::saveCharts()
{
    if (!hasRun()) return;
    const auto filename = QFileDialog::getSaveFileName(this, QStringLiteral("保存当前图表"),
        QDir(outputRoot_).filePath(QStringLiteral("PSKLab-charts.png")), QStringLiteral("PNG 图像 (*.png)"), nullptr,
        QFileDialog::DontUseNativeDialog);
    if (!filename.isEmpty()) {
        setStatus(labViews_->currentWidget()->grab().save(filename) ? QStringLiteral("图表已保存  %1").arg(filename)
                                                                   : QStringLiteral("无法保存图表"));
    }
}

void Window::closeEvent(QCloseEvent* event)
{
    if (livePage_ && livePage_->running()) {
        closeWhenIdle_ = true;
        livePage_->requestStop();
        event->ignore();
        return;
    }
    if (mediaWatcher_.isRunning()) {
        closeWhenIdle_ = true;
        cancelMedia_ = true;
        setStatus(QStringLiteral("正在取消文件传输…"));
        event->ignore();
        return;
    }
    signalPanel_->close();
    if (livePage_) livePage_->closePreviews();
    QMainWindow::closeEvent(event);
}

QString labStyle()
{
    return QStringLiteral(R"QSS(
        QWidget { color: #e5eefc; font-size: 13px; }
        QTabWidget#liveStatusTabs::pane, QTabWidget#m8DetailsTabs::pane, QTabWidget#m8Workspaces::pane { background: #112134; border: 1px solid #263c55; }
        QTabWidget#liveStatusTabs QTabBar::tab, QTabWidget#m8DetailsTabs QTabBar::tab, QTabWidget#m8Workspaces QTabBar::tab {
            background: #102033; color: #a9c1dd; padding: 6px 14px; border-bottom: 2px solid #263c55;
        }
        QTabWidget#liveStatusTabs QTabBar::tab:selected, QTabWidget#m8DetailsTabs QTabBar::tab:selected, QTabWidget#m8Workspaces QTabBar::tab:selected {
            color: #60e1d1; background: #172e45; border-bottom: 2px solid #4bdcca;
        }
        QMainWindow, QWidget#shell, QWidget#dialog, QDialog, QScrollArea, QScrollArea > QWidget > QWidget { background: #0b1625; }
        QFrame#top { background: #101f31; border-bottom: 1px solid #25394f; }
        QFrame#bottom { background: #101f31; border-top: 1px solid #25394f; }
        QFrame#panel, QFrame#sidebar { background: #112134; border: 1px solid #263c55; border-radius: 11px; }
        QFrame#sidebar QScrollArea, QFrame#sidebar QScrollArea > QWidget > QWidget { background: #112134; }
        QFrame#rule { background: #263c55; }
        QLabel#brand { font-size: 22px; font-weight: 700; color: #f2f7ff; }
        QLabel#title { font-size: 24px; font-weight: 700; color: #f2f7ff; }
        QLabel#section { font-size: 17px; font-weight: 700; color: #f2f7ff; }
        QLabel#muted { color: #a1b4cb; font-size: 12px; }
        QLabel#metric, QLabel#metricAccent { font-size: 28px; font-weight: 700; color: #eef5ff; }
        QLabel#metricAccent { color: #4addcd; }
        QLabel#arrow { color: #5d7895; font-size: 19px; }
        QLabel#bits { color: #c9e8f2; font-family: Consolas; font-size: 13px; }
        QLabel#engine { color: #8ce8dc; background: #163136; border: 1px solid #245256; border-radius: 8px; padding: 6px 10px; }
        QPushButton { color: #dce8f9; background: #192b42; border: 1px solid #304661; border-radius: 7px; min-height: 28px; padding: 1px 10px; }
        QPushButton:hover { color: #fff; background: #243b54; border-color: #587394; }
        QPushButton:pressed { background: #102438; }
        QPushButton:focus { border-color: #6bbebc; }
        QPushButton:checked { background: #183b44; border-color: #307c7b; color: #97f3e6; }
        QPushButton:disabled { color: #6d829a; border-color: #26384d; background: #172539; }
        QPushButton[primary="true"] { color: #09272a; background: #4addcd; border-color: #4addcd; font-weight: 700; }
        QPushButton[primary="true"]:hover { background: #77f0e1; }
        QPushButton[primary="true"]:disabled { background: #254c53; color: #8eb9bc; border-color: #315b61; }
        QPushButton#nav { background: transparent; border-color: transparent; min-height: 34px; padding: 0 13px; }
        QPushButton#nav:hover { background: #1a2f47; }
        QPushButton#nav:checked { background: #1a3a44; color: #9af3e7; border: 1px solid #2d5057; }
        QPushButton#select { min-height: 27px; }
        QPushButton#node { min-height: 31px; padding: 1px 5px; }
        QLineEdit, QComboBox, QAbstractSpinBox { background: #0c1a2b; border: 1px solid #314763; border-radius: 6px; min-height: 28px; padding: 0 7px; selection-background-color: #326970; }
        QLineEdit:focus, QComboBox:focus, QAbstractSpinBox:focus { border-color: #4ca79f; }
        QLineEdit:disabled, QComboBox:disabled, QAbstractSpinBox:disabled { color: #647c98; }
        QComboBox QAbstractItemView { background: #112134; border: 1px solid #314763; selection-background-color: #28515d; }
        QCheckBox { spacing: 7px; }
        QCheckBox::indicator { width: 14px; height: 14px; }
        QTableWidget { background: #102033; alternate-background-color: #15283e; border: 1px solid #263c55; border-radius: 6px; gridline-color: #273d54; }
        QHeaderView::section { background: #1b3047; color: #bcd0e9; border: 0; padding: 6px 8px; }
        QTableWidget::item:selected { background: #28515d; color: #e5eefc; }
        QProgressBar { background: #0d1b2b; border: 1px solid #2a405a; border-radius: 6px; min-height: 14px; text-align: center; }
        QProgressBar::chunk { background: #297a76; border-radius: 5px; }
        QScrollBar:vertical { background: #112134; width: 8px; }
        QScrollBar::handle:vertical { background: #38506b; border-radius: 3px; min-height: 22px; }
        QScrollBar::add-line, QScrollBar::sub-line { height: 0; width: 0; }
        QToolTip { background: #1b3047; color: #e5eefc; border: 1px solid #395573; }
    )QSS");
}
