#pragma once

#include "psklab/link.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUuid>

#include <functional>

enum class VideoCodec { passthrough, hevc, av1 };
namespace m8 { class Recorder; }

// Empty optional outputs are ignored. Read-only inputs may refer to the same file.
bool checkOutputPaths(const QStringList& inputs, const QStringList& outputs);

struct MediaRequest {
    QString input;
    QString output;
    VideoCodec codec = VideoCodec::passthrough;
    int videoHeight = 0;
    int videoFps = 0;
    double videoSeconds = 0;
    psk::LinkConfig link;
    std::shared_ptr<psk::SignalMonitor> instrument;
    QString runId = QUuid::createUuid().toString(QUuid::Id128);
    std::shared_ptr<m8::Recorder> experiment;
    bool multiplex = false;
};

struct MediaResult {
    QString message;
    QString output;
    QByteArray sha256;
    qint64 sourceBytes = 0;
    qint64 recoveredBytes = 0;
    quint64 frames = 0;
    quint64 dropped = 0;
    quint64 bits = 0;
    quint64 errors = 0;
    quint64 corrections = 0;
    quint64 samples = 0;
    std::size_t gpuBytes = 0;
    std::array<std::size_t, 6> tones{};
    double linkMs = 0;
    double encodeMs = 0;
    double decodeMs = 0;
    int encodedFrames = 0;
    int decodedFrames = 0;
    bool written = false;
    bool decoded = false;
    bool cancelled = false;
};

using TransferProgress = std::function<void(int percent, const QString& phase)>;
using TransferCancelled = std::function<bool()>;
MediaResult transferFile(const MediaRequest& request, const TransferProgress& progress = {},
                         const TransferCancelled& cancelled = {});
bool writeMediaReport(const QString& filename, const MediaRequest& request, const MediaResult& result);
