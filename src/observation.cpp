#include "psklab/observation.hpp"
#include "psklab/simulation.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace psk {

void SignalSnapshot::addSignal(SignalNode node, const Signal& input, std::size_t first, std::size_t count)
{
    if (first >= input.size()) return;
    const auto length = std::min(count, input.size() - first);
    const auto begin = input.begin() + static_cast<std::ptrdiff_t>(first);
    waveforms.push_back({node, first, Signal(begin, begin + static_cast<std::ptrdiff_t>(length))});
}

const ObservedSignal* SignalSnapshot::waveform(SignalNode node) const
{
    for (const auto& signal : waveforms) if (signal.node == node) return &signal;
    return nullptr;
}

SignalNode SignalSnapshot::preCarrierNode() const
{
    if (mode == SignalMode::passbandPsk) return SignalNode::rxLowPass;
    return waveform(SignalNode::rxBeforeCarrier) ? SignalNode::rxBeforeCarrier : SignalNode::rxMatched;
}

SignalNode SignalSnapshot::shapedNode() const
{
    return mode == SignalMode::passbandPsk ? SignalNode::txLowPass : SignalNode::transmitted;
}

std::optional<double> SignalSnapshot::evm(int tone) const
{
    if (!evmReferenceGain) return {};
    double error = 0;
    double power = 0;
    for (const auto& point : decisions) {
        if (tone != 0 && point.tone != tone) continue;
        const auto reference = point.sent * *evmReferenceGain;
        error += std::norm(point.received - reference);
        power += std::norm(reference);
    }
    if (power <= 0) return {};
    return 100 * std::sqrt(error / power);
}

void SignalMonitor::setActive(bool active)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_.load(std::memory_order_relaxed) == active) return;
    ++generation_;
    if (active) {
        for (auto& slot : slots_) slot.next = std::chrono::steady_clock::time_point::min();
    }
    active_.store(active, std::memory_order_relaxed);
}

void SignalMonitor::clear(SignalSource source)
{
    Slot previous;
    {
        const std::lock_guard lock(mutex_);
        auto& slot = slots_.at(static_cast<std::size_t>(source));
        previous = std::exchange(slot, {});
        slot.firstCaptureId = nextId_ + 1;
    }
}

std::unique_ptr<SignalMonitor::Capture> SignalMonitor::begin(SignalSource source)
{
    // A sweep is finite. Retain its latest actual point for inspection after
    // completion, even if the instrument was opened afterwards.
    const bool sweep = source == SignalSource::ber;
    if (!sweep && !active()) return {};
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(mutex_);
    auto& slot = slots_.at(static_cast<std::size_t>(source));
    const bool continuous = source != SignalSource::basicPsk && source != SignalSource::professionalPsk && !sweep;
    if ((!sweep && !active()) || (continuous && now < slot.next)) return {};
    slot.next = now + observationInterval;
    auto capture = std::make_unique<Capture>();
    capture->generation = generation_;
    capture->snapshot.source = source;
    capture->snapshot.captureId = ++nextId_;
    capture->snapshot.acquisitionId = slot.firstCaptureId;
    capture->snapshot.capturedAt = std::chrono::system_clock::now();
    return capture;
}

void SignalMonitor::publish(std::unique_ptr<Capture> capture)
{
    std::shared_ptr<const SignalSnapshot> superseded;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto& data = capture->snapshot;
        auto& slot = slots_.at(static_cast<std::size_t>(data.source));
        if ((capture->generation != generation_ && data.source != SignalSource::ber) || data.captureId < slot.firstCaptureId
            || (slot.latest && slot.latest->captureId >= data.captureId)) return;
        data.sourceCaptures = ++slot.published;
        superseded = std::move(slot.latest);
        slot.latest = std::make_shared<SignalSnapshot>(std::move(data));
    }
}

void SignalMonitor::recordCarrier(SignalSource source, std::uint64_t packet, const CarrierReport& result, bool valid)
{
    std::lock_guard<std::mutex> lock(mutex_);
    slots_.at(static_cast<std::size_t>(source)).history.append(packet, result, valid);
}

CarrierHistory SignalMonitor::carrierHistory(SignalSource source) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return slots_.at(static_cast<std::size_t>(source)).history;
}

void SignalMonitor::observeRun(const Run& run, std::uint64_t sequence,
                              std::chrono::system_clock::time_point completed, bool sweepPoint)
{
    if (!sweepPoint && !active()) return;
    const auto source = sweepPoint ? SignalSource::ber : run.carrier.settings.mode==SyncMode::closed
        ? SignalSource::professionalPsk : SignalSource::basicPsk;
    const auto previous = latest(source);
    if (previous && previous->sequence == sequence) return;
    auto capture = begin(source);
    if (!capture) return;
    auto& data = capture->snapshot;
    data.capturedAt = completed;
    data.sequence = sequence;
    observePassband(data, run);
    publish(std::move(capture));
}

void observePassband(SignalSnapshot& data, const Run& run)
{
    const auto& cfg = run.config;
    const auto& ch = cfg.channel;
    // Each BCD demonstration and each sweep point has its own reference
    // frame. Only the random stream deliberately spans multiple bursts.
    if (run.telegram || run.bcd || data.source == SignalSource::ber) data.acquisitionId = data.captureId;
    data.eyeSettings = {double(cfg.filterOrder), double(cfg.filterMethod), double(cfg.courseWindowTarget),
        cfg.bandwidth, double(ch.noise), ch.ebN0Db, ch.delaySymbols, double(ch.frameDelaySymbols),
        ch.echoGain, double(ch.echoSamples), ch.fadeDepth, double(run.bcd),
        double(ch.radio.model), ch.radio.carrierMHz, ch.radio.speedKmh, ch.radio.kDb};
    data.carrier = run.carrier;
    if (run.telegram || run.erasure!=Erasure::none) {
        data.frameValid=run.telegram && run.telegram->status==TelegramStatus::delivered;
        data.comparedBits=std::min(run.sent.size(),run.received.size());
    }
    if (cfg.firPath!=FirPath::aligned) data.receiverDelay=cfg.filterOrder;
    data.carrierHistory.append(data.sequence,run.carrier,data.frameValid.value_or(run.bitErrors==0));
    data.sampleRate = run.config.sampleRate;
    data.backend = run.config.backend;
    data.samplesPerSymbol = run.samplesPerSymbol;
    data.modulationOrder = static_cast<int>(run.config.modulation);
    data.wireBits = run.sent.size();
    data.payloadBits = run.telegram ? run.telegram->payload.size()*8 : data.wireBits;
    data.bitErrors = run.bitErrors;
    if (std::abs(run.decisionGain) > 1e-10) data.evmReferenceGain = run.decisionGain;

    constexpr std::array<SignalNode, 7> nodes{SignalNode::baseband, SignalNode::txLowPass,
        SignalNode::transmitted, SignalNode::channel, SignalNode::rxBandPass, SignalNode::mixed, SignalNode::rxLowPass};
    const std::size_t sps = run.samplesPerSymbol;
    const std::size_t trainingSamples = run.trainingSymbols * sps;
    const double firstDecision = run.decisionSample.empty() ? 0 : run.decisionSample.front();
    const auto width = static_cast<std::size_t>(bitsPerSymbol(run.config.modulation));
    const auto count = std::min({observationDecisions,run.constellation.size(),(run.sent.size()+width-1)/width});
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const auto& signal = run.nodes[i];
        const double remaining=i==3 ? data.receiverDelay : i<=5 ? .5*data.receiverDelay : 0.;
        const auto first = i <= 2 ? trainingSamples : static_cast<std::size_t>(std::max(0.0, firstDecision - remaining - 6 * sps));
        // A long BER sweep can have 40 raw samples per symbol. Keep enough
        // actual samples for the last visible decision at the three vector taps.
        const auto n=nodes[i];
        const bool path=n==SignalNode::channel || n==SignalNode::txLowPass || n==SignalNode::rxLowPass;
        const auto length=path ? std::max(observationSamples,(count+14)*sps) : observationSamples;
        data.addSignal(n, signal, signal.size() > observationSamples ? first : 0,length);
    }
    data.decisions.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        std::optional<unsigned> word;
        if ((i + 1) * width <= run.received.size()) {
            word = 0;
            for (std::size_t b = 0; b < width; ++b) *word = (*word << 1) | run.received[i * width + b];
        }
        data.decisions.push_back({i, run.decisionSample[i], 0, run.nodes[0][trainingSamples + i * sps],
                                  run.constellation[i], {}, word, trainingSamples + i * sps + (sps - 1) * .5 + .5*data.receiverDelay,
                                  run.decisionRotation[i]});
    }
}

std::shared_ptr<const SignalSnapshot> SignalMonitor::latest(std::optional<SignalSource> source) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (source) return slots_.at(static_cast<std::size_t>(*source)).latest;
    std::shared_ptr<const SignalSnapshot> newest;
    for (const auto& slot : slots_) {
        if (slot.latest && (!newest || slot.latest->capturedAt > newest->capturedAt
            || (slot.latest->capturedAt == newest->capturedAt && slot.latest->captureId > newest->captureId))) {
            newest = slot.latest;
        }
    }
    return newest;
}

} // namespace psk
