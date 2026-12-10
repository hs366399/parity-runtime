#ifndef PARITY_APPLICATION_ENTRY_ARGUMENTS_H
#define PARITY_APPLICATION_ENTRY_ARGUMENTS_H

#include <Parity/Core/Detail/Utf8.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#if defined(_WIN32)
#include <Windows.h>
#endif

namespace Parity::Detail
{
#if defined(_WIN32)
    using InputCharacter = wchar_t;
#else
    using InputCharacter = char;
#endif
    using InputText = std::basic_string_view<InputCharacter>;

    inline std::optional<InputText> ReadToken(const InputCharacter* token,
                                              std::size_t limit) noexcept
    {
        std::size_t length = 0;
        while (length <= limit && token[length] != 0)
        {
            ++length;
        }
        return length <= limit ? std::optional{InputText(token, length)} : std::nullopt;
    }

    inline bool IsOption(InputText value, std::string_view option) noexcept
    {
        if (value.size() != option.size())
        {
            return false;
        }
        for (std::size_t i = 0; i < option.size(); ++i)
        {
            if (value[i] != static_cast<InputCharacter>(option[i]))
            {
                return false;
            }
        }
        return true;
    }

    inline std::optional<std::string> ForwardedArgument(InputText text, std::size_t remaining)
    {
#if defined(_WIN32)
        if (text.empty())
        {
            return std::string{};
        }
        const auto length = static_cast<int>(text.size());
        const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length,
                                              nullptr, 0, nullptr, nullptr);
        if (bytes <= 0 || static_cast<std::size_t>(bytes) > remaining)
        {
            return std::nullopt;
        }
        std::string utf8(static_cast<std::size_t>(bytes), '\0');
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, utf8.data(),
                                bytes, nullptr, nullptr) != bytes)
        {
            return std::nullopt;
        }
        return utf8;
#else
        if (text.size() > remaining || !Parity::Detail::IsValidUtf8(text))
        {
            return std::nullopt;
        }
        return std::string(text);
#endif
    }

    // The opt-in target defines this and returns an empty result for legacy launch modes.
    std::optional<int> TryLaunchCliEntry(int argc, InputCharacter* argv[]);
} // namespace Parity::Detail

#endif
