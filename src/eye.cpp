#include "psklab/eye.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace psk {
namespace {

constexpr int radius = 8;
constexpr int upsample = 16;

// Lanczos-windowed sinc on the timing-aligned grid. Phase zero is an
// identity, so reconstruction cannot move any of the receiver's samples.
const auto& phases()
{
    static const auto table = [] {
        std::array<std::array<double, 2 * radius>, upsample> weights{};
        for (int p = 1; p < upsample; ++p) {
            double sum = 0;
            for (int j = 0; j < 2 * radius; ++j) {
                const double x = pi * (j - radius + 1 - double(p) / upsample);
                sum += weights[p][j] = std::sin(x) / x * std::sin(x / radius) / (x / radius);
            }
            for (auto& w : weights[p]) w /= sum;
        }
        return weights;
    }();
    return table;
}

std::vector<double> reconstruct(const std::vector<double>& grid, int sps)
{
    std::vector<double> output(2 * sps * upsample + 1);
    for (int i = 0; i < int(output.size()); ++i) {
        const int base = i / upsample + radius;
        const int phase = i % upsample;
        if (!phase) output[i] = grid[base];
        else for (int j = 0; j < 2 * radius; ++j)
            output[i] += phases()[phase][j] * grid[base - radius + 1 + j];
    }
    return output;
}

const ObservedSignal* waveform(const SignalSnapshot& data, SignalNode node)
{
    for (const auto& wave : data.waveforms) if (wave.node == node) return &wave;
    return nullptr;
}

} // namespace

void EyeWindow::clear()
{
    traces_.clear();
    resolution_ = sps_ = 0;
}

void EyeWindow::update(const SignalSnapshot& data, EyeStage stage, bool q, bool smooth, bool persist)
{
    const int sps = data.samplesPerSymbol;
    if (sps <= 0 || data.fftSize || data.decisions.empty()) { clear(); return; }
    const bool course = data.mode == SignalMode::passbandPsk;
    const bool tx = stage == EyeStage::transmit;
    const bool corrected = stage == EyeStage::decision;
    const bool timed = corrected || stage == EyeStage::timed;
    const auto node = tx ? (course ? SignalNode::txLowPass : SignalNode::transmitted)
        : course ? SignalNode::rxLowPass : !corrected && waveform(data, SignalNode::rxBeforeCarrier)
        ? SignalNode::rxBeforeCarrier : SignalNode::rxMatched;
    const auto* signal = waveform(data, node);
    if (!signal || signal->samples.empty()) { clear(); return; }
    const bool expand = smooth && sps == 2;
    const int resolution = expand ? sps * upsample : sps;
    const bool same = source_ == data.source && mode_ == data.mode && sps_ == sps
        && sampleRate_ == data.sampleRate && modulation_ == data.modulationOrder
        && acquisition_ == data.acquisitionId && carrier_ == data.carrier.settings
        && settings_ == data.eyeSettings && stage_ == stage && quadrature_ == q
        && tap_ == node && resolution_ == resolution;
    if (persist && same && !traces_.empty() && data.captureId && traces_.back().capture == data.captureId) return;
    if (!persist || !same || !data.captureId || (!traces_.empty() && traces_.back().capture > data.captureId))
        traces_.clear();
    source_ = data.source;
    mode_ = data.mode;
    sps_ = sps;
    sampleRate_ = data.sampleRate;
    modulation_ = data.modulationOrder;
    acquisition_ = data.acquisitionId;
    carrier_ = data.carrier.settings;
    settings_ = data.eyeSettings;
    stage_ = stage;
    quadrature_ = q;
    tap_ = node;
    resolution_ = resolution;
    const auto project = [q](Complex x) { return q ? x.imag() : x.real(); };
    const auto& points = data.decisions;
    const auto& raw = signal->samples;
    const double last = double(raw.size() - 1);
    for (std::size_t k = 0; k < points.size(); ++k) {
        const auto& p = points[k];
        const double index = timed ? p.sampleIndex : p.nominalSample;
        const double center = index - signal->firstSample;
        if (center < 0 || center > last) continue;
        const double y = project(corrected ? p.received : interpolate(raw, center));
        EyeTrace line{data.captureId, p.symbol, index, project(p.sent), y, {}, {}};
        if (corrected && data.modulationOrder >= 2) {
            // Signed slack to the two decision half-planes. A four-level
            // 8PSK projection can have a wide I opening but a wrong sector.
            const auto z = p.received * std::conj(p.sent);
            const double angle = pi / data.modulationOrder;
            line.decisionMargin = data.modulationOrder==2 ? z.real()
                : z.real()*std::sin(angle) - std::abs(z.imag())*std::cos(angle);
        }
        const int extent = sps + (expand ? radius : 0);
        // Recover the actual clock even at pilots and in the sinc filter's
        // support. At the outer guards hold the nearest known loop state.
        const auto anchor = [&](int offset) {
            if (!timed) return ReceiverClock{center + offset * sps,1.};
            const bool packetClock = !data.receiverClock.empty();
            const int i = int(packetClock ? p.symbol : k) + offset;
            const int count = int(packetClock ? data.receiverClock.size() : points.size());
            const int j = std::clamp(i,0,count-1);
            auto state = packetClock ? data.receiverClock[j]
                : ReceiverClock{points[j].sampleIndex,points[j].correction};
            state.sampleIndex += (i-j)*sps - double(signal->firstSample);
            return state;
        };
        // The NCO updates at symbol rate. Interpolate phase along the short
        // arc between actual states, never from the transmitted reference.
        auto& grid = line.samples;
        grid.reserve(2 * extent + 1);
        for (int i = -extent; i <= extent; ++i) {
            const int symbol = (i+extent)/sps - extent/sps;
            const double fraction = double(i-symbol*sps)/sps;
            const auto a = anchor(symbol);
            const auto b = anchor(symbol+1);
            const double at = a.sampleIndex + fraction * (b.sampleIndex-a.sampleIndex);
            if (at < 0 || at > last) { grid.clear(); break; }
            auto z = interpolate(raw, at);
            if (corrected) z *= a.correction * std::polar(1.,fraction*std::arg(b.correction*std::conj(a.correction)));
            grid.push_back(project(z));
        }
        if (expand && !grid.empty()) grid = reconstruct(grid, sps);
        traces_.push_back(std::move(line));
        if (traces_.size() > capacity) traces_.pop_front();
    }
}

EyeMeasurements EyeWindow::measure() const
{
    EyeMeasurements result;
    if (traces_.empty()) return result;
    const int r = resolution_;
    const double inf = std::numeric_limits<double>::infinity();
    std::vector<double> worst(2*r + 1, inf);
    double plus = inf, minus = inf;
    double mean = 0, m2 = 0;
    bool positive = false, negative = false;
    for (const auto& line : traces_) {
        if (!line.samples.empty()) ++result.windows;
        if (line.decisionMargin)
            result.decisionMargin = std::min(result.decisionMargin.value_or(inf),*line.decisionMargin);
        if (std::abs(line.reference) < 1e-10) continue; // BPSK has no Q eye.
        const double polarity = line.reference > 0 ? 1. : -1.;
        auto& bound = polarity > 0 ? plus : minus;
        bound = std::min(bound, polarity * line.center);
        if (line.samples.empty()) continue;
        (polarity > 0 ? positive : negative) = true;
        for (int i = 0; i <= 2*r; ++i) worst[i] = std::min(worst[i], polarity * line.samples[i]);
        // Count a boundary once, on the right half of the trace. Exclude
        // ambiguous multiple crossings from the edge timing statistics.
        double crossing = 0;
        int count = 0;
        for (int i = r; i < 2*r; ++i) {
            const double a = line.samples[i], b = line.samples[i + 1];
            if ((a > 0 && b <= 0) || (a < 0 && b >= 0)) {
                crossing = (i - r + a / (a - b)) / r;
                ++count;
            }
        }
        if (count == 1 && line.samples[r] * line.samples[2*r] < 0) {
            const double delta = crossing - mean;
            mean += delta / ++result.crossings;
            m2 += delta * (crossing - mean);
        }
    }
    if (!std::isfinite(plus) || !std::isfinite(minus)) return result;
    result.height = plus + minus;
    result.margin = std::min(plus, minus);
    if (*result.margin <= 0) {
        // No reliable reference eye at the current clock. Noise crossings
        // must not masquerade as a low-jitter recovered clock.
        result.crossings = 0;
        result.width = 0;
    }
    if (!positive || !negative) return result;
    if (result.crossings) result.crossing = mean;
    if (result.crossings > 1) result.jitter = std::sqrt(std::max(0., m2 / result.crossings));
    // Maximise the weakest signed distance to zero, without shifting the
    // actual receiver clock. Among ties prefer the present clock.
    int best = r;
    for (int i = r - r/2; i <= r + r/2; ++i)
        if (worst[i] > worst[best] || (worst[i] == worst[best] && std::abs(i-r) < std::abs(best-r))) best = i;
    if (worst[best] > 0) result.bestOffset = double(best-r)/r;
    if (*result.margin <= 0) return result;
    // Intersect the zero-threshold apertures. Interpolate each edge on its
    // own trace, not between minima belonging to different traces.
    double left = inf, right = inf;
    for (const auto& line : traces_) {
        if (line.samples.empty() || std::abs(line.reference) < 1e-10) continue;
        for (int dir : {-1, 1}) {
            for (int i = 1; i <= r; ++i) {
                const int j = r + dir * i;
                const double a = line.samples[j-dir], b = line.samples[j];
                if (b * line.reference <= 0) {
                    auto& edge = dir < 0 ? left : right;
                    edge = std::min(edge, (i - 1 + a / (a-b)) / r);
                    break;
                }
            }
        }
    }
    if (std::isfinite(left+right)) result.width = left + right;
    return result;
}

} // namespace psk
