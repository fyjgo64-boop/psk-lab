#pragma once

#include "psklab/eye.hpp"

#include <QDialog>
#include <functional>

class QLabel;
class QComboBox;
class QCheckBox;
class QPushButton;
class QStackedWidget;
class QTimer;
class Plot;
class VectorScope;
void drawConstellation(Plot& plot, const psk::SignalSnapshot& signal, psk::SignalNode node,
                       const QString& title, bool keepScale, int order = 0);
void drawRecordedSignal(Plot& plot, const psk::SignalSnapshot& signal, int view,
                        psk::SignalNode node, const QString& title, bool keepScale);

class SignalPanel final : public QDialog {
public:
    SignalPanel(std::shared_ptr<psk::SignalMonitor> monitor, QString outputRoot, QWidget* parent = nullptr,
                std::function<std::optional<psk::SignalSource>()> activeSource = {});
    void refresh();
    void inspectDecision(psk::SignalSource source, std::uint64_t sequence, std::size_t index);
    VectorScope* vectors() const { return vectors_; }
    bool exportSnapshot(const QString& filename) const;

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void updateNodes();
    void redraw(bool keepScale);
    void setFrozen(bool frozen);

    const std::shared_ptr<psk::SignalMonitor> monitor_;
    const QString root_;
    const std::function<std::optional<psk::SignalSource>()> activeSource_;
    std::shared_ptr<const psk::SignalSnapshot> snapshot_;
    std::uint64_t rendered_ = 0;
    QComboBox* source_;
    QComboBox* view_;
    QComboBox* node_;
    QComboBox* order_;
    QLabel* details_;
    QLabel* measurements_;
    QLabel* placeholder_;
    QStackedWidget* contents_;
    Plot* plot_;
    VectorScope* vectors_;
    QWidget* eyeBar_;
    QComboBox* eyeAxis_;
    QCheckBox* eyeReconstruct_;
    QCheckBox* eyePersist_;
    QCheckBox* eyeCompare_;
    QLabel* eyeStats_;
    Plot* beforePlot_;
    psk::EyeWindow eye_, before_;
    Plot* lockPlot_;
    QLabel* lockEvents_;
    psk::CarrierHistory history_;
    QPushButton* freeze_;
    QPushButton* export_;
    QTimer* timer_;
};
