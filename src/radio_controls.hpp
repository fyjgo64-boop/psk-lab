#pragma once

#include "psklab/radio.hpp"
#include "psklab/carrier.hpp"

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

class RadioControls final : public QWidget {
public:
    explicit RadioControls(QWidget* parent = nullptr);
    psk::Radio settings() const;
    psk::CarrierSettings carrier() const {return carrier_->settings();}
    std::function<void()> changed;

private:
    QComboBox* model_;
    QDoubleSpinBox *frequency_, *speed_, *k_;
    CarrierControls* carrier_;
};
