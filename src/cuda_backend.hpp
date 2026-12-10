#pragma once

#include "psklab/dsp.hpp"

namespace psk::gpu {

std::string device();
void resetPeak();
std::size_t peak();
void transform(Signal& signal, bool inverse);
Signal convolve(const Signal& signal, const std::vector<double>& taps);
void mix(Signal& signal, double radians, double phase, bool downconvert);
void noise(Signal& signal, double deviation, std::uint64_t seed, bool complexNoise);
std::size_t errors(const Bits& expected, const Bits& actual);

} // namespace psk::gpu
