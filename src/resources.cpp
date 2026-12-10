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

} // namespace psk
