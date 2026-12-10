#ifndef PARITY_ACTIONS_ACTION_ID_H
#define PARITY_ACTIONS_ACTION_ID_H

#include <Parity/Actions/Export.h>
#include <Parity/Core/Result.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

namespace Parity
{
    namespace Detail
    {
        [[nodiscard]] constexpr bool IsQualifiedActionId(std::string_view text,
                                                         std::size_t maxLength,
                                                         bool allowUnderscore) noexcept
        {
            if (text.size() > maxLength)
            {
                return false;
            }
            bool startsSegment = true;
            bool startsWord = false;
            bool qualified = false;
            for (const char character : text)
            {
                const bool letter = character >= 'a' && character <= 'z';
                const bool digit = character >= '0' && character <= '9';
                if (letter || (!startsSegment && digit))
                {
                    startsSegment = false;
                    startsWord = false;
                    continue;
                }
                if (startsSegment || startsWord)
                {
                    return false;
                }
                if (character == '.')
                {
                    qualified = true;
                    startsSegment = true;
                }
                else if (allowUnderscore && character == '_')
                {
                    startsWord = true;
                }
                else
                {
                    return false;
                }
            }
            return qualified && !startsSegment && !startsWord;
        }
    } // namespace Detail

    class ActionId final
    {
    public:
        static constexpr std::size_t MaxLength = 64;

        [[nodiscard]] static constexpr bool IsQualified(std::string_view text) noexcept
        {
            return Detail::IsQualifiedActionId(text, MaxLength, true);
        }

        [[nodiscard]] static PARITY_ACTIONS_API Result<ActionId> Parse(std::string_view text);

        ActionId(const ActionId&) = default;
        ActionId& operator=(const ActionId&) = default;

        // A moved-from ID is empty and cannot be registered or invoked.
        ActionId(ActionId&& other) noexcept : text_(std::move(other.text_))
        {
            other.text_.clear();
        }

        ActionId& operator=(ActionId&& other) noexcept
        {
            if (this != &other)
            {
                text_ = std::move(other.text_);
                other.text_.clear();
            }
            return *this;
        }

        [[nodiscard]] std::string_view Text() const& noexcept
        {
            return text_;
        }

        std::string_view Text() const&& = delete;
        [[nodiscard]] bool operator==(const ActionId&) const = default;

    private:
        explicit ActionId(std::string_view text) : text_(text)
        {
        }

        std::string text_;
    };
} // namespace Parity

#endif
