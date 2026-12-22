#pragma once

#include "psklab/dsp.hpp"
#include "psklab/carrier.hpp"
#include "psklab/radio.hpp"

#include <array>
#include <functional>
#include <optional>
#include <limits>
#include <string_view>

namespace psk {

constexpr int baud = 200;
constexpr int carrierHz = 1000;
constexpr int maxFrameDelaySymbols = 12;
constexpr std::array<int, 4> sampleRates{8000, 6400, 4000, 2000};
constexpr std::array<int, 6> filterOrders{32, 33, 63, 64, 127, 128};

enum class Psk { bpsk = 2, qpsk = 4, psk8 = 8 };
enum class FirPath { aligned, causal, blocked };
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
    FirPath firPath = FirPath::aligned;
    std::size_t blockSize = 257;
    bool captureFir = false;
};

struct SyncResult {
    bool locked = false;
    double pilotCorrelation = 0;
    double pilotAmplitude = 0;
    double acquisitionMs = 0;
    double frequencyHz = 0;
    double initialPhaseDegrees = 0;
    double delaySymbols = 0;
    int frameStartSymbols = 0;
    std::vector<double> acquisitionCorrelation;
    std::vector<double> phaseErrorDegrees;
    std::vector<double> timingOffsetSymbols;
};

// A receiver preset deliberately has no payload, transmit length, impairment
// parameters, seed or oscillator truth. The training sequence is public.
struct PassbandReceiver {
    int sampleRate = 8000;
    int filterOrder = 128;
    double bandwidth = 1;
    FilterMethod method = FilterMethod::frequencySampling;
    bool courseWindowTarget = true;
    Psk modulation = Psk::bpsk;
    Backend backend = Backend::cpu;
    SyncMode mode = SyncMode::closed;
    double kp = .18, ki = .014;
    std::size_t blockSize = 0;
};

constexpr std::size_t maxTelegramBytes = 128;
constexpr std::size_t telegramHeaderBits = 9 * 14;
constexpr int passbandPreamble = 64;
enum class TelegramStatus { noPreamble, truncated, badHeader, badCrc, delivered };
struct Telegram {
    TelegramStatus status = TelegramStatus::noPreamble;
    std::size_t corrected = 0;
    std::size_t declaredBytes = 0;
    std::uint8_t sequence = 0;
    bool binary = false;
    std::vector<std::uint8_t> payload; // Populated only after both checks.
};

enum class Erasure { none, noEnergy, noLock };
// Unit-amplitude PSK. A numerical floor for a missing waveform, not an
// SNR threshold or permission to accept arbitrary noise as a valid frame.
constexpr double observationFloor = 1e-9;

struct Run {
    Erasure erasure = Erasure::none;
    bool bcd = false;
    double inputRms = 0;
    Configuration config;
    std::array<Signal, 7> nodes;
    // Only the equal-length teaching view needs a second copy. A causal
    // run already stores the full FIR output at b, e and g.
    std::array<Signal,3> firBeforeAlignment;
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
    std::optional<Telegram> telegram;
    std::size_t bitErrors = 0;
    int samplesPerSymbol = 0;
    int trainingSymbols = 0;
    double noiseDeviation = 0;
    std::optional<double> rawEvm, trainedEvm;
    double evmPercent = std::numeric_limits<double>::quiet_NaN(); // offline fitted residual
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
    std::size_t compared = 0;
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
PassbandReceiver receiverPreset(const Configuration& config);
Run simulateTelegram(const Configuration& config, const std::vector<std::uint8_t>& payload,
                     bool binary = false, std::uint8_t sequence = 0);
Run receiveTelegram(const PassbandReceiver& preset, Signal recording);
Signal channelNoise(const Run& run);
Signal reconstructedSymbols(const Run& run);
PassbandSpectrumStudy studyPassbandSpectra(const Run& run);
std::vector<ErrorPoint> sweep(Configuration config, const std::vector<int>& rates,
                              const std::vector<double>& levels, std::size_t bitCount,
                              const std::function<bool(const Run&)>& onPoint = {});

} // namespace psk
