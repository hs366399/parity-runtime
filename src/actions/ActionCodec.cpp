#include <Parity/Actions/ActionCodec.h>

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace Parity
{
    void ActionCodecDiagnostic::Prepend(std::string_view prefix, bool field) noexcept
    {
        const auto count = (std::min)(prefix.size(), path_.size());
        const bool separator = count < path_.size() && pathSize_ != 0 && path_.front() != '[';
        const auto offset = count + static_cast<std::size_t>(separator);
        const auto tail = (std::min)(pathSize_, path_.size() - offset);
        std::memmove(path_.data() + offset, path_.data(), tail);
        for (std::size_t i = 0; i < count; ++i)
        {
            const char c = prefix[i];
            const bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                              (c >= '0' && c <= '9') || c == '_' || c == '-';
            path_[i] = !field || safe ? c : '?';
        }
        if (separator)
        {
            path_[count] = '.';
        }
        pathSize_ = offset + tail;
    }

    namespace
    {
        std::string_view KindName(ActionValueKind kind) noexcept
        {
            constexpr std::array names{"invalid", "null",     "bool",    "int8",        "uint8",
                                       "int16",   "uint16",   "int32",   "uint32",      "int64",
                                       "uint64",  "float32",  "float64", "utf8_string", "path",
                                       "enum",    "optional", "list",    "record"};
            const auto index = static_cast<std::size_t>(kind);
            return index < names.size() ? names[index] : "invalid";
        }
    } // namespace

    void ActionCodecDiagnostic::Field(std::string_view name) noexcept
    {
        Prepend(name, true);
    }

    void ActionCodecDiagnostic::Index(std::size_t index) noexcept
    {
        std::array<char, 32> key{};
        key.front() = '[';
        const auto result = std::to_chars(key.data() + 1, key.data() + key.size() - 1, index);
        *result.ptr = ']';
        Prepend({key.data(), static_cast<std::size_t>(result.ptr + 1 - key.data())}, false);
    }

    Error ActionCodecDiagnostic::ToError() const
    {
        std::string details = "path=";
        details.append(Path());
        details.append(" expected=").append(KindName(expected));
        details.append(" actual=").append(KindName(actual));
        return {ErrorCode::InvalidArguments, "Action argument failed validation", details, reason};
    }

    namespace Detail
    {
        ActionValueKind ValueKind(const ActionValue& value) noexcept
        {
            constexpr std::array kinds{ActionValueKind::Void,    ActionValueKind::Bool,
                                       ActionValueKind::Int64,   ActionValueKind::UInt64,
                                       ActionValueKind::Float64, ActionValueKind::Utf8String,
                                       ActionValueKind::List,    ActionValueKind::Record};
            const auto index = value.data.index();
            return index < kinds.size() ? kinds[index] : ActionValueKind::Invalid;
        }

        bool ActionCodecBudget::TakeText(std::string_view text) noexcept
        {
            if (!CanTakeText(text.size()) || !IsValidUtf8(text))
            {
                return false;
            }
            textBytes_ -= text.size();
            return true;
        }

        std::optional<ActionValue> EncodeActionPath(const std::filesystem::path& value,
                                                    ActionCodecBudget& budget, bool materialize)
        {
            if (!budget.CanTakeText(value.native().size()))
            {
                return std::nullopt;
            }
            const auto utf8 = value.u8string();
            const std::string_view text(reinterpret_cast<const char*>(utf8.data()), utf8.size());
            if (text.find('\0') != std::string_view::npos || !budget.TakeText(text))
            {
                return std::nullopt;
            }
            return materialize ? ActionValue{std::string(text)} : ActionValue{};
        }

        std::optional<std::filesystem::path> DecodeActionPath(const ActionValue& value,
                                                              ActionCodecBudget& budget)
        {
            const auto* text = std::get_if<std::string>(&value.data);
            if (!text || !budget.TakeText(*text) || text->find('\0') != std::string::npos)
            {
                return std::nullopt;
            }
            return std::filesystem::path(std::u8string(text->begin(), text->end()));
        }
    } // namespace Detail
} // namespace Parity
