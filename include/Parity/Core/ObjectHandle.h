#ifndef PARITY_CORE_OBJECT_HANDLE_H
#define PARITY_CORE_OBJECT_HANDLE_H

#include <cstddef>
#include <cstdint>
#include <functional>

namespace Parity
{
    struct ObjectHandle
    {
        static constexpr std::uint32_t InvalidIndex = UINT32_MAX;
        static constexpr std::uint32_t InvalidGeneration = 0;

        std::uint32_t index = InvalidIndex;
        std::uint32_t generation = InvalidGeneration;

        // This checks the bit pattern. The issuing registry determines whether a slot is live.
        [[nodiscard]] constexpr bool IsValid() const noexcept
        {
            return index != InvalidIndex && generation != InvalidGeneration;
        }

        constexpr bool operator==(const ObjectHandle&) const noexcept = default;
    };

    static_assert(sizeof(ObjectHandle) == 8);
} // namespace Parity

template <> struct std::hash<Parity::ObjectHandle>
{
    [[nodiscard]] std::size_t operator()(Parity::ObjectHandle handle) const noexcept
    {
        const auto bits = (std::uint64_t{handle.generation} << 32) | handle.index;
        return std::hash<std::uint64_t>{}(bits);
    }
};

#endif
