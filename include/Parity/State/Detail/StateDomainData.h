#ifndef PARITY_STATE_DETAIL_STATE_DOMAIN_DATA_H
#define PARITY_STATE_DETAIL_STATE_DOMAIN_DATA_H

#include <Parity/Core/Delegate.h>
#include <Parity/Core/Result.h>
#include <Parity/State/Export.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>

namespace Parity
{
    struct StateDomainLimits
    {
        std::size_t properties = 256;
        std::size_t subscribersPerProperty = 64;
    };

    namespace Detail
    {
        struct StateDomainData;

        struct StatePropertyCell : std::enable_shared_from_this<StatePropertyCell>
        {
            explicit StatePropertyCell(const std::shared_ptr<StateDomainData>& owner) noexcept
                : domain(owner)
            {
            }
            virtual ~StatePropertyCell() = default;
            virtual void Deliver(std::uint64_t revision) = 0;
            virtual void DisconnectObservers() noexcept = 0;

            const std::weak_ptr<StateDomainData> domain;
            bool active = false;
            std::uint64_t pendingRevision = 0;

        private:
            friend struct StateDomainData;
            StatePropertyCell* previous = nullptr;
            StatePropertyCell* next = nullptr;
            StatePropertyCell* previousLive = nullptr;
            StatePropertyCell* nextLive = nullptr;
            bool dirty = false;
        };

        struct StateDomainData
        {
            explicit StateDomainData(StateDomainLimits bounds) noexcept : limits(bounds)
            {
            }
            [[nodiscard]] PARITY_STATE_API Result<void> CanEdit() const;
            [[nodiscard]] PARITY_STATE_API Result<void> Attach(StatePropertyCell& property);
            PARITY_STATE_API void Detach(StatePropertyCell& property) noexcept;
            PARITY_STATE_API void MarkDirty(StatePropertyCell& property) noexcept;
            [[nodiscard]] Result<std::size_t> Flush(const Delegate<bool()>& stopRequested);
            PARITY_STATE_API void Close() noexcept;

            const std::thread::id owner = std::this_thread::get_id();
            const StateDomainLimits limits;
            std::uint64_t revision = 0;
            bool closed = false;
            bool busy = false;

        private:
            void Unlink(StatePropertyCell& property) noexcept;
            StatePropertyCell* first = nullptr;
            StatePropertyCell* last = nullptr;
            StatePropertyCell* firstLive = nullptr;
            std::size_t live = 0;
        };

        struct StateEditGuard
        {
            explicit StateEditGuard(StateDomainData& data) noexcept : state(data)
            {
                state.busy = true;
            }
            StateEditGuard(const StateEditGuard&) = delete;
            StateEditGuard& operator=(const StateEditGuard&) = delete;
            ~StateEditGuard()
            {
                state.busy = false;
            }
            StateDomainData& state;
        };
    } // namespace Detail
} // namespace Parity

#endif
