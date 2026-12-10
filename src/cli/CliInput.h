#ifndef PARITY_CLI_INPUT_H
#define PARITY_CLI_INPUT_H

#include <Parity/Actions/ActionCodecSchema.h>
#include <Parity/Actions/ActionDescriptor.h>
#include <Parity/Cli/Export.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>

namespace Parity::Cli::Detail
{
    struct CommandPath
    {
        ActionId id;
        std::size_t words;
    };

    struct Arguments
    {
        ActionValue::Record values;
        std::optional<std::uint64_t> expectedRevision;
    };

    [[nodiscard]] PARITY_CLI_API Error InputError(std::string_view reason, std::string_view message,
                                                  std::size_t token);

    [[nodiscard]] PARITY_CLI_API Result<CommandPath>
    ParsePath(std::span<const std::string_view> tokens);
    [[nodiscard]] inline bool IsCommandHelp(std::span<const std::string_view> tokens) noexcept
    {
        return tokens.size() > 1 && tokens.back() == "--help" &&
               std::ranges::none_of(tokens.first(tokens.size() - 1),
                                    [](std::string_view token)
                                    {
                                        return token.starts_with('-');
                                    });
    }
    [[nodiscard]] bool CanUsePosition(const ActionArgumentSchema& argument) noexcept;
    [[nodiscard]] bool CanUseNamedOption(const ActionArgumentSchema& argument) noexcept;
    [[nodiscard]] Result<Arguments> ParseArguments(const ActionDescriptor& descriptor,
                                                   std::span<const std::string_view> tokens,
                                                   std::size_t words);

    // The caller has already counted the root argument record in budget.
    [[nodiscard]] Result<ActionValue::Record>
    ParseJsonArguments(std::string_view token, std::size_t index,
                       Parity::Detail::ActionCodecBudget& budget);

    template <typename T> [[nodiscard]] std::optional<T> ReadNumber(std::string_view text)
    {
        if (text.empty())
        {
            return std::nullopt;
        }
        T value{};
        const auto* end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data(), end, value);
        if (parsed.ec != std::errc{} || parsed.ptr != end)
        {
            return std::nullopt;
        }
        if constexpr (std::is_floating_point_v<T>)
        {
            if (!std::isfinite(value))
            {
                return std::nullopt;
            }
        }
        return value;
    }
} // namespace Parity::Cli::Detail

#endif
