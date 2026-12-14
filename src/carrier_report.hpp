#pragma once

#include "psklab/carrier.hpp"
#include <QJsonObject>

QString carrierStateLabel(psk::LockState state);
QString carrierModeLabel(psk::SyncMode mode);
QJsonObject carrierJson(const psk::CarrierSettings& c);
psk::CarrierSettings readCarrier(const QJsonValue& value);
QJsonObject carrierTrace(const psk::CarrierReport& result);
QJsonObject carrierSummary(const psk::CarrierHistory& history);
