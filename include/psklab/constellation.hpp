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

struct VectorPoint {
    std::size_t index = 0, bit = 0;
    int order = 0, width = 0, validBits = 0;
    unsigned tx = 0, rx = 0;
    double evm = 0, magnitude = 0, margin = 0;
    std::optional<double> phase;
    bool wrong() const { return tx != rx; }
};

struct VectorStats {
    std::vector<VectorPoint> points;
    std::size_t worst = 0, closest = 0, wrong = 0, phases = 0;
    double referenceRms = 0, evm = 0, magRms = 0, magPeak = 0, phaseRms = 0, phasePeak = 0;
    std::array<int, 24> histogram{};
    double binWidth = 0;
};

VectorStats vectorStats(const SignalSnapshot& data, int order = 0);
double decisionMargin(Complex received, Complex sent, int order);

struct SampleWindow {
    SignalNode source{};
    std::size_t first = 0;
    Signal samples;
};

// Physical samples only. No slicing into symbols, resampling, or missing-data fill.
SampleWindow vectorWindow(const SignalSnapshot& data, std::size_t decision, SignalNode source);

} // namespace psk
