// Lecture data only. Compile with the project's CPU sources, using no device
// or network inputs. Never read a student's recording or camera frames.
#include "psklab/link.hpp"
#include <iostream>
#include <iomanip>
#include <stdexcept>
using namespace psk;
int main() {
    std::cout << std::setprecision(12);
    const auto payload = randomBits(2048, 311);
    for (Psk m : {Psk::qpsk, Psk::psk8}) {
        const int w = bitsPerSymbol(m);
        for (bool sync : {false, true}) {
            Configuration c;
            c.modulation = m;
            c.recoverSync = sync;
            c.channel = {false,60.,3199,55,7,.25,6,240,0,3,0};
            const auto run = simulate(c,payload);
            const auto key = std::to_string(int(m)) + (sync ? "on" : "off");
            std::cout << "summary," << key << ',' << run.bitErrors << ',' << run.sync.frequencyHz
                      << ',' << run.sync.delaySymbols << ',' << run.sync.pilotCorrelation << ',' << run.evmPercent << '\n';
            for(size_t j=0;j<run.constellation.size();j++){
                unsigned word=0;
                for(int b=0;b<w;b++) word=(word<<1)|(w*j+b<payload.size()?payload[w*j+b]:0);
                const auto point=run.constellation[j], ideal=pskSymbol(word,m);
                std::cout << "point," << key << ',' << j << ',' << word << ',' << ideal.real() << ',' << ideal.imag()
                          << ',' << point.real() << ',' << point.imag() << ',' << run.decisionSample[j] << ','
                          << (sync?run.sync.phaseErrorDegrees[j]:0.) << ',' << (sync?run.sync.timingOffsetSymbols[j]:0.) << '\n';
            }
        }
    }
    std::vector<std::uint8_t> bytes(434);
    for(size_t i=0;i<bytes.size();i++) bytes[i]=static_cast<std::uint8_t>(i);
    for (int k=0;k<5;k++){
        LinkConfig cfg;
        cfg.mode=static_cast<PhysicalLink>(std::min(2,k));
        cfg.sampleSnrDb=k==4?-8:37;
        cfg.echoGain=k==3?.45:0.;
        SignalSnapshot s;
        PacketObservation obs;
        obs.replay=&s;
        PacketIq iq;
        obs.iq=&iq;
        Signal noise;
        if (k==3) obs.additiveNoise=&noise;
        const auto r=transmit(cfg,bytes,29,true,obs);
        for (auto z : noise)
            std::cout<<"noise,"<<k<<','<<z.real()<<','<<z.imag()<<'\n';
        if(r.valid && r.payload!=bytes)throw std::runtime_error("payload mismatch");
        std::cout << "frame," << k << ',' << r.valid << ',' << r.samples << ',' << r.wireBits << ',' << r.bitErrors
                  << ',' << r.correctedWords << ',' << r.payload.size();
        for(auto n:r.tones)std::cout << ',' << n;
        std::cout << '\n';
        for(auto &t:s.tones)std::cout << "tone,"<<k<<','<<t.index<<','<<t.snrDb<<','<<t.modulationOrder<<'\n';
        for(auto &d:s.decisions)std::cout << "decision,"<<k<<','<<d.tone<<','<<d.sent.real()<<','<<d.sent.imag()<<','
            <<d.beforeEqualization.real()<<','<<d.beforeEqualization.imag()<<','<<d.received.real()<<','<<d.received.imag()<<'\n';
        for(int j=0;j<3;j++) {
            const auto &a=iq.nodes[j];
            std::cout<<"count,"<<k<<','<<j<<','<<a.size()/2<<'\n';
            for (int i=0;i<512 && 2*i+1<static_cast<int>(a.size());i++)
                std::cout<<"node"<<j<<','<<k<<','<<a[2*i]<<','<<a[2*i+1]<<'\n';
        }
    }
    Radio r; r.speedKmh=36;
    for(int i=0;i<=400;i++){
        r.model=Fading::rayleigh; auto a=r.gain(3199,i*.00025);
        r.model=Fading::rician; auto b=r.gain(3199,i*.00025);
        std::cout<<"mobile,0,"<<i*.25<<','<<a.real()<<','<<a.imag()<<','<<b.real()<<','<<b.imag()<<'\n';
    }
}
