#pragma once

#include "media.hpp"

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
    void refresh(quint64 frames, bool finished);
    void configure(const psk::LinkConfig& link);
    const FileTraceFrame& current() const { return current_; }
    const psk::SymbolTap* selected() const;
    void clearFeed(const QString& message);
    void receive(const FileTraceFrame& frame,bool force=false);
    bool following() const { return followFeed_; }
    std::function<void()> onPin;
    std::function<void()> onResume;
    int selectedPayloadByte() const;
private:
    void display(FileTraceFrame frame);
    void updateCursor();
    void pin();
    void move(int direction);
    void jump(bool error);
    enum class Target { payload, error, first, last };
    void requestFrame(int index,Target target=Target::payload);
    void position(Target target);
    void fetch();
    std::shared_ptr<FileTraceBook> book_;
    FileTraceFrame current_;
    TraceCanvas* canvas_;
    QPushButton *follow_,*play_,*error_;
    QComboBox *speed_,*tone_;
    QSpinBox *frame_,*bit_;
    QSlider* sample_;
    QLabel *readout_,*count_,*caption_;
    QTimer* timer_;
    QFutureWatcher<FileTraceFrame> lookup_;
    int pending_=-1, loading_=-1;
    Target target_=Target::payload;
    bool finished_=false;
    bool external_=false,followFeed_=true;
    FileTraceFrame newest_;
    std::shared_ptr<FileTraceBook> loadingBook_;
};
