#include "CliLines.h"

#include <Parity/Core/Detail/Utf8.h>

#include "CliInput.h"

namespace Parity::Cli::Detail
{
    std::span<const std::string_view> LineTokens::View(Views& tokens) const noexcept
    {
        for (std::size_t i = 0; i < count; ++i)
        {
            tokens[i] = std::string_view(text).substr(ranges[i].offset, ranges[i].length);
        }
        return std::span(tokens).first(count);
    }

    Result<LineTokens> TokenizeLine(std::string text)
    {
        using Out = Result<LineTokens>;
        using Limits = ApplicationArgumentLimits;
        if (text.size() > Limits::TotalBytes)
        {
            return Out::Failure({ErrorCode::InvalidArguments, {}, {}, "cli_line_bytes"});
        }
        if (text.find('\0') != std::string::npos || !Parity::Detail::IsValidUtf8(text))
        {
            return Out::Failure({ErrorCode::InvalidArguments, {}, {}, "cli_token_text"});
        }

        LineTokens line{std::move(text)};
        auto& bytes = line.text;
        const auto separator = [](char c)
        {
            return c == ' ' || c == '\t';
        };
        std::size_t written = 0;
        std::size_t next = 0;
        while (next < bytes.size())
        {
            if (separator(bytes[next]))
            {
                ++next;
                continue;
            }
            if (line.count == Limits::Count)
            {
                return Out::Failure({ErrorCode::InvalidArguments, {}, {}, "cli_token_count"});
            }
            const auto start = written;
            char quote = 0;
            while (next < bytes.size() && (quote || !separator(bytes[next])))
            {
                const char c = bytes[next++];
                if (c == quote)
                {
                    quote = 0;
                }
                else if (!quote && (c == '\'' || c == '"'))
                {
                    quote = c;
                }
                else if (quote == '"' && c == '\\' && next < bytes.size() &&
                         (bytes[next] == '"' || bytes[next] == '\\'))
                {
                    bytes[written++] = bytes[next++];
                }
                else
                {
                    bytes[written++] = c;
                }
            }
            if (quote)
            {
                return Out::Failure(InputError("cli_line_quote", {}, line.count));
            }
            if (written - start > Limits::BytesPerArgument)
            {
                return Out::Failure(InputError("cli_token_bytes", {}, line.count));
            }
            line.ranges[line.count++] = {start, written - start};
        }
        bytes.resize(written);
        return Out::Success(std::move(line));
    }
} // namespace Parity::Cli::Detail
