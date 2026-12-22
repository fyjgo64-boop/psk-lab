#pragma once

#include "psklab/simulation.hpp"
#include <memory>
#include <vector>

namespace psk::continuous {

// Public air format. No transmitter, path or reference data belongs to the RX.
struct Format {
    int fs=8000, order=128;
    FilterMethod method=FilterMethod::frequencySampling;
    double bandwidth=1;
    bool courseWindow=true;
    int sps() const { return fs/baud; }
    std::vector<double> taps(FilterKind kind) const;
};

struct Precision {
    int bits=0;                 // 0 = floating, else signed 4..20 bit
    double fullScale=4;         // converter range [-FS,FS)
    int firBits=0;              // 0 = floating, else Q1.(bits-1) taps, Q4.(bits-4) samples
};
struct Meter {
    std::uint64_t samples=0, clipped=0, mac=0, saturated=0;
    double power=0, error=0;
    double snrDb() const;
};
struct Oscillator {
    double offsetHz=0, phaseDeg=0, noiseDeg=0, drift=0;
    std::uint64_t seed=1;
};
struct Path {
    double clockPpm=0, delaySec=0, echoSec=.000375, echoGain=0;
    double deviation=0; // real AWGN standard deviation fixed before the first sample
    std::uint64_t seed=3199;
    Radio radio;
};
enum class Strategy { center, average, matched };
struct Settings {
    Format format;
    Oscillator lo;
    Precision adc;
    SyncMode loop=SyncMode::closed;
    Strategy strategy=Strategy::center;
    bool sinc=true;
    double kp=.18, ki=.014;
};

enum class Event { candidate, tracking, lost, reacquired, badHeader, badCrc, truncated, delivered };
const char* name(Event e);

struct TxSample {
    double s=0,b=0,phase=0;
    Complex rf{}; // real DAC voltage, plus analytic quadrature for complex fading only
};
struct RxSample {
    std::uint64_t n;
    double rf,adc,e,lo;
    Complex f,g;
    double correlation;
    bool tracking;
};
struct Decision {
    double at=0, phase=0, hz=0, timing=0;
    Complex raw{}, corrected{};
    unsigned bit=0;
};
struct Report {
    Event event=Event::candidate;
    std::uint64_t when=0;        // most recent input sample at the instant of the event
    double first=0, score=0, hz=0;
    Telegram message;
    std::vector<Decision> symbols;
};

std::string bcdText(const Telegram&);
Bits wireBcd(std::string_view digits, std::uint8_t sequence);
Bits pilot();
double noiseSigma(const Format&,double mappedDb);

class Transmitter {
public:
    Transmitter(Format,Oscillator={},Precision={});
    ~Transmitter();
    // Each call clocks the same hardware. Zero is an idle input, not a reset.
    TxSample step(double level);
    const Meter& meter() const;
private:
    struct State;
    std::unique_ptr<State> p;
};

class Medium {
public:
    Medium(Format,Path);
    ~Medium();
    // The fractional-delay kernel has a bounded 16-TX-sample lookahead.
    // Output timestamps belong to the independent ADC clock.
    void push(Complex voltage, std::vector<double>& output);
private:
    struct State;
    std::unique_ptr<State> p;
};

class Receiver {
public:
    explicit Receiver(Settings);
    ~Receiver();
    void push(const double* volts,std::size_t count,std::vector<Report>& events,
              std::vector<RxSample>* trace=nullptr);
    void finish(std::vector<Report>& events); // EOF refuses an incomplete frame, never synthesizes data
    const Meter& meter() const;
    std::uint64_t samples() const;
private:
    struct State;
    std::unique_ptr<State> p;
};

// The following diagnostics operate only after RX decisions, never in the loop.
struct Quality {
    std::size_t compared=0, errors=0;
    double raw=0, trained=0, fitted=0;
};
Quality measure(const Report&,const Bits& wire);

} // namespace psk::continuous
