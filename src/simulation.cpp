#include "psklab/simulation.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <numeric>
#include <random>
#include <stdexcept>
#include <utility>

namespace psk {
namespace {

constexpr int pilotCount = 64;

unsigned gray(unsigned value)
{
    return value ^ (value >> 1);
}

unsigned inverseGray(unsigned value)
{
    unsigned result = value;
    while ((value >>= 1) != 0) {
        result ^= value;
    }
    return result;
}

bool validNumber(double value, double minimum, double maximum)
{
    return std::isfinite(value) && value >= minimum && value <= maximum;
}

void validate(const Configuration& config, const Bits& bits)
{
    const auto& c = config.channel;
    if (std::find(sampleRates.begin(), sampleRates.end(), config.sampleRate) == sampleRates.end()
        || std::find(filterOrders.begin(), filterOrders.end(), config.filterOrder) == filterOrders.end()
        || !c.radio.valid() || !config.carrier.valid() || !validNumber(config.bandwidth, 0.4, 2)
        || !validNumber(c.ebN0Db, -30, 60) || !validNumber(c.phaseDegrees, -360, 360)
        || !validNumber(c.frequencyHz, -40, 40) || !validNumber(c.delaySymbols, -0.48, 0.48)
        || c.frameDelaySymbols < 0 || c.frameDelaySymbols > maxFrameDelaySymbols
        || !validNumber(c.clockPpm, -1000, 1000) || !validNumber(c.echoGain, 0, 0.95)
        || !validNumber(c.fadeDepth, 0, 0.9) || c.echoSamples < 1 || c.echoSamples > 80
        || bits.size() > 32768
        || std::any_of(bits.begin(), bits.end(), [](auto bit) { return bit > 1; })) {
        throw std::invalid_argument("invalid simulation parameters");
    }
}

Signal modulateBits(const Bits& bits, Psk modulation)
{
    const auto width = static_cast<std::size_t>(bitsPerSymbol(modulation));
    Signal symbols;
    symbols.reserve((bits.size() + width - 1) / width);
    for (std::size_t i = 0; i < bits.size(); i += width) {
        unsigned word = 0;
        for (std::size_t b = 0; b < width; ++b) {
            word = (word << 1) | (i + b < bits.size() ? bits[i + b] : 0);
        }
        symbols.push_back(pskSymbol(word, modulation));
    }
    return symbols;
}

struct Acquisition {
    double correlation = 0;
    double delay = 0;
    double phase = 0;
    double phaseStep = 0;
};

double correlationScore(Complex sum, double energy, int length)
{
    const double denominator = std::sqrt(energy * length);
    return denominator > 1e-12 ? std::abs(sum) / denominator : 0;
}

Acquisition acquire(const Signal& signal, const Signal& training, int sps)
{
    constexpr int trim = 5;
    Acquisition best;
    const double center = (sps - 1) * 0.5;
    std::array<Complex, pilotCount> correlations{};
    for (int delta = -sps; delta <= (2 * maxFrameDelaySymbols + 1) * sps; ++delta) {
        const double delay = delta * 0.5;
        Complex phaseDifference{};
        double energy = 0;
        for (int k = trim; k < pilotCount - trim; ++k) {
            auto& sample = correlations[k];
            sample = interpolate(signal, k * sps + center + delay) * std::conj(training[k]);
            energy += std::norm(sample);
            if (k > trim) {
                phaseDifference += sample * std::conj(correlations[k - 1]);
            }
        }
        const double phaseStep = std::arg(phaseDifference);
        Complex sum{};
        for (int k = trim; k < pilotCount - trim; ++k) {
            sum += correlations[k] * std::polar(1.0, -phaseStep * k);
        }
        const double score = correlationScore(sum, energy, pilotCount - 2 * trim);
        if (score > best.correlation) {
            best = {score, delay, std::arg(sum), phaseStep};
        }
    }
    return best;
}

void measureAcquisition(SyncResult& sync, const Acquisition& acquisition, const Signal& reception,
                        const Signal& training, int sps)
{
    constexpr int trim = 5;
    constexpr double lockThreshold = 0.68;
    Complex sum{};
    double energy = 0;
    for (int k = trim; k < pilotCount - trim; ++k) {
        const auto sample = interpolate(reception, k * sps + (sps - 1) * 0.5 + acquisition.delay) * std::conj(training[k]);
        sum += sample * std::polar(1.0, -acquisition.phaseStep * k);
        energy += std::norm(sample);
        if (k >= 19) sync.acquisitionCorrelation.push_back(correlationScore(sum, energy, k - trim + 1));
    }
    sync.locked = acquisition.correlation >= lockThreshold;
    if (sync.locked) {
        const auto lastBelow = std::find_if(sync.acquisitionCorrelation.crbegin(), sync.acquisitionCorrelation.crend(),
            [&](double score) { return score < lockThreshold; });
        const double observed = 20.0 + (lastBelow == sync.acquisitionCorrelation.crend() ? 0.0
            : static_cast<double>(sync.acquisitionCorrelation.crend() - lastBelow));
        sync.acquisitionMs = (observed + std::max(0.0, acquisition.delay / sps)) * 1000 / baud;
    }
}

void recover(Run& run, const Signal& training)
{
    const auto& reception = run.nodes[static_cast<std::size_t>(Node::rxLowPass)];
    const int sps = run.samplesPerSymbol;
    const int width = bitsPerSymbol(run.config.modulation);
    const std::size_t dataSymbols = (run.sent.size() + width - 1) / width;
    const double center = (sps - 1) * 0.5;
    Acquisition acquisition;
    if (!training.empty()) {
        acquisition = acquire(reception, training, sps);
        run.sync.pilotCorrelation = acquisition.correlation;
        measureAcquisition(run.sync, acquisition, reception, training, sps);
        run.sync.frequencyHz = acquisition.phaseStep * baud / (2 * pi);
        run.sync.frameStartSymbols = static_cast<int>(std::lround(acquisition.delay / sps));
        run.sync.delaySymbols = acquisition.delay / sps - run.sync.frameStartSymbols;
        run.sync.initialPhaseDegrees = acquisition.phase * 180 / pi;
    }
    double delay = acquisition.delay;
    double timingVelocity = 0;
    double speed = acquisition.phaseStep;
    double phase = acquisition.phase + speed * run.trainingSymbols;
    auto c=run.config.carrier;
    const auto& physical=run.config.channel;
    c.hz=physical.frequencyHz;
    c.phaseDeg=physical.phaseDegrees;
    c.clockPpm=physical.clockPpm;
    if(!training.empty()) c.mode=SyncMode::closed;
    else if(c.hz!=0 || c.phaseDeg!=0 || c.clockPpm!=0) c.mode=SyncMode::open;
    LockDetector detector(run.carrier,c,acquisition.correlation,run.sync.frequencyHz,true);
    for (std::size_t symbol = 0; symbol < dataSymbols; ++symbol) {
        const double time = (symbol + run.trainingSymbols) * sps + center + delay;
        const Complex rotation = std::polar(1.0, -phase);
        const Complex sample = interpolate(reception, time) * rotation;
        const unsigned decision = pskDecision(sample, run.config.modulation);
        run.constellation.push_back(sample);
        run.decisionSample.push_back(time);
        run.decisionRotation.push_back(rotation);
        for (int b = width - 1; b >= 0 && run.received.size() < run.sent.size(); --b) {
            run.received.push_back(static_cast<std::uint8_t>((decision >> b) & 1));
        }
        if (c.mode!=SyncMode::ideal) {
            const Complex ideal = pskSymbol(decision, run.config.modulation);
            // A decision-directed Costas loop corrects the residual carrier rotation.
            const double phaseError = std::arg(sample * std::conj(ideal));
            detector.updatePsk(symbol+1,phaseError,speed*baud/(2*pi),phase,std::abs(sample),delay);
            if(training.empty()) continue;
            speed = std::clamp(speed + c.ki * phaseError, -1.45, 1.45);
            phase = std::remainder(phase + speed + c.kp * phaseError, 2 * pi);
            const Complex early = interpolate(reception, time - sps * 0.18);
            const Complex late = interpolate(reception, time + sps * 0.18);
            const double timingError = std::clamp(std::real((late - early) * rotation * std::conj(ideal)), -1.0, 1.0);
            timingVelocity = std::clamp(timingVelocity + sps * 0.00075 * timingError, -0.003 * sps, 0.003 * sps);
            delay += timingVelocity + sps * 0.047 * timingError;
            run.sync.phaseErrorDegrees.push_back(phaseError * 180 / pi);
            run.sync.timingOffsetSymbols.push_back(delay / sps);
        }
    }
}

void measureDecisions(Run& run, const Signal& symbols, std::size_t firstData)
{
    Complex gain{};
    double topOfZero = -std::numeric_limits<double>::infinity();
    double bottomOfOne = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < run.constellation.size(); ++i) {
        const auto ideal = symbols[i + firstData];
        const auto actual = run.constellation[i];
        gain += actual * std::conj(ideal);
        if (run.config.modulation == Psk::bpsk) {
            if (ideal.real() > 0) bottomOfOne = std::min(bottomOfOne, actual.real());
            else topOfZero = std::max(topOfZero, actual.real());
        }
    }
    const auto count = run.constellation.size();
    gain /= static_cast<double>(count);
    run.decisionGain = gain;
    if (std::abs(gain) > 1e-10) {
        double error = 0;
        for (std::size_t i = 0; i < count; ++i) error += std::norm(run.constellation[i] - gain * symbols[i + firstData]);
        run.evmPercent = 100 * std::sqrt(error / count) / std::abs(gain);
    }
    run.eyeAvailable = std::isfinite(bottomOfOne) && std::isfinite(topOfZero);
    if (run.eyeAvailable) run.eyeOpening = bottomOfOne - topOfZero;
}

} // namespace

int bitsPerSymbol(Psk modulation)
{
    switch (modulation) {
    case Psk::bpsk: return 1;
    case Psk::qpsk: return 2;
    case Psk::psk8: return 3;
    }
    throw std::invalid_argument("unknown PSK modulation");
}

Complex pskSymbol(unsigned word, Psk modulation)
{
    if (modulation == Psk::bpsk) {
        return {word == 0 ? -1.0 : 1.0, 0};
    }
    const int order = static_cast<int>(modulation);
    return std::polar(1.0, (2 * inverseGray(word) + 1) * pi / order);
}

unsigned pskDecision(Complex sample, Psk modulation)
{
    if (modulation == Psk::bpsk) {
        return sample.real() >= 0 ? 1U : 0U;
    }
    const int order = static_cast<int>(modulation);
    const auto index = static_cast<int>(std::lround(std::arg(sample) * order / (2 * pi) - 0.5));
    return gray(static_cast<unsigned>((index + order) % order));
}

Bits encodeBcd(std::string_view digits)
{
    if (digits.size() != 4) {
        throw std::invalid_argument("student ID must contain four decimal digits");
    }
    Bits bits;
    for (char digit : digits) {
        if (digit < '0' || digit > '9') {
            throw std::invalid_argument("student ID must contain four decimal digits");
        }
        for (int b = 3; b >= 0; --b) {
            bits.push_back(static_cast<std::uint8_t>(((digit - '0') >> b) & 1));
        }
    }
    return bits;
}

std::string decodeBcd(const Bits& bits)
{
    if (bits.size() != 16) {
        return {};
    }
    std::string digits;
    for (std::size_t i = 0; i < 16; i += 4) {
        const int value = 8 * bits[i] + 4 * bits[i + 1] + 2 * bits[i + 2] + bits[i + 3];
        digits.push_back(value < 10 ? static_cast<char>('0' + value) : '?');
    }
    return digits;
}

Bits randomBits(std::size_t count, std::uint64_t seed)
{
    std::mt19937_64 generator(seed);
    Bits bits(count);
    for (auto& bit : bits) {
        bit = static_cast<std::uint8_t>(generator() & 1);
    }
    return bits;
}

Run simulate(const Configuration& config, const Bits& payload)
{
    validate(config, payload);
    const auto start = std::chrono::steady_clock::now();
    resetDevicePeak();
    Run run;
    run.config = config;
    run.sent = payload.empty() ? encodeBcd(config.studentId) : payload;
    run.samplesPerSymbol = config.sampleRate / baud;
    const double fs = config.sampleRate;
    const auto backend = config.backend;
    const auto& channel = config.channel;

    run.lpfSpec = {FilterKind::lowPass, config.filterMethod, config.filterOrder, fs,
                   carrierHz, config.bandwidth, config.courseWindowTarget};
    run.bpfSpec = run.lpfSpec;
    run.bpfSpec.kind = FilterKind::bandPass;
    run.lpf = designFir(run.lpfSpec);
    run.bpf = designFir(run.bpfSpec);

    auto symbols = modulateBits(run.sent, config.modulation);
    Signal training;
    if (config.recoverSync || config.carrier.mode==SyncMode::closed) {
        training = modulateBits(randomBits(pilotCount * bitsPerSymbol(config.modulation), 0x50973),
                                config.modulation);
        symbols.insert(symbols.begin(), training.begin(), training.end());
        run.trainingSymbols = pilotCount;
    }
    auto& [base, shaped, transmitted, received, bandpassed, mixed, restored] = run.nodes;
    base.reserve(symbols.size() * run.samplesPerSymbol);
    for (const auto symbol : symbols) {
        base.insert(base.end(), run.samplesPerSymbol, symbol);
    }
    shaped = alignedFir(base, run.lpf, backend);
    transmitted = shaped;
    mix(transmitted, carrierHz / fs, 0, false, backend);

    if (channel.frameDelaySymbols != 0 || channel.delaySymbols != 0 || channel.clockPpm != 0
        || channel.frequencyHz != 0 || channel.phaseDegrees != 0
        || config.carrier.mode!=SyncMode::ideal || channel.radio.model!=Fading::none) {
        const double delay = (channel.frameDelaySymbols + channel.delaySymbols) * run.samplesPerSymbol;
        const double clock = 1 + channel.clockPpm * 1e-6;
        const double added = std::max(0.0, (shaped.size() + delay) * clock - shaped.size());
        received.resize(shaped.size() + static_cast<std::size_t>(std::ceil(added)));
        for (std::size_t n = 0; n < received.size(); ++n) {
            received[n] = interpolate(shaped, n / clock - delay);
        }
        // Apply the stochastic and step terms before the real passband mixer.
        // The course channel below already supplies phase, CFO and clock skew.
        auto extra=config.carrier;
        extra.phaseDeg=extra.hz=extra.clockPpm=0;
        BurstOscillator oscillator(extra,fs,channel.seed);
        oscillator.apply(received,0,static_cast<std::size_t>(std::max(0.,std::round(
            ((run.trainingSymbols+8)*run.samplesPerSymbol+delay)*clock))));
        // A complex path rotates the envelope, before conversion to a real RF waveform.
        channel.radio.apply(received,fs,channel.seed,0);
        mix(received, (carrierHz + channel.frequencyHz) / fs,
            channel.phaseDegrees * pi / 180, false, backend);
    } else {
        received = transmitted;
    }
    if (channel.echoGain != 0) {
        const auto delay = static_cast<std::size_t>(channel.echoSamples);
        for (std::size_t n = received.size(); n > delay;) {
            --n;
            received[n] += channel.echoGain * received[n - delay];
        }
    }
    if (channel.fadeDepth != 0) {
        for (std::size_t n = 0; n < received.size(); ++n) {
            received[n] *= 1 - 0.5 * channel.fadeDepth * (1 - std::cos(2 * pi * 3 * n / fs));
        }
    }
    if (channel.noise) {
        const double energy = std::accumulate(transmitted.begin(), transmitted.end(), 0.0,
            [](double sum, Complex value) { return sum + std::norm(value); });
        const double eb = energy / (symbols.size() * bitsPerSymbol(config.modulation));
        run.noiseDeviation = std::sqrt(eb / (2 * std::pow(10.0, channel.ebN0Db / 10)));
        addNoise(received, run.noiseDeviation, channel.seed, false, backend);
    }
    bandpassed = alignedFir(received, run.bpf, backend);
    mixed = bandpassed;
    mix(mixed, carrierHz / fs, 0, true, backend);
    restored = alignedFir(mixed, run.lpf, backend);
    recover(run, training);
    measureDecisions(run, symbols, training.size());
    run.bitErrors = countErrors(run.sent, run.received, backend);
    run.recoveredId = payload.empty() ? decodeBcd(run.received) : std::string{};
    run.gpuBytes = devicePeak();
    run.milliseconds = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    return run;
}

Signal channelNoise(const Run& run)
{
    Signal noise(run.nodes[static_cast<std::size_t>(Node::channel)].size());
    addNoise(noise, run.noiseDeviation, run.config.channel.seed, false, run.config.backend);
    return noise;
}

Signal reconstructedSymbols(const Run& run)
{
    Signal restored;
    restored.reserve(run.constellation.size() * run.samplesPerSymbol);
    const auto modulation = run.config.modulation;
    for (const auto sample : run.constellation) {
        const auto symbol = pskSymbol(pskDecision(sample, modulation), modulation);
        restored.insert(restored.end(), run.samplesPerSymbol, symbol);
    }
    return restored;
}

PassbandSpectrumStudy studyPassbandSpectra(const Run& run)
{
    const double fs = run.config.sampleRate;
    const auto& frame = run.nodes[static_cast<std::size_t>(Node::modulated)];
    if (frame.empty() || run.lpf.empty() || run.samplesPerSymbol <= 0 || fs <= 0) {
        throw std::invalid_argument("a completed passband run is required");
    }

    PassbandSpectrumStudy study;
    auto samples = spectrum(frame, fs, true, Backend::cpu);
    study.finiteFrame = {std::move(samples.hz), std::move(samples.amplitude)};

    // One unpadded frame is one period. Its DFT divided by N gives the Fourier series coefficients.
    const auto coefficients = dft(frame);
    const auto length = coefficients.size();
    const auto half = static_cast<std::ptrdiff_t>(length / 2);
    study.periodicLines.hz.reserve(length);
    study.periodicLines.value.reserve(length);
    for (std::size_t i = 0; i < length; ++i) {
        const auto harmonic = static_cast<std::ptrdiff_t>(i) - half;
        const auto bin = harmonic < 0 ? length - static_cast<std::size_t>(-harmonic) : static_cast<std::size_t>(harmonic);
        study.periodicLines.hz.push_back(harmonic * fs / length);
        study.periodicLines.value.push_back(std::abs(coefficients[bin]) / length);
    }

    // The carrier makes exactly five cycles per symbol here. Filter and modulate one padded unit symbol
    // to retain the full pulse, including FIR tails and the same half-sample alignment as the experiment.
    const auto width = static_cast<std::size_t>(run.samplesPerSymbol);
    const auto margin = run.lpf.size() - 1;
    Signal pulse(width + 2 * margin);
    std::fill_n(pulse.begin() + static_cast<std::ptrdiff_t>(margin), width, Complex{1, 0});
    pulse = alignedFir(pulse, run.lpf, Backend::cpu);
    mix(pulse, carrierHz / fs, -2 * pi * carrierHz / fs * margin, false, Backend::cpu);
    auto pulseResponse = spectrum(pulse, fs, true, Backend::cpu, true);
    // Independent equiprobable ±1 symbols have zero mean and unit variance. Average over a symbol.
    for (auto& magnitude : pulseResponse.amplitude) magnitude = magnitude * magnitude / (width * fs);
    study.randomBpskPsd = {std::move(pulseResponse.hz), std::move(pulseResponse.amplitude)};
    return study;
}

std::vector<ErrorPoint> sweep(Configuration config, const std::vector<int>& rates,
                              const std::vector<double>& levels, std::size_t bitCount,
                              const std::function<bool(const Run&)>& onPoint)
{
    if (bitCount == 0 || bitCount > 32768) {
        throw std::invalid_argument("BER sample must contain 1 to 32768 bits");
    }
    const Bits bits = randomBits(bitCount, config.channel.seed ^ 0x1a0427);
    std::vector<ErrorPoint> points;
    config.channel.noise = true;
    for (const int rate : rates) {
        config.sampleRate = rate;
        for (const double db : levels) {
            config.channel.ebN0Db = db;
            const auto result = simulate(config, bits);
            if (onPoint && !onPoint(result)) return {};
            const double ber = static_cast<double>(result.bitErrors) / bitCount;
            points.push_back({rate, db, bitCount, result.bitErrors, ber,
                result.bitErrors == 0 ? -std::expm1(std::log(0.05) / bitCount) : 0,
                0.5 * std::erfc(std::sqrt(std::pow(10.0, db / 10))), result.milliseconds});
        }
    }
    return points;
}

} // namespace psk
