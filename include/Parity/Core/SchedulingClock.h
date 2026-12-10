#ifndef PARITY_CORE_SCHEDULING_CLOCK_H
#define PARITY_CORE_SCHEDULING_CLOCK_H

#include <chrono>

namespace Parity
{
    using SchedulingClock = std::chrono::steady_clock;
    using SchedulingTime = SchedulingClock::time_point;
} // namespace Parity

#endif
