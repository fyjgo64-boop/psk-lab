#pragma once

#include "psklab/simulation.hpp"
#include <QWidget>

class Plot;
class QLabel;
class QComboBox;
class QSlider;
class QSpinBox;
class QTableWidget;

class FirInspector final : public QWidget {
public:
    explicit FirInspector(const QString& outputRoot);
    void inspect(const psk::Run& run);
    bool save(const QString& path) const;
private:
    void showEvent(QShowEvent* event) override;
    void changeStage();
    void refresh();
    const psk::Run* run_=nullptr;
    const psk::Signal *input_=nullptr,*full_=nullptr,*next_=nullptr;
    const std::vector<double>* taps_=nullptr;
    QComboBox *stage_,*axis_;
    QSlider* slider_;
    QSpinBox* index_;
    QTableWidget* table_;
    QLabel *lengths_,*sum_;
    Plot* plot_;
    bool pending_=false;
};
