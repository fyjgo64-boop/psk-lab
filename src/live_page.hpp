#pragma once

#include "stream.hpp"
#include "video_quality.hpp"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QWidget>

#include <atomic>
#include <deque>

class CameraCapture;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTimer;

int previewPollIntervalMs(int fps);

class PlaybackBuffer {
public:
    void update(QImage image, const StreamResult& stats);
    QImage take();
    StreamResult stats();
    bool empty();
    std::uint64_t dropped();

private:
    std::mutex mutex_;
    std::deque<QImage> frames_;
    StreamResult stats_;
    std::uint64_t dropped_ = 0;
};

class StreamDisplay final : public QWidget {
public:
    explicit StreamDisplay(QWidget* parent = nullptr);
    void display(QImage image);
    void displayPending(PlaybackBuffer& playback, int fps);
    void reset();
    std::uint64_t presentedFrames() const { return presented_; }
    double framesPerSecond() const;
    void recordPlayback(StreamResult& result, std::uint64_t queueDrops) const;

protected:
    void paintEvent(QPaintEvent*) override;

private:
    QImage image_;
    QElapsedTimer presentation_;
    std::uint64_t presented_ = 0;
    qint64 firstPresentationNs_ = 0;
    qint64 lastPresentationNs_ = 0;
    qint64 longestPresentationGapNs_ = 0;
    bool changed_ = false;
};

class LivePage final : public QWidget {
public:
    LivePage(QString outputRoot, std::function<psk::Configuration()> configuration,
             std::function<void(const QString&)> status, QWidget* parent = nullptr);
    ~LivePage() override;
    bool running() const;
    void requestStop();

private:
    void start();
    void poll();
    void finish(StreamResult result);
    void startQuality();
    void exportReport();
    void showStats(const StreamResult& stats);
    QString suggestedOutput() const;
#ifdef PSKLAB_QT_MULTIMEDIA
    void refreshCameras();
    std::unique_ptr<CameraCapture> camera_;
    QComboBox* cameraDevice_ = nullptr;
#endif

    QString root_;
    std::function<psk::Configuration()> configuration_;
    std::function<void(const QString&)> status_;
    StreamRequest request_;
    StreamResult result_;
    VideoQuality quality_;
    std::shared_ptr<PlaybackBuffer> playback_;
    QFutureWatcher<StreamResult> watcher_;
    QFutureWatcher<VideoQuality> qualityWatcher_;
    std::atomic_bool stop_{false};
    std::atomic_bool stopQuality_{false};
    QElapsedTimer uiRefresh_;
    QTimer* playbackTimer_ = nullptr;
    QComboBox* source_ = nullptr;
    QComboBox* preset_ = nullptr;
    QComboBox* codec_ = nullptr;
    QComboBox* link_ = nullptr;
    QComboBox* sampleRate_ = nullptr;
    QSpinBox* bitrate_ = nullptr;
    QSpinBox* seconds_ = nullptr;
    QDoubleSpinBox* snr_ = nullptr;
    QDoubleSpinBox* echo_ = nullptr;
    QCheckBox* fec_ = nullptr;
    QCheckBox* hwInput_ = nullptr;
    QLineEdit* input_ = nullptr;
    QLineEdit* output_ = nullptr;
    StreamDisplay* image_ = nullptr;
    QTableWidget* metrics_ = nullptr;
    QLabel* state_ = nullptr;
    QPushButton* start_ = nullptr;
    QPushButton* stopButton_ = nullptr;
    QPushButton* qualityButton_ = nullptr;
    QPushButton* exportButton_ = nullptr;
};
