#include "psklab/link.hpp"
#include "framing.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace psk {
namespace {

using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t headerBytes = 12;
constexpr int fftSize = 64;
constexpr int prefix = 16;
constexpr int usedTones = 40;
constexpr int rate = 2;
constexpr int pulseSpan = 10;
constexpr int pilotPeriod = 9; // eight PSK data symbols followed by a pilot
constexpr double rolloff = 0.25;
static_assert(nominalLinkBandwidthFraction == (1 + rolloff) / rate);
static_assert(nominalLinkBandwidthFraction == static_cast<double>(usedTones) / fftSize);

struct Burst {
    Bits decoded;
    std::size_t samples;
    AirUsage air;
    std::array<std::size_t, 6> tones{};
    CarrierReport carrier;
    double mobileMarginDb = 0;
};

void appendBits(Bits& bits, unsigned word, int width)
{
    for (int b = width - 1; b >= 0; --b) {
        bits.push_back(static_cast<std::uint8_t>((word >> b) & 1));
    }
}

unsigned readBits(const Bits& bits, std::size_t pos, int width)
{
    unsigned word = 0;
    for (int b = 0; b < width; ++b, ++pos) {
        word = (word << 1) | (pos < bits.size() ? bits[pos] : 0);
    }
    return word;
}

void appendWord(Bytes& bytes, std::uint32_t word)
{
    for (int shift = 0; shift < 32; shift += 8) {
        bytes.push_back(static_cast<std::uint8_t>(word >> shift));
    }
}

std::uint32_t readWord(const Bytes& bytes, std::size_t index)
{
    std::uint32_t word = 0;
    for (int shift = 0; shift < 32; shift += 8, ++index) {
        word |= static_cast<std::uint32_t>(bytes[index]) << shift;
    }
    return word;
}

using framing::crc32;

Bits frameBits(const Bytes& payload, std::uint32_t sequence, bool last, bool fec, SymbolTrace* trace)
{
    Bytes frame{'P', 'S', 'K', '1'};
    appendWord(frame, sequence);
    frame.push_back(static_cast<std::uint8_t>(payload.size() & 0xff));
    frame.push_back(static_cast<std::uint8_t>(payload.size() >> 8));
    frame.push_back(last ? 1 : 0);
    frame.push_back(0);
    frame.insert(frame.end(), payload.begin(), payload.end());
    frame.resize(headerBytes + payloadBytes);
    appendWord(frame, crc32(frame, frame.size()));
    if (trace) trace->framed=frame;
    Bits bits;
    bits.reserve(frame.size() * 8);
    for (const auto byte : frame) {
        appendBits(bits, byte, 8);
    }
    if (!fec) {
        return bits;
    }

    return framing::encode(bits);
}

void parseFrame(Delivery& delivery, const Bits& decoded, std::uint32_t expectedSequence, bool fec, SymbolTrace* trace)
{
    Bits bits;
    const Bits* source = &decoded;
    if (fec) {
        bits = framing::decode(decoded, delivery.correctedWords, trace ? &trace->correctedWords : nullptr);
        source = &bits;
    }
    Bytes frame;
    for (std::size_t i = 0; i < source->size(); i += 8) {
        frame.push_back(static_cast<std::uint8_t>(readBits(*source, i, 8)));
    }
    if (trace) trace->recovered=frame;
    constexpr auto protectedBytes = headerBytes + payloadBytes;
    if (frame.size() != protectedBytes + 4 || frame[0] != 'P' || frame[1] != 'S'
        || frame[2] != 'K' || frame[3] != '1' || frame[10] > 1 || frame[11] != 0) {
        delivery.failure = FrameFailure::header;
        return;
    }
    if (readWord(frame, 4) != expectedSequence) {
        delivery.failure = FrameFailure::sequence;
        return;
    }
    if (readWord(frame, protectedBytes) != crc32(frame, protectedBytes)) {
        delivery.failure = FrameFailure::crc;
        return;
    }
    const auto length = static_cast<std::size_t>(frame[8]) + (static_cast<std::size_t>(frame[9]) << 8);
    if (length > payloadBytes) {
        delivery.failure = FrameFailure::length;
        return;
    }
    delivery.finalFrame = frame[10] != 0;
    delivery.payload.assign(frame.begin() + headerBytes,
                            frame.begin() + static_cast<std::ptrdiff_t>(headerBytes + length));
    delivery.valid = true;
}

// Capture a fixed search window around each burst. The receiver estimates
// its origin from known training only. Extra RX samples are not TX air time.
struct TimingWindow {
    int interval;
    double origin = 0;
    std::size_t nominal=0;
    bool enabled(const LinkConfig& c) const {
        // Both impaired receivers see the same guard, even at zero injected
        // delay. The estimator never learns whether a timing fault exists.
        return c.carrier.mode!=SyncMode::ideal;
    }
    void propagate(Signal& samples, const LinkConfig& c, std::size_t offset) {
        nominal=samples.size();
        if (!enabled(c)) return;
        const double shift=(c.frameDelaySymbols+c.delaySymbols)*interval + interval/2;
        const double ratio=1+c.carrier.clockPpm*1.e-6;
        // Cover the full supported +/-1000 ppm clock range, independent
        // of the actual error. These are receiver samples, not airtime.
        const auto tail=(offset+nominal+999)/1000+16;
        Signal rx(nominal+(maxFrameDelaySymbols+1)*interval+tail);
        if (ratio==1 && shift==std::floor(shift))
            std::copy(samples.begin(),samples.end(),rx.begin()+std::size_t(shift));
        else for (std::size_t n=0;n<rx.size();++n)
            rx[n]=bandlimitedSample(samples,(double(n)+offset-shift)/ratio-offset);
        samples.swap(rx);
    }
    // The search guard is a receiver buffer. Keep nominal sample zero at
    // the same instant for TX, the raw channel trace, and recorded I/Q.
    void observe(const Signal& rx,const LinkConfig& c, PacketIq* iq,
                 SignalSnapshot* scope=nullptr,std::size_t first=0) const {
        if (!scope && !iq) return;
        Signal samples;
        if (enabled(c)) {
            const auto start=rx.begin()+interval/2;
            samples.assign(start,start+nominal);
        }
        const auto& view=samples.empty()?rx:samples;
        if (iq) iq->append(1,view);
        if (scope) scope->addSignal(SignalNode::channel,view,first);
    }
    void align(Signal& rx, const LinkConfig& c, const Signal& training, int repeats=1) {
        if (!enabled(c)) return;
        const auto span=(maxFrameDelaySymbols+1)*interval;
        {
            origin=interval/2;
            if (c.carrier.mode==SyncMode::closed) {
                // Noncoherent sum over repeated training blocks tolerates CFO.
                const auto length=training.size();
                // A repeated OFDM preamble reuses the same correlation lags.
                // Evaluate each lag once, then add the block energies.
                std::vector<double> score(span+1+(repeats-1)*length);
                for (std::size_t shift=0;shift<score.size();++shift) {
                    Complex cross{};
                    for (std::size_t i=0;i<length;++i)
                        cross+=rx[shift+i]*std::conj(training[i]);
                    score[shift]=std::norm(cross);
                }
                for (int shift=0;shift<=span;++shift)
                    for (int b=1;b<repeats;++b) score[shift]+=score[shift+b*length];
                score.resize(span+1);
                const int best=int(std::max_element(score.begin(),score.end())-score.begin());
                origin=best;
                if (best>0 && best<span) {
                    const double curvature=2*score[best]-score[best-1]-score[best+1];
                    if (curvature>0) origin+=.5*(score[best+1]-score[best-1])/curvature;
                }
            }
        }
        // A matched filter must retain the late end of a clock-stretched
        // burst. The OFDM data burst uses this origin and tracks its own clock.
        Signal aligned(nominal+(interval==rate ? rx.size()-span-nominal : 0));
        for (std::size_t n=0;n<aligned.size();++n)
            aligned[n]=bandlimitedSample(rx,double(n)+origin);
        rx.swap(aligned);
    }
};

Signal channel(Signal signal, const LinkConfig& config, std::uint64_t seed, double fading,
               TimingWindow& timing, BurstOscillator& oscillator, std::size_t jump,
               std::size_t offset = 0, Signal* noise = nullptr, SymbolTrace* trace = nullptr)
{
    const auto length=signal.size();
    if (trace) trace->tx.insert(trace->tx.end(),signal.begin(),signal.end());
    const double energy = std::accumulate(signal.begin(), signal.end(), 0.0,
        [](double sum, Complex sample) { return sum + std::norm(sample); });
    if (energy > 0) {
        const double scale = fading * std::sqrt(signal.size() / energy);
        for (auto& sample : signal) sample *= scale;
    }
    const auto delay = static_cast<std::size_t>(config.echoSamples);
    if (config.echoGain != 0) {
        const Complex echo = std::polar(config.echoGain, 0.4);
        for (std::size_t i = signal.size(); i > delay;) {
            --i;
            signal[i] += echo * signal[i - delay];
        }
    }
    // Both paths share this flat mobile gain. Keep the receiver noise floor
    // independent of channel loss, including during a deep fade.
    config.radio.apply(signal, config.sampleRate, config.seed, offset);
    oscillator.apply(signal,offset,jump);
    timing.propagate(signal,config,offset);
    // The RX search guard lives outside the nominal air-time clock. Keep
    // physical delay in the two channel taps, before any timing recovery.
    const auto record=[&](Signal& lane) {
        const auto start=signal.begin()+(timing.enabled(config)?timing.interval/2:0);
        lane.insert(lane.end(),start,start+length);
    };
    if (trace) record(trace->clean);
    if (noise) noise->assign(signal.begin(),signal.begin()+std::min<std::size_t>(4096,signal.size()));
    if (config.noise) addNoise(signal, std::sqrt(0.5 / std::pow(10, config.sampleSnrDb / 10)), seed, true, config.backend);
    if (trace) record(trace->channel);
    if (noise) {
        for (std::size_t n=0; n<noise->size(); ++n) (*noise)[n] = signal[n]-(*noise)[n];
    }
    return signal;
}

std::vector<double> rootRaisedCosine()
{
    std::vector<double> pulse(pulseSpan * rate + 1);
    double energy = 0;
    for (int i = 0; i <= pulseSpan * rate; ++i) {
        const double t = i / static_cast<double>(rate) - pulseSpan / 2.0;
        if (t == 0) {
            pulse[i] = 1 + rolloff * (4 / pi - 1);
        } else if (std::abs(4 * rolloff * t) == 1) {
            const double angle = pi / (4 * rolloff);
            pulse[i] = rolloff / std::sqrt(2.0)
                * ((1 + 2 / pi) * std::sin(angle) + (1 - 2 / pi) * std::cos(angle));
        } else {
            pulse[i] = (std::sin(pi * t * (1 - rolloff)) + 4 * rolloff * t * std::cos(pi * t * (1 + rolloff)))
                / (pi * t * (1 - std::pow(4 * rolloff * t, 2)));
        }
        energy += pulse[i] * pulse[i];
    }
    const double scale = std::sqrt(rate / energy);
    for (auto& sample : pulse) {
        sample *= scale;
    }
    return pulse;
}

Burst singleCarrier(const LinkConfig& config, const Bits& bits, std::uint64_t seed, double fading,
                    SignalSnapshot* observation, PacketIq* iq, Signal* noise, SymbolTrace* trace)
{
    constexpr int training = 48;
    constexpr int guard = pulseSpan;
    const int width = bitsPerSymbol(config.modulation);
    const auto symbols = (bits.size() + width - 1) / width;
    const auto& sync=config.carrier;
    const bool closed=sync.mode==SyncMode::closed;
    // PSK decisions alone cannot distinguish a cycle slip by 2*pi/M.
    // Spend one known pilot per eight data symbols in BOTH impaired modes.
    const auto trackingPilots=sync.mode==SyncMode::ideal?0:(symbols-1)/(pilotPeriod-1);
    Signal time((symbols + trackingPilots + training + 2 * guard) * rate);
    const auto pilots = randomBits(training * width, 0xb932);
    for (int k = 0; k < training; ++k) {
        time[(guard + k) * rate] = pskSymbol(readBits(pilots, k * width, width), config.modulation);
    }
    for (std::size_t k = 0; k < symbols; ++k) {
        const auto i=guard+training+k+(trackingPilots?k/(pilotPeriod-1):0);
        if(trackingPilots && k && k%(pilotPeriod-1)==0) time[(i-1)*rate]=1.;
        time[i * rate] = pskSymbol(readBits(bits, k * width, width), config.modulation);
    }
    static const auto pulse = rootRaisedCosine();
    const auto shaped = alignedFir(time, pulse, config.backend);
    BurstOscillator oscillator(sync,config.sampleRate,seed,config.radio.startSeconds);
    const auto first = observation && observation->focusDecision < symbols
        ? (observation->focusDecision / observationDecisions) * observationDecisions : 0;
    const auto firstSample = first ? (guard+training+first+(trackingPilots?first/(pilotPeriod-1):0)-8)*rate : 0;
    TimingWindow window{rate};
    auto noisy = channel(shaped, config, seed, fading, window, oscillator, (guard+training+8)*rate, 0, noise,trace);
    if (iq) iq->append(0, shaped);
    window.observe(noisy,config,iq,observation,firstSample);
    if (window.enabled(config)) {
        // The shaped reference contains the public preamble and no payload.
        Signal known(time.begin(),time.begin()+(guard+training)*rate);
        known=alignedFir(known,pulse,config.backend);
        window.align(noisy,config,known);
    }
    // Estimate the rotation from the known PSK training after matched filtering.
    // A least-squares phase slope over the training interval rejects pilot noise.
    auto received = alignedFir(noisy, pulse, config.backend);
    auto* meter = iq && iq->meter ? &*iq->meter : nullptr;
    double coarse=0;
    if(closed) {
        if (observation) observation->addSignal(SignalNode::rxBeforeCarrier, received,firstSample);
        double last=0,slope=0,denominator=0,unwrapped=0;
        for(int k=0;k<training;++k) {
            const auto i=(guard+k)*rate;
            const double a=std::arg(received[i]*std::conj(time[i]));
            unwrapped+=std::remainder(a-last,2*pi);
            last=a;
            const double t=k-(training-1)*.5;
            slope+=t*unwrapped;
            denominator+=t*t;
        }
        coarse=slope/denominator;
        for(std::size_t i=0;i<received.size();++i)
            received[i]*=std::polar(1.,-coarse*i/rate);
    }
    if (iq) {
        iq->append(2, received,0,0,time.size());
    }
    const auto observed = observation ? std::min(symbols, first+observationDecisions) : 0;
    if (observation) {
        observation->firstDecision = first;
        observation->firstBit = first*width;
        observation->samplesPerSymbol = rate;
        observation->addSignal(SignalNode::transmitted, shaped,firstSample);
        observation->addSignal(SignalNode::rxMatched, received,firstSample);
        observation->decisions.reserve(observed-first);
    }
    Complex gain{};
    double energy=0;
    for (int k = 0; k < training; ++k) {
        gain += received[(guard + k) * rate] * std::conj(time[(guard + k) * rate]);
        energy+=std::norm(received[(guard+k)*rate]);
    }
    gain /= training;
    const double coherence=std::min(1.,std::abs(gain)/std::sqrt(std::max(1.e-15,energy/training)));
    if(sync.mode==SyncMode::open) gain=std::abs(gain);
    if (std::abs(gain) < 1e-8) {
        gain = 1;
    }
    if (trace) {
        trace->receiver.assign(received.begin(),received.begin()+time.size());
        trace->timingOffset=window.enabled(config)?window.origin-rate/2:0;
        trace->taps.resize(time.size()/rate);
        for (std::size_t i=0; i<trace->taps.size(); ++i) {
            auto& t=trace->taps[i];
            t.sent=time[i*rate];
            t.clock=double(i*rate);
            t.before=received[i*rate];
            t.received=t.before/gain;
            t.lock=closed?LockState::acquiring:sync.mode==SyncMode::open?LockState::open:LockState::ideal;
        }
    }
    Burst burst{{}, time.size()};
    burst.air = {symbols, symbols, training, trackingPilots, 2 * guard, 0, 0};
    const double scale=config.sampleRate/(2*pi*rate);
    LockDetector detector(burst.carrier,sync,coherence,coarse*scale,true,
                          std::min(.24,pi/int(config.modulation)*.55));
    double phi=0,omega=0,tau=0,velocity=0;
    burst.decoded.reserve(bits.size() + width);
    for (std::size_t k = 0, data=0; k < symbols+trackingPilots; ++k) {
        const bool anchor=trackingPilots && k%pilotPeriod==pilotPeriod-1;
        const auto sampleIndex = (guard + training + k) * rate;
        const double at=sampleIndex+tau;
        const auto rotation=std::polar(1.,-phi);
        const auto symbol = closed ? bandlimitedSample(received,at)*rotation/gain : received[sampleIndex]/gain;
        if (observation && data < observed + 5) observation->receiverClock.push_back({at,rotation/gain});
        const auto word = pskDecision(symbol, config.modulation);
        if(sync.mode!=SyncMode::ideal) {
            const auto ref=anchor ? Complex(1.,0.) : pskSymbol(word,config.modulation);
            const double err=std::arg(symbol*std::conj(ref));
            detector.updatePsk(k+1,err,(coarse+omega)*scale,coarse*at/rate+std::arg(gain)+phi,
                               std::abs(symbol),tau,16);
            if (observation && data>=first && data<observed)
                observation->vectorCarrier.push_back({k+1,burst.carrier.state,err*180/pi,(coarse+omega)*scale,
                    std::remainder(coarse*at/rate+std::arg(gain)+phi,2*pi)*180/pi,
                    std::abs(symbol)>1.e-6 ? std::max(0.,std::cos(err)) : 0.,tau,std::abs(symbol)});
            if(closed) {
                const bool slipped=anchor && std::abs(err)>.35 && std::abs(symbol)>.4;
                if(!slipped) omega=std::clamp(omega+sync.ki*err,-1.45,1.45);
                phi=std::remainder(phi+omega+(slipped?err:sync.kp*err),2*pi);
                {
                    const auto early=bandlimitedSample(received,at-.4),late=bandlimitedSample(received,at+.4);
                    const double ted=std::clamp(std::real((late-early)*rotation*std::conj(ref)/gain),-1.,1.);
                    velocity=std::clamp(velocity+.0007*ted,-.006,.006);
                    tau+=velocity+.025*ted;
                }
            }
        }
        if (trace) {
            auto& t=trace->taps[sampleIndex/rate];
            t.before=closed?bandlimitedSample(received,at):received[sampleIndex];
            t.clock=at;
            t.received=symbol;
            t.lock=burst.carrier.state;
            if (!anchor) {
                t.firstBit=data*width;
                t.width=width;
                t.txWord=readBits(bits,t.firstBit,width);
                t.rxWord=word;
            }
        }
        if(anchor) continue;
        if (meter) meter->observe(time[sampleIndex],symbol,word!=readBits(bits,data*width,width));
        appendBits(burst.decoded, word, width);
        if (data >= first && data < observed)
            observation->decisions.push_back({k, at, 0, time[sampleIndex], symbol, {}, word,
                double(sampleIndex), rotation / gain});
        ++data;
    }
    burst.decoded.resize(bits.size());
    return burst;
}

int toBin(int tone) { return (tone + fftSize) % fftSize; }
bool pilot(int tone) { return std::abs(tone) == 7 || std::abs(tone) == 17; }

template<class Function> void forTones(Function operation)
{
    for (int tone = -usedTones / 2; tone <= usedTones / 2; ++tone) {
        if (tone != 0) {
            operation(tone, toBin(tone));
        }
    }
}

unsigned gray(unsigned value) { return value ^ (value >> 1); }

unsigned inverseGray(unsigned value)
{
    unsigned result = value;
    while ((value >>= 1) != 0) {
        result ^= value;
    }
    return result;
}

Complex mapSymbol(unsigned word, int width)
{
    if (width <= 3) {
        return pskSymbol(word, static_cast<Psk>(1 << width));
    }
    const auto span = static_cast<unsigned>(1 << (width / 2));
    const double x = 2.0 * inverseGray(word / span) - span + 1;
    const double y = 2.0 * inverseGray(word % span) - span + 1;
    return Complex{x, y} / std::sqrt((2.0 / 3) * (span * span - 1));
}

unsigned unmapSymbol(Complex sample, int width)
{
    if (width == 2) {
        const auto real = std::abs(sample.real());
        const auto imag = std::abs(sample.imag());
        // For QPSK the quadrant gives the Gray word. Use the phase calculation near a tie.
        if (std::min(real, imag) > 1e-12 * std::max(real, imag))
            return (sample.imag() < 0 ? 2U : 0U) | (sample.real() < 0 ? 1U : 0U);
    }
    if (width <= 3) {
        return pskDecision(sample, static_cast<Psk>(1 << width));
    }
    const int span = 1 << (width / 2);
    const double scale = std::sqrt((2.0 / 3) * (span * span - 1));
    const auto nearest = [&](double coordinate) {
        const double position = std::clamp((coordinate * scale + span - 1) * 0.5, 0.0, span - 1.0);
        return gray(static_cast<unsigned>(std::lround(position)));
    };
    return nearest(sample.real()) * span + nearest(sample.imag());
}

void appendSymbol(Signal& burst, Signal& bins)
{
    fft(bins, true);
    for (auto& sample : bins) {
        sample *= fftSize / std::sqrt(static_cast<double>(usedTones));
    }
    burst.insert(burst.end(), bins.end() - prefix, bins.end());
    burst.insert(burst.end(), bins.begin(), bins.end());
}

void toFrequency(const Signal& burst, std::size_t offset, Signal& bins)
{
    const auto first = burst.begin() + static_cast<std::ptrdiff_t>(offset + prefix);
    std::copy_n(first, fftSize, bins.begin());
    fft(bins);
    for (auto& sample : bins) {
        sample *= std::sqrt(static_cast<double>(usedTones)) / fftSize;
    }
}

int chooseWidth(double snrDb)
{
    if (snrDb >= 36) return 8;
    if (snrDb >= 29) return 6;
    if (snrDb >= 22) return 4;
    if (snrDb >= 17) return 3;
    if (snrDb >= 12) return 2;
    return 1;
}

// A fixed-length frame can contain mostly zero padding. Gray word zero selects
// an outer QAM corner. Whiten after coding so normalization does not penalize
// sparse packets. The additive PRBS resets at each frame, including without FEC.
void scrambleOfdm(Bits& bits)
{
    static const auto mask = [] {
        std::array<std::uint8_t, (headerBytes + payloadBytes + 4) * 2 * 7> pn{};
        unsigned state = 0x4a35;
        for (auto& bit : pn) {
            bit = ((state >> 14) ^ (state >> 13)) & 1U;
            state = ((state << 1) | bit) & 0x7fffU;
        }
        return pn;
    }();
    for (std::size_t i = 0; i < bits.size(); ++i) bits[i] ^= mask[i];
}

constexpr std::array<int, 6> widths{1, 2, 3, 4, 6, 8};

const auto& symbolTable()
{
    static const auto symbols = [] {
        std::array<Signal, 9> table;
        for (const auto width : widths) {
            auto& words = table[width];
            const unsigned count = 1U << width;
            words.reserve(count);
            for (unsigned word = 0; word < count; ++word) {
                words.push_back(mapSymbol(word, width));
            }
        }
        return table;
    }();
    return symbols;
}

Burst ofdm(const LinkConfig& config, const Bits& bits, std::uint64_t seed, double fading,
           SignalSnapshot* observation, PacketIq* iq, Signal* noise, SymbolTrace* trace)
{
    constexpr std::size_t symbolSamples = fftSize + prefix;
    const auto& symbols = symbolTable();
    static const auto trainingBins = [] {
        Signal bins(fftSize);
        const auto pilotBits = randomBits(usedTones, 0x655e);
        std::size_t index = 0;
        forTones([&](int, int bin) { bins[bin] = pskSymbol(pilotBits[index++], Psk::bpsk); });
        return bins;
    }();
    static const auto training = [] {
        auto bins = trainingBins;
        Signal time;
        appendSymbol(time, bins);
        return time;
    }();
    const bool adaptive = config.mode == PhysicalLink::adaptiveOfdm;
    const auto& sync=config.carrier;
    const bool impaired=sync.mode!=SyncMode::ideal;
    const bool closed=sync.mode==SyncMode::closed;
    BurstOscillator oscillator(sync,config.sampleRate,seed,config.radio.startSeconds);
    // Average independent noisy training symbols for H. Estimate noise from
    // individual idle-bin powers, never from the averaged complex samples.
    const int repeats = adaptive || impaired ? 4 : 1;
    Signal preamble;
    preamble.reserve(repeats * symbolSamples);
    for (int i = 0; i < repeats; ++i) preamble.insert(preamble.end(), training.begin(), training.end());
    if (iq) iq->append(0, preamble);
    TimingWindow window{int(symbolSamples)};
    preamble = channel(std::move(preamble), config, seed ^ 0xa51d, fading, window, oscillator, SIZE_MAX,0,nullptr,trace);
    window.observe(preamble,config,iq);
    const auto rawTraining=closed ? preamble : Signal{};
    window.align(preamble,config,training,repeats);
    double step=0,angle=0,coherence=0;
    if(impaired) {
        // Adjacent repeated symbols, excluding CP. Frequency is identifiable
        // modulo Fs/symbolSamples. No oscillator truth enters the receiver.
        Complex cross{};
        double prevPower=0,nextPower=0;
        for(std::size_t i=symbolSamples;i<preamble.size();++i) if(i%symbolSamples>=prefix) {
            cross+=preamble[i]*std::conj(preamble[i-symbolSamples]);
            prevPower+=std::norm(preamble[i-symbolSamples]);
            nextPower+=std::norm(preamble[i]);
        }
        coherence=std::min(1.,std::abs(cross)/std::sqrt(std::max(1.e-20,prevPower*nextPower)));
        if(closed) {
            step=std::arg(cross)/symbolSamples;
            Complex matched{};
            double txEnergy=0, rxEnergy=0;
            for(std::size_t i=0;i<preamble.size();++i) {
                preamble[i]*=std::polar(1.,-step*i);
                if(i%symbolSamples>=prefix) {
                    matched+=preamble[i]*std::conj(training[i%symbolSamples]);
                    txEnergy+=std::norm(training[i%symbolSamples]);
                    rxEnergy+=std::norm(preamble[i]);
                }
            }
            coherence=std::min(coherence,std::abs(matched)/std::sqrt(std::max(1.e-20,txEnergy*rxEnergy)));
            angle=std::arg(matched);
            const auto correction=std::polar(1.,-angle);
            for(auto& z:preamble) z*=correction;
        }
    }
    // The phase difference between repeated training FFTs has slope
    // -2*pi*deltaSamples/N. Estimate a clock *rate* in samples per block.
    // At the specified maximum clock error, three blocks drift by < 0.25
    // sample, so the active tones do not require phase unwrapping here.
    double clockRate=0;
    constexpr double fftCenter=prefix+(fftSize-1)*.5;
    const double trainingCenter=(repeats-1)*symbolSamples*.5+fftCenter;
    constexpr int advance=4; // centre the interpolation support inside the CP
    if (closed) {
        Signal firstBins(fftSize),lastBins(fftSize);
        toFrequency(preamble,0,firstBins);
        toFrequency(preamble,(repeats-1)*symbolSamples,lastBins);
        double slope=0,weight=0;
        for (int k=1;k<=usedTones/2;++k) {
            const auto delta=[&](int tone){
                const auto bin=toBin(tone);
                return lastBins[bin]*std::conj(firstBins[bin]);
            };
            const auto pair=delta(k)*std::conj(delta(-k));
            slope+=2*k*std::abs(pair)*std::arg(pair);
            weight+=4*k*k*std::abs(pair);
        }
        clockRate=std::clamp(-fftSize*slope/(2*pi*std::max(1.e-15,weight)*(repeats-1)),-.1,.1);
        // Re-read the original samples, not an already interpolated copy.
        // The same FFT origin must be used for training and for data.
        for (std::size_t n=0;n<preamble.size();++n) {
            const double at=window.origin+n-advance+(double(n)-trainingCenter)*clockRate/symbolSamples;
            preamble[n]=bandlimitedSample(rawTraining,at)*std::polar(1.,-angle-step*n);
        }
    }
    if(iq) iq->append(2,preamble,prefix,symbolSamples);
    if (trace) {
        trace->receiver=preamble;
        trace->timingOffset=window.enabled(config)?window.origin-int(symbolSamples)/2:0;
    }
    Signal bins(fftSize);
    Signal gains(fftSize);
    double idlePower = 0;
    std::array<double,2> trainingPower{};
    for (int i = 0; i < repeats; ++i) {
        toFrequency(preamble, i * symbolSamples, bins);
        if (trace) forTones([&](int tone,int bin) {
            SymbolTap t;
            t.tone=tone;
            t.sent=trainingBins[bin];
            t.before=t.received=bins[bin];
            t.clock=double(i*symbolSamples+prefix);
            t.lock=closed?LockState::acquiring:impaired?LockState::open:LockState::ideal;
            trace->taps.push_back(t);
        });
        for (std::size_t bin = 0; bin < trainingBins.size(); ++bin) {
            if (trainingBins[bin] == Complex{}) idlePower += std::norm(bins[bin]);
            else {
                gains[bin] += bins[bin];
                trainingPower[i/2] += std::norm(bins[bin]);
            }
        }
    }
    const double noisePower = std::max(1e-12, idlePower / (repeats * (fftSize - usedTones)));
    double pilotEnergy = 0;
    forTones([&](int tone, int bin) {
        gains[bin] /= static_cast<double>(repeats) * trainingBins[bin];
        if (pilot(tone)) pilotEnergy += std::norm(gains[bin] * trainingBins[bin]);
    });
    if(sync.mode==SyncMode::open) {
        // Keep relative frequency-selective equalization without implicitly
        // erasing the common phase under test.
        const auto common=std::polar(1.,-std::arg(std::accumulate(gains.begin(),gains.end(),Complex{})));
        for(auto& g:gains) g*=common;
    }
    std::array<int, fftSize> allocation{};
    std::array<double, fftSize> snrs{};
    std::size_t bitsPerBlock = 0;
    Burst burst{{}, 0};
    const double scale=config.sampleRate/(2*pi);
    LockDetector detector(burst.carrier,sync,coherence,step*scale,true);
    if (observation) {
        observation->fftSize = fftSize;
        observation->cyclicPrefix = prefix;
        observation->tones.reserve(usedTones - 4);
    }
    forTones([&](int tone, int bin) {
        if (!pilot(tone)) {
            const double gainPower = std::norm(gains[bin]);
            // First-order equalized noise: data + finite training, plus the
            // common complex gain error from this block's four noisy pilots.
            const double penalty = adaptive ? (1.0 + 1.0 / repeats)
                * (1.0 + gainPower / std::max(1e-12, pilotEnergy)) : 1.0;
            snrs[bin] = 10 * std::log10(std::max(1e-10, gainPower / (noisePower * penalty)));
        }
    });
    const std::size_t feedback = adaptive ? (usedTones - 4) * 3 * rate : 0;
    const auto allocate = [&](double margin) {
        bitsPerBlock = 0;
        forTones([&](int tone,int bin) {
            if (pilot(tone)) return;
            allocation[bin] = adaptive ? chooseWidth(snrs[bin] - 1 - margin) : bitsPerSymbol(config.modulation);
            bitsPerBlock += allocation[bin];
        });
    };
    allocate(0);
    if (adaptive && config.mobileLoading && config.radio.dopplerHz()>0) {
        // The loading feedback goes out *before* the data. Estimate radial
        // decline from the two halves of the four received training blocks.
        // Reject changes smaller than two standard errors of that difference.
        const auto rms = [&](double power) {
            return std::sqrt(std::max(0.,power/(2*usedTones)-noisePower));
        };
        const double early=rms(trainingPower[0]), late=rms(trainingPower[1]);
        const double amplitude=std::max(1.e-9,.5*(early+late));
        const double decline=std::max(0.,early-late-2*std::sqrt(noisePower/(2*usedTones)))/(2*symbolSamples);
        // One RMS diffuse-field change per sample (short-lag isotropic
        // scattering). This is a design margin, not a future channel sample.
        const double k=config.radio.model==Fading::rician ? std::pow(10.,config.radio.kDb/10) : 0;
        const double change=2*pi*config.radio.dopplerHz()/(config.sampleRate*std::sqrt(2*(1+k)));
        const double slope=std::max(change,std::min(decline,2*change));
        // A lower order lengthens the burst. Iterate to the first stable
        // allocation. Capacity strictly decreases on every non-final pass.
        for (;;) {
            const auto capacity=bitsPerBlock;
            const auto blocks=(bits.size()+capacity-1)/capacity;
            const double age=double(preamble.size()/2+feedback+blocks*symbolSamples);
            burst.mobileMarginDb=-20*std::log10(std::max(.001,1.-age*slope/amplitude));
            allocate(burst.mobileMarginDb);
            if (bitsPerBlock==capacity) break;
        }
    }
    if (observation) observation->mobileMarginDb=burst.mobileMarginDb;
    forTones([&](int tone,int bin) {
        if (pilot(tone)) return;
        const int width=allocation[bin];
        const auto index=std::find(widths.begin(),widths.end(),width)-widths.begin();
        ++burst.tones[index];
        if (observation) observation->tones.push_back({tone,1<<width,snrs[bin]});
    });

    Bits whitened;
    if (adaptive) {
        whitened = bits;
        scrambleOfdm(whitened);
    }
    const auto& mapped = adaptive ? whitened : bits;
    Signal time;
    const auto blocks = (bits.size() + bitsPerBlock - 1) / bitsPerBlock;
    if (trace) trace->taps.reserve((repeats+blocks)*usedTones);
    time.reserve(blocks * symbolSamples);
    constexpr auto dataTones = usedTones-4;
    const auto first = observation && observation->focusDecision/dataTones < blocks
        ? observation->focusDecision/dataTones/observationOfdmBlocks*observationOfdmBlocks : 0;
    const auto observed = observation ? std::min(blocks, first+observationOfdmBlocks) : 0;
    if (observation) {
        observation->firstDecision = first*dataTones;
        observation->firstBit = first*bitsPerBlock;
        observation->decisions.reserve((observed-first)*dataTones);
    }
    std::size_t index = 0;
    for (std::size_t block = 0; block < blocks; ++block) {
        std::fill(bins.begin(), bins.end(), Complex{});
        forTones([&](int tone, int bin) {
            const auto startBit=index;
            if (pilot(tone)) {
                bins[bin] = trainingBins[bin];
            } else {
                const int width = allocation[bin];
                bins[bin] = symbols[width][readBits(mapped, index, width)];
                index += width;
            }
            if (trace) {
                SymbolTap t;
                t.tone=tone;
                t.firstBit=startBit;
                t.width=allocation[bin];
                t.txWord=readBits(mapped,startBit,t.width);
                t.sent=bins[bin];
                t.clock=double(preamble.size()+feedback+block*symbolSamples+prefix);
                trace->toneSnr[trace->taps.size()%usedTones]=snrs[bin];
                trace->taps.push_back(t);
            }
        });
        if (block >= first && block < observed) {
            for (const auto& tone : observation->tones) {
                const double start = static_cast<double>(block * symbolSamples + prefix);
                observation->decisions.push_back({block, start, tone.index, bins[toBin(tone.index)], {}, {}, {}});
            }
        }
        appendSymbol(time, bins);
    }
    if (observation) observation->addSignal(SignalNode::transmitted, time,first*symbolSamples);
    if (iq) iq->append(0, time);
    const auto offset=preamble.size()+feedback;
    time = channel(std::move(time), config, seed, fading, window, oscillator, offset+8*symbolSamples,offset,noise,trace);
    window.observe(time,config,iq,observation,first*symbolSamples);
    Signal recording;
    if (impaired) {
        recording=std::move(time);
        time.resize(blocks*symbolSamples);
    }
    angle+=step*offset;
    double timing=clockRate*(offset+fftCenter-trainingCenter)/symbolSamples;
    burst.decoded.reserve(blocks * bitsPerBlock);
    std::size_t tapped = 0;
    auto* meter = iq && iq->meter ? &*iq->meter : nullptr;
    for (std::size_t block = 0; block < blocks; ++block) {
        if(impaired) {
            auto rot=std::polar(1.,-angle);
            const auto delta=std::polar(1.,-step);
            for(std::size_t n=0;n<symbolSamples;++n) {
                const auto i=block*symbolSamples+n;
                const double at=window.origin+i+timing+(double(n)-fftCenter)*clockRate/symbolSamples;
                time[i]=closed ? bandlimitedSample(recording,at-advance)*rot : recording[i+symbolSamples/2];
                rot*=delta;
            }
        }
        toFrequency(time, block * symbolSamples, bins);
        Complex pilotCorrection{};
        double pilotPower=0;
        for (const int tone : {-17, -7, 7, 17}) {
            const int bin = toBin(tone);
            const Complex reference = gains[bin] * trainingBins[bin];
            pilotCorrection += bins[bin] * std::conj(reference);
            pilotPower+=std::norm(bins[bin]);
        }
        if(impaired) {
            const double err=std::arg(pilotCorrection);
            const double quality=std::min(1.,std::abs(pilotCorrection)/std::sqrt(std::max(1.e-20,pilotEnergy*pilotPower)));
            const double pilotAmplitude=std::sqrt(pilotPower/std::max(1.e-20,pilotEnergy));
            detector.update(block+1,err,step*scale,angle,quality,pilotAmplitude,timing);
            if(closed) {
                // Pilot phase slope estimates sampling displacement separately
                // from the common rotation. Slow tracking limits pilot jitter.
                double slope=0,weight=0;
                for(const int tone:{-17,-7,7,17}) {
                    const int bin=toBin(tone);
                    const auto ref=gains[bin]*trainingBins[bin];
                    const double w=std::norm(ref);
                    slope+=w*tone*std::arg(bins[bin]*std::conj(ref*pilotCorrection));
                    weight+=w*tone*tone;
                }
                const double dt=std::clamp(-slope*fftSize/(2*pi*std::max(1.e-15,weight)),-.5,.5);
                if (quality>.70) {
                    // Fractional residual in this FFT, then advance the real
                    // sample clock for the next one (including integer slips).
                    forTones([&](int tone,int bin){ bins[bin]*=std::polar(1.,2*pi*tone*dt/fftSize); });
                    clockRate=std::clamp(clockRate+.015*dt,-.1,.1);
                    timing+=.24*dt;
                }
                timing+=clockRate;
                if(quality>.70 && std::abs(err)>.78) {
                    angle+=step*symbolSamples+err; // re-centre from reliable pilots
                } else {
                    step=std::clamp(step+sync.ki*err/symbolSamples,-pi,pi);
                    angle+=step*symbolSamples+sync.kp*err;
                }
                angle=std::remainder(angle,2*pi);
            }
        }
        if (pilotEnergy > 1e-10 && std::abs(pilotCorrection) > 1e-10) {
            pilotCorrection /= pilotEnergy;
        } else {
            pilotCorrection = 1;
        }
        if(sync.mode==SyncMode::open) pilotCorrection=1;
        std::size_t tapIndex=(repeats+block)*usedTones;
        forTones([&](int tone, int bin) {
            SymbolTap* tap=trace?&trace->taps[tapIndex++]:nullptr;
            if (tap) {
                tap->before=bins[bin];
                tap->lock=burst.carrier.state;
                if (pilot(tone)) tap->received=bins[bin];
            }
            if (!pilot(tone)) {
                const Complex gain = gains[bin] * pilotCorrection;
                const Complex sample = std::abs(gain) > 1e-8 ? bins[bin] / gain : Complex{};
                const auto word = unmapSymbol(sample, allocation[bin]);
                if (tap) {
                    tap->received=sample;
                    tap->rxWord=word;
                }
                if (meter) {
                    const auto original = readBits(mapped,burst.decoded.size(),allocation[bin]);
                    meter->observe(symbols[allocation[bin]][original],sample,word!=original);
                }
                appendBits(burst.decoded, word, allocation[bin]);
                if (block >= first && block < observed) {
                    auto& point = observation->decisions[tapped++];
                    point.beforeEqualization = bins[bin];
                    point.received = sample;
                    point.word = word;
                }
            }
        });
    }
    if(iq) iq->append(2,time,prefix,symbolSamples);
    if (trace) trace->receiver.insert(trace->receiver.end(),time.begin(),time.end());
    if(observation) {
        observation->addSignal(SignalNode::rxOfdmTime,time,first*symbolSamples,(observed-first)*symbolSamples);
        observation->addSignal(SignalNode::rxFftInput,time,first*symbolSamples+prefix,fftSize);
    }
    burst.decoded.resize(bits.size());
    if (adaptive) scrambleOfdm(burst.decoded);
    // The adaptive allocator uses reliable feedback, charged as 3 BPSK bits per data tone.
    burst.samples = time.size() + preamble.size() + feedback;
    burst.air = {blocks, blocks*dataTones, std::uint64_t(repeats), blocks*4, 0,
                 feedback/rate, (blocks+repeats)*prefix};
    return burst;
}

} // namespace

const Signal& constellationAlphabet(int order)
{
    for (int width : widths)
        if (order == (1 << width)) return symbolTable()[width];
    return symbolTable()[0];
}

unsigned constellationWord(Complex sample, int order)
{
    for (int width : widths)
        if (order == (1 << width)) return unmapSymbol(sample,width);
    throw std::invalid_argument("invalid constellation order");
}

FrameSample locateFrameSample(const AirUsage& frame, PhysicalLink mode, std::size_t sample)
{
    using Part=FrameSample::Part;
    if (mode==PhysicalLink::singleCarrier) {
        auto k=sample/rate;
        const auto slot=[&](Part part,std::uint64_t index) {
            return FrameSample{part,index,int(sample%rate),rate,false};
        };
        const auto guard=frame.guards/2;
        if (k<guard) return slot(Part::guard,k);
        k-=guard;
        if (k<frame.training) return slot(Part::training,k);
        k-=frame.training;
        if (k<frame.dataIntervals+frame.pilots) {
            if (frame.pilots && k%pilotPeriod==pilotPeriod-1) return slot(Part::pilot,k/pilotPeriod);
            return slot(Part::data,k-(frame.pilots?k/pilotPeriod:0));
        }
        k-=frame.dataIntervals+frame.pilots;
        if (k<guard) return slot(Part::guard,guard+k);
    } else {
        constexpr int period=fftSize+prefix;
        const auto block=[&](Part part) {
            return FrameSample{part,sample/period,int(sample%period),period,sample%period<prefix};
        };
        if (sample<frame.training*period) return block(Part::training);
        sample-=frame.training*period;
        if (sample<frame.feedbackBits*rate)
            return {Part::feedback,sample/rate,int(sample%rate),rate,false};
        sample-=frame.feedbackBits*rate;
        if (sample<frame.dataIntervals*period) return block(Part::data);
    }
    throw std::out_of_range("sample outside physical frame");
}

std::optional<std::size_t> SymbolTrace::iqIndex(std::size_t sample) const
{
    if (sample>=samples) return {};
    if (air.feedbackBits) {
        const auto start=air.training*(fftSize+prefix);
        if (sample>=start) {
            if (sample<start+air.feedbackBits*rate) return {};
            sample-=air.feedbackBits*rate;
        }
    }
    return sample;
}

const SymbolTap* SymbolTrace::at(std::size_t sample, int toneIndex) const
{
    const auto i=iqIndex(sample);
    if (!i || toneIndex<0 || toneIndex>=usedTones) return nullptr;
    const auto n=link.mode==PhysicalLink::singleCarrier ? *i/rate : (*i/(fftSize+prefix))*usedTones+toneIndex;
    return n<taps.size()?&taps[n]:nullptr;
}

BitOrigin SymbolTrace::origin(std::size_t bit) const
{
    if (bit>=encoded.size()) throw std::out_of_range("not a coded bit");
    if (!link.fec) return {bit/8,int(bit/4%2),0,0};
    const auto rows=encoded.size()/7;
    const auto row=bit%rows;
    int syndrome=0;
    for (int col=0;col<7;++col) if (detected[col*rows+row]) syndrome^=col+1;
    return {row/2,int(row%2),int(bit/rows)+1,syndrome};
}

std::optional<std::size_t> SymbolTrace::firstError() const
{
    for (std::size_t i=0;i<encoded.size();++i)
        if (encoded[i]!=detected[i]) return i;
    return {};
}

Delivery transmit(const LinkConfig& config, const std::vector<std::uint8_t>& payload,
                  std::uint32_t sequence, bool finalFrame, PacketObservation observation)
{
    if (payload.size() > payloadBytes || !std::isfinite(config.sampleSnrDb)
        || config.sampleSnrDb < -30 || config.sampleSnrDb > 60 || !std::isfinite(config.echoGain)
        || config.echoGain < 0 || config.echoGain > 0.95 || config.echoSamples < 1
        || config.echoSamples > 80 || !std::isfinite(config.fadeDepth) || config.fadeDepth < 0 || config.fadeDepth > 0.9
        || !std::isfinite(config.delaySymbols) || std::abs(config.delaySymbols) > .48
        || config.frameDelaySymbols < 0 || config.frameDelaySymbols > maxFrameDelaySymbols
        || !config.radio.valid() || !config.carrier.valid() || !std::isfinite(config.sampleRate) || config.sampleRate <= 0) {
        throw std::invalid_argument("invalid packet link configuration");
    }
    const auto start = std::chrono::steady_clock::now();
    resetDevicePeak();
    auto* trace=observation.trace;
    if (trace) {
        *trace={};
        trace->link=config;
        trace->sequence=sequence;
        trace->payloadSize=payload.size();
    }
    const auto sent = frameBits(payload, sequence, finalFrame, config.fec,trace);
    const auto seed = config.seed + 0x9e3779b97f4a7c15ULL * sequence;
    const double fading = 1 - 0.5 * config.fadeDepth * (1 - std::cos(2 * pi * (sequence % 64) / 64));
    const bool single = config.mode == PhysicalLink::singleCarrier;
    auto capture = observation.monitor ? observation.monitor->begin(observation.source) : nullptr;
    auto* snapshot = capture ? &capture->snapshot : observation.replay;
    if (observation.iq) {
        for (auto& node : observation.iq->nodes) node.clear();
        if (observation.iq->meter) observation.iq->meter.emplace();
    }
    auto burst = single ? singleCarrier(config, sent, seed, fading, snapshot, observation.iq, observation.additiveNoise,trace)
                              : ofdm(config, sent, seed, fading, snapshot, observation.iq, observation.additiveNoise,trace);
    Delivery result;
    result.carrier=std::move(burst.carrier);
    result.wireBits = sent.size();
    result.bitErrors = countErrors(sent, burst.decoded, config.backend);
    result.samples = burst.samples;
    result.air = burst.air;
    result.tones = burst.tones;
    result.mobileMarginDb=burst.mobileMarginDb;
    parseFrame(result, burst.decoded, sequence, config.fec,trace);
    if (trace) {
        trace->air=burst.air;
        trace->samples=burst.samples;
        trace->encoded=sent;
        trace->detected=std::move(burst.decoded);
        trace->errors=result.bitErrors;
        trace->corrected=result.correctedWords;
        trace->accepted=result.valid && result.finalFrame==finalFrame;
        trace->failure=result.failure;
    }
    result.gpuBytes = devicePeak();
    if (snapshot) {
        snapshot->eyeSettings = {config.sampleSnrDb, config.echoGain, double(config.echoSamples),
            config.fadeDepth, double(config.fec), double(config.radio.model), config.radio.carrierMHz,
            config.radio.speedKmh, config.radio.kDb, double(config.noise), config.delaySymbols, double(config.frameDelaySymbols)};
        snapshot->carrier=result.carrier;
        snapshot->mode = single ? SignalMode::singleCarrier : config.mode == PhysicalLink::adaptiveOfdm
            ? SignalMode::adaptiveOfdm : SignalMode::fixedOfdm;
        snapshot->backend = config.backend;
        snapshot->sequence = sequence;
        snapshot->sampleRate = config.sampleRate;
        if (config.mode != PhysicalLink::adaptiveOfdm) snapshot->modulationOrder = static_cast<int>(config.modulation);
        snapshot->payloadBits = payload.size() * 8;
        snapshot->wireBits = result.wireBits;
        snapshot->bitErrors = result.bitErrors;
        snapshot->frameValid = result.valid;
        snapshot->includesAudioTrack = observation.includesAudioTrack;
        snapshot->evmReferenceGain = 1.0;
        if (capture) observation.monitor->publish(std::move(capture));
    }
    result.milliseconds = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    return result;
}

} // namespace psk
