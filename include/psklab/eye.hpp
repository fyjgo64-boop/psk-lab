#pragma once

#include "psklab/observation.hpp"

#include <deque>

namespace psk {

enum class EyeStage { decision, timed, input, transmit };

struct EyeTrace {
    std::uint64_t capture;
    std::size_t symbol;
    double sampleIndex;
    double reference;
    double center;
    std::optional<double> decisionMargin;
    // Incomplete windows still contribute a measured centre, never padded edges.
    std::vector<double> samples;
};

struct EyeMeasurements {
    std::size_t windows = 0, crossings = 0;
    std::optional<double> height, margin, decisionMargin, width, bestOffset, crossing, jitter;
};

// One bounded history per instrument. Every measurement uses the same samples
// as the visible traces. Time measurements are in symbol periods (UI).
class EyeWindow {
public:
    static constexpr std::size_t capacity = 1024;
    void update(const SignalSnapshot& snapshot, EyeStage stage, bool quadrature,
                bool reconstruct, bool persist);
    void clear();
    EyeMeasurements measure() const;
    const std::deque<EyeTrace>& traces() const { return traces_; }
    int pointsPerSymbol() const { return resolution_; }
    int samplesPerSymbol() const { return sps_; }
    EyeStage stage() const { return stage_; }
    bool quadrature() const { return quadrature_; }
    SignalNode tap() const { return tap_; }
    SyncMode syncMode() const { return carrier_.mode; }
private:
    std::deque<EyeTrace> traces_;
    int resolution_ = 0, sps_ = 0, modulation_ = 0;
    double sampleRate_ = 0;
    EyeStage stage_ = EyeStage::decision;
    SignalNode tap_ = SignalNode::rxLowPass;
    bool quadrature_ = false;
    SignalSource source_ = SignalSource::basicPsk;
    SignalMode mode_ = SignalMode::passbandPsk;
    CarrierSettings carrier_;
    std::vector<double> settings_;
    std::uint64_t acquisition_ = 0;
};

} // namespace psk
