#include "psklab/continuous.hpp"
#include "telegram.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <numeric>
#include <random>
#include <stdexcept>

namespace psk::continuous {
namespace {
void ensure(bool ok) { if (!ok) throw std::invalid_argument("invalid continuous BPSK setting"); }
void validate(const Format& a)
{
    ensure(std::find(sampleRates.begin(),sampleRates.end(),a.fs)!=sampleRates.end() &&
        std::find(filterOrders.begin(),filterOrders.end(),a.order)!=filterOrders.end() &&
        a.bandwidth>=.4 && a.bandwidth<=2 && int(a.method)>=0 && int(a.method)<=3);
}

struct Nco {
    std::minstd_rand rng;
    std::normal_distribution<double> normal;
    double phase,step,accel,sigma;
    Nco(Oscillator o,int fs):rng(unsigned(o.seed^(o.seed>>32))),phase(o.phaseDeg*pi/180),
        step(2*pi*(carrierHz+o.offsetHz)/fs),accel(2*pi*o.drift/(double(fs)*fs)),
        sigma(o.noiseDeg*pi/180*std::sqrt(1000./fs))
    {
        ensure(std::isfinite(phase) && std::abs(o.offsetHz)<1000 && std::abs(o.drift)<1000 &&
               o.noiseDeg>=0 && o.noiseDeg<=180);
    }
    double next()
    {
        const double v=phase;
        phase=std::remainder(phase+step+.5*accel+(sigma ? sigma*normal(rng) : 0),2*pi);
        step+=accel;
        return v;
    }
};

std::int64_t quantize(double x,int bits,double scale,std::uint64_t& clips)
{
    const int limit=1<<(bits-1);
    const double v=std::round(x*(limit/scale));
    const auto y=std::clamp(v,-double(limit),double(limit-1));
    clips+=y!=v;
    return std::int64_t(y);
}

struct Converter {
    Precision cfg;
    Meter meter;
    explicit Converter(Precision a):cfg(a)
    {
        const auto valid=[](int b){return !b || (b>=4 && b<=20);};
        ensure(valid(a.bits) && valid(a.firBits) && a.fullScale>=.01 && a.fullScale<=100);
    }
    double operator()(double x)
    {
        const int b=cfg.bits;
        const double y=b ? quantize(x,b,cfg.fullScale,meter.clipped)*cfg.fullScale/(1<<(b-1)) : x;
        ++meter.samples;
        meter.power+=x*x;
        meter.error+=(x-y)*(x-y);
        return y;
    }
};

// Direct-form delay line. The circular buffer survives every I/O boundary.
// Integer products are exact. 20+20+ceil(log2(129)) < 64, even at full scale.
class Fir {
    std::vector<double> taps,values;
    std::vector<std::int64_t> coeff,reg;
    Meter& meter;
    int bits;
    std::size_t head=0;
public:
    Fir(std::vector<double> h,int b,Meter& m):taps(std::move(h)),values(taps.size()),meter(m),bits(b)
    {
        if (bits) {
            reg.resize(taps.size());
            for (auto v:taps) coeff.push_back(quantize(v,bits,1,meter.saturated));
        }
    }
    double step(double x)
    {
        const auto n=taps.size();
        head=head ? head-1 : n-1;
        auto j=head;
        meter.mac+=n;
        if (!bits) {
            values[head]=x;
            double y=0;
            for (auto h:taps) {
                y+=values[j]*h;
                if (++j==n) j=0;
            }
            return y;
        }
        reg[head]=quantize(x,bits,8,meter.saturated);
        std::int64_t sum=0;
        for (auto h:coeff) {
            sum+=reg[j]*h;
            if (++j==n) j=0;
        }
        const std::int64_t q=1LL<<(bits-1);
        const auto rounded=(sum+(sum>=0?q/2:-q/2))/q;
        const auto y=std::clamp(rounded,-q,q-1);
        meter.saturated+=rounded!=y;
        return 8.*y/q;
    }
};

// A small absolute-index delay line, also used for the ADC resampler.
// No hidden read beyond the last input. Initial history is physical zero.
struct History {
    Signal data;
    Signal span=Signal(32);
    std::int64_t end=0;
    explicit History(std::size_t n):data(n){}
    void add(Complex v){data[end++%data.size()]=v;}
    Complex get(std::int64_t i) const {
        if (i<0) return {};
        if (i>=end || i<end-std::int64_t(data.size())) throw std::logic_error("stream history bounds");
        return data[i%data.size()];
    }
    Complex at(double index,bool sinc=true)
    {
        const auto i=std::int64_t(std::floor(index));
        const double f=index-i;
        if (!f) return get(i);
        if (!sinc) return (1-f)*get(i)+f*get(i+1);
        for (int k=0;k<32;++k) span[k]=get(i+k-15);
        return bandlimitedSample(span,15+f);
    }
};

double level(unsigned bit) {return bit ? 1. : -1.;}
} // namespace

std::vector<double> Format::taps(FilterKind kind) const {
    validate(*this);
    return designFir({kind,method,order,double(fs),carrierHz,bandwidth,courseWindow});
}
double Meter::snrDb() const {
    return power>0 ? 10*std::log10(power/error) : std::numeric_limits<double>::quiet_NaN();
}
double noiseSigma(const Format& f,double db) {
    validate(f);
    ensure(db>=-60 && db<=100);
    // Nominal unit BPSK, carrier mean-square 1/2, one bit per symbol.
    return std::sqrt(f.sps()/(4.*std::pow(10.,db/10)));
}
Bits pilot(){return randomBits(passbandPreamble,0x50973);}
Bits wireBcd(std::string_view text,std::uint8_t sequence)
{
    const auto bits=encodeBcd(text);
    framing::Bytes payload(2);
    for (unsigned i=0;i<16;++i) payload[i/8]|=std::uint8_t(bits[i]<<(7-i%8));
    return telegram::encode(payload,true,sequence);
}
std::string bcdText(const Telegram& msg)
{
    if (msg.status!=TelegramStatus::delivered || !msg.binary || msg.payload.size()!=2) return {};
    Bits bits;
    for (auto x:msg.payload) for (int i=7;i>=0;--i) bits.push_back((x>>i)&1);
    auto s=decodeBcd(bits);
    return s.find('?')==std::string::npos ? s : std::string{};
}

struct Transmitter::State {
    Converter dac;
    Nco clock;
    Fir filter;
    State(Format f,Oscillator o,Precision q):dac(q),clock(o,f.fs),
        filter(f.taps(FilterKind::lowPass),q.firBits,dac.meter){}
};
Transmitter::Transmitter(Format f,Oscillator o,Precision q):p(std::make_unique<State>(f,o,q)){}
Transmitter::~Transmitter()=default;
const Meter& Transmitter::meter() const {return p->dac.meter;}
TxSample Transmitter::step(double s)
{
    const auto b=p->filter.step(s);
    const double phi=p->clock.next();
    return {s,b,phi,{p->dac(b*std::cos(phi)),b*std::sin(phi)}};
}

struct Medium::State {
    Path path;
    double ratio,delay,extra,rate;
    std::uint64_t n=0;
    std::mt19937_64 rng;
    std::normal_distribution<double> normal;
    History history;
    State(Format f,Path h):path(h),ratio(1+h.clockPpm*1e-6),delay(h.delaySec*f.fs),
        extra(h.echoSec*f.fs),rate(f.fs*ratio),rng(h.seed),history(3*std::size_t(f.fs)+64){}
};
Medium::Medium(Format f,Path h)
{
    validate(f);
    ensure(std::abs(h.clockPpm)<=2000 && h.delaySec>=0 && h.delaySec<=2 &&
        h.echoSec>=0 && h.echoSec<=1 && std::abs(h.echoGain)<=1 && h.deviation>=0 &&
        std::isfinite(h.deviation) && h.radio.valid() && 2*h.radio.dopplerHz()<f.fs*(1+h.clockPpm*1e-6));
    p=std::make_unique<State>(f,h);
}
Medium::~Medium()=default;
void Medium::push(Complex voltage,std::vector<double>& out)
{
    auto& a=*p;
    a.history.add(voltage);
    const auto& c=a.path;
    // Delay the modulated voltage, not just its envelope. The phase
    // contribution of each tap is therefore -2*pi*fc*tau automatically.
    while (a.n/a.ratio+16 < a.history.end) {
        const auto t=a.n/a.ratio-a.delay;
        auto sample=a.history.at(t);
        if (c.echoGain) sample+=c.echoGain*a.history.at(t-a.extra);
        if (c.radio.model!=Fading::none) sample*=c.radio.gain(c.seed,a.n/a.rate);
        out.push_back(sample.real()+(c.deviation ? c.deviation*a.normal(a.rng) : 0));
        ++a.n;
    }
}

const char* name(Event e) {
    constexpr const char* names[]{"candidate","tracking","lost","reacquired","bad_header","bad_crc","truncated","delivered"};
    return names[int(e)];
}

struct Receiver::State {
    Settings cfg;
    int s,order;
    Converter adc;
    Nco lo;
    Fir bp,lpI,lpQ;
    History g,voltage;
    Bits training=pilot(),bits;
    Signal pulse;
    double pulsePower=0;
    std::uint64_t n=0;
    bool closed=false,active=false,failed=false;
    Report frame;
    std::size_t expected=0;
    unsigned weak=0,slips=0;
    double next=0,step=0,phase=0,velocity=0,amplitude=1,correlation=0,searchAt=0;
    struct Peak {
        double first=0,score=0,phase=0,speed=0,gain=0;
    };
    Peak best;
    double confirm=-1;

    explicit State(Settings a):cfg(a),s(a.format.sps()),order(a.format.order),adc(a.adc),lo(a.lo,a.format.fs),
        bp(a.format.taps(FilterKind::bandPass),a.adc.firBits,adc.meter),
        lpI(a.format.taps(FilterKind::lowPass),a.adc.firBits,adc.meter),
        lpQ(a.format.taps(FilterKind::lowPass),a.adc.firBits,adc.meter),
        g((passbandPreamble+10)*s+4*order+64),voltage(4*order+8*s+64)
    {
        ensure(a.kp>=0 && a.kp<=1 && a.ki>=0 && a.ki<=.25);
        pulse=convolve(Signal(s,1.),a.format.taps(FilterKind::lowPass),Backend::cpu);
        for (auto v:pulse) pulsePower+=std::norm(v);
        if (a.strategy==Strategy::matched) ensure(pulsePower>1.e-12);
        searchAt=(passbandPreamble-1)*s;
    }

    // Only evaluate past local windows. The known training signs remove
    // data transitions. No payload decision enters feed-forward acquisition.
    Peak correlate(double first)
    {
        constexpr int trim=4, count=passbandPreamble-2*trim;
        std::array<Complex,count> v;
        double energy=0;
        Complex lag{};
        for (int i=0;i<count;++i) {
            v[i]=g.at(first+(i+trim)*s,false)*level(training[i+trim]);
            energy+=std::norm(v[i]);
            if (i) lag+=v[i]*std::conj(v[i-1]);
        }
        if (energy<=count*observationFloor*observationFloor) return {};
        double w=std::arg(lag);
        Complex slow{};
        for (int i=8;i<count;++i) slow+=v[i]*std::conj(v[i-8]);
        w+=std::arg(slow*std::polar(1.,-8*w))/8;
        if (std::abs(w)>1.5) return {};
        Complex sum{};
        auto z=std::polar(1.,-trim*w);
        const auto advance=std::polar(1.,-w);
        for (auto x:v) {sum+=x*z;z*=advance;}
        return {first,std::abs(sum)/std::sqrt(energy*count),std::arg(sum),w,std::abs(sum)/count};
    }

    void complete(Event event,std::vector<Report>& out)
    {
        frame.when=closed && n ? n-1 : n;
        frame.event=event;
        if (event!=Event::delivered) {
            frame.message.payload.clear();
            failed=true;
        } else failed=false;
        out.push_back(std::move(frame));
        frame={};
        active=false;
        bits.clear();
    }

    void search(std::vector<Report>& out)
    {
        if (double(n)<searchAt) return;
        const auto z=correlate(searchAt-(passbandPreamble-1)*s);
        correlation=z.score;
        if (z.score>=.70 && confirm<0) {
            confirm=searchAt+1.25*s;
            Report candidate;
            candidate.when=n;
            candidate.first=z.first;
            candidate.score=z.score;
            candidate.hz=z.speed*baud/(2*pi);
            out.push_back(candidate);
        }
        if (confirm>=0 && z.score>best.score) best=z;
        if (confirm<0 || searchAt<confirm) {
            searchAt+=s*.25;
            return;
        }
        const auto around=best.first;
        for (int j=-s/2;j<=s/2;++j) {
            auto exact=correlate(around+.5*j);
            if (exact.score>best.score) best=exact;
        }
        const auto peak=best;
        best={};
        confirm=-1;
        searchAt+=.25*s;
        if (peak.score<.75 || peak.gain<=observationFloor) return;
        // A new valid preamble can interrupt an incomplete/corrupted frame.
        // Scanning continues while tracking, so no declared length blinds RX.
        if (active) complete(Event::truncated,out);
        active=true;
        frame={};
        frame.event=failed ? Event::reacquired : Event::tracking;
        frame.when=n;
        frame.score=peak.score;
        frame.first=peak.first;
        frame.hz=peak.speed*baud/(2*pi);
        frame.message.status=TelegramStatus::truncated;
        out.push_back(frame);
        searchAt+=s*8;
        next=peak.first+passbandPreamble*s;
        expected=telegramHeaderBits;
        bits.clear();
        weak=slips=0;
        velocity=0;
        const bool feedback=cfg.loop==SyncMode::closed;
        step=feedback?peak.speed:0;
        phase=feedback ? std::remainder(peak.phase+passbandPreamble*step,2*pi) : 0;
        amplitude=peak.gain;
    }

    Complex decisionSample(double t)
    {
        if (cfg.strategy==Strategy::center) return g.at(t,cfg.sinc);
        if (cfg.strategy==Strategy::average) {
            Complex x{};
            for (int i=0;i<s;++i) x+=g.at(t+i-.5*(s-1),cfg.sinc);
            return x/double(s);
        }
        // Matched branch works on the same ADC voltage BEFORE receive
        // filtering. Align the centre of the shaped TX pulse, not its head.
        Complex inner{};
        const double head=t-order-.5*(pulse.size()-1);
        for (std::size_t k=0;k<pulse.size();++k)
            inner+=pulse[k].real()*voltage.at(head+k,cfg.sinc);
        return inner/pulsePower;
    }

    void decide(std::vector<Report>& out)
    {
        const Complex rot=std::polar(1.,-phase);
        const Complex raw=decisionSample(next);
        const auto y=raw*rot/amplitude;
        const bool usable=std::abs(y)>.07 && std::abs(y.real())>1.e-8;
        const unsigned bit=y.real()>0;
        const double error=usable ? std::arg(y*level(bit)) : 0;
        weak=usable ? 0 : weak+1;
        slips=std::abs(error)>1.03 ? slips+1 : 0;
        if (weak>=4 || slips>=5) {complete(Event::lost,out);return;}
        // Do not silently slice an unobserved symbol. Fail this frame and
        // stay in preamble search even when its body length was already read.
        if (std::abs(raw)<=observationFloor || std::abs(y.real())<1.e-10) {
            complete(Event::lost,out);
            return;
        }
        const double offset=next-frame.first-(passbandPreamble+bits.size())*s;
        frame.symbols.push_back({next,phase,step*baud/(2*pi),offset,raw,y,bit});
        bits.push_back(std::uint8_t(bit));
        if (bits.size()==telegramHeaderBits) {
            expected=telegram::readHeader(bits,frame.message);
            if (!expected) {complete(Event::badHeader,out);return;}
        }
        if (bits.size()==expected) {
            telegram::readBody(bits,frame.message);
            complete(frame.message.status==TelegramStatus::delivered ? Event::delivered : Event::badCrc,out);
            return;
        }
        if (cfg.loop==SyncMode::closed && usable) {
            step=std::clamp(step+cfg.ki*error,-1.48,1.48);
            phase=std::remainder(phase+step+cfg.kp*error,2*pi);
            const Complex early=g.at(next-.18*s,cfg.sinc);
            const Complex late=g.at(next+.18*s,cfg.sinc);
            const auto e=std::clamp(((late-early)*rot).real()*level(bit)/amplitude,-1.,1.);
            velocity=std::clamp(velocity+.00075*s*e,-.003*s,.003*s);
            next+=.047*s*e;
        } else phase=std::remainder(phase+step,2*pi);
        next+=s+velocity;
    }

    void input(double x,std::vector<Report>& out,std::vector<RxSample>* trace)
    {
        ensure(std::isfinite(x));
        const auto v=adc(x);
        const auto e=bp.step(v);
        const auto angle=lo.next();
        const auto mixer=std::polar(2.,-angle);
        voltage.add(v*mixer);
        const auto f=e*mixer*std::polar(1.,pi*carrierHz*order/cfg.format.fs);
        const Complex base{lpI.step(f.real()),lpQ.step(f.imag())};
        g.add(base);
        search(out);
        // Wait for actual late/interpolation samples. Never extend EOF
        // by zeros just to complete a header, a CRC or an entire frame.
        while (active && next+16+.5*s<=double(n)) decide(out);
        if (trace) trace->push_back({n,x,v,e,angle,f,base,correlation,active});
        ++n;
    }
};
Receiver::Receiver(Settings a):p(std::make_unique<State>(a)){}
Receiver::~Receiver()=default;
void Receiver::push(const double* x,std::size_t k,std::vector<Report>& events,std::vector<RxSample>* trace)
{
    ensure(!p->closed && (x || !k));
    for (std::size_t i=0;i<k;++i) p->input(x[i],events,trace);
}
void Receiver::finish(std::vector<Report>& events)
{
    if (p->closed) return;
    p->closed=true;
    if (p->active) p->complete(Event::truncated,events);
}
const Meter& Receiver::meter() const {return p->adc.meter;}
std::uint64_t Receiver::samples() const {return p->n;}

Quality measure(const Report& r,const Bits& wire)
{
    Quality q;
    q.compared=std::min(wire.size(),r.symbols.size());
    if (!q.compared) return q;
    Complex fit{};
    for (std::size_t i=0;i<q.compared;++i) {
        const auto ref=level(wire[i]);
        auto& x=r.symbols[i];
        q.errors+=wire[i]!=x.bit;
        q.raw+=std::norm(x.raw-ref);
        q.trained+=std::norm(x.corrected-ref);
        fit+=x.corrected*ref;
    }
    fit/=double(q.compared);
    for (std::size_t i=0;i<q.compared;++i)
        q.fitted+=std::norm(r.symbols[i].corrected-fit*level(wire[i]));
    q.raw=100*std::sqrt(q.raw/q.compared);
    q.trained=100*std::sqrt(q.trained/q.compared);
    q.fitted=std::abs(fit)>observationFloor ? 100*std::sqrt(q.fitted/q.compared)/std::abs(fit)
                                          : std::numeric_limits<double>::quiet_NaN();
    return q;
}

} // namespace psk::continuous
