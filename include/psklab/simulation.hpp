#pragma once

#include "psklab/dsp.hpp"
#include "psklab/carrier.hpp"
#include "psklab/radio.hpp"

#include <array>
#include <functional>
#include <string_view>

namespace psk {

constexpr int baud = 200;
constexpr int carrierHz = 1000;
constexpr int maxFrameDelaySymbols = 12;
constexpr std::array<int, 4> sampleRates{8000, 6400, 4000, 2000};
constexpr std::array<int, 6> filterOrders{32, 33, 63, 64, 127, 128};

enum class Psk { bpsk = 2, qpsk = 4, psk8 = 8 };
enum class Node { baseband, txLowPass, modulated, channel, rxBandPass, mixed, rxLowPass };
inline constexpr std::string_view courseNodeCodes = "sbcdefgrw";

struct Channel {
    bool noise = true;
    double ebN0Db = 12;
    std::uint64_t seed = 3199;
    double phaseDegrees = 0;
    double frequencyHz = 0;
    double delaySymbols = 0;
    int frameDelaySymbols = 0;
    double clockPpm = 0;
    double echoGain = 0;
    int echoSamples = 3;
    double fadeDepth = 0;
    Radio radio;
};

struct Configuration {
    std::string studentId = "3199";
    int sampleRate = 8000;
    int filterOrder = 128;
    double bandwidth = 1;
    FilterMethod filterMethod = FilterMethod::frequencySampling;
    bool courseWindowTarget = true;
    Psk modulation = Psk::bpsk;
    Backend backend = Backend::cpu;
    bool recoverSync = false;
    Channel channel;
    CarrierSettings carrier;
};

struct SyncResult {
    bool locked = false;
    double pilotCorrelation = 0;
    double acquisitionMs = 0;
    double frequencyHz = 0;
    double initialPhaseDegrees = 0;
    double delaySymbols = 0;
    int frameStartSymbols = 0;
    std::vector<double> acquisitionCorrelation;
    std::vector<double> phaseErrorDegrees;
    std::vector<double> timingOffsetSymbols;
};

struct Run {
    Configuration config;
    std::array<Signal, 7> nodes;
    Filter lpfSpec;
    Filter bpfSpec;
    std::vector<double> lpf;
    std::vector<double> bpf;
    Bits sent;
    Bits received;
    Signal constellation;
    Complex decisionGain{};
    std::vector<double> decisionSample;
    Signal decisionRotation; // Receiver NCO phasor used before updating the loop.
    SyncResult sync;
    CarrierReport carrier;
    std::string recoveredId;
    std::size_t bitErrors = 0;
    int samplesPerSymbol = 0;
    int trainingSymbols = 0;
    double noiseDeviation = 0;
    double evmPercent = 0;
    double eyeOpening = 0;
    bool eyeAvailable = false;
    double milliseconds = 0;
    std::size_t gpuBytes = 0;
};

struct ErrorPoint {
    int sampleRate;
    double ebN0Db;
    std::size_t bits;
    std::size_t errors;
    double ber;
    double zeroErrorUpper95;
    double idealBpsk;
    double milliseconds;
};

struct FrequencySeries {
    std::vector<double> hz;
    std::vector<double> value;
};

struct PassbandSpectrumStudy {
    FrequencySeries finiteFrame;
    FrequencySeries periodicLines;
    FrequencySeries randomBpskPsd;
};

int bitsPerSymbol(Psk modulation);
Complex pskSymbol(unsigned word, Psk modulation);
unsigned pskDecision(Complex sample, Psk modulation);
Bits encodeBcd(std::string_view digits);
std::string decodeBcd(const Bits& bits);
Bits randomBits(std::size_t count, std::uint64_t seed);
Run simulate(const Configuration& config, const Bits& payload = {});
Signal channelNoise(const Run& run);
Signal reconstructedSymbols(const Run& run);
PassbandSpectrumStudy studyPassbandSpectra(const Run& run);
std::vector<ErrorPoint> sweep(Configuration config, const std::vector<int>& rates,
                              const std::vector<double>& levels, std::size_t bitCount,
                              const std::function<bool(const Run&)>& onPoint = {});

} // namespace psk
