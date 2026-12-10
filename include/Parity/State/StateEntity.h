#ifndef PARITY_STATE_STATE_ENTITY_H
#define PARITY_STATE_STATE_ENTITY_H

#include <Parity/Core/Result.h>
#include <Parity/State/Export.h>

#include <cstdint>

namespace Parity
{
    class StateEntityId final
    {
    public:
        StateEntityId() noexcept = default;
        [[nodiscard]] static PARITY_STATE_API Result<StateEntityId> Allocate() noexcept;

        [[nodiscard]] std::uint64_t Value() const noexcept
        {
            return id_;
        }

        [[nodiscard]] explicit operator bool() const noexcept
        {
            return id_ != 0;
        }

        bool operator==(const StateEntityId&) const noexcept = default;

    private:
        explicit StateEntityId(std::uint64_t id) noexcept : id_(id)
        {
        }
        std::uint64_t id_ = 0;
    };

    template <typename T> struct StateEntity
    {
        StateEntityId id;
        T value;

        bool operator==(const StateEntity&) const = default;
    };
} // namespace Parity

#endif
