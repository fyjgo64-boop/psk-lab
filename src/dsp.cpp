#include "psklab/dsp.hpp"

#include "noise.hpp"
#ifdef PSKLAB_HAS_CUDA
#include "cuda_backend.hpp"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace psk {
namespace {

void requireCpu(Backend backend)
{
    if (backend != Backend::cpu) {
        throw std::runtime_error("CUDA backend is unavailable");
    }
}

double idealLowPass(double hz, double sampleRate, double index)
{
    hz = std::clamp(hz, 0.0, sampleRate / 2);
    if (index == 0) {
        return 2 * hz / sampleRate;
    }
    return std::sin(2 * pi * hz * index / sampleRate) / (pi * index);
}

double window(FilterMethod method, double angle)
{
    switch (method) {
    case FilterMethod::hann: return 0.5 - 0.5 * std::cos(angle);
    case FilterMethod::hamming: return 0.54 - 0.46 * std::cos(angle);
    case FilterMethod::blackman: return 0.42 - 0.5 * std::cos(angle) + 0.08 * std::cos(2 * angle);
    case FilterMethod::frequencySampling: break;
    }
    return 1;
}

} // namespace

std::string cudaDevice()
{
#ifdef PSKLAB_HAS_CUDA
    return gpu::device();
#else
    return {};
#endif
}

void resetDevicePeak()
{
#ifdef PSKLAB_HAS_CUDA
    gpu::resetPeak();
#endif
}

std::size_t devicePeak()
{
#ifdef PSKLAB_HAS_CUDA
    return gpu::peak();
#else
    return 0;
#endif
}

double targetAmplitude(const Filter& filter, double frequency)
{
    const double hz = std::abs(frequency);
    const double scale = filter.bandwidth;
    const double distance = filter.kind == FilterKind::bandPass ? std::abs(hz - filter.carrier) : hz;
    if (filter.method != FilterMethod::frequencySampling && filter.courseWindowTarget) {
        return distance <= 400 * scale ? 1.0 : 0.0;
    }
    return std::clamp((300 * scale - distance) / (200 * scale), 0.0, 1.0);
}

Signal frequencySamples(const Filter& filter)
{
    if (filter.order < 1 || filter.sampleRate <= 0 || filter.bandwidth <= 0) {
        throw std::invalid_argument("invalid FIR specification");
    }
    const int length = filter.order + 1;
    Signal samples(length);
    samples[0] = targetAmplitude(filter, 0);
    for (int k = 1; k <= (length - 1) / 2; ++k) {
        const double hz = k * filter.sampleRate / length;
        const double phase = -pi * k * filter.order / length;
        samples[k] = std::polar(targetAmplitude(filter, hz), phase);
        samples[length - k] = std::conj(samples[k]);
    }
    // An even-length symmetric FIR is Type II and has a forced zero at Nyquist.
    return samples;
}

std::vector<double> designFir(const Filter& filter)
{
    if (filter.method == FilterMethod::frequencySampling) {
        const auto impulse = dft(frequencySamples(filter), true);
        std::vector<double> taps(impulse.size());
        for (std::size_t i = 0; i < taps.size(); ++i) {
            taps[i] = (impulse[i].real() + impulse[taps.size() - 1 - i].real()) * 0.5;
        }
        return taps;
    }

    if (filter.order < 1 || filter.sampleRate <= 0 || filter.bandwidth <= 0) {
        throw std::invalid_argument("invalid FIR specification");
    }
    const double scale = filter.bandwidth;
    const double center = filter.kind == FilterKind::bandPass ? filter.carrier : 0;
    std::vector<double> taps(filter.order + 1);
    for (int n = 0; n <= filter.order; ++n) {
        const double index = n - filter.order / 2.0;
        const auto idealBand = [&](double lower, double upper) {
            return idealLowPass(upper, filter.sampleRate, index)
                 - idealLowPass(lower, filter.sampleRate, index);
        };
        double impulse = 0;
        if (filter.courseWindowTarget) {
            impulse = idealBand(center - 400 * scale, center + 400 * scale);
        } else {
            // Average rectangular passbands to obtain the same linear transition as A(f).
            constexpr int steps = 64;
            for (int step = 0; step < steps; ++step) {
                const double halfWidth = (100 + 200 * (step + 0.5) / steps) * scale;
                impulse += idealBand(center - halfWidth, center + halfWidth) / steps;
            }
        }
        taps[n] = window(filter.method, 2 * pi * n / filter.order) * impulse;
    }
    if (center < filter.sampleRate / 2) {
        const double gain = std::abs(response(taps, 2 * pi * center / filter.sampleRate));
        if (gain > 1e-8) {
            for (double& sample : taps) {
                sample /= gain;
            }
        }
    }
    return taps;
}

Complex response(const std::vector<double>& taps, double radians)
{
    Complex value{};
    for (std::size_t n = 0; n < taps.size(); ++n) {
        value += taps[n] * std::polar(1.0, -radians * static_cast<double>(n));
    }
    return value;
}

Signal dft(const Signal& input, bool inverse)
{
    const auto length = input.size();
    Signal transformed(length);
    for (std::size_t k = 0; k < length; ++k) {
        const double radians = (inverse ? 2 : -2) * pi * static_cast<double>(k) / length;
        for (std::size_t n = 0; n < length; ++n) {
            transformed[k] += input[n] * std::polar(1.0, radians * static_cast<double>(n));
        }
        if (inverse) {
            transformed[k] /= static_cast<double>(length);
        }
    }
    return transformed;
}

void fft(Signal& input, bool inverse, Backend backend)
{
    const std::size_t count = input.size();
    if (count <= 1) {
        return;
    }
    if ((count & (count - 1)) != 0) {
        throw std::invalid_argument("FFT length must be a power of two");
    }
#ifdef PSKLAB_HAS_CUDA
    if (backend == Backend::cuda) {
        gpu::transform(input, inverse);
        return;
    }
#endif
    requireCpu(backend);
    for (std::size_t i = 1, rev = 0; i < count; ++i) {
        std::size_t bit = count >> 1;
        for (; (rev & bit) != 0; bit >>= 1) {
            rev ^= bit;
        }
        rev ^= bit;
        if (i < rev) {
            std::swap(input[i], input[rev]);
        }
    }
    for (std::size_t width = 2; width <= count; width <<= 1) {
        const auto step = std::polar(1.0, (inverse ? 2 : -2) * pi / width);
        for (std::size_t start = 0; start < count; start += width) {
            Complex twiddle{1, 0};
            for (std::size_t i = start; i < start + width / 2; ++i) {
                const Complex even = input[i];
                const Complex odd = twiddle * input[i + width / 2];
                input[i] = even + odd;
                input[i + width / 2] = even - odd;
                twiddle *= step;
            }
        }
    }
    if (inverse) {
        for (auto& sample : input) {
            sample /= static_cast<double>(count);
        }
    }
}

Signal convolve(const Signal& signal, const std::vector<double>& taps, Backend backend)
{
    if (signal.empty() || taps.empty()) {
        return {};
    }
#ifdef PSKLAB_HAS_CUDA
    if (backend == Backend::cuda) {
        return gpu::convolve(signal, taps);
    }
#endif
    requireCpu(backend);
    Signal output(signal.size() + taps.size() - 1);
    for (std::size_t n = 0; n < output.size(); ++n) {
        const std::size_t first = n >= signal.size() ? n - signal.size() + 1 : 0;
        const std::size_t end = std::min(n + 1, taps.size());
        double i = 0;
        double q = 0;
        for (std::size_t tap = first; tap < end; ++tap) {
            i += taps[tap] * signal[n - tap].real();
            q += taps[tap] * signal[n - tap].imag();
        }
        output[n] = {i, q};
    }
    return output;
}

FirStream::FirStream(std::vector<double> taps, Backend backend)
    : taps_(std::move(taps)),backend_(backend)
{
    if (taps_.empty()) throw std::invalid_argument("missing FIR taps");
}

Signal FirStream::push(const Signal& input)
{
    if (input.empty()) return {};
    auto output=convolve(input,taps_,backend_);
    // Include *all* outstanding contributions before splitting. A block
    // may be shorter than the impulse response or even one sample long.
    for (std::size_t i=0;i<pending_.size();++i) output[i]+=pending_[i];
    pending_.assign(output.begin()+input.size(),output.end());
    output.resize(input.size());
    return output;
}

Signal FirStream::finish()
{
    Signal last;
    last.swap(pending_);
    return last;
}

Signal convolveBlocks(const Signal& signal, const std::vector<double>& taps,
                      Backend backend, std::size_t blockSize)
{
    if (!blockSize) throw std::invalid_argument("zero FIR block size");
    if (signal.empty() || taps.empty()) return {};
    FirStream filter(taps,backend);
    Signal output;
    output.reserve(signal.size()+taps.size()-1);
    for (std::size_t i=0;i<signal.size();) {
        const auto count=std::min(blockSize,signal.size()-i);
        auto part=filter.push(Signal(signal.begin()+i,signal.begin()+i+count));
        output.insert(output.end(),part.begin(),part.end());
        i+=count;
    }
    const auto tail=filter.finish();
    output.insert(output.end(),tail.begin(),tail.end());
    return output;
}

Signal alignedFir(const Signal& signal, const std::vector<double>& taps, Backend backend, Signal* fullOutput)
{
    auto full = convolve(signal, taps, backend);
    if (fullOutput) *fullOutput=full;
    if (full.empty()) {
        return {};
    }
    const std::size_t order = taps.size() - 1;
    const auto first = full.begin() + static_cast<std::ptrdiff_t>(order / 2);
    if (order % 2 != 0) {
        // A two-point average multiplies the response by cos(omega/2).
        // Evaluate the unmodified full output at the true half-sample grid.
        Signal aligned(signal.size());
        for (std::size_t n=0;n<aligned.size();++n)
            aligned[n]=bandlimitedSample(full,n+.5*order);
        return aligned;
    }
    return Signal(first, first + static_cast<std::ptrdiff_t>(signal.size()));
}

Complex bandlimitedSample(const Signal& signal, double index)
{
    // Both packet waveforms use |f| <= 0.3125 Fs. Linear interpolation at
    // half a sample attenuates the band edge by cos(0.3125 pi). Use a
    // normalized Blackman-windowed sinc bank and an exact integer bypass.
    constexpr int radius=16, phases=1024;
    if (signal.empty() || !std::isfinite(index) || index<=-radius || index>=double(signal.size())+radius)
        return {};
    const auto pos=std::ptrdiff_t(std::floor(index));
    const auto phase=int((index-pos)*phases+.5);
    if (!phase || phase==phases) {
        const auto i=std::size_t(pos+(phase==phases));
        return i<signal.size()?signal[i]:Complex{};
    }
    using Taps=std::array<double,2*radius>;
    static const auto bank=[=] {
        std::vector<Taps> weights(phases);
        for (int p=1;p<phases;++p) {
            double sum=0;
            for (int j=0;j<2*radius;++j) {
                const double x=pi*(j-radius+1-double(p)/phases);
                const double w=.42+.5*std::cos(x/radius)+.08*std::cos(2*x/radius);
                sum+=weights[p][j]=w*std::sin(x)/x;
            }
            for (auto& h:weights[p]) h/=sum;
        }
        return weights;
    }();
    const auto start=pos-radius+1;
    const int begin=int(std::max<std::ptrdiff_t>(0,-start));
    const int end=int(std::min<std::ptrdiff_t>(2*radius,std::ptrdiff_t(signal.size())-start));
    double real=0,imag=0;
    const auto& taps=bank[phase];
    for (int j=begin;j<end;++j) {
        real+=signal[start+j].real()*taps[j];
        imag+=signal[start+j].imag()*taps[j];
    }
    return {real,imag};
}

Complex interpolate(const Signal& signal, double index)
{
    if (index <= -1 || index >= static_cast<double>(signal.size()) || signal.empty()) {
        return {};
    }
    if (index < 0) {
        return signal.front() * (1 + index);
    }
    const auto first = static_cast<std::size_t>(index);
    const double fraction = index - static_cast<double>(first);
    const Complex second = first + 1 < signal.size() ? signal[first + 1] : Complex{};
    return (1 - fraction) * signal[first] + fraction * second;
}

Spectrum spectrum(const Signal& signal, double sampleRate, bool complexInput,
                  Backend backend, bool filterResponse)
{
    if (signal.empty()) {
        return {};
    }
    std::size_t length = filterResponse ? 2048 : 1;
    while (length < signal.size()) {
        length *= 2;
    }
    auto data = signal;
    // A one-sided plot represents the displayed I trace, including after complex mixing.
    if (!complexInput) {
        for (auto& sample : data) sample.imag(0);
    }
    data.resize(length);
    fft(data, false, backend);
    const std::size_t bins = complexInput ? length : length / 2 + 1;
    Spectrum result;
    result.hz.reserve(bins);
    result.amplitude.reserve(bins);
    result.phase.reserve(bins);
    for (std::size_t k = 0; k < bins; ++k) {
        const auto bin = complexInput ? (k + length / 2) % length : k;
        const double position = static_cast<double>(k) - (complexInput ? length / 2.0 : 0);
        double scale = 1;
        if (!filterResponse) {
            scale = (!complexInput && k != 0 && k != length / 2 ? 2.0 : 1.0) / signal.size();
        }
        result.hz.push_back(position * sampleRate / length);
        result.amplitude.push_back(std::abs(data[bin]) * scale);
        result.phase.push_back(std::arg(data[bin]) * 180 / pi);
    }
    return result;
}

FilterMetrics measureFilter(const Filter& filter, const Spectrum& bins)
{
    const double missing = std::numeric_limits<double>::quiet_NaN();
    if (bins.hz.empty() || bins.hz.size() != bins.amplitude.size()) return {missing, missing, missing, missing};
    double passMin = std::numeric_limits<double>::infinity();
    double passMax = 0;
    double stopMax = 0;
    bool stopSeen = false;
    for (std::size_t i = 0; i < bins.hz.size(); ++i) {
        const auto amplitude = bins.amplitude[i];
        const auto ideal = targetAmplitude(filter, bins.hz[i]);
        if (ideal >= 1 - 1e-12) {
            passMin = std::min(passMin, amplitude);
            passMax = std::max(passMax, amplitude);
        } else if (ideal <= 1e-12) {
            stopMax = std::max(stopMax, amplitude);
            stopSeen = true;
        }
    }
    const double ripple = std::isfinite(passMin) && passMax > 1e-12
        ? 20 * std::log10(passMax / std::max(1e-12, passMin)) : missing;
    const double rejection = stopSeen ? -20 * std::log10(std::max(1e-12, stopMax)) : missing;
    const bool band = filter.kind == FilterKind::bandPass;
    const double center = band ? filter.carrier : 0;
    const auto first = std::lower_bound(bins.hz.begin(), bins.hz.end(), center);
    if (first == bins.hz.end()) return {ripple, rejection, missing, missing};
    const auto index = static_cast<std::ptrdiff_t>(first - bins.hz.begin());
    const auto limit = static_cast<std::ptrdiff_t>(bins.hz.size());
    const auto transition = [&](int direction) {
        auto last = index;
        double ninety = missing;
        for (auto at = index + direction; at >= 0 && at < limit; at += direction) {
            const double before = bins.amplitude[last];
            const double after = bins.amplitude[at];
            const auto crossing = [&](double level) {
                return bins.hz[last] + (bins.hz[at] - bins.hz[last]) * (before - level) / (before - after);
            };
            if (!std::isfinite(ninety) && before >= 0.9 && after < 0.9) ninety = crossing(0.9);
            if (std::isfinite(ninety) && before >= 0.1 && after < 0.1) return std::abs(crossing(0.1) - ninety);
            last = at;
        }
        return missing;
    };
    return {ripple, rejection, band ? transition(-1) : missing, transition(1)};
}

void mix(Signal& signal, double cyclesPerSample, double phase, bool downconvert, Backend backend)
{
    const double radians = 2 * pi * cyclesPerSample;
#ifdef PSKLAB_HAS_CUDA
    if (backend == Backend::cuda) {
        gpu::mix(signal, radians, phase, downconvert);
        return;
    }
#endif
    requireCpu(backend);
    for (std::size_t n = 0; n < signal.size(); ++n) {
        const double angle = radians * static_cast<double>(n) + phase;
        const auto carrier = std::polar(1.0, angle);
        if (downconvert) {
            signal[n] = 2.0 * signal[n].real() * std::conj(carrier);
        } else {
            signal[n] = {(signal[n] * carrier).real(), 0};
        }
    }
}

void addNoise(Signal& signal, double deviation, std::uint64_t seed, bool complexNoise, Backend backend)
{
    if (deviation == 0) {
        return;
    }
#ifdef PSKLAB_HAS_CUDA
    if (backend == Backend::cuda) {
        gpu::noise(signal, deviation, seed, complexNoise);
        return;
    }
#endif
    requireCpu(backend);
    for (std::size_t n = 0; n < signal.size(); ++n) {
        double i, q;
        detail::gaussian(seed, n, i, q);
        signal[n] += deviation * Complex(i, complexNoise ? q : 0);
    }
}

std::size_t countErrors(const Bits& expected, const Bits& actual, Backend backend)
{
    if (expected.size() != actual.size()) {
        throw std::invalid_argument("bit streams have different lengths");
    }
#ifdef PSKLAB_HAS_CUDA
    if (backend == Backend::cuda) {
        return gpu::errors(expected, actual);
    }
#endif
    requireCpu(backend);
    return static_cast<std::size_t>(std::inner_product(expected.begin(), expected.end(), actual.begin(),
        std::size_t{0}, std::plus<>{}, std::not_equal_to<>{}));
}

} // namespace psk
