#pragma once

#include "psklab/dsp.hpp"

#include <algorithm>
#include <cmath>
#include <random>

namespace psk {

// Frequencies are physical Hz. The loop step and gains operate once per
// decision (one PSK symbol or one FFT block), not once per RF sample.
enum class SyncMode { ideal, open, closed };
enum class LockState { acquiring, tracking, lost, relocked, ideal, open };

struct CarrierSettings {
    SyncMode mode = SyncMode::ideal;
    double hz = 0;
    double phaseDeg = 0;
    double clockPpm = 0;
    double noiseDeg = 0;    // Wiener phase increment RMS in one millisecond
    double driftHzPerS = 0;
    double jumpDeg = 0;     // persistent phase step within each burst
    double kp = .18;
    double ki = .014;

    bool valid() const {
        const auto in=[](double x,double l,double h){return std::isfinite(x) && x>=l && x<=h;};
        return int(mode)>=0 && int(mode)<=2 && in(hz,-1e6,1e6) && in(phaseDeg,-360,360)
            && in(clockPpm,-1000,1000) && in(noiseDeg,0,180) && in(driftHzPerS,-1e6,1e6)
            && in(jumpDeg,-180,180) && in(kp,0,1) && in(ki,0,.25);
    }
    bool operator==(const CarrierSettings& b) const {
        return mode==b.mode && hz==b.hz && phaseDeg==b.phaseDeg && clockPpm==b.clockPpm
            && noiseDeg==b.noiseDeg && driftHzPerS==b.driftHzPerS && jumpDeg==b.jumpDeg
            && kp==b.kp && ki==b.ki;
    }
};

struct CarrierPoint {
    std::size_t symbol;
    LockState state;
    double errorDeg, estimateHz, ncoDeg, quality, timingSamples;
    double amplitude = 1;
};

// Transmitter/channel side only. Rate error stretches the sampling grid.
// Samples in a feedback gap advance both the oscillator and its random walk.
class BurstOscillator {
public:
    BurstOscillator(const CarrierSettings& c, double fs, std::uint64_t seed, double start = 0)
        : c_(c), random_(static_cast<std::minstd_rand::result_type>(seed ^ (seed>>32) ^ 0x84c91e21ULL)),
          phase_(c.phaseDeg*pi/180 + 2*pi*start*(c.hz + .5*c.driftHzPerS*start)),
          step_(2*pi*(c.hz+c.driftHzPerS*start)/fs), acceleration_(2*pi*c.driftHzPerS/(fs*fs)),
          sigma_(c.noiseDeg*pi/180*std::sqrt(1000/fs)) {}
    void apply(Signal& signal, std::size_t offset, std::size_t jump) {
        if(c_.mode==SyncMode::ideal) return;
        while(index_<offset) advance();
        if(c_.clockPpm!=0) {
            const auto original=signal;
            for(std::size_t i=0;i<signal.size();++i)
                signal[i]=interpolate(original,(i+offset)/(1+c_.clockPpm*1e-6)-offset);
        }
        for(auto& z:signal) {
            if(index_==jump) phase_+=c_.jumpDeg*pi/180;
            z*=std::polar(1.,phase_);
            advance();
        }
    }
private:
    void advance() {
        phase_+=step_+.5*acceleration_;
        if(sigma_>0) phase_+=sigma_*normal_(random_);
        step_+=acceleration_;
        ++index_;
    }
    CarrierSettings c_;
    std::minstd_rand random_;
    std::normal_distribution<double> normal_;
    double phase_,step_,acceleration_,sigma_;
    std::size_t index_=0;
};

struct CarrierReport {
    CarrierSettings settings;
    LockState state = LockState::ideal;
    double correlation = 0, coarseHz = 0, lastHz = 0, peakErrorDeg = 0;
    unsigned losses = 0, relocks = 0;
    unsigned observations = 0, lowAmplitude = 0;
    bool tracked = false;
    bool acquisitionFailed = false;
    std::vector<CarrierPoint> points;
};

// State is inferred solely from receiver observations. A known training
// sequence admits a candidate. It takes consecutive good innovations to lock.
// No transmitted data, simulated oscillator setting or CRC enters this test.
class LockDetector {
public:
    LockDetector(CarrierReport& result, const CarrierSettings& settings, double quality,
                 double frequency, bool capture, double errorLimit = .24)
        : out_(result), capture_(capture), limit_(errorLimit) {
        out_.settings=settings;
        out_.correlation=quality;
        out_.coarseHz=frequency;
        out_.lastHz=frequency;
        out_.state=settings.mode==SyncMode::ideal ? LockState::ideal :
                   settings.mode==SyncMode::open ? LockState::open : LockState::acquiring;
        if(capture_ && settings.mode!=SyncMode::ideal) {
            out_.points.reserve(96);
            out_.points.push_back({0,out_.state,0,frequency,0,quality,0});
        }
    }

    // PSK is constant modulus. A radial excursion alone cannot be a
    // phase slip. A vanishing phasor supplies no phase observation.
    void updatePsk(std::size_t k,double error,double frequency,double phase,double amplitude,
                   double timing, unsigned stride=1) {
        const double alignment=amplitude>1.e-6 ? std::max(0.,std::cos(error)) : 0.;
        update(k,error,frequency,phase,alignment,amplitude,timing,stride);
    }

    void update(std::size_t k,double error,double frequency,double phase,double quality,
                double amplitude,double timing, unsigned stride=1) {
        const auto before=out_.state;
        const double magnitude=std::abs(error);
        ++out_.observations;
        if (amplitude<.5) ++out_.lowAmplitude;
        out_.lastHz=frequency;
        out_.peakErrorDeg=std::max(out_.peakErrorDeg,magnitude*180/pi);
        if(out_.settings.mode==SyncMode::closed) {
            const bool good=out_.correlation>=.68 && quality>=.70 && magnitude<=limit_;
            consecutive_=good ? consecutive_+1 : 0;
            poor_=good ? 0 : poor_+1;
            if(poor_>=3 || magnitude>.78 || quality<.30) {
                if(out_.tracked) {
                    if(before!=LockState::lost) ++out_.losses;
                    out_.state=LockState::lost;
                } else out_.acquisitionFailed=true;
            } else if(consecutive_>=4) {
                if(before==LockState::lost && out_.tracked) {
                    out_.state=LockState::relocked;
                    ++out_.relocks;
                } else out_.state=LockState::tracking;
                out_.tracked=true;
                out_.acquisitionFailed=false;
            }
        }
        if(capture_ && (k<=48 || k%stride==0 || before!=out_.state) && out_.points.size()<2048)
            out_.points.push_back({k,out_.state,error*180/pi,frequency,
                std::remainder(phase,2*pi)*180/pi,quality,timing,amplitude});
    }
private:
    CarrierReport& out_;
    bool capture_;
    double limit_;
    unsigned consecutive_=0, poor_=0;
};

struct CarrierEvent {
    std::uint64_t packet;
    std::size_t symbol;
    LockState state;
    double errorDeg, hz;
};

// Only feed this accumulator after in-order delivery. Decoding workers can
// complete out of order and the normal waveform sampler is limited to 4 Hz.
struct CarrierHistory {
    std::uint64_t packets=0, lockedPackets=0, losses=0, relocks=0, rejected=0;
    std::uint64_t observations=0, lowAmplitude=0;
    LockState last=LockState::ideal;
    bool wasLocked=false;
    std::vector<CarrierEvent> events;
    void append(std::uint64_t packet,const CarrierReport& result,bool valid) {
        if(!valid) ++rejected;
        ++packets;
        observations+=result.observations;
        lowAmplitude+=result.lowAmplitude;
        if(result.tracked) ++lockedPackets;
        const auto event=[&](LockState state,std::size_t symbol,double error,double hz){
            if(!events.empty() && last==state) return;
            if(state==LockState::lost && wasLocked) ++losses;
            if(state==LockState::relocked) ++relocks;
            if(state==LockState::tracking || state==LockState::relocked) wasLocked=true;
            if(state==LockState::open || state==LockState::ideal) wasLocked=false;
            if(events.size()>=96) events.erase(events.begin()+6,events.begin()+30);
            events.push_back({packet,symbol,state,error,hz});
            last=state;
        };
        if(result.settings.mode!=SyncMode::closed) {
            event(result.state,0,0,0);
            return;
        }
        if(events.empty() || last==LockState::open || last==LockState::ideal)
            event(LockState::acquiring,0,0,result.coarseHz);
        const auto sample=[&](LockState state,std::size_t k,double error,double hz){
            if(state==LockState::acquiring) return;
            if(state==LockState::tracking && last==LockState::lost && wasLocked)
                event(LockState::relocked,k,error,hz);
            event(state,k,error,hz);
        };
        for(const auto& p:result.points) sample(p.state,p.symbol,p.errorDeg,p.estimateHz);
        if(result.points.empty()) sample(result.state,0,result.peakErrorDeg,result.lastHz);
        // A fresh receiver that has never locked stays in acquisition. For
        // an established stream, a failed new burst breaks the prior lock.
        if(wasLocked && result.acquisitionFailed && !result.tracked)
            event(LockState::lost,result.points.empty()?0:result.points.back().symbol,result.peakErrorDeg,result.lastHz);
    }
};

} // namespace psk
