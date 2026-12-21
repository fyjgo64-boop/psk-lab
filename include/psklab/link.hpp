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
    bool mobileLoading = true; // Older experiments used training-only OFDM allocation.
};

enum class FrameFailure { none, header, sequence, crc, length };

struct Delivery {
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
