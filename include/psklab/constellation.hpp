#pragma once

#include "psklab/observation.hpp"

#include <map>

namespace psk {

// Index into the immutable snapshot, not the index within a filtered trace.
struct ConstellationPoint {
    std::size_t decision;
    Complex value;
};

struct Constellation {
    std::map<int, std::vector<ConstellationPoint>> groups;
    std::size_t count = 0;
    std::optional<double> nominalEvmPercent;
};

// Zero selects all modulation orders. Pre-correction probes intentionally
// carry no decision EVM. A missing waveform never falls back to decisions.
Constellation measureConstellation(const SignalSnapshot& data, SignalNode node, int order = 0);

} // namespace psk
