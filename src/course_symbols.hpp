#pragma once

#include "psklab/simulation.hpp"

#include <QWidget>
#include <memory>

class QSlider;
class QLabel;
class QPushButton;

// Keep a bounded window from the real sweep, including the original training
// preamble and the samples needed by the last retained receiver decision.
struct CourseCapture {
    psk::Configuration config;
    std::array<psk::Signal,7> nodes;
    psk::Bits tx,rx;
    psk::Signal decisions;
    std::vector<double> clock;
    int training,sps,width;
    std::size_t total;
    double sigma;
    explicit CourseCapture(const psk::Run& run, std::size_t limit);
};

class CourseSymbols final : public QWidget {
public:
    explicit CourseSymbols(const QString& scope);
    void showCapture(std::shared_ptr<const CourseCapture> capture);
private:
    void refresh();
    class Scope;
    Scope* scope_;
    QSlider* cursor_;
    QLabel* header_;
    QPushButton *play_,*error_;
};
