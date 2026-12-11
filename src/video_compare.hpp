#pragma once

#include "video_quality.hpp"

#include <QDialog>
#include <QElapsedTimer>
#include <memory>

class QLabel;
class QMediaPlayer;
class QProcess;
class QPushButton;
class QSlider;
class QTemporaryDir;

class VideoCompare final : public QDialog {
public:
    VideoCompare(QString scratchRoot, QWidget* parent);
    ~VideoCompare() override;
    void setOriginal(const QString& path);
    void setRecovered(const QString& path, qint64 sourceOffsetMs = 0);
    void setSegments(const QList<ReceivedSegment>& segments);
    QString activeSegmentPath() const { return recoveryPath_; }

protected:
    void hideEvent(QHideEvent* event) override;

private:
    void clearIndex();
    void loadSegment(int index);
    void updatePosition(qint64 position);
    void seek();
    void alignRecovered(qint64 position, bool force);

    QString scratchRoot_;
    QList<ReceivedSegment> segments_;
    int currentSegment_ = -1;
    QString recoveryPath_;
    qint64 recoveryStartMs_ = 0;
    QString indexedPath_;
    std::unique_ptr<QTemporaryDir> scratch_;
    QMediaPlayer* original_;
    QMediaPlayer* recovered_;
    QProcess* indexer_;
    QWidget* recoveredPane_;
    QLabel* originalStatus_;
    QLabel* recoveredStatus_;
    QLabel* position_;
    QPushButton* play_;
    QSlider* timeline_;
    QElapsedTimer lastAlignment_;
};
