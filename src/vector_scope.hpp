#pragma once

#include "psklab/constellation.hpp"
#include "psklab/eye.hpp"

#include <QJsonObject>
#include <QWidget>
#include <deque>
#include <functional>

class QComboBox;
class QCheckBox;
class QDoubleSpinBox;
class QSpinBox;
class QLabel;
class QPushButton;
class VectorCanvas;

class VectorScope final : public QWidget {
public:
    using Frame = std::shared_ptr<const psk::SignalSnapshot>;
    struct Clip {
        std::deque<Frame> frames;
        int event = -1;
        int index = -1;
        QString reason;
        int mode=0, order=0, tap=0, axis=0;
    };
    explicit VectorScope(QWidget* parent, bool live);
    void accept(Frame data, int focus = -1);
    void clear();
    void restoreView(const Clip& clip);
    void selectDecision(int index);
    bool armed() const;
    QJsonObject report() const;
    Frame current() const { return data_; }
    std::function<void(Clip)> sendToReplay;
    std::function<void()> pause;
    std::function<void(Frame)> freezeEvent;
private:
    friend class VectorCanvas;
    void rebuild();
    void select(int row);
    void display(Frame data,int focus=-1);
    void updateControls();
    void locateEvent();
    void rearm();
    psk::SignalNode waveformNode() const;
    int order() const;
    Frame data_;
    Clip clip_;
    int replay_ = -1;
    int selected_ = 0;
    psk::VectorStats stats_;
    psk::SampleWindow samples_;
    psk::EyeWindow eye_;
    psk::Spectrum spectrum_;
    std::deque<Frame> persistence_;
    QComboBox *mode_, *order_, *tap_, *trigger_, *axis_;
    QCheckBox *persist_;
    QSpinBox* row_;
    QDoubleSpinBox* limit_;
    QLabel *metrics_, *detail_, *event_;
    QPushButton *locate_, *send_;
    VectorCanvas* canvas_;
};

// Live instruments also cover non-packet experiments such as the passband lab.
// Share immutable captures with M8 without fabricating a packet or a media clock.
QWidget* vectorReplayPage(QWidget* parent, VectorScope& live, std::function<void()> open);
