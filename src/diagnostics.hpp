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
QPushButton* logButton(QWidget* parent);
void failure(const char* stage, const QString& message, QJsonObject details = {});
void simulationFailure(const char* stage, const QString& message, const psk::Configuration& config,
                       int bits = 0, bool allRates = false);
void fileFinished(const MediaRequest& request, const MediaResult& result);
void streamFinished(const StreamRequest& request, const StreamResult& result);
void streamStartFailed(const StreamRequest& request, const QString& error);
void packetRejected(const MediaRequest& media, const StreamRequest* stream, const psk::LinkConfig& link,
                    quint64 revision, quint32 sequence, bool last, const QByteArray& bytes,
                    const psk::Delivery& delivery, quint64 rejected);

} // namespace diagnostics
