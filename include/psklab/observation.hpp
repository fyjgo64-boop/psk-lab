#pragma once

#include "psklab/dsp.hpp"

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
    continuousVideo, continuousAv, liveUrl, camera, captureFixture, count
};

enum class SignalNode {
    baseband, txLowPass, transmitted, channel, rxBandPass, mixed, rxLowPass, rxMatched, rxFftInput,
    fftBefore, fftAfter, decision, dataTones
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
};

struct ObservedTone {
    int index;
    int modulationOrder;
    double snrDb;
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
    std::size_t bitErrors = 0;
    bool includesAudioTrack = false;
    std::optional<bool> frameValid;
    std::optional<Complex> evmReferenceGain;
    std::vector<ObservedSignal> waveforms;
    std::vector<ObservedDecision> decisions;
    std::vector<ObservedTone> tones;

    void addSignal(SignalNode node, const Signal& input, std::size_t first = 0,
                   std::size_t count = observationSamples);
    std::optional<double> evm(int tone = 0) const;
};

class SignalMonitor {
public:
    struct Capture {
        SignalSnapshot snapshot;
        std::uint64_t generation = 0;
    };

    void setActive(bool active);
    void clear(SignalSource source);
    std::unique_ptr<Capture> begin(SignalSource source);
    void publish(std::unique_ptr<Capture> capture);
    void observeRun(const Run& run, std::uint64_t sequence, std::chrono::system_clock::time_point completed);
    std::shared_ptr<const SignalSnapshot> latest(std::optional<SignalSource> source = {}) const;

private:
    struct Slot {
        std::chrono::steady_clock::time_point next = std::chrono::steady_clock::time_point::min();
        std::shared_ptr<const SignalSnapshot> latest;
        std::uint64_t published = 0;
        std::uint64_t firstCaptureId = 0;
    };
    mutable std::mutex mutex_;
    std::atomic_bool active_{false};
    std::array<Slot, static_cast<std::size_t>(SignalSource::count)> slots_;
    std::uint64_t generation_ = 0;
    std::uint64_t nextId_ = 0;
};

struct PacketObservation {
    SignalMonitor* monitor = nullptr;
    SignalSource source = SignalSource::binaryFile;
    bool includesAudioTrack = false;
};

} // namespace psk
