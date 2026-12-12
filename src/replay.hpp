#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>

#include <deque>
#include <mutex>

class QWidget;
struct StreamRequest;
struct StreamResult;

namespace diagnostics {

// Owned by exactly one stream segment. Only the display thread supplies pixels.
// The link worker may read the history while later frames are being submitted.
class ReplayHistory {
public:
    explicit ReplayHistory(bool pictures);
    bool beginSample();
    void observe(const StreamResult& result);
    void submitted(qint64 index, qint64 ptsMs, quint64 count, QImage image);
    QJsonArray capture(QJsonObject& details, bool includePictures) const;

private:
    struct Sample {
        QJsonObject state;
        QImage image;
    };
    const bool pictures_;
    QElapsedTimer clock_;
    qint64 nextMs_ = 0;
    mutable std::mutex mutex_;
    QJsonObject counters_;
    QJsonObject latest_;
    std::deque<Sample> history_;
};

// Read-only replay. Never uses media paths, commands or URLs from an imported log.
QWidget* replayPanel(QWidget* parent);
bool importLog(QWidget* panel, const QString& path);

} // namespace diagnostics
