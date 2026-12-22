#include "psklab/continuous_lab.hpp"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <random>
#include <stdexcept>

namespace psk::continuous {
namespace {
constexpr int bodyBits=(2+4)*14;
constexpr int wireLength=telegramHeaderBits+bodyBits;
constexpr int frameSymbols=passbandPreamble+wireLength;
constexpr double missing=std::numeric_limits<double>::quiet_NaN();
}

double Capture::mappedEb() const {
    return tx.empty()?missing:energy/(setup.ids.size()*frameSymbols);
}
double Capture::infoEb() const {
    return tx.empty()?missing:energy/(setup.ids.size()*16);
}

Capture run(const Bench& c)
{
    if (!c.maxBlock || c.maxBlock>65536 || c.ids.empty() || c.ids.size()>256 || c.leading<0 || c.leading>160000)
        throw std::invalid_argument("invalid stream fixture");
    Capture a;
    a.setup=c;
    const auto fmt=c.rx.format;
    const int s=fmt.sps();
    Transmitter tx(fmt,c.tx,c.dac);
    Medium path(fmt,c.path);
    Receiver rx(c.rx);
    std::minstd_rand chunks(c.blockSeed);
    std::vector<double> buffer;
    unsigned size=1+chunks()%c.maxBlock;
    const auto flush=[&] {
        rx.push(buffer.data(),buffer.size(),a.events,&a.rx);
        buffer.clear();
        size=1+chunks()%c.maxBlock;
    };
    const auto clock=[&](double v) {
        const auto x=tx.step(v);
        a.tx.push_back(x);
        a.energy+=x.rf.real()*x.rf.real();
        path.push(x.rf,buffer);
        if (buffer.size()>=size) flush();
    };
    for (int i=0;i<c.leading;++i) clock(0);
    const auto send=[&](const Bits& bits) {
        for (auto bit:bits) for (int k=0;k<s;++k) clock(bit ? 1 : -1);
    };
    for (std::size_t i=0;i<c.ids.size();++i) {
        send(pilot());
        send(wireBcd(c.ids[i],std::uint8_t(i)));
    }
    // Explicit idle clocks at the end of the session only. No drain or
    // reset at internal frame boundaries. Receiver EOF supplies no bits.
    const int idle=int(std::ceil((c.path.delaySec+(c.path.echoGain?c.path.echoSec:0))*fmt.fs))+3*fmt.order+2*s+32;
    for (int i=0;i<idle;++i) clock(0);
    flush();
    rx.finish(a.events);
    a.adc=rx.meter();
    a.dac=tx.meter();
    return a;
}

Capture listen(const Settings& s,const std::vector<double>& v,unsigned block)
{
    if (!block) throw std::invalid_argument("zero input block");
    Capture c;
    c.setup.ids.clear();
    c.setup.rx=s;
    Receiver rx(s);
    for (std::size_t i=0;i<v.size();i+=block)
        rx.push(v.data()+i,std::min<std::size_t>(v.size()-i,block),c.events,&c.rx);
    rx.finish(c.events);
    c.adc=rx.meter();
    return c;
}

// Align references only in this scorer, after all decisions are final.
// A miss is charged to FER and unavailable bits, never to error-free bits.
void Counts::add(const Capture& a)
{
    const auto& c=a.setup;
    const double s=c.rx.format.sps(),ratio=1+c.path.clockPpm*1.e-6;
    const auto& ids=c.ids;
    std::vector<bool> seen(ids.size());
    sent+=ids.size();
    missing+=ids.size()*wireLength;
    const double first=(c.leading+c.path.delaySec*c.rx.format.fs+.5*c.rx.format.order+.5*(s-1))*ratio+c.rx.format.order;
    const double period=s*frameSymbols*ratio;
    for (const auto& r:a.events) {
        if (r.event==Event::candidate || r.event==Event::tracking || r.event==Event::reacquired) continue;
        const auto j=std::lround((r.first-first)/period);
        if (j<0 || std::size_t(j)>=ids.size() || std::abs(r.first-first-period*j)>.65*s || seen[j]) {
            ++spurious;
            continue;
        }
        seen[j]=true;
        ++captured;
        const auto q=measure(r,wireBcd(ids[j],std::uint8_t(j)));
        bits+=q.compared;
        errors+=q.errors;
        missing-=q.compared;
        raw2+=q.raw*q.raw*q.compared;
        trained2+=q.trained*q.trained*q.compared;
        fitted2+=q.fitted*q.fitted*q.compared;
        if (r.event!=Event::delivered) continue;
        if (bcdText(r.message)==ids[j] && r.message.sequence==j) ++delivered;
        else ++incorrect;
    }
}

double Counts::upper95() const {
    return bits && !errors ? -std::expm1(std::log(.05)/bits) : std::numeric_limits<double>::quiet_NaN();
}

// TX and ADC have separate clocks. The rows share an integer index,
// not a physical timestamp when ppm != 0. Decision rows include the
// fractional epoch and the ADC index when the result became available.
void writeTrace(const Capture& a,std::ostream& out)
{
    const auto& c=a.setup;
    out<<std::setprecision(17);
    out<<"domain,n,seconds,x_i,x_q,y_i,y_q,phase_rad,aux,state\n";
    for (std::size_t i=0;i<a.tx.size();++i) {
        const auto& t=a.tx[i];
        out<<"tx,"<<i<<','<<double(i)/c.rx.format.fs<<','<<t.s<<",0,"<<t.b<<",0,"<<t.phase<<','<<t.rf.real()<<",\n";
    }
    const double adcRate=c.rx.format.fs*(1+c.path.clockPpm*1.e-6);
    for (const auto& x:a.rx) {
        out<<"rf,"<<x.n<<','<<x.n/adcRate<<','<<x.rf<<",0,"<<x.adc<<",0,"<<x.lo<<','<<x.e<<",\n";
        out<<"bb,"<<x.n<<','<<x.n/adcRate<<','<<x.f.real()<<','<<x.f.imag()<<','<<x.g.real()<<','<<x.g.imag()
           <<",,"<<x.correlation<<','<<(x.tracking?"track":"search")<<'\n';
    }
    for (const auto& r:a.events) {
        out<<"event,"<<r.when<<','<<r.when/adcRate<<','<<r.first<<','<<r.hz<<','<<r.score<<','<<r.symbols.size()
           <<",,"<<int(r.message.sequence)<<','<<name(r.event)<<'\n';
        for (const auto& x:r.symbols)
            out<<"decision,"<<x.at<<','<<x.at/adcRate<<','<<x.raw.real()<<','<<x.raw.imag()<<','<<x.corrected.real()
               <<','<<x.corrected.imag()<<','<<x.phase<<','<<x.hz<<','<<x.bit<<'\n';
    }
}
} // namespace psk::continuous
