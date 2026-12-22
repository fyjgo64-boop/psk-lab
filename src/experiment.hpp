#pragma once

#include "media.hpp"
#include "carrier_report.hpp"
#include <QImage>
#include <QJsonObject>
#include <QVector>
#include <QHash>

class QWidget;
class QFile;
struct ChannelProfile;
struct StreamRequest;
struct StreamResult;

namespace m8 {

enum class Mode { light, standard, full, synchronized };
struct Options {
    Mode mode = Mode::light;
    unsigned iqMask = 7;
    int limitMiB = 1024;
    unsigned vectorTrigger = 0; // RMS EVM, symbol mismatch, loss of lock, rejection (bits 0..3).
    double evmLimit = 15;
};
QString directory();
QString latest();
QWidget* recordingControls(QWidget* parent);
Options options(QWidget* parent);
QWidget* workspace(QWidget* parent);
bool applyChannel(QWidget& window,const ChannelProfile& profile);
bool open(QWidget& window, const QString& path, const QString& expectedRun = {});
int checkWorkspace(QWidget& window, const QString& path, const QString& screenshot);
int checkVectors(QWidget& window, const QString& path, const QString& report);
int checkSync(QWidget& window, const QString& log, const QString& report, const QString& sourceFile = {});

QJsonObject radioJson(const psk::Radio& radio);
QJsonObject configJson(const psk::LinkConfig& link);
QJsonObject verdict(const psk::Delivery& frame, bool last);
psk::LinkConfig parseConfig(const QJsonObject& json);
QByteArray iqBytes(const psk::PacketIq& iq);

class Recorder {
public:
    static void start(MediaRequest& media, Options settings, const StreamRequest* stream = nullptr);
    Recorder(const MediaRequest& media, Options settings, const StreamRequest* stream);
    ~Recorder();
    std::shared_ptr<psk::PacketIq> taps() const;
    void packet(const psk::LinkConfig& link, quint64 revision, quint32 sequence, bool last,
                const QByteArray& bytes, const psk::Delivery& result, const std::shared_ptr<psk::PacketIq>& iq,
                double delayMs, qint64 queuedBytes = 0, qint64 sentUs = -1, qint64 retryOf = -1,
                qint64 backoffNs = 0);
    qint64 elapsedUs() const;
    void submission(qint64 index, qint64 ptsMs, quint64 count, const QImage& image);
    void pcm(qint64 ptsMs, QByteArrayView samples, bool input = false);
    void camera(qint64 ptsMs, QByteArrayView pixels, QSize size, bool nv12);
    void action(const QString& name, QJsonObject details = {});
    void metrics(const StreamResult& stats);
    void resources(const QJsonObject& sample);
    bool pictures() const;
    QString liveCopy() const;
    qint64 liveCopyLimit() const;
    QString path() const;
    void finish(const MediaResult& media, const StreamResult* result = nullptr);
private:
    struct State;
    std::unique_ptr<State> s;
};

// Payloads and IQ stay on disk. The only cached media are bounded live-source thumbnails.
struct Row {
    qint64 us = 0, offset = 0;
    int header = 0, bytes = 0, id = 0;
    qint64 pts = -1;
    int packet = -1;
};
struct Record {
    QJsonObject fields;
    QByteArray bytes;
};
struct Archive {
    QString path, error;
    QJsonObject header, summary;
    QVector<Row> packets, frames, sender, original, blocks, audio, decodedAudio, events, stats, resources, source;
    QHash<int, Row> iq;
    QHash<qint64, int> videoBlocks;
    QVector<QByteArray> liveImages;
    static std::shared_ptr<Archive> read(const QString& path);
    Record load(const Row& row, bool body = true) const;
    int packetForFrame(qint64 pts) const;
    int referenceAt(qint64 pts) const;
};

} // namespace m8
