#pragma once

#include "experiment.hpp"
#include <QPointF>
#include <QVector>
#include <atomic>
#include <functional>

struct ChannelProfile;

namespace mux {

enum Service { telemetry, audio, video, bulk, services };
enum class Policy { arrival, roundRobin, realtime };

struct Settings {
    psk::LinkConfig link;
    Policy policy = Policy::realtime;
    int sensorHz = 10;
    int backgroundKbps = 800;
    bool alarm = false;
    bool pcm = true;
    bool picture = true;
    quint64 revision = 0;
};

struct Input {
    QString movie;
    QString dataFile;
    int seconds = 0;   // 0 = manual stop
    std::shared_ptr<psk::SignalMonitor> monitor;
    m8::Options recording;
    bool symbolView = false;
};

struct Counters {
    qint64 offered = 0, dispatched = 0, good = 0, discarded = 0, waiting = 0;
    qint64 bits = 0, errors = 0, bytes = 0, complete = 0, late = 0;
    double delay95 = 0;
};

struct Snapshot {
    std::array<FileTraceFrame,services> symbols;
    FileTraceFrame picturePacket;
    int latestService=-1;
    psk::CarrierHistory carrierHistory;
    std::array<Counters,services> flow;
    Settings settings;
    double now = 0, wall = 0, busy = 0;
    double receivedAt = -1, temperature = 0, memoryMiB = 0, sensorDelay = 0;
    quint32 reading = 0;
    double frameAt = -1;
    QImage frame;
    QVector<QPointF> sensor, gain, pcm;
    QVector<QPointF> density, spectrum;
    double noisePower = 0, expectedPower = 0, noiseSampleRate = 0;
    int noiseCount = 0;
    std::array<QVector<QPointF>,services> delays;
    QString experiment, error, source;
    bool fileDone = false;
};

struct Result {
    Snapshot last;
    QByteArray receivedFile, receivedAudio;
    QByteArray report;
};

// Controls are read on packet boundaries only. No widget runs on the worker.
using ReadSettings = std::function<Settings()>;
using Observer = std::function<void(const Snapshot&)>;
Result simulate(const Input& input, const ReadSettings& settings, const Observer& publish,
                const std::atomic_bool& stop, bool paced = true);
QString describePayload(QByteArrayView packet);
QString serviceName(int service);
QWidget* workspace(const QString& root, std::shared_ptr<psk::SignalMonitor> monitor);
void applyChannel(QWidget& window,const ChannelProfile& profile);
bool running(QWidget& window);
void runSample(QWidget& window);
int checkUi(QWidget& window, const QString& screenshot);
int checkServices(const QString& movie, const QString& destination);

} // namespace mux
