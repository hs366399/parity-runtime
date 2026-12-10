#ifndef PARITY_ACTIONS_ACTION_RUNTIME_CODEC_H
#define PARITY_ACTIONS_ACTION_RUNTIME_CODEC_H

#include <Parity/Actions/ActionRuntime.h>

#include <array>

namespace Parity::Detail
{
    struct CanonicalArguments
    {
        std::array<char, InvocationLedger::ArgumentBytes> bytes;
        std::size_t size = 0;

        [[nodiscard]] std::string_view View() const noexcept
        {
            return {bytes.data(), size};
        }
    };

    [[nodiscard]] Result<void> EncodeInvocationArguments(std::uint64_t incarnation,
                                                         std::optional<std::uint64_t> revision,
                                                         const ActionValue::Record& arguments,
                                                         CanonicalArguments& encoded);
    [[nodiscard]] InvocationOutcome EncodeInvocationOutcome(const ActionInvocationResult& outcome);
} // namespace Parity::Detail

#endif
