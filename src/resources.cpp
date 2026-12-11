#include "psklab/resources.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#endif

namespace psk {

WorkingSet workingSet(std::uint64_t processId)
{
#ifdef _WIN32
    const HANDLE process = processId == 0 ? GetCurrentProcess()
        : OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, static_cast<DWORD>(processId));
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    const bool read = process && K32GetProcessMemoryInfo(process, &counters, sizeof(counters)) != FALSE;
    if (process && processId != 0) CloseHandle(process);
    if (read) return {counters.WorkingSetSize, counters.PeakWorkingSetSize};
#else
    (void)processId;
#endif
    return {};
}

std::uint64_t processCpuMicroseconds(std::uint64_t processId)
{
#ifdef _WIN32
    const HANDLE process = processId == 0 ? GetCurrentProcess()
        : OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(processId));
    FILETIME created{}, ended{}, kernel{}, user{};
    const bool read = process && GetProcessTimes(process, &created, &ended, &kernel, &user);
    if (process && processId != 0) CloseHandle(process);
    const auto units = [](FILETIME time) { return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime; };
    if (read) return (units(kernel) + units(user)) / 10;
#else
    (void)processId;
#endif
    return 0;
}

} // namespace psk
