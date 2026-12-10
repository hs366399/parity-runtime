#ifndef PARITY_ACTIONS_ACTION_VALUE_H
#define PARITY_ACTIONS_ACTION_VALUE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace Parity
{
    struct ActionCodecLimits
    {
        static constexpr std::size_t MaxDepth = 16;
        static constexpr std::size_t MaxNodes = 4096;
        static constexpr std::size_t MaxEntries = 256;
        static constexpr std::size_t MaxTextBytes = 64 * 1024;
    };

    struct ActionValueField;

    // An owning in-memory value. The codecs validate it when converting to or from native types.
    struct ActionValue
    {
        using Null = std::monostate;
        using List = std::vector<ActionValue>;
        using Record = std::vector<ActionValueField>;
        using Storage = std::variant<Null, bool, std::int64_t, std::uint64_t, double, std::string,
                                     List, Record>;

        Storage data;
    };

    struct ActionValueField
    {
        std::string name;
        ActionValue value;
    };
} // namespace Parity

#endif
