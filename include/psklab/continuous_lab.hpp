#pragma once
#include "psklab/continuous.hpp"

namespace psk::continuous {

// Finite bench recorder. Unlike the transceiver, this object deliberately
// retains samples for exporting and comparing several RX implementations.
struct Bench {
    Settings rx;
    Oscillator tx;
    Precision dac;
    Path path;
    std::vector<std::string> ids{"3199","0039"};
    int leading=97;
    unsigned maxBlock=257,blockSeed=2468;
};
struct Capture {
    Bench setup;
    std::vector<TxSample> tx;
    std::vector<RxSample> rx;
    std::vector<Report> events;
    Meter dac,adc;
    double energy=0;
    double mappedEb() const;
    double infoEb() const;
};
struct Counts {
    std::size_t sent=0,captured=0,delivered=0,incorrect=0,spurious=0;
    std::size_t bits=0,errors=0,missing=0;
    double raw2=0,trained2=0,fitted2=0;
    double upper95() const;
    void add(const Capture&);
};
Capture run(const Bench&);
Capture listen(const Settings&,const std::vector<double>&,unsigned block=257);
void writeTrace(const Capture&,std::ostream&);

} // namespace psk::continuous
