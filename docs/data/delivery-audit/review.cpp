// Independent CPU sweep of the public simulation and packet functions.
// No real inputs, network or hardware. Run in an empty output directory.
#include "psklab/link.hpp"
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace psk;
using Bytes = std::vector<std::uint8_t>;
constexpr std::uint64_t seeds[]{3199, 41, 7517, 20261214};
std::ofstream csv(const std::string& name) {
    std::ofstream out(name);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out << std::setprecision(10);
    return out;
}
void basic() {
    auto out=csv("basic.csv");
    out<<"fs,noise,ebn0_db,seed,frames,frame_errors,bit_errors,first_bad_id\n";
    for(bool noise:{false,true}) {
        Configuration c;
        c.channel.noise=noise;
        int bad=0, bits=0, first=-1;
        for(int i=0;i<10000;++i){
            c.studentId=std::to_string(10000+i).substr(1);
            const auto r=simulate(c);
            if(r.recoveredId!=c.studentId){
                if(!bad)first=i;
                ++bad;
            }
            bits+=r.bitErrors;
        }
        out<<c.sampleRate<<','<<noise<<','<<c.channel.ebN0Db<<','<<c.channel.seed
           <<",10000,"<<bad<<','<<bits<<','<<first<<'\n';
    }
}
struct Impairment {double phase, hz, delay, ppm; int frameStart;};
void synchronization() {
    auto out=csv("sync.csv");
    out<<"order,fs,phase_deg,cfo_hz,delay_t,clock_ppm,frame_start,payload_seed,noise,locked,correlation,estimated_hz,errors,bits\n";
    const Impairment cases[]={{55,7,.25,240,6},{-32,-7,-.25,-240,4},{85,24,.4,750,8},
        {0,0,0,0,0},{-60,-35,.12,-900,3},{12,7,.25,240,0}};
    for(auto m:{Psk::qpsk,Psk::psk8}) for(int rate:{8000,6400,4000,2000})
    for(auto a:cases) for(auto seed:seeds){
        Configuration c;
        c.sampleRate=rate;
        c.modulation=m;
        c.recoverSync=true;
        c.channel={false,60.,seed,a.phase,a.hz,a.delay,a.frameStart,a.ppm,0,3,0};
        const auto r=simulate(c, randomBits(2048,seed));
        out<<int(m)<<','<<rate<<','<<a.phase<<','<<a.hz<<','<<a.delay<<','<<a.ppm
           <<','<<a.frameStart<<','<<seed<<",0,"<<r.sync.locked<<','<<r.sync.pilotCorrelation
           <<','<<r.sync.frequencyHz<<','<<r.bitErrors<<','<<r.sent.size()<<'\n';
    }
}
Bytes data(int pattern, std::uint32_t index){
    const int lengths[]={16,434,1024,1024,1024};
    Bytes b(lengths[pattern]);
    std::uint32_t x=0x12acf351u+index;
    for(std::size_t i=0;i<b.size();++i){
        x^=x<<13; x^=x>>17; x^=x<<5;
        b[i]=pattern==0?std::uint8_t(i*73+19):pattern==1?std::uint8_t(i):
             pattern==2?0:pattern==3?255:std::uint8_t(x>>24);
    }
    return b;
}
void sweep(std::ostream& out,const char* test,int msps,int delay,double echo,double snr,int per,
           PhysicalLink mode=PhysicalLink::adaptiveOfdm){
    for(auto seed:seeds) for(int pattern=0;pattern<5;++pattern) {
        LinkConfig c;
        c.mode=mode;
        c.seed=seed;
        c.sampleRate=msps*1e6;
        c.sampleSnrDb=snr;
        c.echoSamples=delay;
        c.echoGain=echo;
        std::array<int,5> results{};
        std::uint64_t errors=0,wire=0,words=0,samples=0,high=0;
        for(int n=0;n<per;++n){
            const std::uint32_t seq=17000+n;
            const auto payload=data(pattern,seq);
            const auto r=transmit(c,payload,seq,false);
            if(r.valid && (r.payload!=payload || r.finalFrame)) throw std::runtime_error("silent data mismatch");
            if(!r.valid && !r.payload.empty()) throw std::runtime_error("rejected bytes exposed");
            if(r.valid!=(r.failure==FrameFailure::none)) throw std::runtime_error("invalid result class");
            ++results.at(std::size_t(r.failure));
            errors+=r.bitErrors;
            wire+=r.wireBits;
            words+=r.correctedWords;
            samples+=r.samples;
            high+=r.tones[5];
        }
        out<<test<<','<<int(mode)<<','<<msps<<','<<delay<<','<<echo<<','<<snr<<','<<seed<<','
           <<pattern<<','<<per;
        for(auto value:results)out<<','<<value;
        out<<','<<errors<<','<<wire<<','<<words<<','<<samples<<','<<high<<'\n';
    }
}
std::ofstream packets(const char* name){
    auto out=csv(name);
    out<<"test,mode,msps,echo_samples,echo_gain,snr_db,seed,pattern,frames,ok,header_fail,seq_fail,crc_fail,len_fail,wire_errors,bits,syndromes,samples,qam256_tones\n";
    return out;
}
void delaySweep(){
    auto out=packets("delay.csv");
    sweep(out,"flat",16,3,0,37,128);
    for(int msps:{2,4,8,16,24,32}){
        sweep(out,"three_samples",msps,3,.6,37,64);
        sweep(out,"one_us",msps,msps,.6,37,64);
    }
    for(int delay:{17,18,20,24})sweep(out,"cp",16,delay,.6,37,64);
}
void thresholdSweep(){
    auto out=packets("snr.csv");
    for(int snr:{11,12,13,16,17,18,21,22,23,28,29,30,31,34,35,36,37,38,40}){
        sweep(out,"flat_snr",16,3,0,snr,48);
    }
    for(int snr:{12,22,30,36,37}){
        sweep(out,"echo_snr",16,3,.6,snr,48);
        sweep(out,"compare",16,3,.6,snr,48,PhysicalLink::fixedOfdm);
    }
}
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--prefix-control") {
        auto out = packets("prefix-control.csv");
        for (int msps : {16,24,32}) sweep(out, "one_us", msps, msps, .6, 37, 64);
        return 0;
    }
    if (argc != 1) return 2;
    auto a=std::async(std::launch::async,basic);
    auto b=std::async(std::launch::async,synchronization);
    auto c=std::async(std::launch::async,delaySweep);
    thresholdSweep();
    a.get();b.get();c.get();
    std::cout<<"Finished deterministic, CPU-only simulation checks.\n";
}
