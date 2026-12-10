#ifndef PARITY_CORE_DETAIL_OWNER_THREAD_H
#define PARITY_CORE_DETAIL_OWNER_THREAD_H

#include <Parity/Core/Assert.h>

#include <thread>

namespace Parity::Detail
{
    [[nodiscard]] inline bool CheckOwnerThread(std::thread::id owner) noexcept
    {
        const bool matches = owner == std::this_thread::get_id();
        PARITY_ASSERT(matches);
        return matches;
    }
} // namespace Parity::Detail

#endif
