#pragma once

#include "psklab/observation.hpp"

#include <QJsonObject>
#include <QString>

QString signalSourceCode(psk::SignalSource source);
QString signalSourceName(psk::SignalSource source);
QString signalModeName(psk::SignalMode mode);
QString modulationOrderName(int order);
QString signalNodeCode(psk::SignalNode node);
QString signalNodeName(psk::SignalNode node, psk::SignalMode mode);
QString signalTimestamp(const psk::SignalSnapshot& snapshot);

bool writeSignalSnapshot(const QString& filename, const psk::SignalSnapshot& snapshot,
                         std::uint64_t rendered = 0, const QJsonObject& view = {});
