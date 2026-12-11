#pragma once

#include <cstdint>

namespace psk {

struct WorkingSet {
    std::uint64_t current = 0;
    std::uint64_t peak = 0;
};

// A zero process ID measures this process. A zero result means that the OS did not expose a sample.
WorkingSet workingSet(std::uint64_t processId = 0);
std::uint64_t processCpuMicroseconds(std::uint64_t processId = 0);

} // namespace psk
