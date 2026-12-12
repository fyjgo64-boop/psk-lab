#pragma once

#include "psklab/radio.hpp"

#include <QWidget>
#include <functional>

class QComboBox;
class QDoubleSpinBox;

class RadioControls final : public QWidget {
public:
    explicit RadioControls(QWidget* parent = nullptr);
    psk::Radio settings() const;
    std::function<void()> changed;

private:
    QComboBox* model_;
    QDoubleSpinBox *frequency_, *speed_, *k_;
};
