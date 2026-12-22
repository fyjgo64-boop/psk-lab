#pragma once

#include "psklab/link.hpp"

#include <QWidget>
#include <functional>

class QComboBox;
class QDoubleSpinBox;

class CarrierControls final : public QWidget {
public:
    explicit CarrierControls(QWidget* parent=nullptr);
    psk::CarrierSettings settings() const;
    void restore(const psk::CarrierSettings& c);
    std::function<void()> changed;
private:
    bool restoring_=false;
    QComboBox* sync_;
    QDoubleSpinBox *hz_, *phase_, *jump_, *ppm_, *noise_, *drift_, *kp_, *ki_;
};

// Applied as one snapshot. Modulation, FEC, processing backend and sample
// rate belong to the business and must survive a propagation change.
struct ChannelProfile {
    psk::Channel path;
    psk::CarrierSettings carrier;
    double packetSnr=37;
    enum class Change { all, noise, seed, mode } change=Change::all;
    bool full() const { return change==Change::all; }
    void apply(psk::LinkConfig& link) const;
};

class FadingControls final : public QWidget {
public:
    explicit FadingControls(QWidget* parent=nullptr);
    psk::Radio settings() const;
    void restore(const psk::Radio&);
    std::function<void()> changed;
private:
    bool restoring_=false;
    QComboBox* model_;
    QDoubleSpinBox *frequency_, *speed_, *k_;
};

class RadioControls final : public QWidget {
public:
    explicit RadioControls(QWidget* parent=nullptr);
    void restore(const ChannelProfile&);
    void configure(psk::LinkConfig&) const;
    std::function<void()> changed;
private:
    ChannelProfile profile_;
    FadingControls* fading_;
    CarrierControls* carrier_;
};
