#pragma once

#include "psklab/link.hpp"

#include <QJsonObject>

class QPushButton;
class QWidget;
struct MediaRequest;
struct MediaResult;
struct StreamRequest;
struct StreamResult;

namespace diagnostics {

// One journal per process, one run ID per file transfer or continuous segment.
void initialize();
QString currentLogPath();
QPushButton* logButton(QWidget* parent);
bool openReplay(QWidget& window, const QString& path);
void failure(const char* stage, const QString& message, QJsonObject details = {});
void simulationFailure(const char* stage, const QString& message, const psk::Configuration& config,
                       int bits = 0, bool allRates = false);
void fileFinished(const MediaRequest& request, const MediaResult& result);
void servicesFinished(const MediaRequest& request, const MediaResult& result, qint64 queueDrops, const QString& error);
void streamFinished(const StreamRequest& request, const StreamResult& result);
void streamStartFailed(const StreamRequest& request, const QString& error);
void packetRejected(const MediaRequest& media, const StreamRequest* stream, const psk::LinkConfig& link,
                    quint64 revision, quint32 sequence, bool last, const QByteArray& bytes,
                    const psk::Delivery& delivery, quint64 rejected, qint64 filePosition = -1, qint64 totalBytes = -1);

} // namespace diagnostics
