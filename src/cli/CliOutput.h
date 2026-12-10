#ifndef PARITY_CLI_OUTPUT_DETAIL_H
#define PARITY_CLI_OUTPUT_DETAIL_H

#include <Parity/Cli/Output.h>

#include <array>
#include <charconv>
#include <string_view>
#include <type_traits>
#include <utility>

namespace Parity::Cli::Detail
{
    class OutputText
    {
    public:
        explicit OutputText(std::size_t limit = MaxOutputBytes) : limit_(limit)
        {
        }

        PARITY_CLI_API bool Append(std::string_view text);
        PARITY_CLI_API bool Quote(std::string_view text);

        void Clear() noexcept
        {
            text_.clear();
        }
        [[nodiscard]] std::string_view View() const noexcept
        {
            return text_;
        }
        [[nodiscard]] std::size_t Remaining() const noexcept
        {
            return limit_ - text_.size();
        }

        template <typename T> bool Number(T number)
        {
            std::array<char, 64> buffer{};
            const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), number);
            if (result.ec != std::errc{})
            {
                return false;
            }
            const std::string_view text(buffer.data(),
                                        static_cast<std::size_t>(result.ptr - buffer.data()));
            if constexpr (std::is_floating_point_v<T>)
            {
                return Append(text) &&
                       (text.find_first_of(".eE") != std::string_view::npos || Append(".0"));
            }
            else
            {
                return Append(text);
            }
        }

        [[nodiscard]] std::string Take() &&
        {
            return std::move(text_);
        }

    private:
        std::string text_;
        std::size_t limit_;
    };

    enum class FailureSource
    {
        Operation,
        Input,
        UnknownCommand,
        Startup,
        Publication,
    };

    [[nodiscard]] PARITY_CLI_API Result<std::string>
    FormatDiagnostic(const Error& error, OutputMode mode, FailureSource source,
                     bool actionCompleted = false, bool interactive = false);
} // namespace Parity::Cli::Detail

#endif
