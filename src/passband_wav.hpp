#pragma once

#include "psklab/simulation.hpp"
#include <QString>

namespace passband {
bool writeWav(const QString& path,const psk::Run& run);
QString payloadText(const psk::Telegram& msg);
QString status(const psk::Telegram& msg);
QString decodeWav(const QString& path,psk::PassbandReceiver preset);
}
