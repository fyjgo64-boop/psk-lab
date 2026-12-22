#include "psklab/link.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <stdexcept>

namespace {
using namespace psk;
using Bytes = std::vector<std::uint8_t>;

void check(bool ok, const char* reason)
{
    if (!ok) throw std::runtime_error(reason);
}

Bytes testData(std::size_t size, std::uint64_t seed=0x892df)
{
    const auto bits=randomBits(size*8,seed);
    Bytes bytes(size);
    for (std::size_t i=0;i<bits.size();++i) bytes[i/8]|=std::uint8_t(bits[i]<<(i%8));
    return bytes;
}

void matrix(bool enforce)
{
    std::cout << "link,frame_offset_T,fraction_T,clock_ppm,valid,bit_errors,wire_bits,evm_percent,cfo_est_hz,losses,corrected,tones_64qam,tones_256qam\n";
    const auto bytes=testData(payloadBytes);
    int failed=0;
    for (auto mode:{PhysicalLink::singleCarrier,PhysicalLink::fixedOfdm,PhysicalLink::adaptiveOfdm}) {
        for (double fraction:{0.,.25625,-.31875}) {
            for (double ppm:{0.,250.,-250.,1000.,-1000.}) {
                LinkConfig c;
                c.mode=mode;
                c.sampleRate=8e6;
                c.sampleSnrDb=37;
                c.carrier.mode=SyncMode::closed;
                c.carrier.phaseDeg=43;
                c.carrier.hz=4500;
                c.carrier.clockPpm=ppm;
                c.frameDelaySymbols=fraction==0 ? 0 : 5;
                c.delaySymbols=fraction;
                PacketIq iq;
                iq.mask=0;
                iq.meter.emplace();
                PacketObservation obs;
                obs.iq=&iq;
                const auto result=transmit(c,bytes,17,true,obs);
                const auto& m=*iq.meter;
                const double evm=100*std::sqrt(m.error/m.energy);
                std::cout << int(mode)<<','<<c.frameDelaySymbols<<','<<fraction<<','<<ppm<<','
                          <<result.valid<<','<<result.bitErrors<<','<<result.wireBits<<','<<evm<<','
                          <<result.carrier.coarseHz<<','<<result.carrier.losses<<','<<result.correctedWords
                          <<','<<result.tones[4]<<','<<result.tones[5]<<'\n';
                if (!result.valid || result.payload!=bytes || !m.count || !(evm<4) ||
                    !result.carrier.tracked || result.carrier.losses ||
                    (mode==PhysicalLink::adaptiveOfdm && result.tones[4]+result.tones[5]==0)) ++failed;
            }
        }
    }
    std::cerr << "Packet failures: " << failed << "/45\n";
    if (enforce) check(!failed,"packet timing matrix");
}

void telegrams()
{
    const auto bytes=testData(32);
    for (auto mode:{Psk::bpsk,Psk::qpsk,Psk::psk8}) {
        for (int rate:sampleRates) {
            Configuration c;
            c.sampleRate=rate;
            c.modulation=mode;
            c.carrier.mode=SyncMode::closed;
            c.channel.phaseDegrees=52;
            c.channel.frequencyHz=7;
            c.channel.clockPpm=240;
            c.channel.frameDelaySymbols=6;
            c.channel.delaySymbols=.31;
            const auto sent=simulateTelegram(c,bytes,true,249);
            Signal samples(23*rate/baud+7);
            const auto& channel=sent.nodes[std::size_t(Node::channel)];
            samples.insert(samples.end(),channel.begin(),channel.end());
            samples.resize(samples.size()+3*rate/baud);
            const auto rx=receiveTelegram(receiverPreset(c),std::move(samples));
            const auto& msg=*rx.telegram;
            std::cerr<<"PB "<<int(mode)<<","<<rate<<"Hz status "<<int(msg.status)<<" errors "<<sent.bitErrors
                     <<" corrected "<<msg.corrected<<" corr "<<rx.sync.pilotCorrelation
                     <<" delay "<<rx.sync.frameStartSymbols+rx.sync.delaySymbols<<" CFO "<<rx.sync.frequencyHz<<'\n';
            check(rx.sent.empty() && rx.nodes[0].empty() && rx.config.studentId.empty(),"receiver leaked reference");
            if (rate>2*carrierHz) {
                check(msg.status==TelegramStatus::delivered && sent.telegram->payload==bytes,"missed passband telegram");
                const double expected=(carrierHz+c.channel.frequencyHz)/(1+c.channel.clockPpm*1.e-6)-carrierHz;
                check(std::abs(rx.sync.frequencyHz-expected)<.5,"passband frequency on RX clock");
                check(std::abs(rx.sync.frameStartSymbols+rx.sync.delaySymbols-29.31-7.*baud/rate)<.14,
                    "passband recovered origin");
                check(msg.payload==bytes && msg.binary && msg.sequence==249,"wrong independent delivery");
            } else check(msg.payload.empty(),"Nyquist stress case reported a valid frame");
        }
    }
}

void firTests(Backend backend)
{
    double worst=0, worstGain=0;
    int filters=0;
    const auto compare=[&](const Signal& a,const Signal& b){
        check(a.size()==b.size(),"wrong FIR output length");
        for (std::size_t i=0;i<a.size();++i) {
            const auto e=std::abs(a[i]-b[i]);
            check(std::isfinite(e) && e<1.e-10,"FIR reference mismatch");
            worst=std::max(worst,e);
        }
    };
    for (int fs:sampleRates) for (int order:filterOrders)
    for (auto method:{FilterMethod::frequencySampling,FilterMethod::hann,FilterMethod::hamming,FilterMethod::blackman})
    for (auto kind:{FilterKind::lowPass,FilterKind::bandPass}) {
        const auto h=designFir({kind,method,order,double(fs)});
        Signal x(311);
        for (std::size_t n=0;n<x.size();++n) x[n]={std::sin(.123*n),std::cos(.741*n+.2)};
        // Scatter each input into future outputs. Independent of the gather
        // loops, tile boundaries and summation order of the production code.
        Signal ref(x.size()+order);
        for (std::size_t n=0;n<x.size();++n)
            for (std::size_t k=0;k<h.size();++k) ref[n+k]+=x[n]*h[k];
        compare(convolve(x,h,backend),ref);
        compare(convolveBlocks(x,h,backend,63),ref);
        if (backend==Backend::cpu) {
            FirStream f(h,backend);
            Signal streamed;
            std::size_t i=0;
            for (auto count:{1,0,17,5,128,3,157}) {
                const auto part=f.push(Signal(x.begin()+i,x.begin()+i+count));
                check(part.size()==std::size_t(count),"FIR stream did not emit one sample per input");
                streamed.insert(streamed.end(),part.begin(),part.end());
                i+=count;
            }
            const auto tail=f.finish();
            check(tail.size()==std::size_t(order) && f.finish().empty(),"duplicate or missing FIR tail");
            streamed.insert(streamed.end(),tail.begin(),tail.end());
            compare(streamed,ref);
            const auto impulse=f.push({1.});
            check(impulse[0]==Complex(h[0],0),"FIR reset left history");
            compare(f.finish(),Signal(h.begin()+1,h.end()));
        }
        if (kind==FilterKind::bandPass && fs>2*carrierHz) {
            const auto omega=2*pi*carrierHz/fs;
            Signal tone(512);
            for (std::size_t n=0;n<tone.size();++n) tone[n]=std::polar(1.,omega*n);
            const auto y=alignedFir(tone,h,backend);
            const auto gain=response(h,omega)*std::polar(1.,omega*order*.5);
            for (std::size_t n=160;n<350;++n)
                worstGain=std::max(worstGain,std::abs(y[n]-tone[n]*gain));
        }
        ++filters;
    }
    check(worstGain<.001,"compensated FIR changed carrier gain");
    std::cerr<<"FIR "<<filters<<" combinations, peak absolute error "<<worst<<", aligned tone error "<<worstGain<<'\n';
    for (int order:filterOrders) {
        Configuration c;
        c.channel.noise=false;
        c.filterOrder=order;
        c.backend=backend;
        c.firPath=FirPath::causal;
        auto a=simulate(c);
        c.firPath=FirPath::blocked;
        c.blockSize=31;
        auto b=simulate(c);
        for (int i=0;i<7;++i) compare(a.nodes[i],b.nodes[i]);
        check(a.nodes[1].size()==640+order && a.nodes[4].size()==640+2*order && a.nodes[6].size()==640+3*order
              && a.decisionSample.front()==19.5+1.5*order && !b.bitErrors,"causal signal clock");
        c.carrier.mode=SyncMode::closed;
        c.channel.frameDelaySymbols=12;
        c.channel.delaySymbols=.32;
        auto d=simulate(c);
        check(d.sync.locked && d.sync.frameStartSymbols==12 && !d.bitErrors,"FIR delay leaked into propagation estimate");
    }
}

void holdout()
{
    int tried=0,failed=0;
    for (auto mode:{PhysicalLink::singleCarrier,PhysicalLink::fixedOfdm,PhysicalLink::adaptiveOfdm}) {
        for (int i=0;i<12;++i) {
            LinkConfig c;
            c.mode=mode;
            c.carrier.mode=SyncMode::closed;
            c.sampleRate=std::array<double,3>{4.e6,16.e6,24.e6}[i%3];
            c.seed=89823+i*107;
            c.modulation=i%2?Psk::bpsk:Psk::qpsk;
            c.sampleSnrDb=37;
            c.carrier.hz=-7300;
            c.carrier.phaseDeg=-63;
            c.frameDelaySymbols=i;
            c.delaySymbols=.47-i*.081;
            c.carrier.clockPpm=-820+i*149;
            const auto bytes=testData(689+i*13,3317+i*119);
            const auto got=transmit(c,bytes,34+i,false);
            ++tried;
            if (!got.valid || got.payload!=bytes) {
                std::cerr<<"holdout failed "<<int(mode)<<","<<i<<","<<got.bitErrors<<'\n';
                ++failed;
            }
            if (i==0) {
                c.sampleSnrDb=-15;
                const auto bad=transmit(c,bytes,34,false);
                check(!bad.valid && bad.payload.empty(),"reject under insufficient SNR");
            }
        }
    }
    std::cerr<<"Held out "<<tried-failed<<"/"<<tried<<" valid\n";
    check(!failed,"held-out seed/fraction/rate cases");
}

void negativeTests()
{
    Configuration c;
    c.channel.noise=false;
    c.carrier.mode=SyncMode::closed;
    auto tx=simulateTelegram(c,testData(53),true,8);
    auto preset=receiverPreset(c);
    const auto& d=tx.nodes[3];
    check(receiveTelegram(preset,Signal(8000)).telegram->status==TelegramStatus::noPreamble,"silence acquired");
    Signal shortFrame(d.begin(),d.end()-4800);
    auto result=receiveTelegram(preset,std::move(shortFrame));
    check(result.telegram->status==TelegramStatus::truncated && result.telegram->payload.empty(),"truncated frame accepted");
    for (const auto start:{80,265,270}) {
        auto damaged=d;
        const auto erased=start==270 ? 300 : 100;
        for (int i=start*40;i<(start+erased)*40;++i) damaged[i]=0.;
        const auto rejected=receiveTelegram(preset,std::move(damaged));
        std::cerr<<"Erasure start "<<start<<", length "<<erased<<", status "<<int(rejected.telegram->status)
                 <<", corrected "<<rejected.telegram->corrected<<", bytes "<<rejected.telegram->payload.size()<<'\n';
        if (start==265) {
            check(rejected.telegram->corrected>0 && rejected.telegram->payload==testData(53),
                  "interleaved single-bit corrections failed");
            continue;
        }
        check(rejected.telegram->payload.empty() && rejected.telegram->status==
            (start==80?TelegramStatus::badHeader:TelegramStatus::badCrc),"damaged header or body accepted");
    }
}
} // namespace

int main(int argc,char** argv)
{
    try {
        std::cout<<std::setprecision(9);
        const std::string_view arg=argc>1 ? argv[1] : "";
        if (arg=="--cuda") {firTests(Backend::cuda);return 0;}
        matrix(arg!="--matrix");
        telegrams();
        firTests(Backend::cpu);
        holdout();
        negativeTests();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what()<<'\n';
        return 1;
    }
}
