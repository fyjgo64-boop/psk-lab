#include "psklab/simulation.hpp"
#include "psklab/link.hpp"
#include "psklab/resources.hpp"
#include "psklab/eye.hpp"

#ifdef PSKLAB_HAS_CUDA
#include <cuda_runtime_api.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string_view>

namespace {

using namespace psk;

void require(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

double distance(const Signal& a, const Signal& b)
{
    require(a.size() == b.size(), "signal size mismatch");
    double maximum = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const double error = std::abs(a[i] - b[i]);
        require(std::isfinite(error), "non-finite signal difference");
        maximum = std::max(maximum, error);
    }
    return maximum;
}

void filters()
{
    double maximum = 0;
    for (const auto rate : sampleRates) {
        for (const auto order : filterOrders) {
            for (const auto kind : {FilterKind::lowPass, FilterKind::bandPass}) {
                Filter spec{kind, FilterMethod::frequencySampling, order, static_cast<double>(rate)};
                const auto samples = frequencySamples(spec);
                const auto taps = designFir(spec);
                require(taps.size() == static_cast<std::size_t>(order + 1), "FIR length");
                for (std::size_t k = 0; k < samples.size(); ++k) {
                    maximum = std::max(maximum, std::abs(response(taps, 2 * pi * k / taps.size()) - samples[k]));
                    require(std::abs(taps[k] - taps[taps.size() - 1 - k]) < 1e-13, "FIR symmetry");
                }
                if (order % 2) {
                    require(std::abs(response(taps, pi)) < 1e-12, "Type II Nyquist zero");
                }
                for (const auto method : {FilterMethod::hann, FilterMethod::hamming, FilterMethod::blackman}) {
                    spec.method = method;
                    const auto windowed = designFir(spec);
                    require(windowed.size() == taps.size(), "window FIR length");
                    for (std::size_t n = 0; n < windowed.size(); ++n) {
                        require(std::abs(windowed[n] - windowed[windowed.size() - 1 - n]) < 1e-12,
                                "window FIR symmetry");
                    }
                }
            }
        }
    }
    require(maximum < 1e-9, "frequency sampling complex response");
    for (const auto method : {FilterMethod::hann, FilterMethod::hamming, FilterMethod::blackman}) {
        const Filter spec{FilterKind::bandPass, method, 128, 8000};
        require(targetAmplitude(spec, 599) == 0 && targetAmplitude(spec, 600) == 1
                && targetAmplitude(spec, -800) == 1 && targetAmplitude(spec, 1400) == 1
                && targetAmplitude(spec, 1401) == 0, "course window BPF 600–1400 Hz target");
        const auto taps = designFir(spec);
        require(std::abs(response(taps, 2 * pi * 800 / 8000)) > 0.95
                && std::abs(std::abs(response(taps, 2 * pi * 1000 / 8000)) - 1) < 1e-12,
                "course window BPF lower half and carrier gain");
    }
    std::cout << "FIR max design-bin complex error: " << maximum << '\n';
    const Signal impulse{0, 1, 0};
    require(distance(convolve(impulse, {1, 1}, Backend::cpu), Signal{0, 1, 1, 0}) < 1e-13,
            "linear convolution length/indices");
    Signal tone(256);
    for (std::size_t i=0;i<tone.size();++i) tone[i]=std::polar(1.,pi*i/2);
    const auto aligned=alignedFir(tone,{1,1},Backend::cpu);
    for (std::size_t i=20;i<tone.size()-20;++i)
        require(std::abs(aligned[i]-std::sqrt(2.)*tone[i])<.001,"Type II half sample gain and phase");
    const Signal time{{1, -3}, {1, 1}, {2, 4}, {-5, 2}, {0, 1}, {-1, 4}, {1, 0}, {0, 0}};
    auto bins = time;
    fft(bins);
    require(distance(dft(time), bins) < 1e-11, "DFT versus FFT");
    fft(bins, true);
    require(distance(time, bins) < 1e-11, "FFT round trip");
}

void baseLink()
{
    for (auto path:{FirPath::aligned,FirPath::causal,FirPath::blocked}) {
        for (int order:{127,128}) {
            Configuration null;
            null.sampleRate=2000;
            null.channel.noise=false;
            null.channel.phaseDegrees=90;
            null.filterOrder=order;
            null.firPath=path;
            const auto lost=simulate(null);
            require(lost.erasure==Erasure::noEnergy && lost.received.empty() &&
                lost.decisionSample.empty() && lost.constellation.empty() && lost.recoveredId.empty() &&
                !lost.sync.locked && reconstructedSymbols(lost).empty(),"reject RF numerical residue");
            null.channel.phaseDegrees=0;
            const auto nominal=simulate(null);
            const bool blind=order%2 && path!=FirPath::aligned;
            require(nominal.inputRms>.1 && nominal.received.empty()==blind,
                "Nyquist nominal projection must be measured separately from input power");
        }
        if (path==FirPath::aligned) continue;
        Configuration causal;
        causal.channel.noise=false;
        causal.firPath=path;
        const auto run=simulate(causal);
        constexpr std::array<std::size_t,7> lengths{640,768,768,768,896,896,1024};
        for (std::size_t i=0;i<7;++i) require(run.nodes[i].size()==lengths[i],"causal BCD length");
        require(run.decisionSample.size()==16 && run.recoveredId=="3199","causal BCD recovery");
        for (int i=0;i<16;++i) require(run.decisionSample[i]==211.5+40*i,"causal BCD epoch");
    }
    Configuration silent;
    silent.recoverSync=true;
    const auto dropout=sweep(silent,{8000},{-30},512).front();
    require(dropout.compared==0 && std::isnan(dropout.ber) && std::isnan(dropout.zeroErrorUpper95),
            "no lock must not count as error-free");
    require(decodeBcd(encodeBcd("0039")) == "0039", "BCD preservation of leading zeros");
    Configuration config;
    config.channel.noise = false;
    for (const auto modulation : {Psk::bpsk, Psk::qpsk, Psk::psk8}) {
        config.modulation = modulation;
        const auto run = simulate(config);
        require(run.recoveredId == "3199" && run.bitErrors == 0, "noiseless standard PSK round trip");
        std::cout << static_cast<int>(modulation) << "-PSK recovery: " << run.recoveredId
                  << ", " << run.nodes[0].size() << " samples\n";
    }
    config.modulation = Psk::bpsk;
    for (const int fs : {8000, 6400, 4000}) {
        config.sampleRate = fs;
        for (const int order : filterOrders) {
            config.filterOrder = order;
            require(simulate(config).recoveredId == "3199", "standard BPSK sample-rate/order grid");
        }
    }
    config.studentId = "0039";
    config.sampleRate = 8000;
    require(simulate(config).recoveredId == "0039", "leading-zero link round trip");

    config.modulation = Psk::qpsk;
    config.channel.phaseDegrees = 55;
    config.channel.frequencyHz = 7;
    config.channel.delaySymbols = 0.25;
    const auto unsynchronized = simulate(config);
    config.recoverSync = true;
    const auto synchronized = simulate(config);
    require(synchronized.sync.locked && synchronized.recoveredId == "0039" && synchronized.bitErrors == 0,
            "QPSK carrier/timing acquisition and decision");
    require(synchronized.rawEvm && synchronized.trainedEvm && *synchronized.rawEvm>*synchronized.trainedEvm &&
            !unsynchronized.trainedEvm,"training and raw EVM must remain distinct");
    require(std::abs(synchronized.sync.frequencyHz - 7) < 0.5, "frequency estimate");
    std::cout << "QPSK offset test BER errors " << unsynchronized.bitErrors << " -> " << synchronized.bitErrors
              << ", frequency estimate " << synchronized.sync.frequencyHz << " Hz, delay "
              << synchronized.sync.delaySymbols << " T, correlation " << synchronized.sync.pilotCorrelation << '\n';
    config.channel.frameDelaySymbols = 6;
    config.channel.clockPpm = 240;
    const auto delayed = simulate(config, randomBits(2048, 311));
    require(delayed.sync.locked && delayed.sync.frameStartSymbols == 6 && delayed.bitErrors < 4,
            "delayed QPSK frame acquisition and clock tracking");
    std::cout << "Delayed frame: start " << delayed.sync.frameStartSymbols << " T, lock estimate "
              << delayed.sync.acquisitionMs << " ms, errors " << delayed.bitErrors << "/2048\n";
}

void courseWaveforms()
{
    Configuration config;
    const auto run = simulate(config);
    const auto noise = channelNoise(run);
    for (const auto node : {Node::mixed, Node::rxLowPass}) {
        const auto& iq = run.nodes[static_cast<std::size_t>(node)];
        auto real = iq;
        for (auto& sample : real) sample.imag(0);
        const auto single = spectrum(iq, config.sampleRate, false, Backend::cpu);
        const auto both = spectrum(real, config.sampleRate, true, Backend::cpu);
        const auto half = both.hz.size() / 2;
        for (std::size_t k = 0; k <= half; ++k) {
            const double expected = both.amplitude[(half + k) % (2 * half)] * (k && k < half ? 2 : 1);
            require(std::abs(single.amplitude[k] - expected) < 1e-12, "one-sided spectrum must match displayed I");
        }
    }
    for (std::size_t i = 0; i < noise.size(); ++i) {
        require(std::abs(noise[i] + run.nodes[2][i] - run.nodes[3][i]) < 1e-12,
                "course AWGN trace must match the channel samples");
    }
    const auto restored = reconstructedSymbols(run);
    require(restored.size() == run.received.size() * run.samplesPerSymbol, "reconstructed BPSK duration");
    for (std::size_t i = 0; i < restored.size(); ++i) {
        const auto expected = run.received[i / run.samplesPerSymbol] ? 1.0 : -1.0;
        require(restored[i] == Complex(expected, 0), "course waveform must repeat each decided symbol");
    }
    config.channel.noise = false;
    const auto quiet = channelNoise(simulate(config));
    require(std::all_of(quiet.begin(), quiet.end(), [](Complex value) { return value == Complex{}; }),
            "disabled AWGN trace is zero");
}

void spectrumModels()
{
    Configuration config;
    const auto run = simulate(config);
    const auto study = studyPassbandSpectra(run);
    const auto& frame = run.nodes[static_cast<std::size_t>(Node::modulated)];
    const auto& line = study.periodicLines;
    const auto& finite = study.finiteFrame;
    require(finite.hz.size() == 1024 && finite.hz[1] - finite.hz[0] == 7.8125, "padded frame FFT frequency grid");
    require(line.hz.size() == 640 && line.hz[1] - line.hz[0] == 12.5, "periodic line frequency grid");
    const auto carrierAmplitude = [](const FrequencySeries& series) {
        const auto carrier = std::find(series.hz.begin(), series.hz.end(), 1000.0);
        require(carrier != series.hz.end(), "carrier bin of the selected grid");
        return series.value[static_cast<std::size_t>(carrier - series.hz.begin())];
    };
    require(std::abs(carrierAmplitude(finite) - carrierAmplitude(line)) < 1e-12, "frequency samples agree at a common bin");
    double meanSquare = 0;
    for (const auto sample : frame) meanSquare += std::norm(sample) / frame.size();
    double totalLines = 0;
    for (double amplitude : line.value) totalLines += amplitude * amplitude;
    require(std::abs(meanSquare - totalLines) < 1e-12, "periodic line Parseval normalization");


    for (const auto fs : sampleRates) {
        config.sampleRate = fs;
        auto unshaped = simulate(config);
        unshaped.lpf = {1.0};
        const auto psd = studyPassbandSpectra(unshaped).randomBpskPsd;
        const double df = psd.hz[1] - psd.hz[0];
        const double totalPower = df * std::accumulate(psd.value.begin(), psd.value.end(), 0.0);
        // At Nyquist the real carrier alternates ±1, so its squared sample value is always 1.
        require(std::abs(totalPower - (fs == 2000 ? 1.0 : 0.5)) < 1e-11, "BPSK PSD integrates to mean power");
        for (std::size_t i = 1; i < psd.hz.size(); ++i) {
            require(psd.value[i] >= 0 && std::abs(psd.value[i] - psd.value[psd.hz.size() - i]) < 1e-13,
                    "random BPSK PSD is nonnegative and even");
        }
    }

    config.modulation = Psk::qpsk;
    const Bits positiveQ(16, 0);
    Bits negativeQ = positiveQ;
    // Gray words 00 and 10 have the same I and opposite Q.
    for (std::size_t i = 0; i < negativeQ.size(); i += 2) negativeQ[i] = 1;
    const auto transmittedDifference = [&](int rate) {
        config.sampleRate = rate;
        const auto positive = simulate(config, positiveQ);
        const auto negative = simulate(config, negativeQ);
        const auto node = static_cast<std::size_t>(Node::modulated);
        double maximum = 0;
        for (std::size_t i = 0; i < positive.nodes[node].size(); ++i) {
            maximum = std::max(maximum, std::abs(positive.nodes[node][i] - negative.nodes[node][i]));
        }
        return maximum;
    };
    require(transmittedDifference(2000) < 1e-12, "at 2 kHz the zero-phase samples lose Q");
    require(transmittedDifference(4000) > 1, "at 4 kHz quadrature remains observable");
    std::cout << "Spectrum study: FFT and line spacing, PSD power at all four rates, and Nyquist quadrature verified.\n";
}

void csvCourseWaveforms(std::string_view studentId)
{
    Configuration config;
    config.studentId = studentId;
    const auto run = simulate(config);
    const std::array<Signal, 2> extra{reconstructedSymbols(run), channelNoise(run)};
    std::cout << "kind,node,index,x,i,q,magnitude,target\n";
    for (std::size_t node = 0; node < courseNodeCodes.size(); ++node) {
        const auto& signal = node < run.nodes.size() ? run.nodes[node] : extra[node - run.nodes.size()];
        const auto code = courseNodeCodes[node];
        for (std::size_t i = 0; i < signal.size(); ++i) {
            std::cout << "time," << code << ',' << i << ',' << 1000.0 * i / config.sampleRate << ','
                      << signal[i].real() << ',' << signal[i].imag() << ",,\n";
        }
        // The BPSK handout plots I in time, so its centered spectrum uses the same real trace.
        Signal inPhase;
        inPhase.reserve(signal.size());
        for (const auto sample : signal) inPhase.emplace_back(sample.real(), 0);
        const auto bins = spectrum(inPhase, config.sampleRate, true, Backend::cpu);
        for (std::size_t k = 0; k < bins.hz.size(); ++k) {
            std::cout << "spectrum," << code << ',' << k << ',' << bins.hz[k] << ",,," << bins.amplitude[k] << ",\n";
        }
    }
    for (std::size_t i = 0; i < run.decisionSample.size(); ++i) {
        std::cout << "decision,g," << i << ',' << 1000.0 * run.decisionSample[i] / config.sampleRate << ','
                  << run.constellation[i].real() << ',' << run.constellation[i].imag() << ",," << static_cast<int>(run.received[i]) << '\n';
    }
    const auto writeFilter = [&](const char* name, const Filter& filter, const std::vector<double>& taps) {
        for (std::size_t i = 0; i < taps.size(); ++i) {
            std::cout << "impulse," << name << ',' << i << ',' << i << ',' << taps[i] << ",,,\n";
        }
        const auto bins = spectrum(Signal(taps.begin(), taps.end()), config.sampleRate, false, Backend::cpu, true);
        for (std::size_t k = 0; k < bins.hz.size(); ++k) {
            std::cout << "response," << name << ',' << k << ',' << bins.hz[k] << ",,," << bins.amplitude[k]
                      << ',' << targetAmplitude(filter, bins.hz[k]) << '\n';
        }
    };
    writeFilter("LPF", run.lpfSpec, run.lpf);
    writeFilter("BPF", run.bpfSpec, run.bpf);
    auto windowBpf = run.bpfSpec;
    windowBpf.method = FilterMethod::hamming;
    writeFilter("BPF-Hamming", windowBpf, designFir(windowBpf));
    std::cout << "summary,sent_id,0," << config.studentId << ",,,,\n"
              << "summary,recovered_id,0," << run.recoveredId << ",,,,\n"
              << "summary,noise_sigma,0," << run.noiseDeviation << ",,,,\n"
              << "summary,bit_errors,0," << run.bitErrors << ",,,,\n";
}

// Short, deterministic path for device breakpoints. Unlike the optional
// hardware checks in the default suite, this command must exercise a GPU.
void cudaDebug()
{
#ifdef PSKLAB_HAS_CUDA
    // A fresh cuda-gdb process has no current context. Select the first
    // visible device before the runtime probes cuCtxGetDevice.
    const auto status = cudaSetDevice(0);
    require(status == cudaSuccess, cudaGetErrorString(status));
#endif
    const auto device = cudaDevice();
    require(!device.empty(), "--cuda-debug requires a CUDA build and a visible GPU");
    Configuration config;
    config.firPath = FirPath::causal;
    const auto cpu = simulate(config);
    config.backend = Backend::cuda;
    const auto gpu = simulate(config);
    require(gpu.gpuBytes > 0, "no CUDA buffers used");
    constexpr std::array<std::size_t, 7> lengths{640, 768, 768, 768, 896, 896, 1024};
    double maximum = 0;
    std::cout << device << " | samples";
    for (std::size_t i = 0; i < lengths.size(); ++i) {
        require(gpu.nodes[i].size() == lengths[i], "causal BPSK node length");
        maximum = std::max(maximum, distance(cpu.nodes[i], gpu.nodes[i]));
        std::cout << ' ' << lengths[i];
    }
    std::cout << " | max waveform error " << maximum << " | recovered " << gpu.recoveredId
              << " | errors " << gpu.bitErrors << '/' << gpu.received.size() << '\n';
    require(maximum < 1e-9, "CPU/CUDA waveform parity");
    require(gpu.erasure == Erasure::none && gpu.received == cpu.received && gpu.received == gpu.sent
            && gpu.recoveredId == config.studentId && gpu.bitErrors == 0, "CUDA BPSK recovery");
}

void cudaParity()
{
    const auto device = cudaDevice();
    if (device.empty()) {
        std::cout << "CUDA unavailable in this build/session.\n";
        return;
    }
    Configuration config;
    config.channel.ebN0Db = 1;
    const auto bits = randomBits(7001, 516);
    // The waveform crosses a CUDA tile boundary in every FIR stage.
    const auto cpu = simulate(config, bits);
    config.backend = Backend::cuda;
    const auto gpu = simulate(config, bits);
    double maximum = 0;
    for (std::size_t i = 0; i < cpu.nodes.size(); ++i) {
        maximum = std::max(maximum, distance(cpu.nodes[i], gpu.nodes[i]));
    }
    require(maximum < 1e-9, "CPU/CUDA waveform parity");
    require(cpu.received == gpu.received && cpu.bitErrors == gpu.bitErrors, "CPU/CUDA decision parity");
    auto cpuFft = Signal(cpu.nodes[3].begin(), cpu.nodes[3].begin() + 1024);
    auto gpuFft = cpuFft;
    fft(cpuFft);
    fft(gpuFft, false, Backend::cuda);
    require(distance(cpuFft, gpuFft) < 1e-8, "CPU/CUDA FFT parity");
    std::cout << device << ": max waveform error " << maximum << ", errors " << gpu.bitErrors << '\n';
    std::cout << "7001 bit CPU " << cpu.milliseconds << " ms, CUDA " << gpu.milliseconds
              << " ms, CUDA buffers " << gpu.gpuBytes << " bytes\n";
}

void csvSweep()
{
    Configuration config;
    std::cout << "fs_hz,eb_n0_db,bits,errors,ber,zero_error_upper95,ideal_bpsk,elapsed_ms,course_window_target\n";
    for (const auto& point : sweep(config, {8000, 6400, 4000, 2000}, {-8, -4, 0, 4, 8, 12, 16}, 8192)) {
        std::cout << point.sampleRate << ',' << point.ebN0Db << ',' << point.bits << ',' << point.errors << ','
                  << point.ber << ',' << point.zeroErrorUpper95 << ',' << point.idealBpsk << ','
                  << point.milliseconds << ',' << config.courseWindowTarget << '\n';
    }
}

void mobileChannel()
{
    Radio r;
    require(r.gain(3199) == Complex(1,0) && r.dopplerHz() == 0, "disabled radio is transparent");
    r.model = Fading::rayleigh;
    r.speedKmh = 36;
    require(std::abs(r.dopplerHz() - 80.05538) < .001, "Doppler uses m/s and Hz");
    for (const auto model : {Fading::rayleigh, Fading::rician}) {
        r.model = model;
        Complex mean{};
        double power = 0;
        const int count = 8192;
        for (int k=0; k<count; ++k) {
            const auto h = r.gain(k);
            mean += h;
            power += std::norm(h);
        }
        mean /= count;
        power /= count;
        const double k = model == Fading::rayleigh ? 0 : std::pow(10.,r.kDb/10);
        require(std::abs(mean - std::sqrt(k/(1+k))) < .04 && std::abs(power-1) < .05,
                "scatter ensemble power and LOS component");
        std::cout << (k ? "Rice" : "Rayleigh") << " average power " << power << ", mean " << mean << '\n';
        Signal samples(4096, 1.);
        r.apply(samples, 2e6, 3199, 536);
        for (std::size_t i = 0; i < samples.size(); i += 19)
            require(std::abs(samples[i] - r.gain(3199, (536+i)/2e6)) < .0003, "continuous time gain");
    }
    r.speedKmh = 0;
    require(r.gain(3199) == r.gain(3199,17) && r.gain(123) != r.gain(3199), "static seeded gain");
    std::vector<std::uint8_t> bytes(384, 27);
    for (const auto mode : {PhysicalLink::singleCarrier, PhysicalLink::fixedOfdm, PhysicalLink::adaptiveOfdm}) {
        LinkConfig c;
        c.mode = mode;
        c.sampleSnrDb = 37;
        c.radio = r;
        c.radio.speedKmh = 1;
        PacketIq a, b;
        PacketObservation taps;
        taps.iq = &a;
        const auto packet = transmit(c,bytes,9,false,taps);
        taps.iq = &b;
        const auto copy = transmit(c,bytes,9,false,taps);
        require(packet.valid && packet.payload == bytes && a.nodes == b.nodes && packet.tones == copy.tones,
                "repeatable mobile packet");
        c.radio.startSeconds += packet.samples / c.sampleRate;
        transmit(c,bytes,9,false,taps);
        require(a.nodes[1] != b.nodes[1], "next air interval advances fading");
    }
}

void adaptivePackets()
{
    LinkConfig cfg;
    cfg.mode = PhysicalLink::adaptiveOfdm;
    cfg.sampleSnrDb = 37;
    cfg.sampleRate = 16e6;
    std::vector<std::uint8_t> shortPacket(16);
    for (std::size_t i = 0; i < shortPacket.size(); ++i)
        shortPacket[i] = static_cast<std::uint8_t>(73 * i + 19);
    const auto regression = transmit(cfg, shortPacket, 587, false);
    require(regression.valid && regression.payload == shortPacket && !regression.finalFrame,
            "37 dB adaptive padded packet, sequence 587");
    std::array<std::size_t, 6> allocations{};
    constexpr std::array<int, 6> widths{1, 2, 3, 4, 6, 8};
    for (unsigned sequence = 0; sequence < 64; ++sequence) {
        cfg.fec = sequence % 2 == 0;
        const auto payload = sequence % 3 == 0 ? shortPacket :
            std::vector<std::uint8_t>(sequence % 3 == 1 ? 0 : payloadBytes, 0);
        const auto result = transmit(cfg, payload, sequence, true);
        require(result.valid && result.payload == payload && result.finalFrame,
                "adaptive whitening round trip with and without FEC");
        const auto capacity = std::inner_product(widths.begin(), widths.end(), result.tones.begin(), std::size_t{0});
        require(capacity && result.wireBits == (cfg.fec ? 14560U : 8320U)
                && result.samples == 80 * (4 + (result.wireBits + capacity - 1) / capacity) + 216,
                "account for all adaptive training, data, and feedback");
        for (std::size_t i = 0; i < allocations.size(); ++i) allocations[i] += result.tones[i];
    }
    require(allocations[4] && allocations[5], "37 dB must still exercise both 64-QAM and 256-QAM");
    cfg.fec = true;
    cfg.echoGain = 0.6;
    const auto selective = transmit(cfg, shortPacket, 587, false);
    require(selective.valid && selective.payload == shortPacket
            && std::count_if(selective.tones.begin(), selective.tones.end(), [](auto n) { return n != 0; }) > 1,
            "per-tone adaptation in a frequency-selective channel");
    cfg.sampleSnrDb = -24;
    const auto bad = transmit(cfg, shortPacket, 587, false);
    require(!bad.valid && bad.payload.empty() && bad.bitErrors && bad.failure != FrameFailure::none,
            "adaptive rejection remains active and reports its cause");

    // Replay two measured preamble times with synthetic payloads. The
    // receiver must choose from training alone, before seeing any data.
    cfg.echoGain=0;
    cfg.sampleSnrDb=37;
    cfg.carrier.mode=SyncMode::closed;
    cfg.radio.model=Fading::rayleigh;
    cfg.radio.speedKmh=36;
    for (const auto& [seq,t] : {std::pair{224u,.079429},std::pair{410u,.147670}}) {
        cfg.radio.startSeconds=t;
        cfg.mobileLoading=false;
        const auto legacy=transmit(cfg,shortPacket,seq,false);
        cfg.mobileLoading=true;
        SignalSnapshot snapshot;
        PacketObservation obs;
        obs.replay=&snapshot;
        const auto mobile=transmit(cfg,shortPacket,seq,false,obs);
        const auto other=transmit(cfg,std::vector<std::uint8_t>(payloadBytes,0x3d),seq,false);
        require(mobile.mobileMarginDb>0 && mobile.samples>legacy.samples && mobile.valid
                && mobile.payload==shortPacket && mobile.tones==other.tones
                && other.mobileMarginDb==mobile.mobileMarginDb && mobile.mobileMarginDb==snapshot.mobileMarginDb,
                "mobile loading must allow for a fading packet without using future data");
        const auto capacity=std::inner_product(widths.begin(),widths.end(),mobile.tones.begin(),std::size_t{0});
        require(capacity && mobile.samples==536+80*((mobile.wireBits+capacity-1)/capacity),
                "reduced order must pay the full airtime cost");
    }
    cfg.radio.startSeconds=0;
    const auto strong=transmit(cfg,shortPacket,0,false);
    require(strong.valid && strong.tones[4]+strong.tones[5]>0, "mobile OFDM retains high-order QAM");
    cfg.radio.speedKmh=0;
    const auto still=transmit(cfg,shortPacket,0,false);
    cfg.mobileLoading=false;
    const auto previous=transmit(cfg,shortPacket,0,false);
    require(still.mobileMarginDb==0 && still.tones==previous.tones && still.samples==previous.samples,
            "static fading keeps training-only loading");
}

void carrierTests()
{
    CarrierSettings settings;
    settings.mode=SyncMode::closed;
    CarrierReport lock;
    LockDetector observer(lock,settings,1,0,true);
    for(unsigned i=1;i<=24;++i)
        observer.updatePsk(i,0.,0.,0.,i<=8?1.:i<=16?.1:2.5,0.);
    require(lock.tracked && !lock.losses && lock.lowAmplitude==8 && lock.observations==24
            && lock.points[9].quality==1 && lock.points[9].amplitude==.1,
            "pure amplitude variation has a separate counter, not a phase slip");
    observer.updatePsk(25,1.,0.,0.,1.,0.);
    for(unsigned i=26;i<=30;++i) observer.updatePsk(i,0.,0.,0.,1.,0.);
    CarrierHistory history;
    history.append(0,lock,true);
    require(history.losses==1 && history.relocks==1 && history.lowAmplitude==8 && history.observations==30,
            "phase jump still reports loss and relock after a fade");
    std::vector<std::uint8_t> bytes(payloadBytes);
    for(std::size_t n=0;n<bytes.size();++n) bytes[n]=static_cast<std::uint8_t>(n*47);
    for(auto mode:{PhysicalLink::singleCarrier,PhysicalLink::fixedOfdm,PhysicalLink::adaptiveOfdm}) {
        LinkConfig link;
        link.mode=mode;
        link.sampleSnrDb=37;
        link.sampleRate=8e6;
        const auto base=transmit(link,bytes,17,true);
        auto& c=link.carrier;
        c.hz=12000; c.phaseDeg=35; c.jumpDeg=65;
        const auto bypass=transmit(link,bytes,17,true);
        require(base.valid && bypass.valid && base.payload==bypass.payload && base.bitErrors==bypass.bitErrors
            && base.samples==bypass.samples && bypass.carrier.points.empty(),"ideal carrier must bypass offsets");
        c.mode=SyncMode::open;
        const auto open=transmit(link,bytes,17,true);
        require(!open.valid && open.payload.empty() && open.carrier.state==LockState::open
             && !open.carrier.tracked && open.carrier.losses==0,"open receiver must not track");
        c.mode=SyncMode::closed;
        const auto closed=transmit(link,bytes,17,true);
        require(closed.valid && closed.payload==bytes && closed.carrier.tracked
            && std::abs(closed.carrier.coarseHz-c.hz)<1500,"closed loop estimates CFO from received training");
        CarrierHistory timeline;
        timeline.append(17,closed.carrier,true);
        require(timeline.losses==1 && timeline.relocks==1 && timeline.events.size()==5
            && timeline.events.front().state==LockState::acquiring
            && timeline.events[1].state==LockState::tracking && timeline.events[2].state==LockState::lost
            && timeline.events[2].symbol==9 && timeline.events[3].state==LockState::relocked
            && timeline.events[4].state==LockState::tracking,"carrier lock transition order");
        c.jumpDeg=0; c.hz=-7000; c.noiseDeg=.2; c.clockPpm=3; c.driftHzPerS=25;
        PacketIq iq1,iq2;
        PacketObservation obs;
        obs.iq=&iq1;
        const auto other=transmit(link,bytes,1,false,obs);
        obs.iq=&iq2;
        const auto replay=transmit(link,bytes,1,false,obs);
        require(other.valid && other.payload==bytes && other.carrier.losses==0 && replay.valid
            && iq1.nodes==iq2.nodes && other.carrier.lastHz==replay.carrier.lastHz,"deterministic carrier and clock replay");
        link.sampleSnrDb=-12;
        const auto bad=transmit(link,bytes,2,false);
        require(!bad.valid && !bad.carrier.tracked && !bad.carrier.relocks
            && bad.carrier.state==LockState::acquiring && !bad.carrier.losses,
            "failed initial acquisition must not claim prior lock");
        timeline.append(18,bad.carrier,false);
        timeline.append(19,other.carrier,true);
        require(timeline.rejected==1 && timeline.losses==2 && timeline.relocks==2,"relock across rejected packet");
    }
    Configuration cfg;
    cfg.channel.noise=false;cfg.recoverSync=true;
    cfg.carrier.mode=SyncMode::closed; cfg.carrier.jumpDeg=65;
    const auto run=simulate(cfg,randomBits(160,91));
    require(run.carrier.losses && run.carrier.relocks && run.carrier.points.size()==161,
        "passband PLL must report its real innovations");
    SignalMonitor monitor;
    unsigned index=0;
    const auto observed=sweep(cfg,{8000},{-8,16},512,[&](const Run& point) {
        monitor.observeRun(point,++index,std::chrono::system_clock::now(),true);
        return true;
    });
    const auto last=monitor.latest(SignalSource::ber);
    require(last && last->sequence==2 && last->bitErrors==observed.back().errors
        && last->wireBits==512 && last->carrier.settings.jumpDeg==65,
        "BER monitor must retain the last actual scan point");
    require(sweep(cfg,{8000},{-8,16},512,[](const Run&){return false;}).empty(),
        "cancelled BER scans must not mix loop settings");
}

void packetTimingAndSymbols()
{
    const std::vector<std::uint8_t> payload{1,2,3};
    LinkConfig c;
    c.noise=false;
    c.sampleSnrDb=-30;
    for (auto mode:{PhysicalLink::singleCarrier,PhysicalLink::fixedOfdm,PhysicalLink::adaptiveOfdm}) {
        c.mode=mode;
        c.carrier.mode=SyncMode::closed;
        c.frameDelaySymbols=4;
        c.delaySymbols=.25;
        SymbolTrace trace;
        PacketIq iq;
        PacketObservation observe;
        observe.iq=&iq;
        observe.trace=&trace;
        const auto f=transmit(c,payload,3,true,observe);
        require(f.valid && f.payload==payload,"closed-loop timing recovery of delayed burst");
        const auto& a=f.air;
        require(trace.framed==trace.recovered && trace.framed.size()==1040 && trace.accepted
            && trace.framed[12]==1 && trace.payloadSize==3 && trace.sequence==3,"complete frame taps");
        require(trace.tx.size()+2*a.feedbackBits==f.samples && trace.clean==trace.channel
            && trace.tx.size()==trace.receiver.size() && trace.tx.size()==trace.channel.size(),
            "every real waveform sample and no invented feedback");
        std::size_t iqPos=0,rxPos=0;
        const auto single=mode==PhysicalLink::singleCarrier;
        for (std::size_t n=0;n<f.samples;++n) {
            const auto part=locateFrameSample(a,mode,n);
            const auto i=trace.iqIndex(n);
            if (part.part==FrameSample::Part::feedback) {
                require(!i && !trace.at(n),"feedback has no forward samples");
                continue;
            }
            require(i && *i==iqPos && trace.at(n) && float(trace.tx[iqPos].real())==iq.nodes[0][2*iqPos]
                && float(trace.channel[iqPos].imag())==iq.nodes[1][2*iqPos+1],"aligned M8 TX and channel taps");
            if (single || !part.cyclicPrefix) {
                require(float(trace.receiver[iqPos].real())==iq.nodes[2][2*rxPos],"aligned receiver tap");
                ++rxPos;
            }
            ++iqPos;
        }
        std::size_t mapped=0, bit=0;
        for (const auto& t:trace.taps) if (t.width) {
            require(t.firstBit==bit && t.sent==constellationAlphabet(1<<t.width).at(t.txWord)
                && t.rxWord==constellationWord(t.received,1<<t.width),"actual Gray mapper and detector taps");
            for(int b=t.width-1;b>=0;--b,++bit) if(bit<f.wireBits)
                require(((t.txWord^t.rxWord)>>b&1u)==unsigned(trace.encoded[bit]^trace.detected[bit]),
                    "scrambler preserves decision differences");
            ++mapped;
        }
        require(mapped==a.mappedSymbols && bit>=f.wireBits && trace.origin(24).byte==12
            && trace.origin(24).column==1 && trace.origin(2080*6+25).column==7
            && trace.origin(2080*6+25).nibble==1,"whole-frame interleaver address");
        auto lowSnr=c;
        lowSnr.noise=true;
        const auto lost=transmit(lowSnr,payload,3,true,observe);
        require(!lost.valid && !trace.accepted && trace.firstError() && trace.errors==lost.bitErrors
            && trace.clean!=trace.channel && trace.recovered.size()==1040,"rejected frame remains inspectable");
        require(f.wireBits==14560 && a.training>0,"padded packet includes header, CRC and coding");
        std::array<std::size_t,5> slots{};
        std::size_t cp=0;
        for (std::size_t n=0;n<f.samples;++n) {
            const auto cursor=locateFrameSample(a,mode,n);
            if (!cursor.offset) require(cursor.index==slots[int(cursor.part)]++,"frame timeline order");
            cp+=cursor.cyclicPrefix;
        }
        require(slots[0]==a.guards && slots[1]==a.training
            && slots[2]==(mode==PhysicalLink::singleCarrier?a.pilots:0)
            && slots[3]==a.feedbackBits && slots[4]==a.dataIntervals && cp==a.prefixSamples,
            "scrubbing a frame preserves symbol and sample counts");
        if (mode==PhysicalLink::singleCarrier) {
            require(a.dataIntervals==7280 && a.mappedSymbols==7280 && a.pilots==909 && a.guards==20
                && f.samples==2*(a.dataIntervals+a.pilots+a.guards+a.training),"PSK symbol conservation");
        } else {
            require(a.training==4 && a.mappedSymbols==a.dataIntervals*36 && a.pilots==4*a.dataIntervals
                && a.feedbackBits==(mode==PhysicalLink::adaptiveOfdm?108:0)
                && a.prefixSamples==(a.dataIntervals+a.training)*16
                && f.samples==(a.training+a.dataIntervals)*64+a.prefixSamples+2*a.feedbackBits,
                "OFDM air samples include parallel pilots, CP and reverse feedback");
        }
        c.carrier.mode=SyncMode::open;
        const auto bad=transmit(c,payload,3,true);
        require(!bad.valid && bad.air.dataIntervals>0,"open loop does not get exact burst origin");
        c.frameDelaySymbols=0;
        c.delaySymbols=0;
        require(transmit(c,payload,3,true).valid,"disabled noise must not add AWGN");
        c.carrier.mode=SyncMode::closed;
        c.delaySymbols=-.25;
        require(transmit(c,payload,3,true).valid,"early start in timing search window");
    }
    Configuration course;
    course.channel.noise=false;
    auto normal=simulate(course);
    course.channel.radio.model=Fading::rayleigh;
    auto mobile=simulate(course);
    require(mobile.nodes[3]!=normal.nodes[3] && mobile.nodes[2]==normal.nodes[2],
        "course mobile channel affects propagation only");
}

void packetLink()
{
    adaptivePackets();
    const std::vector<std::uint8_t> bytes{0, 255, 1, 19, 32, 0, 8, 251};
    LinkConfig config;
    config.sampleSnrDb = 43;
    config.echoGain = 0.23;
    for (const auto mode : {PhysicalLink::singleCarrier, PhysicalLink::fixedOfdm, PhysicalLink::adaptiveOfdm}) {
        config.mode = mode;
        const auto decoded = transmit(config, bytes, 73, true);
        require(decoded.valid && decoded.finalFrame && decoded.payload == bytes, "packet decoding and CRC");
        if (mode == PhysicalLink::adaptiveOfdm) {
            require(decoded.tones.back() == 36, "256-QAM allocation and decision");
        }
    }
    config.mode = PhysicalLink::fixedOfdm;
    const auto empty = transmit(config, {}, 0, true);
    require(empty.valid && empty.finalFrame && empty.payload.empty(), "empty file frame");
    config.sampleSnrDb = -24;
    const auto failed = transmit(config, bytes, 73, false);
    require(!failed.valid && failed.payload.empty() && failed.bitErrors > 0, "reject corrupted frame");
    std::cout << "PSK / fixed OFDM / adaptive OFDM packet paths and CRC rejection passed.\n";
}

void linkObservations()
{
    auto payload = std::vector<std::uint8_t>(payloadBytes, 0x69);
    LinkConfig config;
    config.sampleSnrDb = 43;
    config.echoGain = 0.23;
    SignalMonitor monitor;
    const PacketObservation tap{&monitor, SignalSource::textFile};
    const auto checkPacket = [&](PhysicalLink mode) {
        config.mode = mode;
        monitor.setActive(false);
        const auto baseline = transmit(config, payload, 73, true, tap);
        const auto previous = monitor.latest();
        monitor.setActive(true);
        const auto traced = transmit(config, payload, 73, true, tap);
        const auto snapshot = monitor.latest(tap.source);
        require(traced.valid && baseline.valid && traced.payload == baseline.payload && traced.samples == baseline.samples
                && traced.tones == baseline.tones && traced.bitErrors == baseline.bitErrors,
                "monitoring changed the packet link");
        require(snapshot && snapshot != previous && snapshot->sequence == 73 && snapshot->frameValid == traced.valid
                && snapshot->sampleRate == config.sampleRate && snapshot->bitErrors == traced.bitErrors,
                "packet metadata must match its live delivery");
        for (const auto& waveform : snapshot->waveforms)
            require(waveform.samples.size() <= observationSamples, "observed time window bound");
        require(snapshot->decisions.size() <= observationDecisions && snapshot->evm().has_value(), "observed decisions and EVM");
        if (mode == PhysicalLink::singleCarrier) {
            require(snapshot->waveforms.back().node == SignalNode::rxMatched && snapshot->samplesPerSymbol == 2
                    && snapshot->tones.empty(), "single-carrier eye uses matched filter samples");
            return;
        }
        const auto& channel = snapshot->waveforms[1];
        const auto& input = snapshot->waveforms.back();
        require(input.node == SignalNode::rxFftInput && input.firstSample == 16 && input.samples.size() == 64
                && std::equal(input.samples.begin(), input.samples.end(), channel.samples.begin() + input.firstSample),
                "OFDM tap captured a contiguous post-prefix receive window");
        const auto bins = dft(input.samples);
        require(snapshot->tones.size() == 36 && snapshot->decisions.size() == 36 * observationOfdmBlocks
                && snapshot->samplesPerSymbol == 0, "OFDM data tones and observation limits");
        for (std::size_t i = 0; i < snapshot->tones.size(); ++i) {
            const auto& point = snapshot->decisions[i];
            const auto& tone = snapshot->tones[i];
            const auto expected = bins[(point.tone + 64) % 64] * (std::sqrt(40.) / 64);
            require(point.tone == tone.index && point.symbol == 0 && point.word
                    && std::abs(expected - point.beforeEqualization) < 1e-10
                    && *point.word < static_cast<unsigned>(tone.modulationOrder)
                    && snapshot->evm(tone.index).has_value(),
                    "OFDM pre-equalizer FFT, per-tone allocation and EVM");
            require(tone.modulationOrder == (mode == PhysicalLink::fixedOfdm ? 4 : 256), "observed order is the mapper order");
        }
    };
    checkPacket(PhysicalLink::singleCarrier);
    checkPacket(PhysicalLink::fixedOfdm);
    checkPacket(PhysicalLink::adaptiveOfdm);
    if (!cudaDevice().empty()) {
        config.backend = Backend::cuda;
        checkPacket(PhysicalLink::fixedOfdm);
        config.backend = Backend::cpu;
    }

    auto stale = monitor.begin(SignalSource::imageFile);
    require(stale && !monitor.begin(SignalSource::imageFile), "per-business acquisition throttle");
    monitor.setActive(false);
    monitor.setActive(true);
    monitor.publish(std::move(stale));
    require(!monitor.latest(SignalSource::imageFile), "freezing invalidates an in-flight capture");
    auto oldStream = monitor.begin(SignalSource::continuousVideo);
    require(static_cast<bool>(oldStream), "first continuous stream can be observed");
    monitor.clear(SignalSource::continuousVideo);
    monitor.publish(std::move(oldStream));
    require(!monitor.latest(SignalSource::continuousVideo), "new stream cannot publish the previous capture");
    auto newStream = monitor.begin(SignalSource::continuousVideo);
    require(static_cast<bool>(newStream), "a new stream resets the capture throttle");
    monitor.publish(std::move(newStream));
    require(monitor.latest(SignalSource::continuousVideo)->sourceCaptures == 1, "new stream restarts its capture count");
    config.mode = PhysicalLink::fixedOfdm;
    config.sampleSnrDb = -24;
    const auto rejected = transmit(config, payload, 91, true, tap);
    require(!rejected.valid && monitor.latest(tap.source)->frameValid == false, "rejected packets are observable");
    const auto latest = monitor.latest();
    monitor.setActive(false);
    transmit(config, payload, 92, true, tap);
    require(monitor.latest() == latest, "closed monitor must retain its last capture");

    Configuration course;
    monitor.setActive(true);
    for (const bool sync : {false, true}) {
        course.recoverSync = sync;
        if (sync) course.channel.phaseDegrees = 40;
        const auto run = simulate(course);
        monitor.observeRun(run, 95, std::chrono::system_clock::now());
        const auto snapshot = monitor.latest(sync ? SignalSource::professionalPsk : SignalSource::basicPsk);
        require(snapshot && snapshot->wireBits == 16 && snapshot->waveforms.size() == 7
                && snapshot->decisions.size() == run.constellation.size(), "real passband run observed");
        for (std::size_t i = 0; i < run.constellation.size(); ++i) {
            require(snapshot->decisions[i].received == run.constellation[i]
                    && snapshot->decisions[i].sampleIndex == run.decisionSample[i],
                    "passband tap matches the actual slicer input");
        }
        require(snapshot->evm() && std::abs(*snapshot->evm() - run.evmPercent) < 1e-10, "passband EVM matches the run");
    }
    std::cout << "Real signal taps, FFT bins, modulation, acquisition and freeze checks passed.\n";
}

void eyeTests()
{
    EyeWindow eye;
    const auto checkCenters = [](const EyeWindow& w) {
        for (const auto& trace : w.traces()) if (!trace.samples.empty())
            require(std::abs(trace.samples[w.pointsPerSymbol()] - trace.center) < 1e-10,
                    "eye centre differs from the receiver decision");
    };
    Configuration c;
    c.channel.noise = false;
    c.carrier.mode = SyncMode::closed;
    for (double hz : {0., 5., -4.}) {
        c.channel.phaseDegrees = 90;
        c.channel.frequencyHz = hz;
        const auto run = simulate(c);
        SignalSnapshot s;
        observePassband(s, run);
        eye.update(s, EyeStage::timed, false, true, false);
        const auto pre = eye.measure();
        require(pre.height && (hz != 0. || std::abs(*pre.height) < .1), "uncorrected 90 degree I eye");
        eye.update(s, EyeStage::decision, false, true, false);
        const auto post = eye.measure();
        std::cout << "PLL 90 deg, " << hz << " Hz: eye " << *pre.height << " -> "
                  << post.height.value_or(-99) << ", slicer " << run.eyeOpening << ", errors " << run.bitErrors << '\n';
        require(post.height && *post.height > 1.8 && std::abs(*post.height - run.eyeOpening) < 1e-10
             && run.bitErrors == 0 && post.windows && post.jitter && post.width && post.margin && post.bestOffset,
                "closed-loop I eye and its measurements");
        checkCenters(eye);
        eye.update(s, EyeStage::decision, true, true, false);
        checkCenters(eye);
        require(!eye.measure().height, "no BPSK Q polarity labels");
    }
    c = {};
    c.channel.noise = false;
    SignalSnapshot oneLevel;
    observePassband(oneLevel, simulate(c, Bits(32, 1)));
    eye.update(oneLevel, EyeStage::decision, false, true, false);
    require(!eye.measure().height && !eye.measure().width && !eye.measure().jitter, "no made-up missing levels");
    // A symmetric piecewise-linear eye with transitions exactly at half a UI.
    SignalSnapshot fixture;
    fixture.samplesPerSymbol = 2;
    fixture.addSignal(SignalNode::rxLowPass, {1.,0.,-1.,0.,1.,0.,-1.,0.,1.});
    for (unsigned i = 1; i <= 3; ++i) {
        const double sign = i % 2 ? -1. : 1.;
        fixture.decisions.push_back({i, 2.*i, 0, sign, sign, {}, {}, 2.*i, 1.});
    }
    eye.update(fixture, EyeStage::decision, false, false, false);
    const auto ideal = eye.measure();
    require(ideal.height == 2. && ideal.margin == 1. && ideal.width == 1. && ideal.bestOffset == 0.
            && ideal.crossing == .5 && ideal.jitter == 0. && ideal.crossings == 3, "analytical eye aperture");
    fixture.waveforms.front().samples[3]=.25;
    fixture.waveforms.front().samples[5]=-.25;
    eye.update(fixture,EyeStage::decision,false,false,false);
    const auto skew=eye.measure();
    require(skew.crossing && skew.jitter && std::abs(*skew.crossing - 13./30)<1e-9
            && std::abs(*skew.jitter-std::sqrt(2.)/30)<1e-9, "asymmetric crossings and RMS jitter");
    fixture.modulationOrder = 8;
    for (auto& d : fixture.decisions) {
        d.sent = pskSymbol(0,Psk::psk8);
        d.received = d.sent * std::polar(1.,pi/4);
    }
    eye.update(fixture, EyeStage::decision, false, false, false);
    require(eye.measure().decisionMargin && std::abs(*eye.measure().decisionMargin+std::sin(pi/8))<1e-10,
            "an 8PSK sector error need not invert I polarity");
    std::uint64_t id = 0;
    for (const auto mode : {SyncMode::ideal, SyncMode::open, SyncMode::closed}) {
        for (const auto mod : {Psk::bpsk, Psk::qpsk, Psk::psk8}) {
            LinkConfig cfg;
            cfg.mode = PhysicalLink::singleCarrier;
            cfg.modulation = mod;
            cfg.carrier.mode = mode;
            cfg.carrier.hz = 1700;
            cfg.carrier.phaseDeg = 90;
            cfg.carrier.clockPpm = 40;
            cfg.sampleSnrDb = 37;
            SignalSnapshot s;
            const auto packet = transmit(cfg, std::vector<std::uint8_t>(1024, 0x69), 7, true,
                                         {nullptr, SignalSource::videoFile, false, &s});
            require(mode == SyncMode::open || packet.valid, "single carrier eye test delivery");
            s.source = SignalSource::videoFile;
            s.captureId = ++id;
            for (bool q : {false,true}) {
                EyeWindow native;
                native.update(s, EyeStage::decision, q, false, false);
                eye.update(s, EyeStage::decision, q, true, true);
                require(eye.traces().size() == s.decisions.size() && eye.pointsPerSymbol() == 32,
                        "one complete capture on parameter change");
                checkCenters(eye);
                for (std::size_t k = 0; k < eye.traces().size(); ++k) {
                    const auto& a = native.traces()[k].samples;
                    const auto& b = eye.traces()[k].samples;
                    require(a.size() == 5 && b.size() == 65, "bandlimited reconstruction grid");
                    for (int i=0; i<5; ++i) require(a[i] == b[i*16], "reconstruction preserved samples");
                }
            }
            if (mode == SyncMode::closed) {
                eye.update(s, EyeStage::input, false, true, false);
                require(eye.tap() == SignalNode::rxBeforeCarrier, "raw eye must precede coarse CFO correction");
            }
            for (int src = int(SignalSource::textFile); src <= int(SignalSource::multiplex); ++src) {
                s.source = SignalSource(src);
                s.captureId = ++id;
                eye.update(s, EyeStage::decision, false, true, true);
                eye.update(s, EyeStage::decision, false, true, true);
                require(eye.traces().size() == s.decisions.size(), "no duplicate or cross-source eye data");
                s.captureId = ++id;
                eye.update(s, EyeStage::decision, false, true, true);
                require(eye.traces().size() == EyeWindow::capacity, "live eye accumulation");
                ++s.acquisitionId;
                s.captureId = ++id;
                eye.update(s, EyeStage::decision, false, true, true);
                require(eye.traces().size() == s.decisions.size(), "new acquisition clears previous eye");
            }
        }
    }
    fixture.fftSize = 64;
    eye.update(fixture, EyeStage::decision, false, false, true);
    require(eye.traces().empty() && !eye.measure().height, "no OFDM time-domain eye");
    std::cout << "Carrier-corrected eyes, timing, persistence and receiver samples verified.\n";
}

void csvCompare()
{
    std::vector<std::uint8_t> bytes(payloadBytes);
    const auto bits = randomBits(payloadBytes * 8, 3199);
    for (std::size_t i = 0; i < bits.size(); ++i) bytes[i / 8] |= bits[i] << (i % 8);
    std::cout << "mode,snr_db,echo_gain,frames,valid,wire_bits,wire_errors,sim_samples,net_kbps,link_ms,"
        "sample_rate_hz,nominal_bandwidth_hz,net_bits_per_second_hz,fec,seed,frame_compute_p95_ms,"
        "bpsk_tones,qpsk_tones,psk8_tones,qam16_tones,qam64_tones,qam256_tones\n";
    for (const double snrDb : {18, 25, 36}) {
        for (const double echo : {0.0, 0.45}) {
            for (const auto mode : {PhysicalLink::singleCarrier, PhysicalLink::fixedOfdm, PhysicalLink::adaptiveOfdm}) {
                LinkConfig config;
                config.mode = mode;
                config.sampleSnrDb = snrDb;
                config.echoGain = echo;
                constexpr std::uint32_t frames = 12;
                std::size_t valid = 0, errors = 0, bitsSent = 0, samples = 0;
                std::array<double, frames> times{};
                std::array<std::size_t, 6> tones{};
                for (std::uint32_t sequence = 0; sequence < frames; ++sequence) {
                    const auto result = transmit(config, bytes, sequence, sequence + 1 == frames);
                    valid += result.valid;
                    errors += result.bitErrors;
                    bitsSent += result.wireBits;
                    samples += result.samples;
                    times[sequence] = result.milliseconds;
                    for (std::size_t i = 0; i < tones.size(); ++i) tones[i] += result.tones[i];
                }
                const double net = valid * bytes.size() * 8 * config.sampleRate / samples / 1000;
                const double bandwidth = nominalLinkBandwidthFraction * config.sampleRate;
                const double ms = std::accumulate(times.begin(), times.end(), 0.0);
                std::sort(times.begin(), times.end());
                std::cout << static_cast<int>(mode) << ',' << snrDb << ',' << echo << ',' << frames << ',' << valid
                    << ',' << bitsSent << ',' << errors << ',' << samples << ',' << net << ',' << ms
                    << ',' << config.sampleRate << ',' << bandwidth << ',' << net * 1000 / bandwidth
                    << ',' << config.fec << ',' << config.seed << ',' << times[(95 * frames + 99) / 100 - 1];
                for (const auto count : tones) std::cout << ',' << count;
                std::cout << '\n';
            }
        }
    }
}

void csvBenchmark(const std::vector<Backend>& backends)
{
    if (std::find(backends.begin(), backends.end(), Backend::cuda) != backends.end() && cudaDevice().empty()) {
        throw std::runtime_error("CUDA device unavailable");
    }
    Configuration config;
    config.channel.ebN0Db = 4;
    std::cout << "backend,bits,median_ms,kbit_per_wall_second,device_buffer_bytes,host_peak_working_set_bytes\n";
    for (const auto count : {16, 8192, 32768}) {
        const auto bits = randomBits(count, 3199);
        for (const auto backend : backends) {
            config.backend = backend;
            simulate(config, bits);
            std::vector<double> times;
            std::size_t memory = 0;
            for (int trial = 0; trial < 5; ++trial) {
                const auto run = simulate(config, bits);
                times.push_back(run.milliseconds);
                memory = std::max(memory, run.gpuBytes);
            }
            std::sort(times.begin(), times.end());
            const double median = times[times.size() / 2];
            std::cout << (backend == Backend::cpu ? "CPU" : "CUDA") << ',' << count << ',' << median << ','
                      << count / median << ',' << memory << ',' << workingSet().peak << '\n';
        }
    }
}

void csvFilters()
{
    Configuration config;
    config.channel.noise = false;
    const auto bits = randomBits(1024, 3199);
    std::cout << "method,order,bandwidth,filter,pass_ripple_db,stop_rejection_db,lower_90_10_hz,upper_90_10_hz,eye_opening,evm_percent,bit_errors\n";
    for (const auto method : {FilterMethod::frequencySampling, FilterMethod::hann, FilterMethod::hamming, FilterMethod::blackman}) {
        config.filterMethod = method;
        config.courseWindowTarget = false;
        for (int order : {32, 64, 128}) {
            config.filterOrder = order;
            for (double bandwidth : {0.6, 1.0, 1.5}) {
                config.bandwidth = bandwidth;
                const auto run = simulate(config, bits);
                const auto emit = [&](const Filter& spec, const std::vector<double>& taps, const char* name) {
                    const auto values = measureFilter(spec, spectrum(Signal(taps.begin(), taps.end()), config.sampleRate, false, Backend::cpu, true));
                    std::cout << static_cast<int>(method) << ',' << order << ',' << bandwidth << ',' << name << ','
                              << values.passRippleDb << ',' << values.stopRejectionDb << ',' << values.lowerTransitionHz
                              << ',' << values.upperTransitionHz << ',' << run.eyeOpening << ',' << run.evmPercent << ',' << run.bitErrors << '\n';
                };
                emit(run.lpfSpec, run.lpf, "LPF");
                emit(run.bpfSpec, run.bpf, "BPF");
            }
        }
    }
}

void csvSync()
{
    const auto payload = randomBits(2048, 311);
    std::cout << "modulation,enabled,eb_n0_db,noise,phase_deg,cfo_hz,frame_offset,timing_t,clock_ppm,locked,est_start_t,est_cfo_hz,est_timing_t,pilot_corr,threshold_ms,errors,bits,evm_percent\n";
    for (const auto modulation : {Psk::qpsk, Psk::psk8}) {
        for (const double eb : {60.0, 12.0, -14.0}) {
            for (bool recovery : {false, true}) {
                Configuration config;
                config.modulation = modulation;
                config.recoverSync = recovery;
                config.channel = {eb < 60.0, eb, 3199, 55, 7, 0.25, 6, 240, 0, 3, 0};
                const auto run = simulate(config, payload);
                const auto& lock = run.sync;
                std::cout << static_cast<int>(modulation) << ',' << recovery << ',' << eb << ',' << config.channel.noise
                          << ",55,7,6,0.25,240," << lock.locked << ',' << lock.frameStartSymbols << ',' << lock.frequencyHz
                          << ',' << lock.delaySymbols << ',' << lock.pilotCorrelation << ',' << lock.acquisitionMs << ','
                          << run.bitErrors << ',' << run.sent.size() << ',' << run.evmPercent << '\n';
            }
        }
    }
}

void csvNyquist()
{
    std::cout << "sample_rate_hz,order,phase_deg,receiver_rms,errors,expected,recovered,decided,status,rf_rms\n";
    for (int fs : {8000, 2000}) {
        for (int order : {127, 128}) {
            for (double phase : {0., 45., 90.}) {
                Configuration config;
                config.sampleRate = fs;
                config.filterOrder = order;
                config.channel.noise = false;
                config.channel.phaseDegrees = phase;
                const auto run = simulate(config);
                double energy = 0;
                // Retain the diagnostic grid even when no hard decision is valid.
                for (int k=0;k<16;++k) {
                    const auto x=interpolate(run.nodes[6],(k+.5)*run.samplesPerSymbol-.5).real();
                    energy+=x*x;
                }
                std::cout << fs << ',' << order << ',' << phase << ',' << std::sqrt(energy/16) << ',';
                if (!run.received.empty()) std::cout << run.bitErrors;
                std::cout << ',' << run.sent.size() << ',' << run.recoveredId << ',' << run.received.size()
                          << ',' << (run.erasure==Erasure::noEnergy ? "erased_no_energy" : "observed")
                          << ',' << run.inputRms << '\n';
            }
        }
    }
}

} // namespace

int main(int argc, char** argv)
{
    std::cout << std::setprecision(9);
    try {
        const auto command = argc >= 2 ? std::string_view(argv[1]) : std::string_view{};
        if (command == "--course-waveforms") {
            if (argc > 3) throw std::invalid_argument("usage: psklab_check --course-waveforms [four-digit id]");
            csvCourseWaveforms(argc == 3 ? argv[2] : "3199");
        } else if (command == "--sweep") {
            csvSweep();
        } else if (command == "--compare") {
            csvCompare();
        } else if (command == "--cuda-debug") {
            cudaDebug();
        } else if (command == "--benchmark") {
            csvBenchmark({Backend::cpu, Backend::cuda});
        } else if (command == "--benchmark-cpu") {
            csvBenchmark({Backend::cpu});
        } else if (command == "--benchmark-cuda") {
            csvBenchmark({Backend::cuda});
        } else if (command == "--filters") {
            csvFilters();
        } else if (command == "--sync") {
            csvSync();
        } else if (command == "--nyquist") {
            csvNyquist();
        } else {
            filters();
            baseLink();
            courseWaveforms();
            spectrumModels();
            mobileChannel();
            packetLink();
            packetTimingAndSymbols();
            carrierTests();
            linkObservations();
            eyeTests();
            cudaParity();
            std::cout << "All checks passed.\n";
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
