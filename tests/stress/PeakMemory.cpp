#include "PeakMemory.h"

#if defined(_WIN32)
// psapi.h uses types declared by windows.h.
// clang-format off
#include <windows.h>
#include <psapi.h>
// clang-format on
#elif defined(__linux__)
#include <limits>
#include <sys/resource.h>
#endif

namespace Parity::Testing
{
    std::optional<std::uint64_t> PeakResidentBytes() noexcept
    {
#if defined(_WIN32)
        PROCESS_MEMORY_COUNTERS counters{};
        counters.cb = static_cast<DWORD>(sizeof(counters));
        if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, counters.cb))
        {
            return counters.PeakWorkingSetSize;
        }
#elif defined(__linux__)
        rusage usage{};
        if (getrusage(RUSAGE_SELF, &usage) == 0 && usage.ru_maxrss >= 0)
        {
            constexpr std::uint64_t bytesPerKib = 1024;
            const auto kib = static_cast<std::uint64_t>(usage.ru_maxrss);
            if (kib <= std::numeric_limits<std::uint64_t>::max() / bytesPerKib)
            {
                return kib * bytesPerKib;
            }
        }
#endif
        return std::nullopt;
    }
} // namespace Parity::Testing
