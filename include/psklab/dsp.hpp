#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace psk {

constexpr double pi = 3.14159265358979323846;
using Complex = std::complex<double>;
using Signal = std::vector<Complex>;
using Bits = std::vector<std::uint8_t>;

enum class Backend { cpu, cuda };
enum class FilterMethod { frequencySampling, hann, hamming, blackman };
enum class FilterKind { lowPass, bandPass };

struct Filter {
    FilterKind kind = FilterKind::lowPass;
    FilterMethod method = FilterMethod::frequencySampling;
    int order = 128;
    double sampleRate = 8000;
    double carrier = 1000;
    double bandwidth = 1;
    bool courseWindowTarget = true;
};

struct Spectrum {
    std::vector<double> hz;
    std::vector<double> amplitude;
    std::vector<double> phase;
};

struct FilterMetrics {
    double passRippleDb;
    double stopRejectionDb;
    double lowerTransitionHz;
    double upperTransitionHz;
};

std::string cudaDevice();
void resetDevicePeak();
std::size_t devicePeak();

double targetAmplitude(const Filter& filter, double frequency);
Signal frequencySamples(const Filter& filter);
std::vector<double> designFir(const Filter& filter);
Complex response(const std::vector<double>& taps, double radians);
Signal dft(const Signal& input, bool inverse = false);
void fft(Signal& input, bool inverse = false, Backend backend = Backend::cpu);
Signal convolve(const Signal& signal, const std::vector<double>& taps, Backend backend);
Signal alignedFir(const Signal& signal, const std::vector<double>& taps, Backend backend,
                  Signal* fullOutput = nullptr);

// Causal overlap-add. Each push emits exactly one sample per input sample.
// Finish emits the remaining M-1 samples once, then resets for a new record.
class FirStream {
public:
    FirStream(std::vector<double> taps, Backend backend);
    Signal push(const Signal& input);
    Signal finish();
private:
    std::vector<double> taps_;
    Backend backend_;
    Signal pending_;
};
Signal convolveBlocks(const Signal& signal, const std::vector<double>& taps,
                      Backend backend, std::size_t blockSize);
Complex interpolate(const Signal& signal, double index);
// Fractional sample of an oversampled waveform, with zero extension.
Complex bandlimitedSample(const Signal& signal, double index);
Spectrum spectrum(const Signal& signal, double sampleRate, bool complexInput,
                  Backend backend, bool filterResponse = false);
FilterMetrics measureFilter(const Filter& filter, const Spectrum& bins);

void mix(Signal& signal, double cyclesPerSample, double phase, bool downconvert, Backend backend);
void addNoise(Signal& signal, double deviation, std::uint64_t seed, bool complexNoise, Backend backend);
std::size_t countErrors(const Bits& expected, const Bits& actual, Backend backend);

} // namespace psk
