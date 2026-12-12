#include "radio_controls.hpp"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>

RadioControls::RadioControls(QWidget* parent) : QWidget(parent)
{
    auto* row = new QHBoxLayout(this);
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
    frequency_->setToolTip(QStringLiteral("只用于计算多普勒频移，不改变复基带采样率。"));
    speed_ = field(QStringLiteral("速度"),0,500,defaults.speedKmh," km/h");
    speed_->setObjectName("radioSpeed");
    k_ = field("K",-20,40,defaults.kDb," dB");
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
        if (changed) changed();
    };
    connect(model_, &QComboBox::currentIndexChanged, this, refresh);
    for (auto* spin : {frequency_, speed_, k_}) connect(spin, &QDoubleSpinBox::valueChanged, this, refresh);
    refresh();
}

psk::Radio RadioControls::settings() const
{
    return {static_cast<psk::Fading>(model_->currentIndex()), frequency_->value(), speed_->value(), k_->value()};
}
