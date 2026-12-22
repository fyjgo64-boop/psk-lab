#pragma once

#include "psklab/simulation.hpp"
#include "symbol_cycle.hpp"

#include <QFutureWatcher>
#include <QWidget>
#include <functional>
#include <memory>

class QSlider;
class QLabel;
class QPushButton;
class QTimer;

// Only the selected scan point needs to retain a complete passband frame.
struct CourseCapture {
    psk::Configuration config;
    std::array<psk::Signal,7> nodes;
    psk::Bits tx,rx;
    psk::Signal decisions;
    std::vector<double> clock;
    int training,sps,width;
    double sigma;
    bool causal;
    bool telegram;
    explicit CourseCapture(const psk::Run& run);
};

class CourseSymbols final : public QWidget {
public:
    explicit CourseSymbols(const QString& scope);
    void showCapture(std::shared_ptr<const CourseCapture> capture);
    void selectPoint(psk::Configuration config,psk::ErrorPoint point);
private:
    using Capture=std::shared_ptr<const CourseCapture>;
    void fetch();
    void accept(Capture capture);
    void showCurrent();
    void resetClock();
    void refresh();
    SymbolMode mode() const {return static_cast<SymbolMode>(mode_->currentIndex());}
    class Scope;
    Scope* scope_;
    QSlider* cursor_;
    QLabel* header_;
    QPushButton* error_;
    QComboBox *mode_,*speed_;
    QTimer* timer_;
    SymbolCycle cycle_;
    Capture latest_;
    QFutureWatcher<Capture> work_;
    std::function<Capture()> pending_;
    quint64 requested_=0,loading_=0;
};
