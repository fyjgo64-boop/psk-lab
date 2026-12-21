#include "psklab/constellation.hpp"

#include <cmath>

namespace psk {

Constellation measureConstellation(const SignalSnapshot& data, SignalNode node, int order)
{
    const bool fft = node == SignalNode::fftBefore;
    const bool timed = node == SignalNode::timedBeforeCarrier;
    const bool tx = node == SignalNode::txNominal;
    const bool waveform = tx || timed || node == SignalNode::rxNominal;
    if ((fft || node == SignalNode::fftAfter) && !data.fftSize) return {};
    if (waveform && data.fftSize) return {};
    if (!fft && !waveform && node != SignalNode::fftAfter && node != SignalNode::decision) return {};
    const auto* raw = waveform ? data.waveform(tx ? data.shapedNode() : data.preCarrierNode()) : nullptr;
    if (waveform && (!raw || raw->samples.empty())) return {};

    Constellation result;
    std::map<int,int> allocation;
    for (const auto& tone : data.tones) allocation[tone.index] = tone.modulationOrder;
    double error = 0, power = 0;
    for (std::size_t i = 0; i < data.decisions.size(); ++i) {
        const auto& point = data.decisions[i];
        const auto tone = allocation.find(point.tone);
        const int m = tone == allocation.end() ? data.modulationOrder : tone->second;
        if (order && order != m) continue;
        auto observed = fft ? point.beforeEqualization : point.received;
        if (raw) {
            // Same clock and interpolation as the corresponding eye centre.
            const double at = (timed ? point.sampleIndex : point.nominalSample) - raw->firstSample;
            if (!std::isfinite(at) || at < 0 || at > double(raw->samples.size() - 1)) continue;
            observed = interpolate(raw->samples, at);
        }
        if (!std::isfinite(observed.real()) || !std::isfinite(observed.imag())) continue;
        result.groups[m].push_back({i, observed});
        ++result.count;
        if (!waveform && !fft) {
            error += std::norm(observed - point.sent);
            power += std::norm(point.sent);
        }
    }
    if (power > 0) result.nominalEvmPercent = 100 * std::sqrt(error/power);
    return result;
}

} // namespace psk
