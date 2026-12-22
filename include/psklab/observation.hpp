#pragma once

#include "psklab/dsp.hpp"
#include "psklab/carrier.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>

namespace psk {

struct Run;

enum class SignalSource {
    basicPsk, professionalPsk, textFile, imageFile, audioFile, videoFile, binaryFile,
    continuousVideo, continuousAv, liveUrl, camera, captureFixture, multiplex, ber, count
};

enum class SignalNode {
    baseband, txLowPass, transmitted, channel, rxBandPass, mixed, rxLowPass, rxMatched, rxFftInput,
    fftBefore, fftAfter, decision, dataTones, rxBeforeCarrier, timedBeforeCarrier, txNominal, rxNominal,
    rxOfdmTime
};

enum class SignalMode { passbandPsk, singleCarrier, fixedOfdm, adaptiveOfdm };

inline constexpr auto observationInterval = std::chrono::milliseconds(250);
inline constexpr std::size_t observationSamples = 2048;
inline constexpr std::size_t observationDecisions = 512;
inline constexpr std::size_t observationOfdmBlocks = 12;

struct ObservedSignal {
    SignalNode node;
    std::size_t firstSample;
    Signal samples;
};

struct ObservedDecision {
    std::size_t symbol;
    double sampleIndex;
    int tone;
    Complex sent;
    Complex received;
    Complex beforeEqualization;
    std::optional<unsigned> word;
    double nominalSample = 0; // TX clock, including guards and tracking pilots.
    Complex correction = 1.; // Exact residual NCO and gain applied to the RX tap.
};

struct ObservedTone {
    int index;
    int modulationOrder;
    double snrDb;
};

struct ReceiverClock {
    double sampleIndex;
    Complex correction;
};

struct SignalSnapshot {
    SignalSource source = SignalSource::basicPsk;
    SignalMode mode = SignalMode::passbandPsk;
    Backend backend = Backend::cpu;
    std::chrono::system_clock::time_point capturedAt;
    std::uint64_t captureId = 0;
    std::uint64_t sourceCaptures = 0;
    std::uint64_t sequence = 0;
    double sampleRate = 0;
    int samplesPerSymbol = 0;
    int fftSize = 0;
    int cyclicPrefix = 0;
    int modulationOrder = 0;
    std::size_t payloadBits = 0;
    std::size_t wireBits = 0;
    std::optional<std::size_t> comparedBits;
    double receiverDelay = 0; // Causal BPF + LPF, from d[n] to g[n], samples.
    std::size_t bitErrors = 0;
    bool includesAudioTrack = false;
    std::optional<bool> frameValid;
    std::optional<Complex> evmReferenceGain;
    std::vector<ObservedSignal> waveforms;
    std::vector<ObservedDecision> decisions;
    // Packet clock states include the intervening tracking pilots. They are
    // interpolation anchors, never counted as payload decisions.
    std::vector<ReceiverClock> receiverClock;
    std::vector<ObservedTone> tones;
    double mobileMarginDb = 0;
    CarrierReport carrier;
    std::vector<CarrierPoint> vectorCarrier;  // Dense taps in the observed PSK window, including pilots.
    CarrierHistory carrierHistory;
    // Constant within a persistence window. Excludes noise draws and packet time.
    std::vector<double> eyeSettings;
    std::uint64_t acquisitionId = 0;
    // M8 can request a bounded window containing a late anomalous decision.
    std::size_t focusDecision = 0, firstDecision = 0, firstBit = 0;

    void addSignal(SignalNode node, const Signal& input, std::size_t first = 0,
                   std::size_t count = observationSamples);
    const ObservedSignal* waveform(SignalNode node) const;
    SignalNode preCarrierNode() const;
    SignalNode shapedNode() const;
    std::optional<double> evm(int tone = 0) const;
};

void observePassband(SignalSnapshot& data, const Run& run);

class SignalMonitor {
public:
    struct Capture {
        SignalSnapshot snapshot;
        std::uint64_t generation = 0;
    };

    void setActive(bool active);
    bool active() const { return active_.load(std::memory_order_relaxed); }
    void clear(SignalSource source);
    std::unique_ptr<Capture> begin(SignalSource source);
    void publish(std::unique_ptr<Capture> capture);
    void recordCarrier(SignalSource source, std::uint64_t packet, const CarrierReport& result, bool valid);
    CarrierHistory carrierHistory(SignalSource source) const;
    void observeRun(const Run& run, std::uint64_t sequence, std::chrono::system_clock::time_point completed,
                    bool sweepPoint = false);
    std::shared_ptr<const SignalSnapshot> latest(std::optional<SignalSource> source = {}) const;

private:
    struct Slot {
        std::chrono::steady_clock::time_point next = std::chrono::steady_clock::time_point::min();
        std::shared_ptr<const SignalSnapshot> latest;
        std::uint64_t published = 0;
        std::uint64_t firstCaptureId = 0;
        CarrierHistory history;
    };
    mutable std::mutex mutex_;
    std::atomic_bool active_{false};
    std::array<Slot, static_cast<std::size_t>(SignalSource::count)> slots_;
    std::uint64_t generation_ = 0;
    std::uint64_t nextId_ = 0;
};

// Optional per-packet meter, independent of the UI's rate-limited snapshots.
struct PacketMeter {
    std::size_t count = 0, peakIndex = 0;
    std::optional<std::size_t> firstWrong;
    double error = 0, energy = 0, peak = 0;
    void observe(Complex sent, Complex received, bool wrong) {
        const double e = std::norm(received-sent);
        if (wrong && !firstWrong) firstWrong = count;
        if (e > peak) { peak = e; peakIndex = count; }
        error += e;
        energy += std::norm(sent);
        ++count;
    }
};

// Optional forensic taps. Values are interleaved float32 I,Q at the actual
// transmitter, channel and receiver input. No synthetic feedback samples.
struct PacketIq {
    std::optional<PacketMeter> meter;
    std::array<std::vector<float>, 3> nodes;
    unsigned mask = 7;
    void append(unsigned node, const Signal& signal, std::size_t skip = 0, std::size_t stride = 0,
                std::size_t count = SIZE_MAX)
    {
        if (!(mask & (1u << node))) return;
        auto& out = nodes[node];
        count=std::min(count,signal.size());
        out.reserve(out.size() + 2 * count);
        for (std::size_t i = 0; i < count; ++i) {
            if (stride && i % stride < skip) continue;
            out.push_back(static_cast<float>(signal[i].real()));
            out.push_back(static_cast<float>(signal[i].imag()));
        }
    }
};

struct SymbolTrace;
struct PacketObservation {
    SignalMonitor* monitor = nullptr;
    SignalSource source = SignalSource::binaryFile;
    bool includesAudioTrack = false;
    SignalSnapshot* replay = nullptr;
    PacketIq* iq = nullptr;
    Signal* additiveNoise = nullptr;  // Data portion only, before/after AWGN difference.
    SymbolTrace* trace = nullptr; // Optional complete, sample-addressable burst for the file workspace.
};

} // namespace psk
