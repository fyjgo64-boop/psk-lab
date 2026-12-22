// C++17 workshop: change only the input block size, never the receiver's information.
#include "psklab/continuous.hpp"
#include <algorithm>
#include <iomanip>
#include <iostream>
#include <stdexcept>

using namespace psk;
using namespace psk::continuous;

namespace {
std::vector<double> record(const Format& format, bool damage)
{
    Oscillator clock;
    clock.offsetHz = 2.0;
    clock.phaseDeg = 23;
    Transmitter tx(format, clock);
    Medium path(format, Path{});
    std::vector<double> volts;

    auto tick = [&](double level) {
        const auto sample = tx.step(level);
        path.push(sample.rf, volts);
    };
    auto send = [&](const Bits& bits) {
        for (auto bit : bits)
            for (int k = 0; k < format.sps(); ++k)
                tick(bit ? 1.0 : -1.0);
    };

    for (int i = 0; i < 317; ++i) tick(0);
    auto first = wireBcd("3199", 0);
    if (damage) {
        // Corrupt two complete Hamming codewords AFTER encoding, leaving the CRC unchanged.
        for (int i = 0; i < 14; ++i)
            first[telegramHeaderBits + i] ^= 1;
    }
    send(pilot());
    send(first);
    send(pilot());
    send(wireBcd("0039", 1));
    for (int i = 0; i < 512; ++i) tick(0);
    return volts;
}

using Log = std::vector<Report>;
Log receive(const std::vector<double>& volts, std::size_t block,
            std::vector<RxSample>* trace = nullptr)
{
    if (!block) throw std::invalid_argument("empty block");
    Receiver rx(Settings{});
    Log log;
    for (std::size_t i = 0; i < volts.size(); i += block) {
        const auto n = std::min(block, volts.size() - i);
        rx.push(volts.data() + i, n, log, trace);
    }
    rx.finish(log);
    return log;
}

using Messages = std::vector<std::string>;
Messages delivered(const Log& log)
{
    Messages result;
    for (const auto& r : log)
        if (r.event == Event::delivered)
            result.push_back(bcdText(r.message));
    return result;
}

bool contains(const Log& log, Event event)
{
    return std::any_of(log.begin(), log.end(),
        [=](const Report& r) { return r.event == event; });
}

void show(const char* title, const Log& log)
{
    std::cout << title << '\n';
    for (const auto& r : log) {
        std::cout << std::setw(6) << r.when << "  " << name(r.event);
        if (r.event == Event::delivered) std::cout << "  " << bcdText(r.message);
        std::cout << '\n';
    }
}
} // namespace

int main(int argc, char** argv)
{
    const Format format;
    const auto clean = record(format, false);
    const auto damaged = record(format, true);
    std::vector<RxSample> trace;
    const auto a = receive(clean, 257);
    const auto b = receive(damaged, 257, &trace);
    if (argc == 2 && std::string_view(argv[1]) == "--trace") {
        std::cout << "n,rf,e,f_i,g_i,g_q,score,tracking\n" << std::setprecision(15);
        for (const auto& x : trace)
            std::cout << x.n << ',' << x.rf << ',' << x.e << ',' << x.f.real() << ','
                      << x.g.real() << ',' << x.g.imag() << ',' << x.correlation << ',' << x.tracking << '\n';
        return std::cout ? 0 : 1;
    }
    show("clean", a);
    show("damaged", b);
    if (delivered(a) != Messages{"3199", "0039"}) return 2;
    if (delivered(b) != Messages{"0039"}) return 3;
    if (!contains(b, Event::badCrc) || !contains(b, Event::reacquired)) return 4;

    for (auto block : {1, 13, 257, 7919}) {
        const auto other = receive(damaged, block);
        if (other.size() != b.size()) return 5;
        for (std::size_t i = 0; i < b.size(); ++i) {
            if (other[i].event != b[i].event || other[i].when != b[i].when ||
                other[i].message.payload != b[i].message.payload) return 6;
        }
    }
    auto shortClip = clean;
    shortClip.resize(200 * format.sps());
    const auto cut = receive(shortClip, 13);
    if (!contains(cut, Event::truncated) || !delivered(cut).empty()) return 7;
    const std::vector<double> silence(clean.size(), 0.0);
    if (!receive(silence, 257).empty()) return 8;
    std::cout << "PASS  blocks 1/13/257/7919; truncated; silence\n";
}
