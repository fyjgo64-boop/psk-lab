// A separate, non-GUI testbench. The receiver never consumes a probe or a test limit.
#include "psklab/constellation.hpp"
#include "psklab/link.hpp"

#include <cmath>
#include <iostream>
#include <numeric>
#include <set>
#include <stdexcept>

namespace {
using namespace psk;

void require(bool test, const char* what)
{
    if (!test) throw std::runtime_error(what);
}

void referenceChecks()
{
    for (const int m : {2,4,8,16,64,256}) {
        const auto& alphabet = constellationAlphabet(m);
        std::set<std::pair<double,double>> unique;
        double energy = 0;
        for (auto z : alphabet) {
            unique.emplace(z.real(),z.imag());
            energy += std::norm(z);
            const double margin=m<=8?std::sin(std::acos(-1.)/m):1/std::sqrt(2.*(m-1)/3);
            require(std::abs(decisionMargin(z,z,m)-margin)<1e-12,"nominal decision margin");
            require(decisionMargin(-z,z,m)<0,"opposite decision margin");
            if (m <= 8) require(std::abs(std::abs(z)-1) < 1e-12,"PSK radius");
            else for (double axis : {z.real(),z.imag()}) {
                const double level = std::abs(axis)*std::sqrt(2.*(m-1)/3);
                require(std::abs(level-std::round(level)) < 1e-12 && std::lround(level)%2 == 1
                        && level < std::sqrt(m),"QAM level");
            }
        }
        require(unique.size() == std::size_t(m) && std::abs(energy/m-1) < 1e-12,"alphabet count or power");
    }
    SignalSnapshot s;
    s.modulationOrder = 4;
    s.evmReferenceGain = Complex{0,1};
    for (auto z : constellationAlphabet(4))
        s.decisions.push_back({s.decisions.size(),0,0,z,z*Complex{0,1},{},{}});
    const auto rotated = measureConstellation(s,SignalNode::decision);
    require(std::abs(rotated.nominalEvmPercent.value_or(-1)-100*std::sqrt(2.)) < 1e-10
            && s.evm().value_or(-1) == 0,"a common rotation must remain visible");
    require(!measureConstellation(s,SignalNode::timedBeforeCarrier).count,"missing tap fallback");
    require(!measureConstellation(s,SignalNode::fftBefore).count,"no FFT on single carrier");
    const auto test=vectorStats(s);
    require(test.wrong==4 && std::abs(test.phaseRms-90)<1.e-10 && test.magRms<1.e-10
        && std::abs(test.evm-100*std::sqrt(2.))<1.e-10,"phase and gain decomposition");
    s.decisions.front().received={};
    s.wireBits=7;
    const auto zero=vectorStats(s);
    require(!zero.points.front().phase && zero.phases==3 && zero.points.back().validBits==1,"zero phasor and padding");
    const auto corner=Complex(3,3)/std::sqrt(10.);
    require(decisionMargin(4.*corner,corner,16)>1,"outer QAM cell clipped");
}

void checkWindow(const SignalSnapshot& s, std::size_t index, bool cleanClock)
{
    const auto node=s.fftSize ? SignalNode::rxOfdmTime : SignalNode::rxMatched;
    const auto& p=s.decisions.at(index);
    const auto window=vectorWindow(s,index,node);
    const auto* tap=s.waveform(node);
    require(tap && !window.samples.empty() && window.first>=tap->firstSample && window.first<=p.sampleIndex
        && window.first+window.samples.size()<=tap->firstSample+tap->samples.size()
        && std::equal(window.samples.begin(),window.samples.end(),tap->samples.begin()+(window.first-tap->firstSample)),
        "IQ path is not a contiguous tap");
    if (!s.fftSize) return;
    require(window.samples.size()==64 && window.first==p.sampleIndex,"wrong OFDM symbol or CP");
    if (!cleanClock) return;
    Complex dft{};
    for (int n=0;n<64;++n) dft+=window.samples[n]*std::polar(1.,-2*std::acos(-1.)*p.tone*n/64);
    require(std::abs(dft*std::sqrt(40.)/64.-p.beforeEqualization)<1.e-10,"DFT does not reproduce FFT bin");
}

void phaseStep()
{
    Configuration config;
    config.channel.noise = false;
    config.channel.phaseDegrees = 90;
    config.recoverSync = true;
    SignalSnapshot data;
    observePassband(data,simulate(config));
    const auto before = measureConstellation(data,SignalNode::timedBeforeCarrier);
    const auto after = measureConstellation(data,SignalNode::decision);
    require(before.count == 16 && after.count == 16 && !before.nominalEvmPercent,"BPSK tap count");
    double raw = 0, decision = 0;
    for (auto sample : before.groups.at(2)) raw += std::abs(sample.value.real());
    for (auto sample : after.groups.at(2)) decision += std::abs(sample.value.real());
    std::cout << "90 deg BPSK mean |I| before=" << raw/16 << " after=" << decision/16 << '\n';
    require(raw/16 < .05 && decision/16 > .95 && !data.bitErrors,"90 degree correction");
    SignalSnapshot sweep;
    sweep.source=SignalSource::ber;
    observePassband(sweep,simulate(config,randomBits(4096,53)));
    for(auto tap:{SignalNode::rxLowPass,SignalNode::channel,SignalNode::txLowPass}) {
        const auto rawWindow=vectorWindow(sweep,sweep.decisions.size()-1,tap);
        require(!rawWindow.samples.empty() && rawWindow.first>2048,"late BER decision loses real time samples");
    }
}

void packets()
{
    std::set<int> covered;
    const std::vector<std::uint8_t> payload(480,0xa5);
    int cases = 0;
    const auto test = [&](const LinkConfig& config) {
        SignalSnapshot s;
        PacketObservation tap;
        tap.replay = &s;
        PacketIq iq;
        iq.mask=0;
        iq.meter.emplace();
        tap.iq=&iq;
        const auto delivery = transmit(config,payload,0,true,tap);
        const auto reference = transmit(config,payload,0,true);
        require(delivery.bitErrors == reference.bitErrors && delivery.valid == reference.valid
                && delivery.payload == reference.payload && delivery.samples == reference.samples,"probe changed link");
        const auto stage = s.fftSize ? SignalNode::fftBefore : SignalNode::timedBeforeCarrier;
        const auto before = measureConstellation(s,stage);
        const auto after = measureConstellation(s,SignalNode::decision);
        require(before.count == s.decisions.size() && before.count && !before.nominalEvmPercent,"pre-tap size");
        require(after.count == before.count && after.nominalEvmPercent && s.evm()
                && std::abs(*after.nominalEvmPercent-*s.evm()) < 1e-10,"post-tap EVM");
        std::set<std::size_t> indices;
        for (int m : {2,4,8,16,64,256}) {
            const auto group = measureConstellation(s,SignalNode::decision,m);
            if (group.count == 0) {
                require(!group.nominalEvmPercent,"absent order must not read 0% EVM");
                continue;
            }
            if (s.mode == SignalMode::adaptiveOfdm) covered.insert(m);
            require(group.groups.size()==1 && group.count==after.groups.at(m).size(),"wrong order count");
            for (const auto& point : group.groups.at(m)) {
                const auto& d = s.decisions.at(point.decision);
                require(indices.insert(point.decision).second && d.received == point.value,"duplicate or moved point");
                bool mapped = false;
                for (auto z : constellationAlphabet(m)) if (std::abs(d.sent-z)<1e-10) mapped = true;
                require(mapped,"wrong alphabet");
            }
        }
        require(indices.size()==s.decisions.size(),"filter dropped samples");
        const auto metrics=vectorStats(s);
        require(std::abs(metrics.evm-*s.evm())<1.e-9 && metrics.points.size()==indices.size()
            && std::accumulate(metrics.histogram.begin(),metrics.histogram.end(),0)==int(indices.size()),"vector statistics");
        for (const auto& x:metrics.points) {
            const auto& d=s.decisions[x.index];
            require(x.rx==*d.word && (x.margin<0)==x.wrong(),"margin versus receiver");
        }
        const auto check=[&](const SignalSnapshot& frame,std::size_t i) {
            checkWindow(frame,i,config.carrier.mode!=SyncMode::closed);
        };
        check(s,0);
        check(s,s.decisions.size()-1);
        const auto meter=*iq.meter;
        require(meter.count>=s.decisions.size() && meter.energy>0 && meter.peakIndex<meter.count,"packet meter coverage");
        SignalSnapshot focus;
        focus.focusDecision=meter.firstWrong.value_or(meter.peakIndex);
        tap.replay=&focus;
        const auto repeated=transmit(config,payload,0,true,tap);
        const auto index=focus.focusDecision-focus.firstDecision;
        require(repeated.payload==delivery.payload && index<focus.decisions.size() && iq.meter->count==meter.count,
            "trigger did not reproduce focused packet");
        const auto selected=vectorStats(focus).points.at(index);
        require(selected.wrong()==meter.firstWrong.has_value(),"whole packet verdict and cursor disagree");
        check(focus,index);
        SignalSnapshot last;
        last.focusDecision=meter.count-1;
        tap.replay=&last;
        transmit(config,payload,0,true,tap);
        require(last.firstDecision+last.decisions.size()==meter.count,"missing packet tail");
        check(last,last.decisions.size()-1);
        ++cases;
    };
    LinkConfig config;
    for (auto mode : {PhysicalLink::singleCarrier,PhysicalLink::fixedOfdm})
        for (auto modulation : {Psk::bpsk,Psk::qpsk,Psk::psk8})
            for (auto sync : {SyncMode::ideal,SyncMode::open,SyncMode::closed}) {
                config.mode = mode;
                config.modulation = modulation;
                config.carrier.mode = sync;
                config.carrier.phaseDeg = sync == SyncMode::ideal ? 0 : 40;
                test(config);
            }
    config = {};
    config.mode = PhysicalLink::adaptiveOfdm;
    for (int snr : {10,16,20,23,26,33,41})
        for (int seed : {3199,3323,8513}) {
            config.sampleSnrDb = snr;
            config.seed = seed;
            test(config);
        }
    require(covered == std::set<int>{2,4,8,16,64,256},"missing adaptive order");
    std::cout << cases << " packet cases, six adaptive orders, paired observation on/off\n";
}
} // namespace

int main()
{
    try {
        referenceChecks();
        phaseStep();
        packets();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Constellation bench: " << e.what() << '\n';
        return 1;
    }
}
