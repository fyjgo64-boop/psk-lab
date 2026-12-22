#include "psklab/continuous_lab.hpp"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <stdexcept>
using namespace psk;
using namespace psk::continuous;
namespace {
void check(bool ok,const char* msg){if(!ok) throw std::runtime_error(msg);}
std::vector<double> samples(const Capture& a) {
    std::vector<double> v;
    for (const auto& x:a.rx) v.push_back(x.rf);
    return v;
}
std::vector<std::string> messages(const Capture& c) {
    std::vector<std::string> v;
    for (const auto& r:c.events) if (r.event==Event::delivered) v.push_back(bcdText(r.message));
    return v;
}
bool has(const Capture& c,Event e) {
    return std::any_of(c.events.begin(),c.events.end(),[&](const auto& r){return r.event==e;});
}
void show(const char* tag,const Capture& c) {
    std::cout<<tag;
    for (const auto& e:c.events) {
        std::cout<<" "<<name(e.event)<<"@"<<e.when;
        if (e.event==Event::delivered) std::cout<<"="<<bcdText(e.message);
    }
    std::cout<<'\n';
}
void refusal()
{
    Bench b;
    b.leading=20517;
    b.ids={"0039","3199"};
    const auto a=run(b);
    const int s=b.rx.format.sps(),frame=(passbandPreamble+telegramHeaderBits+84)*s;
    auto v=samples(a);
    check(messages(a)==b.ids,"unknown leading silence");
    for(int i=b.leading;i<b.leading+frame;++i) v[i]*=.08;
    const auto independent=listen(b.rx,v,1);
    show("weak_then_strong",independent);
    check(messages(independent)==b.ids,"weaker first frame skipped");
    // Submit a prefix ending before the second preamble can possibly be confirmed.
    const auto end=b.leading+frame+500;
    Receiver rx(b.rx);
    std::vector<Report> events;
    rx.push(v.data(),end,events);
    check(!events.empty() && bcdText(events.back().message)=="0039" && events.back().when<std::uint64_t(end),
          "first result requires future samples");
    rx.push(v.data()+end,v.size()-end,events);
    rx.finish(events);
    check(bcdText(events.back().message)=="3199","second frame missing");
    for (unsigned n:{1u,13u,257u,7919u}) {
        b.maxBlock=n;
        auto c=run(b);
        check(c.events.size()==a.events.size() && c.rx.size()==a.rx.size(),"chunk-dependent count");
        for (std::size_t i=0;i<c.events.size();++i)
            check(c.events[i].when==a.events[i].when && c.events[i].event==a.events[i].event &&
                  c.events[i].message.payload==a.events[i].message.payload,"chunk-dependent events");
        for (std::size_t i=0;i<c.rx.size();++i) check(c.rx[i].g==a.rx[i].g,"chunk-dependent signal");
    }
    auto bad=[&](int start,int length,double mult) {
        auto d=samples(a);
        for (int i=0;i<length*s;++i) d[b.leading+64+start*s+i]*=mult;
        return listen(b.rx,d,193);
    };
    const auto header=bad(78,57,-1),body=bad(204,32,-1),lost=bad(90,30,0);
    for (auto pair:{std::make_pair(&header,Event::badHeader),std::make_pair(&body,Event::badCrc),std::make_pair(&lost,Event::lost)}) {
        show(name(pair.second),*pair.first);
        check(has(*pair.first,pair.second) && has(*pair.first,Event::reacquired) &&
              messages(*pair.first)==std::vector<std::string>{"3199"},"rejection or recovery failed");
    }
    // Remove a tail with no idle gap. Search must continue even during the body.
    auto cut=samples(a);
    cut.erase(cut.begin()+b.leading+205*s,cut.begin()+b.leading+frame);
    auto resumed=listen(b.rx,cut);
    show("cut_then_valid",resumed);
    check(messages(resumed)==std::vector<std::string>{"3199"},"short frame masked next frame");
    v.resize(b.leading+200*s);
    auto shortInput=listen(b.rx,v);
    show("truncated",shortInput);
    check(has(shortInput,Event::truncated) && messages(shortInput).empty(),"truncated body accepted");
    std::mt19937 rng(324);
    std::normal_distribution<double> noise;
    v.resize(40000);
    for(auto& t:v) t=noise(rng);
    auto random=listen(b.rx,v);
    check(!has(random,Event::tracking) && messages(random).empty(),"false capture on noise");
    for(auto& t:v) t=1e-14*noise(rng);
    check(listen(b.rx,v).events.empty(),"numerical residue admitted");
    std::fill(v.begin(),v.end(),0);
    check(listen(b.rx,v).events.empty(),"silence admitted");
    std::cout<<"Noise, residue and silence: no capture. Partition invariance and prefix delivery passed.\n";
}
void physical()
{
    for(auto rate:sampleRates) for(auto order:{127,128}) {
        Format f{rate,order};
        Path h;
        h.delaySec=.000125;
        h.echoSec=.000375;
        h.echoGain=.25;
        Medium m(f,h);
        std::vector<double> voltage;
        for(int i=0;i<1100;++i) m.push(std::cos(2*pi*carrierHz*i/rate),voltage);
        double err=0;
        for(int i=120;i<950;++i) {
            const auto t=i/double(rate)-h.delaySec;
            err=std::max(err,std::abs(voltage[i]-std::cos(2*pi*carrierHz*t)-.25*std::cos(2*pi*carrierHz*(t-h.echoSec))));
        }
        if(rate>2000) check(err<.001,"physical delay phase error");
        if(order==128) std::cout<<"Delay and echo "<<rate<<" Hz, max error "<<err<<'\n';
        for (auto strategy:{Strategy::center,Strategy::average,Strategy::matched}) {
            Bench b;
            b.rx.format=f;
            b.rx.strategy=strategy;
            b.tx={7.25,52,.1,.02,7123};
            b.rx.lo={-.23,-9,.05,0,38};
            b.path.clockPpm=240;
            b.path.delaySec=.03155;
            b.path.deviation=noiseSigma(f,12);
            auto a=run(b);
            Counts q;
            q.add(a);
            if (rate>2000) check(q.delivered==2 && !q.incorrect && !q.missing,"impaired dual-frame recovery");
            else check(!q.delivered,"Nyquist impaired experiment");
        }
        if(rate==2000) {
            Bench b;
            b.rx.format=f;
            b.tx.phaseDeg=90;
            const auto a=run(b);
            check(a.events.empty(),"Nyquist 90-degree carrier fabricated a frame");
        }
    }
    Bench b;
    b.path.echoGain=.2;
    b.path.delaySec=.002125;
    b.path.clockPpm=-670;
    b.tx={-9,72,.1,.01,77};
    b.rx.lo={1,15,.04,.02,877};
    b.path.deviation=noiseSigma(b.rx.format,13);
    const auto good=run(b);
    b.rx.loop=SyncMode::open;
    auto open=run(b);
    check(samples(open)==samples(good) && messages(good)==b.ids && messages(open).empty(),"loop changed physical channel");
    show("open",open);
    show("closed",good);
    b.rx.loop=SyncMode::closed;
    b.rx.adc=b.dac={12,4,16};
    auto fixed=run(b);
    check(messages(fixed)==b.ids && fixed.adc.error>0 && fixed.dac.error>0,"quantized round trip");
    b.rx.adc={6,.15,10};
    auto clipped=run(b);
    check(clipped.adc.clipped>0 && clipped.adc.mac==clipped.adc.samples*3*(b.rx.format.order+1),"ADC saturation accounting");
}

// Long run deliberately uses no Capture or unbounded sample history.
// A different consumer partition is used every time a block fills.
void endurance()
{
    Format f;
    Path path;
    path.clockPpm=670;
    path.delaySec=.002125;
    path.echoSec=.000375;
    path.echoGain=.12;
    path.deviation=noiseSigma(f,16);
    const Precision fixed{12,4,16};
    Transmitter tx(f,{5.5,31,.03,0,7},fixed);
    Medium channel(f,path);
    Settings settings;
    settings.adc=fixed;
    settings.lo={-.3,20,.02,0,9};
    Receiver rx(settings);
    std::minstd_rand rng(89127);
    std::vector<Report> out;
    std::vector<double> volts;
    unsigned limit=1,delivered=0;
    const auto drain=[&] {
        rx.push(volts.data(),volts.size(),out);
        for(const auto& r:out) {
            if(r.event==Event::delivered) {
                check(r.message.sequence==std::uint8_t(delivered) &&
                      bcdText(r.message)==std::to_string(1000+delivered),"stream order or wrong payload");
                ++delivered;
            } else check(r.event==Event::candidate || r.event==Event::tracking,"stream lock interruption");
        }
        out.clear();volts.clear();
        limit=1+rng()%501;
    };
    auto clock=[&](double level) {
        channel.push(tx.step(level).rf,volts);
        if (volts.size()>=limit) drain();
    };
    for (int i=0;i<3721;++i) clock(0);
    for(unsigned i=0;i<260;++i) {
        auto send=[&](const Bits& symbols){
            for(auto bit:symbols) for(int k=0;k<f.sps();++k) clock(bit?1:-1);
        };
        send(pilot());
        send(wireBcd(std::to_string(1000+i),std::uint8_t(i)));
    }
    for(int i=0;i<500;++i) clock(0);
    drain();
    rx.finish(out);
    check(delivered==260 && out.empty(),"long stream delivery");
    std::cout<<"Continuous fixed-point stream "<<delivered<<" BCD frames, "<<delivered*210
             <<" coded bits, "<<rx.samples()<<" ADC samples, 8-bit sequence wrap passed.\n";
}

namespace fs=std::filesystem;
std::ofstream file(const fs::path& dir,const char* leaf) {
    const auto path=dir/leaf;
    check(!fs::exists(path),"choose an empty output folder");
    std::ofstream out(path);
    out.exceptions(std::ios::failbit|std::ios::badbit);
    out<<std::setprecision(17);
    return out;
}

// Identical real noise samples, bits and FIRs feed all four branches.
// The matched reference is the modulated TX pulse, not a rectangle
// applied to the already coloured noise after the RX filters.
void courseGrid(const fs::path& dir)
{
    auto fir=file(dir,"coefficients.csv");
    auto grid=file(dir,"course.csv");
    fir<<"fs,order,method,width,kind,n,h,H_real,H_imag\n";
    grid<<"fs,order,method,width,eb_db,bits,linear_errors,sinc_errors,mean_errors,matched_errors,linear_rms_delta,signal_rms,linear_n,sinc_n,mean_n,matched_n\n";
    for(int rate:sampleRates) for(int order:filterOrders) for(int method=0;method<7;++method)
    for (double width:{.5,1.,1.5}) {
        Configuration c;
        c.sampleRate=rate;
        c.filterOrder=order;
        c.firPath=FirPath::causal;
        c.bandwidth=width;
        c.filterMethod=FilterMethod(method>3 ? method-3 : method);
        c.courseWindowTarget=method<=3;
        Format f{rate,order,c.filterMethod,width,c.courseWindowTarget};
        const int s=f.sps();
        auto pulse=convolve(Signal(s,1.),f.taps(FilterKind::lowPass),Backend::cpu);
        mix(pulse,double(carrierHz)/rate,0,false,Backend::cpu);
        for(auto kind:{FilterKind::lowPass,FilterKind::bandPass}) {
            const auto h=f.taps(kind);
            Signal H;
            if(!method) H=frequencySamples({kind,c.filterMethod,order,double(rate),carrierHz,width,true});
            for (int i=0;i<=order;++i) {
                fir<<rate<<','<<order<<','<<method<<','<<width<<','<<int(kind)<<','<<i<<','<<h[i]<<',';
                if(!method) fir<<H[i].real()<<','<<H[i].imag();
                else fir<<',';
                fir<<'\n';
            }
        }
        const bool reference=order==128 && method==0 && width==1;
        for(double db:{-4.,0.,3.,6.,9.,12.,16.}) {
            if (!reference && db!=6) continue;
            std::size_t errors[4]{},compared[4]{},n=0;
            double delta=0,energy=0;
            const int draws=reference?8:2;
            for (int seed=0;seed<draws;++seed) {
                c.channel.seed=931+seed*139;
                c.channel.ebN0Db=db;
                const auto tx=randomBits(1024,1613+seed*349);
                const auto r=simulate(c,tx);
                std::size_t mistakes[4]{};
                double power[4]{};
                const auto& g=r.nodes[6];
                const auto& d=r.nodes[3];
                for (std::size_t i=0;i<tx.size();++i) {
                    const double t=i*s+.5*(s-1)+1.5*order;
                    const double linear=interpolate(g,t).real();
                    const double sinc=bandlimitedSample(g,t).real();
                    double mean=0,matched=0;
                    for(int j=0;j<s;++j) mean+=bandlimitedSample(g,t+j-.5*(s-1)).real();
                    for(std::size_t j=0;j<pulse.size();++j) matched+=d[i*s+j].real()*pulse[j].real();
                    int k=0;
                    for(double v:{linear,sinc,mean/s,matched}) {
                        power[k]+=v*v;
                        mistakes[k++]+=(v>=0)!=bool(tx[i]);
                    }
                    delta+=(linear-sinc)*(linear-sinc);
                    energy+=sinc*sinc;
                    ++n;
                }
                for (int branch=0;branch<4;++branch) {
                    const bool valid=power[branch]>tx.size()*observationFloor*observationFloor;
                    if (!branch) check(valid==!r.received.empty() && (!valid || mistakes[0]==r.bitErrors),
                                       "course decision availability mismatch");
                    if (!valid) continue;
                    errors[branch]+=mistakes[branch];
                    compared[branch]+=tx.size();
                }
            }
            grid<<rate<<','<<order<<','<<method<<','<<width<<','<<db<<','<<n;
            for(int k=0;k<4;++k) {
                grid<<',';
                if (compared[k]) grid<<errors[k];
            }
            grid<<','<<std::sqrt(delta/n)<<','<<std::sqrt(energy/n);
            for(auto v:compared) grid<<','<<v;
            grid<<'\n';
        }
    }
}

void evidence(const fs::path& dir)
{
    fs::create_directories(dir);
    Bench demo;
    demo.leading=117;
    demo.tx.phaseDeg=31;
    demo.tx.offsetHz=5;
    demo.rx.lo.phaseDeg=-7;
    demo.rx.lo.offsetHz=-1;
    demo.path.delaySec=.000125;
    demo.path.echoSec=.000375;
    demo.path.echoGain=.15;
    for (bool fixed:{false,true}) {
        demo.rx.adc=demo.dac=fixed ? Precision{12,4,16} : Precision{};
        auto trace=file(dir,fixed?"fixed.csv":"double.csv");
        auto a=run(demo);
        check(messages(a)==demo.ids,"trace reference delivery");
        writeTrace(a,trace);
    }
    auto results=file(dir,"trials.csv");
    results<<"fs,method,eb_db,adc_bits,fir_bits,full_scale,frames,uncaptured,frame_errors,false_accept,spurious,decided,missing,bit_errors,ber,zero_upper95,fer,miss_rate,raw_evm,rx_evm,fit_evm,mapped_eb,info_eb,adc_clip,dac_clip,adc_snr,dac_snr,mac_per_rx,fir_saturations,stop\n";
    auto field=[&](double x){ if (std::isfinite(x)) results<<x; results<<','; };
    for (int rate:sampleRates) for(int method=0;method<3;++method)
    for(double db:{-6.,0.,4.,8.,12.,18.}) for(int profile=0;profile<4;++profile) {
        if(profile && (db!=12 || rate!=8000)) continue;
        Bench b;
        b.rx.format.fs=rate;
        b.rx.strategy=Strategy(method);
        b.tx={7.25,52,.1,.02,482};
        b.rx.lo={-.23,-9,.05,0,38};
        b.path.clockPpm=240;
        b.path.delaySec=.001125;
        b.path.echoGain=.12;
        b.path.deviation=noiseSigma(b.rx.format,db);
        const Precision q=profile==1 ? Precision{12,4,16} : profile==2 ? Precision{8,2,12} :
                           profile==3 ? Precision{5,.45,8} : Precision{};
        b.rx.adc=b.dac=q;
        Counts counts;
        double eb=0,info=0;
        Meter adc,dac;
        std::string stop="cap";
        const auto accum=[](Meter& total,const Meter& x){
            total.samples+=x.samples;
            total.clipped+=x.clipped;
            total.saturated+=x.saturated;
            total.power+=x.power;
            total.error+=x.error;
            total.mac+=x.mac;
        };
        for (unsigned i=0;i<32;++i) {
            b.path.seed=511+i*137;
            b.tx.seed=53+i*107;
            b.rx.lo.seed=31+i*109;
            b.ids={std::to_string(1000+((i*917+3347)%9000)),std::to_string(1000+((i*83+159)%9000))};
            b.leading=7+(i*221)%1200;
            b.blockSeed=i+71;
            const auto a=run(b);
            counts.add(a);
            eb+=a.mappedEb();
            info+=a.infoEb();
            accum(adc,a.adc);
            accum(dac,a.dac);
            if (i>=7 && counts.errors>=100) {stop="100_errors";break;}
            if (i>=7 && counts.upper95()<.001) {stop="zero_upper_0.001";break;}
        }
        const auto& z=counts;
        const auto n=z.sent;
        const double count=double(z.bits);
        results<<rate<<','<<method<<','<<db<<','<<q.bits<<','<<q.firBits<<','<<q.fullScale<<','
               <<n<<','<<n-z.captured<<','<<n-z.delivered<<','<<z.incorrect<<','<<z.spurious<<','
               <<z.bits<<','<<z.missing<<',';
        if (z.bits) results<<z.errors;
        results<<',';
        field(z.bits?z.errors/count:NAN);
        field(z.upper95());
        field(1.-double(z.delivered)/n);
        field(1.-double(z.captured)/n);
        for (double v:{z.raw2,z.trained2,z.fitted2}) field(z.bits?std::sqrt(v/count):NAN);
        field(eb*2/n);field(info*2/n);
        field(double(adc.clipped)/adc.samples);field(double(dac.clipped)/dac.samples);
        field(adc.snrDb());field(dac.snrDb());
        field(double(adc.mac+dac.mac)/adc.samples);
        results<<adc.saturated+dac.saturated<<','<<stop<<'\n';
        check(z.bits+z.missing==n*210 && !z.incorrect,"invalid accounting or wrong delivery");
    }
    std::cout<<"Monte Carlo completed\n"<<std::flush;
    courseGrid(dir);
}

} // namespace
int main(int argc,char** argv)
{
    try {
        refusal();
        physical();
        endurance();
        if (argc==3 && std::string_view(argv[1])=="--evidence") evidence(std::filesystem::u8path(argv[2]));
        else check(argc==1,"usage: psklab_continuous [--evidence new-directory]");
        std::cout<<"Continuous BPSK checks passed.\n";
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
