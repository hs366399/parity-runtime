#ifndef PARITY_CORE_DETAIL_UTF8_H
#define PARITY_CORE_DETAIL_UTF8_H

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace Parity::Detail
{
    constexpr bool IsValidUtf8(std::string_view text) noexcept
    {
        std::size_t index = 0;
        while (index < text.size())
        {
            const auto lead = static_cast<unsigned char>(text[index++]);
            if (lead < 0x80)
            {
                continue;
            }

            std::size_t trailing;
            std::uint32_t scalar;
            std::uint32_t minimum;
            if (lead >= 0xC2 && lead <= 0xDF)
            {
                trailing = 1;
                scalar = lead & 0x1FU;
                minimum = 0x80;
            }
            else if (lead >= 0xE0 && lead <= 0xEF)
            {
                trailing = 2;
                scalar = lead & 0x0FU;
                minimum = 0x800;
            }
            else if (lead >= 0xF0 && lead <= 0xF4)
            {
                trailing = 3;
                scalar = lead & 0x07U;
                minimum = 0x10000;
            }
            else
            {
                return false;
            }
            if (trailing > text.size() - index)
            {
                return false;
            }
            for (std::size_t i = 0; i < trailing; ++i)
            {
                const auto next = static_cast<unsigned char>(text[index++]);
                if ((next & 0xC0U) != 0x80U)
                {
                    return false;
                }
                scalar = (scalar << 6U) | (next & 0x3FU);
            }
            if (scalar < minimum || scalar > 0x10FFFFU || (scalar >= 0xD800U && scalar <= 0xDFFFU))
            {
                return false;
            }
        }
        return true;
    }
} // namespace Parity::Detail

#endif
