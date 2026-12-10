#ifndef PARITY_CORE_DETAIL_TYPE_KEY_H
#define PARITY_CORE_DETAIL_TYPE_KEY_H

#include <string_view>

namespace Parity::Detail
{
    constexpr bool IsQualifiedTypeId(std::string_view id) noexcept
    {
        bool atSegmentStart = true;
        bool hasSeparator = false;
        for (const auto character : id)
        {
            if (character == '.')
            {
                if (atSegmentStart)
                {
                    return false;
                }
                atSegmentStart = true;
                hasSeparator = true;
                continue;
            }

            const bool isLetter =
                (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z');
            const bool isDigit = character >= '0' && character <= '9';
            if (!isLetter && character != '_' && (atSegmentStart || !isDigit))
            {
                return false;
            }
            atSegmentStart = false;
        }
        return hasSeparator && !atSegmentStart;
    }
} // namespace Parity::Detail

#endif
