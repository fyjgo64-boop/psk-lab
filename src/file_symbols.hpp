#pragma once

#include "media.hpp"
#include "symbol_cycle.hpp"

#include <QFrame>
#include <QFutureWatcher>

class QComboBox;
class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;
class QTimer;
class TraceCanvas;

// All readouts belong to one immutable frame. The worker never waits for
// playback, and selecting an older capture never changes the RF experiment.
class FileSymbolView final : public QFrame {
public:
    explicit FileSymbolView(QWidget* parent=nullptr,const QString& scope={});
    void start(std::shared_ptr<FileTraceBook> book);
    void refresh(quint64 frames);
    void configure(const psk::LinkConfig& link);
    const FileTraceFrame& current() const { return current_; }
    const psk::SymbolTap* selected() const;
    void clearFeed(const QString& message);
    void receive(const FileTraceFrame& frame,bool force=false);
    SymbolMode mode() const {return static_cast<SymbolMode>(mode_->currentIndex());}
    bool following() const { return mode()!=SymbolMode::frozen; }
    bool tracking() const { return mode()==SymbolMode::track; }
    const FileTraceFrame& newest() const {return newest_;}
    int completedCycles() const {return cycles_;}
    int cursor() const;
    std::function<void()> onPin;
    std::function<void()> onResume;
    int selectedPayloadByte() const;
private:
    void display(FileTraceFrame frame);
    void updateCursor();
    void pin();
    void startCycle();
    void tick();
    void setClock();
    void move(int direction);
    void jump(bool error);
    enum class Target { payload, error, first, last };
    void requestFrame(int index,Target target=Target::payload);
    void position(Target target);
    void fetch();
    std::shared_ptr<FileTraceBook> book_;
    FileTraceFrame current_;
    TraceCanvas* canvas_;
    QPushButton *play_,*error_;
    QComboBox *mode_,*speed_,*tone_;
    QSpinBox *frame_,*bit_;
    QSlider* sample_;
    QLabel *readout_,*count_,*caption_;
    QTimer* timer_;
    QFutureWatcher<FileTraceFrame> lookup_;
    int pending_=-1, loading_=-1;
    Target target_=Target::payload;
    bool external_=false;
    SymbolCycle sweep_;
    int cycles_=0;
    FileTraceFrame newest_;
    std::shared_ptr<FileTraceBook> loadingBook_;
};
