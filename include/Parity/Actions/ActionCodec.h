#ifndef PARITY_ACTIONS_ACTION_CODEC_H
#define PARITY_ACTIONS_ACTION_CODEC_H

#include <Parity/Actions/ActionCodecSchema.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

namespace Parity
{
    struct ActionCodecDiagnostic
    {
        static constexpr std::size_t MaxPathBytes = 256;
        ActionValueKind expected = ActionValueKind::Invalid;
        ActionValueKind actual = ActionValueKind::Invalid;
        std::string_view reason;

        [[nodiscard]] std::string_view Path() const noexcept
        {
            return {path_.data(), pathSize_};
        }

        PARITY_ACTIONS_API void Field(std::string_view name) noexcept;
        PARITY_ACTIONS_API void Index(std::size_t index) noexcept;
        [[nodiscard]] PARITY_ACTIONS_API Error ToError() const;

    private:
        void Prepend(std::string_view prefix, bool field) noexcept;
        std::array<char, MaxPathBytes> path_{};
        std::size_t pathSize_ = 0;
    };

    namespace Detail
    {
        [[nodiscard]] PARITY_ACTIONS_API ActionValueKind
        ValueKind(const ActionValue& value) noexcept;
        [[nodiscard]] PARITY_ACTIONS_API std::optional<ActionValue>
        EncodeActionPath(const std::filesystem::path& value, ActionCodecBudget& budget,
                         bool materialize);

        [[nodiscard]] PARITY_ACTIONS_API std::optional<std::filesystem::path>
        DecodeActionPath(const ActionValue& value, ActionCodecBudget& budget);

        template <bool materialize = true, typename T>
        std::optional<ActionValue> EncodeCodec(const T& value, ActionCodecBudget& budget,
                                               std::size_t depth,
                                               ActionCodecDiagnostic* diagnostic = nullptr)
        {
            using Kind = ActionValueKind;
            constexpr auto kind = CodecKind<T>();
            const auto fail = [&](std::string_view reason) -> std::optional<ActionValue>
            {
                if (diagnostic)
                {
                    diagnostic->expected = kind;
                    diagnostic->actual = kind;
                    diagnostic->reason = reason;
                }
                return std::nullopt;
            };
            if constexpr (kind == Kind::Optional)
            {
                if (value)
                {
                    return EncodeCodec<materialize>(*value, budget, depth, diagnostic);
                }
            }
            if (!budget.Enter(depth))
            {
                return fail("codec_budget");
            }
            if constexpr (kind == Kind::Optional)
            {
                return ActionValue{};
            }
            else if constexpr (kind == Kind::Bool)
            {
                return materialize ? ActionValue{value} : ActionValue{};
            }
            else if constexpr (std::is_integral_v<T>)
            {
                using Number = std::conditional_t<std::is_signed_v<T>, std::int64_t, std::uint64_t>;
                return materialize ? ActionValue{static_cast<Number>(value)} : ActionValue{};
            }
            else if constexpr (std::is_floating_point_v<T>)
            {
                if (std::isfinite(value))
                {
                    return materialize ? ActionValue{static_cast<double>(value)} : ActionValue{};
                }
                return fail("nonfinite_number");
            }
            else if constexpr (kind == Kind::Utf8String)
            {
                if (budget.TakeText(value))
                {
                    return materialize ? ActionValue{value} : ActionValue{};
                }
                return fail("codec_text");
            }
            else if constexpr (kind == Kind::Path)
            {
                auto path = EncodeActionPath(value, budget, materialize);
                return path ? std::move(path) : fail("invalid_path");
            }
            else if constexpr (kind == Kind::Enum)
            {
                const auto& symbols = ActionEnumTraits<T>::Symbols;
                const auto symbol = std::find_if(symbols.begin(), symbols.end(),
                                                 [value](const auto& entry)
                                                 {
                                                     return entry.value == value;
                                                 });
                if (symbol != symbols.end() && budget.TakeText(symbol->name))
                {
                    return materialize ? ActionValue{std::string(symbol->name)} : ActionValue{};
                }
                return fail("invalid_enum_symbol");
            }
            else if constexpr (kind == Kind::List)
            {
                if (!budget.CanEnterChildren(value.size(), depth))
                {
                    return fail("codec_budget");
                }
                using Element = typename ActionElement<T>::Type;
                ActionValue::List list;
                if constexpr (materialize)
                {
                    list.reserve(value.size());
                }
                std::size_t index = 0;
                for (const Element& item : value)
                {
                    auto encoded = EncodeCodec<materialize>(item, budget, depth + 1, diagnostic);
                    if (!encoded)
                    {
                        if (diagnostic)
                        {
                            diagnostic->Index(index);
                        }
                        return std::nullopt;
                    }
                    if constexpr (materialize)
                    {
                        list.push_back(std::move(*encoded));
                    }
                    ++index;
                }
                return ActionValue{std::move(list)};
            }
            else if constexpr (kind == Kind::Record)
            {
                constexpr auto& fields = ActionRecordTraits<T>::Fields;
                constexpr auto size = std::tuple_size_v<std::remove_cvref_t<decltype(fields)>>;
                if (!budget.CanEnterChildren(size, depth))
                {
                    return fail("codec_budget");
                }
                ActionValue::Record record;
                if constexpr (materialize)
                {
                    record.reserve(size);
                }
                const auto add = [&](const auto& field)
                {
                    if (!budget.TakeText(field.name))
                    {
                        (void)fail("codec_text");
                        return false;
                    }
                    auto encoded = EncodeCodec<materialize>(value.*field.member, budget, depth + 1,
                                                            diagnostic);
                    if (!encoded)
                    {
                        if (diagnostic)
                        {
                            diagnostic->Field(field.name);
                        }
                        return false;
                    }
                    if constexpr (materialize)
                    {
                        record.push_back({std::string(field.name), std::move(*encoded)});
                    }
                    return true;
                };
                if (std::apply(
                        [&](const auto&... field)
                        {
                            return (add(field) && ...);
                        },
                        fields))
                {
                    return ActionValue{std::move(record)};
                }
                return std::nullopt;
            }
        }

        template <typename T>
        std::optional<T> DecodeCodec(const ActionValue& value, ActionCodecBudget& budget,
                                     std::size_t depth, ActionCodecDiagnostic* diagnostic = nullptr)
        {
            using Kind = ActionValueKind;
            constexpr auto kind = CodecKind<T>();
            const auto fail = [&](std::string_view reason =
                                      "incompatible_value_type") -> std::optional<T>
            {
                if (diagnostic)
                {
                    diagnostic->expected = kind;
                    diagnostic->actual = ValueKind(value);
                    diagnostic->reason = reason;
                }
                return std::nullopt;
            };
            if constexpr (kind == Kind::Optional)
            {
                if (std::holds_alternative<ActionValue::Null>(value.data))
                {
                    if (!budget.Enter(depth))
                    {
                        return fail("codec_budget");
                    }
                    return std::optional<T>(std::in_place);
                }
                auto decoded =
                    DecodeCodec<typename ActionElement<T>::Type>(value, budget, depth, diagnostic);
                if (decoded)
                {
                    return std::optional<T>(std::in_place, std::move(*decoded));
                }
                return std::nullopt;
            }
            else if (!budget.Enter(depth))
            {
                return fail("codec_budget");
            }
            else if constexpr (kind == Kind::Bool)
            {
                if (const auto* boolean = std::get_if<bool>(&value.data))
                {
                    return *boolean;
                }
                return fail();
            }
            else if constexpr (std::is_integral_v<T>)
            {
                if (const auto* number = std::get_if<std::int64_t>(&value.data);
                    number && std::in_range<T>(*number))
                {
                    return static_cast<T>(*number);
                }
                if (const auto* number = std::get_if<std::uint64_t>(&value.data);
                    number && std::in_range<T>(*number))
                {
                    return static_cast<T>(*number);
                }
                return fail(std::holds_alternative<std::int64_t>(value.data) ||
                                    std::holds_alternative<std::uint64_t>(value.data)
                                ? "numeric_out_of_range"
                                : "incompatible_value_type");
            }
            else if constexpr (std::is_floating_point_v<T>)
            {
                constexpr auto maximum = static_cast<double>((std::numeric_limits<T>::max)());
                if (const auto* number = std::get_if<double>(&value.data);
                    number && std::isfinite(*number) && *number >= -maximum && *number <= maximum)
                {
                    return static_cast<T>(*number);
                }
                return fail(std::holds_alternative<double>(value.data) ? "numeric_out_of_range"
                                                                       : "incompatible_value_type");
            }
            else if constexpr (kind == Kind::Utf8String)
            {
                if (const auto* text = std::get_if<std::string>(&value.data);
                    text && budget.TakeText(*text))
                {
                    return *text;
                }
                return fail(std::holds_alternative<std::string>(value.data)
                                ? "codec_text"
                                : "incompatible_value_type");
            }
            else if constexpr (kind == Kind::Path)
            {
                auto path = DecodeActionPath(value, budget);
                return path ? std::move(path)
                            : fail(std::holds_alternative<std::string>(value.data)
                                       ? "invalid_path"
                                       : "incompatible_value_type");
            }
            else if constexpr (kind == Kind::Enum)
            {
                if (const auto* text = std::get_if<std::string>(&value.data);
                    text && budget.TakeText(*text))
                {
                    const auto& symbols = ActionEnumTraits<T>::Symbols;
                    const auto symbol = std::find_if(symbols.begin(), symbols.end(),
                                                     [&](const auto& entry)
                                                     {
                                                         return entry.name == *text;
                                                     });
                    if (symbol != symbols.end())
                    {
                        return symbol->value;
                    }
                }
                return fail(std::holds_alternative<std::string>(value.data)
                                ? "invalid_enum_symbol"
                                : "incompatible_value_type");
            }
            else if constexpr (kind == Kind::List)
            {
                const auto* list = std::get_if<ActionValue::List>(&value.data);
                if (!list)
                {
                    return fail();
                }
                if (!budget.CanEnterChildren(list->size(), depth))
                {
                    return fail("codec_budget");
                }
                using Element = typename ActionElement<T>::Type;
                T decoded;
                decoded.reserve(list->size());
                for (std::size_t index = 0; index < list->size(); ++index)
                {
                    auto element =
                        DecodeCodec<Element>((*list)[index], budget, depth + 1, diagnostic);
                    if (!element)
                    {
                        if (diagnostic)
                        {
                            diagnostic->Index(index);
                        }
                        return std::nullopt;
                    }
                    decoded.push_back(std::move(*element));
                }
                return decoded;
            }
            else if constexpr (kind == Kind::Record)
            {
                constexpr auto& fields = ActionRecordTraits<T>::Fields;
                constexpr auto size = std::tuple_size_v<std::remove_cvref_t<decltype(fields)>>;
                const auto* record = std::get_if<ActionValue::Record>(&value.data);
                if (!record)
                {
                    return fail();
                }
                if (!budget.CanEnterChildren(record->size(), depth))
                {
                    return fail("codec_budget");
                }
                if (record->size() != size)
                {
                    return fail("record_shape");
                }
                constexpr auto names = std::apply(
                    [](const auto&... field)
                    {
                        return std::array<std::string_view, size>{field.name...};
                    },
                    fields);
                std::array<const ActionValue*, size> values{};
                for (const auto& field : *record)
                {
                    if (!budget.TakeText(field.name))
                    {
                        return fail("codec_text");
                    }
                    const auto expected = std::find(names.begin(), names.end(), field.name);
                    if (expected == names.end())
                    {
                        return fail("unknown_field");
                    }
                    auto& slot = values[static_cast<std::size_t>(expected - names.begin())];
                    if (slot)
                    {
                        if (diagnostic)
                        {
                            diagnostic->Field(*expected);
                        }
                        return fail("duplicate_field");
                    }
                    slot = &field.value;
                }
                // Size equality plus unique known keys guarantees every slot is populated.
                T decoded{};
                std::size_t index = 0;
                const auto read = [&](const auto& field)
                {
                    using Member = typename std::remove_cvref_t<decltype(field)>::Type;
                    auto child =
                        DecodeCodec<Member>(*values[index++], budget, depth + 1, diagnostic);
                    if (!child)
                    {
                        if (diagnostic)
                        {
                            diagnostic->Field(field.name);
                        }
                        return false;
                    }
                    decoded.*field.member = std::move(*child);
                    return true;
                };
                if (std::apply(
                        [&](const auto&... field)
                        {
                            return (read(field) && ...);
                        },
                        fields))
                {
                    return decoded;
                }
                return std::nullopt;
            }
        }
    } // namespace Detail

    template <ActionCodecType T> [[nodiscard]] Result<ActionValue> EncodeActionValue(const T& value)
    {
        return Detail::RunCodec<ActionValue>(
            [&](auto& budget)
            {
                return Detail::EncodeCodec(value, budget, 1);
            });
    }

    template <ActionCodecType T>
    [[nodiscard]] Result<T> DecodeActionValue(const ActionValue& value,
                                              ActionCodecDiagnostic* diagnostic = nullptr)
    {
        if (diagnostic)
        {
            *diagnostic = {};
        }
        return Detail::RunCodec<T>(
            [&](auto& budget)
            {
                return Detail::DecodeCodec<T>(value, budget, 1, diagnostic);
            });
    }
} // namespace Parity

#endif
