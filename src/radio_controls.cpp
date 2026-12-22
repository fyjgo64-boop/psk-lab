#include "radio_controls.hpp"
#include "carrier_report.hpp"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

void ChannelProfile::apply(psk::LinkConfig& link) const
{
    link.seed=path.seed;
    link.noise=path.noise;
    link.sampleSnrDb=packetSnr;
    link.echoGain=path.echoGain;
    link.echoSamples=path.echoSamples;
    link.fadeDepth=path.fadeDepth;
    link.delaySymbols=path.delaySymbols;
    link.frameDelaySymbols=path.frameDelaySymbols;
    link.radio=path.radio;
    link.carrier=carrier;
}

FadingControls::FadingControls(QWidget* parent) : QWidget(parent)
{
    auto* stack=new QVBoxLayout(this);
    stack->setContentsMargins(0,0,0,0);
    stack->setSpacing(5);
    auto* row = new QHBoxLayout;
    stack->addLayout(row);
    row->setContentsMargins(0,0,0,0);
    row->setSpacing(7);
    row->addWidget(new QLabel(QStringLiteral("移动衰落")));
    model_ = new QComboBox;
    model_->setObjectName("radioModel");
    model_->addItems({QStringLiteral("关闭"),QStringLiteral("瑞利 · 无直射"),QStringLiteral("莱斯 · 有直射")});
    model_->setToolTip(QStringLiteral("在回波之后、白噪声之前叠加复增益。关闭时保留原链路参数。"));
    row->addWidget(model_, 2);
    const auto field = [&](const QString& name, double lo, double hi, double initial, const QString& suffix) {
        row->addWidget(new QLabel(name));
        auto* spin = new QDoubleSpinBox;
        spin->setDecimals(1);
        spin->setRange(lo,hi);
        spin->setSuffix(suffix);
        spin->setValue(initial);
        spin->setKeyboardTracking(false);
        row->addWidget(spin, 1);
        return spin;
    };
    const psk::Radio defaults;
    frequency_ = field(QStringLiteral("射频"),100,6000,defaults.carrierMHz," MHz");
    frequency_->setObjectName("radioMHz");
    frequency_->setToolTip(QStringLiteral("只用于计算多普勒频移，不改变复基带采样率。"));
    speed_ = field(QStringLiteral("速度"),0,500,defaults.speedKmh," km/h");
    speed_->setObjectName("radioSpeed");
    k_ = field("K",-20,40,defaults.kDb," dB");
    k_->setObjectName("radioK");
    k_->setToolTip(QStringLiteral("莱斯直射功率与散射平均功率之比。"));
    auto* fd = new QLabel;
    fd->setObjectName("muted");
    fd->setMinimumWidth(114);
    row->addWidget(fd);
    const auto refresh = [this,fd] {
        const auto r = settings();
        speed_->setEnabled(r.model != psk::Fading::none);
        frequency_->setEnabled(speed_->isEnabled());
        k_->setEnabled(r.model == psk::Fading::rician);
        fd->setText(QStringLiteral("最大频移 %1 Hz").arg(r.dopplerHz(),0,'f',1));
        if (!restoring_ && changed) changed();
    };
    connect(model_, &QComboBox::currentIndexChanged, this, refresh);
    for (auto* spin : {frequency_, speed_, k_}) connect(spin, &QDoubleSpinBox::valueChanged, this, refresh);
    refresh();
}

void FadingControls::restore(const psk::Radio& r)
{
    restoring_=true;
    model_->setCurrentIndex(int(r.model));
    frequency_->setValue(r.carrierMHz);
    speed_->setValue(r.speedKmh);
    k_->setValue(r.kDb);
    restoring_=false;
}

void RadioControls::restore(const ChannelProfile& profile)
{
    if (!profile.full()) {
        // A sidebar edit must not overwrite an unrelated per-page adjustment.
        if (profile.change==ChannelProfile::Change::noise) profile_.path.noise=profile.path.noise;
        if (profile.change==ChannelProfile::Change::seed) profile_.path.seed=profile.path.seed;
        if (profile.change==ChannelProfile::Change::mode) {
            auto sync=carrier_->settings();
            sync.mode=profile.carrier.mode;
            carrier_->restore(sync);
            profile_.path.delaySymbols=profile.path.delaySymbols;
            profile_.path.frameDelaySymbols=profile.path.frameDelaySymbols;
        }
        return;
    }
    profile_=profile;
    fading_->restore(profile.path.radio);
    carrier_->restore(profile.carrier);
}

void RadioControls::configure(psk::LinkConfig& link) const
{
    profile_.apply(link);
    link.radio=fading_->settings();
    link.carrier=carrier_->settings();
}

RadioControls::RadioControls(QWidget* parent) : QWidget(parent)
{
    auto* stack=new QVBoxLayout(this);
    stack->setContentsMargins(0,0,0,0);
    stack->setSpacing(5);
    fading_=new FadingControls;
    stack->addWidget(fading_);
    fading_->changed=[this]{if(changed) changed();};
    carrier_=new CarrierControls;
    stack->addWidget(carrier_);
    carrier_->changed=[this]{if(changed) changed();};
}

CarrierControls::CarrierControls(QWidget* parent) : QWidget(parent)
{
    auto* stack=new QVBoxLayout(this);
    stack->setContentsMargins(0,0,0,0);
    stack->setSpacing(5);
    auto* main=new QHBoxLayout;
    stack->addLayout(main);
    main->addWidget(new QLabel(QStringLiteral("载波同步")));
    sync_=new QComboBox;
    sync_->setObjectName("carrierMode");
    for(auto mode:{psk::SyncMode::ideal,psk::SyncMode::open,psk::SyncMode::closed})
        sync_->addItem(carrierModeLabel(mode));
    main->addWidget(sync_,2);
    const auto spin=[](QHBoxLayout* layout,const char* name,const QString& caption,const QString& unit,
                       double lo,double hi,double step,int decimals=1,double initial=0.) {
        auto* field=new QDoubleSpinBox;
        field->setObjectName(name);
        field->setDecimals(decimals);
        field->setRange(lo,hi);
        field->setSingleStep(step);
        field->setSuffix(unit);
        field->setValue(initial);
        field->setKeyboardTracking(false);
        layout->addWidget(new QLabel(caption));
        layout->addWidget(field,1);
        return field;
    };
    hz_=spin(main,"carrierHz",QStringLiteral("频偏")," Hz",-1e6,1e6,500);
    phase_=spin(main,"carrierPhase",QStringLiteral("初相"),"°",-360,360,5);
    jump_=spin(main,"carrierJump",QStringLiteral("包内相跳"),"°",-180,180,5);
    jump_->setToolTip(QStringLiteral("每包在 8 个数据符号后施加持续相位阶跃。可用 65° 观察失锁和重捕获。"));
    auto* more=new QPushButton(QStringLiteral("环路参数"));
    more->setObjectName("carrierMore");
    more->setCheckable(true);
    main->addWidget(more);
    auto* advanced=new QWidget;
    auto* fine=new QHBoxLayout(advanced);
    fine->setContentsMargins(0,0,0,0);
    stack->addWidget(advanced);
    advanced->hide();
    connect(more,&QPushButton::toggled,advanced,&QWidget::setVisible);
    ppm_=spin(fine,"carrierPpm",QStringLiteral("采样钟")," ppm",-1000,1000,5);
    noise_=spin(fine,"carrierNoise",QStringLiteral("相噪")," °/√ms",0,180,.1,2);
    drift_=spin(fine,"carrierDrift",QStringLiteral("频漂")," Hz/s",-1e6,1e6,10);
    kp_=spin(fine,"carrierKp","Kp","",0,1,.01,3,.18);
    ki_=spin(fine,"carrierKi","Ki","",0,.25,.001,4,.014);
    const auto update=[this] {
        for(auto* w:{hz_,phase_,jump_,ppm_,noise_,drift_}) w->setEnabled(sync_->currentIndex()!=0);
        for(auto* w:{kp_,ki_}) w->setEnabled(sync_->currentIndex()==2);
        if(!restoring_ && changed) changed();
    };
    connect(sync_,&QComboBox::currentIndexChanged,this,update);
    for(auto* w:{hz_,phase_,jump_,ppm_,noise_,drift_,kp_,ki_}) connect(w,&QDoubleSpinBox::valueChanged,this,update);
    update();
}

void CarrierControls::restore(const psk::CarrierSettings& c)
{
    restoring_=true;
    sync_->setCurrentIndex(int(c.mode));
    hz_->setValue(c.hz);
    phase_->setValue(c.phaseDeg);
    jump_->setValue(c.jumpDeg);
    ppm_->setValue(c.clockPpm);
    noise_->setValue(c.noiseDeg);
    drift_->setValue(c.driftHzPerS);
    kp_->setValue(c.kp);
    ki_->setValue(c.ki);
    restoring_=false;
}

psk::CarrierSettings CarrierControls::settings() const
{
    return {static_cast<psk::SyncMode>(sync_->currentIndex()),hz_->value(),phase_->value(),ppm_->value(),
            noise_->value(),drift_->value(),jump_->value(),kp_->value(),ki_->value()};
}

psk::Radio FadingControls::settings() const
{
    return {static_cast<psk::Fading>(model_->currentIndex()), frequency_->value(), speed_->value(), k_->value()};
}
