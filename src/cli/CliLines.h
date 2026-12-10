#ifndef PARITY_CLI_LINES_DETAIL_H
#define PARITY_CLI_LINES_DETAIL_H

#include <Parity/Application/Application.h>

#include <array>

namespace Parity::Cli::Detail
{
    struct LineTokens
    {
        using Views = std::array<std::string_view, ApplicationArgumentLimits::Count>;
        struct Range
        {
            std::size_t offset;
            std::size_t length;
        };

        [[nodiscard]] std::span<const std::string_view> View(Views& tokens) const noexcept;

        std::string text;
        std::array<Range, ApplicationArgumentLimits::Count> ranges{};
        std::size_t count = 0;
    };

    [[nodiscard]] Result<LineTokens> TokenizeLine(std::string text);
} // namespace Parity::Cli::Detail

#endif
