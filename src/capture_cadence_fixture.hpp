#pragma once

#include <QtTypes>

namespace captureCadenceFixture {

constexpr int targetFps = 30;
constexpr int seconds = 8;
constexpr int firstFrame = 6;
constexpr int intervals = 241;

// Model the observed endpoint spans and inject repeatable neighboring-frame jitter.
constexpr qint64 frameStartUs(qint64 frame)
{
    return frame * 7944969 / intervals;
}

constexpr bool shortInterval(qint64 frame)
{
    const auto position = frame - firstFrame;
    return position >= 32 && position % 8 == 0;
}

constexpr qint64 arrivalUs(qint64 frame)
{
    return frameStartUs(frame) - (shortInterval(frame) ? 15500 : 0);
}

constexpr qint64 deviceUs(qint64 frame)
{
    return 1000000 + (frame - firstFrame) * 7999600 / intervals - (shortInterval(frame) ? 14500 : 0);
}

} // namespace captureCadenceFixture
