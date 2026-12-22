#include "psklab/simulation.hpp"
#include "telegram.hpp"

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

constexpr int pilotCount = passbandPreamble;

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
    double gain = 0;
};

Signal preamble(Psk modulation)
{
    return modulateBits(randomBits(pilotCount * bitsPerSymbol(modulation), 0x50973), modulation);
}

double correlationScore(Complex sum, double energy, int length)
{
    const double denominator = std::sqrt(energy * length);
    return denominator > 1e-12 ? std::abs(sum) / denominator : 0;
}

Acquisition acquire(const Signal& signal, const Signal& training, int sps, bool recording, double latency)
{
    constexpr int trim = 5;
    Acquisition best;
    const double center = (sps - 1) * 0.5;
    std::array<Complex, pilotCount> correlations{};
    const auto check = [&](double delay) {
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
        double phaseStep = std::arg(phaseDifference);
        if (recording) {
            // Refine the one-symbol CFO estimate with a longer baseline.
            // First remove the coarse phase, so the 8-symbol lag is unambiguous.
            constexpr int lag = 8;
            Complex delta{};
            for (int k = trim + lag; k < pilotCount - trim; ++k)
                delta += correlations[k] * std::conj(correlations[k-lag]);
            phaseStep += std::arg(delta * std::polar(1., -lag*phaseStep))/lag;
        }
        Complex sum{};
        for (int k = trim; k < pilotCount - trim; ++k) {
            sum += correlations[k] * std::polar(1.0, -phaseStep * k);
        }
        const double score = correlationScore(sum, energy, pilotCount - 2 * trim);
        if (score > best.correlation) {
            best = {score, delay, std::arg(sum), phaseStep,std::abs(sum)/(pilotCount-2*trim)};
        }
    };
    if (recording) {
        // Unknown leading noise/silence. Search the recording on a quarter-T
        // grid, then refine the winning peak at half-sample resolution.
        const double end = double(signal.size()) - (pilotCount-.5)*sps;
        for (double delay = -.5*sps; delay <= end; delay += .25*sps) check(delay);
        const auto coarse = best.delay;
        for (int d = -sps; d <= sps; ++d) {
            const double delay = coarse + d*.5;
            if (delay >= -.5*sps && delay <= end) check(delay);
        }
    } else {
        for (int delta = -sps; delta <= (2 * maxFrameDelaySymbols + 1) * sps; ++delta)
            check(latency+delta * .5);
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

void recover(Run& run, const Signal& training, std::size_t fixedBits)
{
    const auto& reception = run.nodes[static_cast<std::size_t>(Node::rxLowPass)];
    const int sps = run.samplesPerSymbol;
    const int width = bitsPerSymbol(run.config.modulation);
    std::size_t wanted = run.telegram ? telegramHeaderBits : fixedBits;
    const double center = (sps - 1) * 0.5;
    Acquisition acquisition;
    // The message path preserves all three causal FIR transients. A
    // nominal receiver knows the specified filter delays, never the path.
    const double latency=run.config.firPath!=FirPath::aligned ? 1.5*run.config.filterOrder : 0.;
    acquisition.delay=latency;
    const bool feedback = !training.empty() && (!run.telegram || run.config.carrier.mode==SyncMode::closed);
    if (feedback) {
        acquisition = acquire(reception, training, sps, run.telegram.has_value(),latency);
        run.sync.pilotCorrelation = acquisition.correlation;
        run.sync.pilotAmplitude=acquisition.gain;
        measureAcquisition(run.sync, acquisition, reception, training, sps);
        run.sync.frequencyHz = acquisition.phaseStep * baud / (2 * pi);
        const double origin=(acquisition.delay-latency)/sps;
        run.sync.frameStartSymbols = static_cast<int>(std::lround(origin));
        run.sync.delaySymbols = origin - run.sync.frameStartSymbols;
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
    if(feedback) c.mode=SyncMode::closed;
    else if(c.hz!=0 || c.phaseDeg!=0 || c.clockPpm!=0) c.mode=SyncMode::open;
    LockDetector detector(run.carrier,c,acquisition.correlation,run.sync.frequencyHz,true);
    // Reject RF roundoff before slicing, including in the unframed
    // course receiver. Measure the observed waveform, never TX truth.
    const auto& rf=run.nodes[std::size_t(Node::channel)];
    double power=0;
    for (auto z:rf) power+=std::norm(z);
    run.inputRms=rf.empty()?0:std::sqrt(power/rf.size());
    // Nonzero RF energy need not project onto the BPSK decision axis.
    // In particular, the causal Type II BPF shifts a Nyquist LO by an
    // odd multiple of pi/2. Never slice the roundoff of that projection.
    bool energy=run.inputRms>observationFloor;
    if (energy && !feedback && run.config.modulation==Psk::bpsk) {
        double projection=0;
        for (std::size_t i=0;i<wanted;++i) {
            const auto x=interpolate(reception,(run.trainingSymbols+i)*sps+center+delay).real();
            projection+=x*x;
        }
        energy=projection>wanted*observationFloor*observationFloor;
    }
    if (!energy || (feedback && !run.sync.locked)) {
        run.erasure=energy ? Erasure::noLock : Erasure::noEnergy;
        run.sync.locked=false;
        run.carrier.acquisitionFailed=true;
        run.carrier.state=LockState::lost;
        return;
    }
    if (run.telegram) {
        run.telegram->status=TelegramStatus::truncated;
    }
    for (std::size_t symbol = 0; run.received.size() < wanted; ++symbol) {
        const double time = (symbol + run.trainingSymbols) * sps + center + delay;
        // interpolate() zero-extends waveforms for plotting. A missing
        // decision in an actual recording must never become a received bit.
        if (run.telegram && (time < 0 || time-run.config.filterOrder >
            double(run.nodes[std::size_t(Node::channel)].size())-1)) return;
        const Complex rotation = std::polar(1.0, -phase);
        const Complex sample = interpolate(reception, time) * rotation;
        const unsigned decision = pskDecision(sample, run.config.modulation);
        run.constellation.push_back(sample);
        run.decisionSample.push_back(time);
        run.decisionRotation.push_back(rotation);
        for (int b = width - 1; b >= 0 && run.received.size() < wanted; --b) {
            run.received.push_back(static_cast<std::uint8_t>((decision >> b) & 1));
        }
        if (run.telegram && run.received.size()==telegramHeaderBits) {
            wanted = telegram::readHeader(run.received,*run.telegram);
            if (!wanted) return;
        }
        if (c.mode!=SyncMode::ideal) {
            const Complex ideal = pskSymbol(decision, run.config.modulation);
            // A decision-directed Costas loop corrects the residual carrier rotation.
            const double phaseError = std::arg(sample * std::conj(ideal));
            detector.updatePsk(symbol+1,phaseError,speed*baud/(2*pi),phase,std::abs(sample),delay-latency);
            if(!feedback) continue;
            speed = std::clamp(speed + c.ki * phaseError, -1.45, 1.45);
            phase = std::remainder(phase + speed + c.kp * phaseError, 2 * pi);
            const Complex early = interpolate(reception, time - sps * 0.18);
            const Complex late = interpolate(reception, time + sps * 0.18);
            const double timingError = std::clamp(std::real((late - early) * rotation * std::conj(ideal)), -1.0, 1.0);
            timingVelocity = std::clamp(timingVelocity + sps * 0.00075 * timingError, -0.003 * sps, 0.003 * sps);
            delay += timingVelocity + sps * 0.047 * timingError;
            run.sync.phaseErrorDegrees.push_back(phaseError * 180 / pi);
            run.sync.timingOffsetSymbols.push_back((delay-latency) / sps);
        }
    }
    if (run.telegram) telegram::readBody(run.received,*run.telegram);
}

void measureDecisions(Run& run, const Signal& symbols, std::size_t firstData)
{
    Complex gain{};
    double topOfZero = -std::numeric_limits<double>::infinity();
    double bottomOfOne = std::numeric_limits<double>::infinity();
    const auto count = std::min(run.constellation.size(),symbols.size()-firstData);
    if (!count) return;
    double raw=0,trained=0;
    const bool calibrated=run.sync.locked && run.sync.pilotAmplitude>observationFloor;
    for (std::size_t i = 0; i < count; ++i) {
        const auto ideal = symbols[i + firstData];
        const auto actual = run.constellation[i];
        raw+=std::norm(actual*std::conj(run.decisionRotation[i])-ideal);
        if (calibrated) trained+=std::norm(actual/run.sync.pilotAmplitude-ideal);
        gain += actual * std::conj(ideal);
        if (run.config.modulation == Psk::bpsk) {
            if (ideal.real() > 0) bottomOfOne = std::min(bottomOfOne, actual.real());
            else topOfZero = std::max(topOfZero, actual.real());
        }
    }
    gain /= static_cast<double>(count);
    run.decisionGain = gain;
    run.rawEvm=100*std::sqrt(raw/count);
    if (calibrated) run.trainedEvm=100*std::sqrt(trained/count);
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

PassbandReceiver receiverPreset(const Configuration& c)
{
    return {c.sampleRate,c.filterOrder,c.bandwidth,c.filterMethod,c.courseWindowTarget,
            c.modulation,c.backend,c.recoverSync ? SyncMode::closed : c.carrier.mode,c.carrier.kp,c.carrier.ki,
            c.firPath==FirPath::blocked ? c.blockSize : 0};
}

namespace {

void makeFilters(Run& run)
{
    const auto& c=run.config;
    run.lpfSpec = {FilterKind::lowPass,c.filterMethod,c.filterOrder,double(c.sampleRate),
                   carrierHz,c.bandwidth,c.courseWindowTarget};
    run.bpfSpec = run.lpfSpec;
    run.bpfSpec.kind = FilterKind::bandPass;
    run.lpf = designFir(run.lpfSpec);
    run.bpf = designFir(run.bpfSpec);
}

Signal filterStage(Run& run, const Signal& input, int stage)
{
    const auto& c=run.config;
    const auto& taps=stage==1 ? run.bpf : run.lpf;
    switch (c.firPath) {
    case FirPath::causal: return convolve(input,taps,c.backend);
    case FirPath::blocked: return convolveBlocks(input,taps,c.backend,c.blockSize);
    case FirPath::aligned:
        return alignedFir(input,taps,c.backend,c.captureFir ? &run.firBeforeAlignment[stage] : nullptr);
    }
    throw std::invalid_argument("unknown FIR mode");
}

void demodulate(Run& run, const Signal& training, std::size_t fixedBits)
{
    auto& [base, shaped, transmitted, received, bandpassed, mixed, restored] = run.nodes;
    const auto backend = run.config.backend;
    bandpassed = filterStage(run,received,1);
    mixed = bandpassed;
    const double cycles=double(carrierHz)/run.config.sampleRate;
    // Match the nominal LO phase at the centre of the causal band-pass FIR.
    mix(mixed, cycles, run.config.firPath==FirPath::aligned ? 0. : -pi*cycles*run.config.filterOrder, true, backend);
    restored = filterStage(run,mixed,2);
    recover(run,training,fixedBits);
}

Run simulateBurst(const Configuration& config, const Bits& payload, bool framed)
{
    validate(config, payload);
    const auto start = std::chrono::steady_clock::now();
    resetDevicePeak();
    Run run;
    run.config = config;
    run.bcd = payload.empty();
    run.sent = payload.empty() ? encodeBcd(config.studentId) : payload;
    run.samplesPerSymbol = config.sampleRate / baud;
    const double fs = config.sampleRate;
    const auto backend = config.backend;
    const auto& channel = config.channel;

    makeFilters(run);

    auto symbols = modulateBits(run.sent, config.modulation);
    Signal training;
    if (framed || config.recoverSync || config.carrier.mode==SyncMode::closed) {
        training = preamble(config.modulation);
        symbols.insert(symbols.begin(), training.begin(), training.end());
        run.trainingSymbols = pilotCount;
    }
    auto& [base, shaped, transmitted, received, bandpassed, mixed, restored] = run.nodes;
    base.reserve(symbols.size() * run.samplesPerSymbol);
    for (const auto symbol : symbols) {
        base.insert(base.end(), run.samplesPerSymbol, symbol);
    }
    shaped = filterStage(run,base,0);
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
            received[n] = bandlimitedSample(shaped, n / clock - delay);
        }
        // Apply the stochastic and step terms before the real passband mixer.
        // The course channel below already supplies phase, CFO and clock skew.
        auto extra=config.carrier;
        extra.phaseDeg=extra.hz=extra.clockPpm=0;
        BurstOscillator oscillator(extra,fs,channel.seed);
        oscillator.apply(received,0,static_cast<std::size_t>(std::max(0.,std::round(
            ((run.trainingSymbols+8)*run.samplesPerSymbol+delay+
             (config.firPath==FirPath::aligned ? 0. : .5*config.filterOrder))*clock))));
        // A complex path rotates the envelope, before conversion to a real RF waveform.
        channel.radio.apply(received,fs,channel.seed,0);
        // A sampling clock mismatch scales the measured carrier as well as
        // the envelope. The separate start-of-frame offset shifts its epoch.
        mix(received, (carrierHz + channel.frequencyHz) / (fs*clock),
            channel.phaseDegrees * pi / 180, false, backend);
    } else {
        received = transmitted;
    }
    if (channel.echoGain != 0) {
        const auto delay = static_cast<std::size_t>(channel.echoSamples);
        if (config.firPath!=FirPath::aligned) received.resize(received.size()+delay);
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
    if (framed) {
        auto rx = receiveTelegram(receiverPreset(config),std::move(received));
        // Rejoin the two sides only for instruments and error measurement.
        for (std::size_t i=0; i<3; ++i) rx.nodes[i]=std::move(run.nodes[i]);
        rx.sent=std::move(run.sent);
        rx.config=config;
        rx.config.recoverSync=rx.carrier.settings.mode==SyncMode::closed;
        // Attach injected settings for post-run diagnostics only.
        rx.carrier.settings.hz=channel.frequencyHz;
        rx.carrier.settings.phaseDeg=channel.phaseDegrees;
        rx.carrier.settings.clockPpm=channel.clockPpm;
        rx.carrier.settings.jumpDeg=config.carrier.jumpDeg;
        rx.carrier.settings.driftHzPerS=config.carrier.driftHzPerS;
        rx.carrier.settings.noiseDeg=config.carrier.noiseDeg;
        rx.noiseDeviation=run.noiseDeviation;
        run=std::move(rx);
    } else {
        // The syllabus fixes BCD to 16 bits. A BER trial specifies its
        // observation length separately; neither is a variable-length packet.
        demodulate(run,training,payload.empty() ? 16 : payload.size());
    }
    measureDecisions(run, symbols, training.size());
    if (run.sent.size()==run.received.size())
        run.bitErrors = countErrors(run.sent, run.received, backend);
    else
        for (std::size_t i=0;i<std::min(run.sent.size(),run.received.size());++i)
            run.bitErrors += run.sent[i]!=run.received[i];
    run.recoveredId = payload.empty() ? decodeBcd(run.received) : std::string{};
    run.gpuBytes = devicePeak();
    run.milliseconds = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    return run;
}

} // namespace

Run simulate(const Configuration& config, const Bits& payload)
{
    return simulateBurst(config,payload,false);
}

Run simulateTelegram(const Configuration& config, const std::vector<std::uint8_t>& payload,
                     bool binary, std::uint8_t sequence)
{
    auto causal=config;
    if (causal.firPath==FirPath::aligned) causal.firPath=FirPath::causal;
    return simulateBurst(causal,telegram::encode(payload,binary,sequence),true);
}

Run receiveTelegram(const PassbandReceiver& preset, Signal recording)
{
    Run rx;
    auto& c = rx.config;
    c.studentId.clear();
    c.channel.noise=false;
    c.sampleRate=preset.sampleRate;
    c.filterOrder=preset.filterOrder;
    c.filterMethod=preset.method;
    c.courseWindowTarget=preset.courseWindowTarget;
    c.bandwidth=preset.bandwidth;
    c.modulation=preset.modulation;
    c.backend=preset.backend;
    c.firPath=preset.blockSize ? FirPath::blocked : FirPath::causal;
    c.blockSize=preset.blockSize;
    c.carrier.mode=preset.mode;
    c.carrier.kp=preset.kp;
    c.carrier.ki=preset.ki;
    c.recoverSync=preset.mode==SyncMode::closed;
    validate(c,{});
    if (recording.size()>std::size_t(c.sampleRate)*60 ||
        std::any_of(recording.begin(),recording.end(),[](Complex v){
            return !std::isfinite(v.real()) || v.imag()!=0;
        })) throw std::invalid_argument("expected up to 60 seconds of real passband samples");
    rx.samplesPerSymbol=c.sampleRate/baud;
    rx.trainingSymbols=pilotCount;
    rx.telegram.emplace();
    makeFilters(rx);
    rx.nodes[std::size_t(Node::channel)]=std::move(recording);
    demodulate(rx,preamble(preset.modulation),0);
    return rx;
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

namespace {

Signal frameDft(const Signal& frame)
{
    // Bluestein's identity computes the exact N-point grid for arbitrary
    // frame lengths. Padding the frame itself would change the line spacing.
    const auto n=frame.size();
    if (n<256) return dft(frame);
    std::size_t m=1;
    while (m<2*n-1) m*=2;
    Signal a(m),b(m);
    const auto chirp=[n](std::size_t k) {
        return std::polar(1.,pi*double((std::uint64_t(k)*k)%(2*n))/n);
    };
    for (std::size_t i=0; i<n; ++i) {
        b[i]=chirp(i);
        if (i) b[m-i]=b[i];
        a[i]=frame[i]*std::conj(b[i]);
    }
    fft(a);
    fft(b);
    for (std::size_t i=0; i<m; ++i) a[i]*=b[i];
    fft(a,true);
    a.resize(n);
    for (std::size_t i=0; i<n; ++i) a[i]*=std::conj(chirp(i));
    return a;
}

} // namespace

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
    const auto coefficients = frameDft(frame);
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
    pulse = run.config.firPath==FirPath::aligned ? alignedFir(pulse,run.lpf,Backend::cpu) : convolve(pulse,run.lpf,Backend::cpu);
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
            const auto compared=std::min(result.received.size(),result.sent.size());
            const auto missing=std::numeric_limits<double>::quiet_NaN();
            const double ber=compared ? double(result.bitErrors)/compared : missing;
            points.push_back({rate, db, bitCount, result.bitErrors, ber,
                !compared ? missing : result.bitErrors == 0 ? -std::expm1(std::log(0.05)/compared) : 0,
                0.5 * std::erfc(std::sqrt(std::pow(10.0, db / 10))), result.milliseconds,compared});
        }
    }
    return points;
}

} // namespace psk
