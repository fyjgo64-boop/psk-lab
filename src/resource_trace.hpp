#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <memory>
#include <QWidget>

class StreamDisplay;
class PlaybackBuffer;
class AvPlayback;
struct StreamRequest;
struct StreamResult;
class QCheckBox;
class QLabel;
class QTableWidget;
class LoadGraph;

namespace resources {

// The rolling measurement is independent of the existing all-run acceptance metrics.
struct Intervals {
    qint64 maxNs = 0;
    qint64 endedNs = 0;
    int gaps = 0;
    qint64 thresholdNs = 50000000;
    void observe(qint64 now, qint64 previous);
    void begin(int fps);
};

class Trace {
public:
    Trace();
    ~Trace();
    // Called from the existing GUI playback loop. Only the worker touches Windows counters.
    bool poll(const StreamRequest& request, PlaybackBuffer& buffer, StreamDisplay& display,
              AvPlayback* audio, bool gateway, StreamResult* final = nullptr);
    const QJsonArray& samples() const;
    bool slowUi() const;
private:
    struct State;
    std::unique_ptr<State> s;
};

class Panel final : public QWidget {
public:
    explicit Panel(bool live);
    bool pingEnabled() const;
    bool reduceRefresh() const;
    void render(const QJsonArray& recent);
private:
    QTableWidget* table_ = nullptr;
    QCheckBox* probe_ = nullptr;
    QCheckBox* protect_ = nullptr;
    QLabel* line_ = nullptr;
    LoadGraph* graph_ = nullptr;
};
QString describe(const QJsonObject& sample);
int check(QWidget& window, const QString& output);
} // namespace resources
