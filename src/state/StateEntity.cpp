#include <Parity/State/StateEntity.h>

#include <atomic>

namespace Parity
{
    Result<StateEntityId> StateEntityId::Allocate() noexcept
    {
        static std::atomic<std::uint64_t> next{1};
        auto id = next.load(std::memory_order_relaxed);
        while (id != 0)
        {
            if (next.compare_exchange_weak(id, id + 1, std::memory_order_relaxed))
            {
                return Result<StateEntityId>::Success(StateEntityId(id));
            }
        }
        return Result<StateEntityId>::Failure(Error::Builtin(ErrorCode::Unavailable));
    }
} // namespace Parity
