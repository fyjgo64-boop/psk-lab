#include "psklab/constellation.hpp"
#include "psklab/link.hpp"

#include <algorithm>
#include <cmath>

namespace psk {

Constellation measureConstellation(const SignalSnapshot& data, SignalNode node, int order)
{
    const bool fft = node == SignalNode::fftBefore;
    const bool timed = node == SignalNode::timedBeforeCarrier;
    const bool tx = node == SignalNode::txNominal;
    const bool waveform = tx || timed || node == SignalNode::rxNominal;
    if ((fft || node == SignalNode::fftAfter) && !data.fftSize) return {};
    if (waveform && data.fftSize) return {};
    if (!fft && !waveform && node != SignalNode::fftAfter && node != SignalNode::decision) return {};
    const auto* raw = waveform ? data.waveform(tx ? data.shapedNode() : data.preCarrierNode()) : nullptr;
    if (waveform && (!raw || raw->samples.empty())) return {};

    Constellation result;
    std::map<int,int> allocation;
    for (const auto& tone : data.tones) allocation[tone.index] = tone.modulationOrder;
    double error = 0, power = 0;
    for (std::size_t i = 0; i < data.decisions.size(); ++i) {
        const auto& point = data.decisions[i];
        const auto tone = allocation.find(point.tone);
        const int m = tone == allocation.end() ? data.modulationOrder : tone->second;
        if (order && order != m) continue;
        auto observed = fft ? point.beforeEqualization : point.received;
        if (raw) {
            // Same clock and interpolation as the corresponding eye centre.
            const double at = (timed ? point.sampleIndex : point.nominalSample+(tx ? 0. : data.receiverDelay)) - raw->firstSample;
            if (!std::isfinite(at) || at < 0 || at > double(raw->samples.size() - 1)) continue;
            observed = data.mode==SignalMode::passbandPsk ? interpolate(raw->samples,at) : bandlimitedSample(raw->samples,at);
        }
        if (!std::isfinite(observed.real()) || !std::isfinite(observed.imag())) continue;
        result.groups[m].push_back({i, observed});
        ++result.count;
        if (!waveform && !fft) {
            error += std::norm(observed - point.sent);
            power += std::norm(point.sent);
        }
    }
    if (power > 0) result.nominalEvmPercent = 100 * std::sqrt(error/power);
    return result;
}

double decisionMargin(Complex received, Complex sent, int order)
{
    if (order<=8) {
        const auto z = received*std::conj(sent);
        if (order==2) return z.real();
        const double half = pi/order;
        return z.real()*std::sin(half)-std::abs(z.imag())*std::cos(half);
    }
    const double step = 1/std::sqrt(2.*(order-1)/3);
    const double edge = (std::sqrt(double(order))-1)*step;
    // Outermost QAM cells are unbounded on the outside.
    const auto slack = [=](double x,double y) {
        if (x>=edge-1.e-10) return y-x+step;
        if (x<=-edge+1.e-10) return x+step-y;
        return step-std::abs(y-x);
    };
    return std::min(slack(sent.real(),received.real()),slack(sent.imag(),received.imag()));
}

VectorStats vectorStats(const SignalSnapshot& s,int filter)
{
    VectorStats out;
    std::map<int,int> orders;
    for (const auto& tone:s.tones) orders[tone.index]=tone.modulationOrder;
    auto bit=s.firstBit;
    double power=0, error=0, amplitude=0, angle=0;
    for (std::size_t i=0;i<s.decisions.size();++i) {
        const auto& d=s.decisions[i];
        const int m=s.fftSize ? orders[d.tone] : s.modulationOrder;
        if (constellationAlphabet(m).empty()) continue;
        VectorPoint p;
        p.index=i;
        p.order=m;
        p.width=int(std::log2(m));
        p.bit=bit;
        p.validBits=int(std::min<std::size_t>(p.width,bit<s.wireBits ? s.wireBits-bit : 0));
        bit+=p.width;
        if (filter && m!=filter) continue;
        p.tx=constellationWord(d.sent,m);
        p.rx=d.word ? *d.word : constellationWord(d.received,m);
        p.margin=decisionMargin(d.received,d.sent,m);
        p.evm=std::abs(d.received-d.sent);
        p.magnitude=std::abs(d.received)-std::abs(d.sent);
        if (std::abs(d.received)>1.e-12 && std::abs(d.sent)>1.e-12) {
            p.phase=std::arg(d.received*std::conj(d.sent))*180/pi;
            angle+=*p.phase * *p.phase;
            out.phasePeak=std::max(out.phasePeak,std::abs(*p.phase));
            ++out.phases;
        }
        out.magPeak=std::max(out.magPeak,std::abs(p.magnitude));
        if (out.points.empty() || p.evm>out.points[out.worst].evm) out.worst=out.points.size();
        if (out.points.empty() || p.margin<out.points[out.closest].margin) out.closest=out.points.size();
        out.wrong+=p.wrong();
        error+=p.evm*p.evm;
        amplitude+=p.magnitude*p.magnitude;
        power+=std::norm(d.sent);
        out.points.push_back(p);
    }
    if (power<=0 || out.points.empty()) return {};
    out.referenceRms=std::sqrt(power/out.points.size());
    const double scale=100/out.referenceRms;
    out.evm=100*std::sqrt(error/power);
    out.magRms=100*std::sqrt(amplitude/power);
    out.magPeak*=scale;
    if (out.phases) out.phaseRms=std::sqrt(angle/out.phases);
    out.binWidth=std::max(.1,std::ceil(out.points[out.worst].evm*scale*10/out.histogram.size())*.1);
    for (auto& p:out.points) {
        p.evm*=scale;
        p.magnitude*=scale;
        ++out.histogram[std::min(out.histogram.size()-1,std::size_t(p.evm/out.binWidth))];
    }
    return out;
}

SampleWindow vectorWindow(const SignalSnapshot& s,std::size_t decision,SignalNode source)
{
    const auto* signal=s.waveform(source);
    if (!signal || decision>=s.decisions.size() || signal->samples.empty()) return {};
    const auto& p=s.decisions[decision];
    const auto at=!s.fftSize && source==s.shapedNode() ? p.nominalSample :
        p.sampleIndex-(source==SignalNode::channel?s.receiverDelay:0.);
    if (!std::isfinite(at) || at<double(signal->firstSample)) return {};
    const auto center=std::size_t(at)-signal->firstSample;
    if (center>=signal->samples.size()) return {};
    const auto span=std::size_t(std::max(1,s.samplesPerSymbol))*6;
    const auto first=s.fftSize ? center : center>span ? center-span : 0;
    const auto end=s.fftSize ? first+std::size_t(s.fftSize) : std::min(signal->samples.size(),center+span+1);
    if (end>signal->samples.size()) return {};
    return {source,first+signal->firstSample,{signal->samples.begin()+first,signal->samples.begin()+end}};
}

} // namespace psk
