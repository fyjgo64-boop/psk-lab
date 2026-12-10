#pragma once

#include <cmath>
#include <cstdint>

#ifdef __CUDACC__
#define PSKLAB_HD __host__ __device__
#else
#define PSKLAB_HD
#endif

namespace psk::detail {

PSKLAB_HD inline std::uint64_t hash(std::uint64_t value)
{
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

PSKLAB_HD inline void gaussian(std::uint64_t seed, std::uint64_t index, double& first, double& second)
{
    constexpr auto increment = 0x9e3779b97f4a7c15ULL;
    const double u = (static_cast<double>(hash(seed + (2 * index + 1) * increment) >> 12) + 0.5)
        / 4503599627370496.0;
    const double v = (static_cast<double>(hash(seed + (2 * index + 2) * increment) >> 12) + 0.5)
        / 4503599627370496.0;
    const double radius = ::sqrt(-2.0 * ::log(u));
    const double angle = 6.28318530717958647692 * v;
    first = radius * ::cos(angle);
    second = radius * ::sin(angle);
}

} // namespace psk::detail

#undef PSKLAB_HD
