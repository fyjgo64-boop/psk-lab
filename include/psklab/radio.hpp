#pragma once

#include "psklab/dsp.hpp"

namespace psk {

enum class Fading { none, rayleigh, rician };

// Complex baseband. The RF frequency is used for Doppler, never sampled as a carrier.
struct Radio {
    Fading model = Fading::none;
    double carrierMHz = 2400;
    double speedKmh = 3;
    double kDb = 8;
    double startSeconds = 0;  // First sample of this packet on the simulation clock.

    double dopplerHz() const;
    bool valid() const;
    bool sameSettings(const Radio& other) const;
    Complex gain(std::uint64_t seed, double offsetSeconds = 0) const;
    void apply(Signal& samples, double sampleRate, std::uint64_t seed, std::size_t offset) const;
};

} // namespace psk
