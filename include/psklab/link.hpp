#pragma once

#include "psklab/observation.hpp"
#include "psklab/radio.hpp"
#include "psklab/simulation.hpp"

namespace psk {

constexpr std::size_t payloadBytes = 1024;
constexpr double nominalLinkBandwidthFraction = 0.625;
enum class PhysicalLink { singleCarrier, fixedOfdm, adaptiveOfdm };

// Indexed by the Gray word. Unknown orders have no reference alphabet.
const Signal& constellationAlphabet(int order);
unsigned constellationWord(Complex sample, int order);

struct LinkConfig {
    PhysicalLink mode = PhysicalLink::fixedOfdm;
    Psk modulation = Psk::qpsk;
    bool fec = true;
    double sampleSnrDb = 23;
    double echoGain = 0;
    int echoSamples = 3;
    double fadeDepth = 0;
    double sampleRate = 2e6;
    std::uint64_t seed = 3199;
    Backend backend = Backend::cpu;
    Radio radio;
    CarrierSettings carrier;
    bool noise = true;
    double delaySymbols = 0;
    int frameDelaySymbols = 0;
    bool mobileLoading = true; // Older experiments used training-only OFDM allocation.
};

enum class FrameFailure { none, header, sequence, crc, length };

// A PSK decision and an OFDM block occupy different amounts of air time.
// Embedded pilots share an OFDM block. Feedback is costed at two samples/bit.
struct AirUsage {
    std::uint64_t dataIntervals = 0;  // PSK symbols or OFDM blocks, excluding training
    std::uint64_t mappedSymbols = 0;  // includes all mapped slots of the padded last block
    std::uint64_t training = 0;
    std::uint64_t pilots = 0;
    std::uint64_t guards = 0;
    std::uint64_t feedbackBits = 0;
    std::uint64_t prefixSamples = 0;

    AirUsage& operator+=(const AirUsage& b) {
        dataIntervals+=b.dataIntervals;
        mappedSymbols+=b.mappedSymbols;
        training+=b.training;
        pilots+=b.pilots;
        guards+=b.guards;
        feedbackBits+=b.feedbackBits;
        prefixSamples+=b.prefixSamples;
        return *this;
    }
};

struct FrameSample {
    enum class Part { guard, training, pilot, feedback, data };
    Part part;
    std::uint64_t index; // zero-based interval within its part
    int offset, length; // sample inside this serial interval
    bool cyclicPrefix;
};

// Locate one sample in a single burst, including the charged feedback gap.
FrameSample locateFrameSample(const AirUsage& frame, PhysicalLink mode, std::size_t sample);

// One serial interval in PSK or one occupied subcarrier of an OFDM block.
// width=0 denotes a known reference or a guard, never a payload decision.
struct SymbolTap {
    Complex sent{}, before{}, received{};
    std::size_t firstBit = 0;
    unsigned txWord = 0, rxWord = 0;
    int tone = 0, width = 0;
    double clock = 0;
    LockState lock = LockState::ideal;
};

struct BitOrigin {
    std::size_t byte;
    int nibble, column, syndrome; // 1-based Hamming position, 0 when uncoded
};

struct SymbolTrace {
    LinkConfig link;
    std::uint32_t sequence = 0;
    std::size_t payloadSize = 0, samples = 0, errors = 0, corrected = 0;
    bool accepted = false;
    FrameFailure failure = FrameFailure::none;
    AirUsage air;
    std::vector<std::uint8_t> framed, recovered;  // before FEC / after FEC, including CRC
    Bits encoded, detected;                       // before whitening / after dewhitening
    Bits correctedWords;                          // actual decoder output, contiguous 7-bit words
    Signal tx, clean, channel, receiver;           // no fabricated samples in the feedback gap
    std::vector<SymbolTap> taps;                   // serial PSK or 40 signed tones per block
    std::array<double,40> toneSnr{};
    double timingOffset = 0;
    std::optional<std::size_t> iqIndex(std::size_t sample) const;
    const SymbolTap* at(std::size_t sample, int toneIndex=0) const;
    BitOrigin origin(std::size_t encodedBit) const;
    std::optional<std::size_t> firstError() const;
};

struct Delivery {
    AirUsage air;
    std::vector<std::uint8_t> payload;
    bool valid = false;
    FrameFailure failure = FrameFailure::none;
    bool finalFrame = false;
    std::size_t wireBits = 0;
    std::size_t bitErrors = 0;
    std::size_t correctedWords = 0;
    std::size_t samples = 0;
    std::array<std::size_t, 6> tones{};
    double milliseconds = 0;
    std::size_t gpuBytes = 0;
    CarrierReport carrier;
    double mobileMarginDb = 0;
};

Delivery transmit(const LinkConfig& config, const std::vector<std::uint8_t>& payload,
                  std::uint32_t sequence, bool finalFrame, PacketObservation observation = {});

} // namespace psk
