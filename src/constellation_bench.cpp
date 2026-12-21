// A separate, non-GUI testbench. The receiver never consumes a probe or a test limit.
#include "psklab/constellation.hpp"
#include "psklab/link.hpp"

#include <cmath>
#include <iostream>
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
