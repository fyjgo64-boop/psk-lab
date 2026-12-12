#include "psklab/radio.hpp"
#include "noise.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace psk {
namespace {

// Finite angular approximation of isotropic scattering. Proper complex Gaussian
// coefficients give a unit-power Gaussian diffuse component across realizations.
// Use the session seed, never the packet's changing AWGN seed.
struct Scatter {
    static constexpr int rays = 32;
    std::array<Complex, rays> weights;
    std::array<double, rays> omega;
    double los;
    double maxOmega;

    Scatter(const Radio& r, std::uint64_t seed)
    {
        const auto key = seed ^ 0xd06f34e115b7ac23ULL;
        const double k = r.model == Fading::rician ? std::pow(10., r.kDb / 10) : 0;
        const double scale = 1 / std::sqrt(2 * rays * (k + 1));
        los = std::sqrt(k / (1 + k));
        maxOmega = 2 * pi * r.dopplerHz();
        for (int i = 0; i < rays; ++i) {
            double a, b;
            detail::gaussian(key, i, a, b);
            weights[i] = Complex(a, b) * scale;
            const double jitter = (detail::hash(key + i) >> 12) / 4503599627370496.;
            omega[i] = maxOmega * std::cos(2 * pi * (i + jitter) / rays);
        }
    }

    Complex at(double t) const
    {
        // The line of sight is parallel to the direction of travel.
        Complex h = std::polar(los, maxOmega * t);
        for (int i = 0; i < rays; ++i) h += weights[i] * std::polar(1., omega[i] * t);
        return h;
    }
};

} // namespace

double Radio::dopplerHz() const
{
    return model == Fading::none ? 0 : speedKmh / 3.6 * carrierMHz * 1e6 / 299792458.;
}

bool Radio::valid() const
{
    return (model == Fading::none || model == Fading::rayleigh || model == Fading::rician)
        && carrierMHz >= 100 && carrierMHz <= 6000 && speedKmh >= 0 && speedKmh <= 500
        && kDb >= -20 && kDb <= 40 && startSeconds >= 0 && startSeconds <= 1e8;
}

bool Radio::sameSettings(const Radio& r) const
{
    return model == r.model && carrierMHz == r.carrierMHz && speedKmh == r.speedKmh && kDb == r.kDb;
}

Complex Radio::gain(std::uint64_t seed, double offsetSeconds) const
{
    if (!valid()) throw std::invalid_argument("invalid radio channel");
    return model == Fading::none ? Complex(1, 0) : Scatter(*this, seed).at(startSeconds + offsetSeconds);
}

void Radio::apply(Signal& samples, double fs, std::uint64_t seed, std::size_t offset) const
{
    if (model == Fading::none || samples.empty()) return;
    if (!valid() || !std::isfinite(fs) || fs <= 2 * dopplerHz())
        throw std::invalid_argument("invalid radio clock or Doppler aliasing");
    const Scatter field(*this, seed);
    const auto time = [&](std::size_t i) { return startSeconds + (offset + i) / fs; };
    Complex left = field.at(time(0));
    if (!field.maxOmega) {
        for (auto& x : samples) x *= left;
        return;
    }
    // Bound the fastest ray's phase increment between knots to 0.02 rad.
    // For slower sample clocks use exact gains at every sample.
    const auto stride = static_cast<std::size_t>(std::clamp(0.02 * fs / field.maxOmega, 1., double(samples.size())));
    for (std::size_t first = 0; first < samples.size(); first += stride) {
        const auto end = std::min(samples.size(), first + stride);
        const Complex right = field.at(time(end));
        const Complex step = (right - left) / double(end - first);
        for (auto n = first; n < end; ++n) samples[n] *= left + double(n - first) * step;
        left = right;
    }
}

} // namespace psk
