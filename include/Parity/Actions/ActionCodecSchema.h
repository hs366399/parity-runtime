#ifndef PARITY_ACTIONS_ACTION_CODEC_SCHEMA_H
#define PARITY_ACTIONS_ACTION_CODEC_SCHEMA_H

#include <Parity/Actions/ActionDescriptor.h>
#include <Parity/Actions/ActionValue.h>
#include <Parity/Actions/Export.h>
#include <Parity/Core/Detail/Utf8.h>
#include <Parity/Core/Result.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace Parity
{
    template <typename E> struct ActionEnumSymbol
    {
        std::string_view name;
        E value;
    };

    template <typename Owner, typename Value> struct ActionMember
    {
        using Record = Owner;
        using Type = Value;

        std::string_view name;
        Value Owner::* member;
    };

    // Specialize explicitly with a constexpr qualified Id and Symbols array or Fields tuple.
    // Records are owning value types with default construction and assignable named members.
    template <typename E> struct ActionEnumTraits;
    template <typename T> struct ActionRecordTraits;

    namespace Detail
    {
        template <typename T> struct ActionElement
        {
            static constexpr auto Kind = ActionValueKind::Invalid;
        };

        template <typename T> struct ActionElement<std::optional<T>>
        {
            static constexpr auto Kind = ActionValueKind::Optional;
            using Type = T;
        };

        template <typename T> struct ActionElement<std::vector<T>>
        {
            static constexpr auto Kind = ActionValueKind::List;
            using Type = T;
        };

        template <typename T> inline constexpr auto ScalarKind = ActionValueKind::Invalid;
        template <> inline constexpr auto ScalarKind<bool> = ActionValueKind::Bool;
        template <> inline constexpr auto ScalarKind<std::int8_t> = ActionValueKind::Int8;
        template <> inline constexpr auto ScalarKind<std::uint8_t> = ActionValueKind::UInt8;
        template <> inline constexpr auto ScalarKind<std::int16_t> = ActionValueKind::Int16;
        template <> inline constexpr auto ScalarKind<std::uint16_t> = ActionValueKind::UInt16;
        template <> inline constexpr auto ScalarKind<std::int32_t> = ActionValueKind::Int32;
        template <> inline constexpr auto ScalarKind<std::uint32_t> = ActionValueKind::UInt32;
        template <> inline constexpr auto ScalarKind<std::int64_t> = ActionValueKind::Int64;
        template <> inline constexpr auto ScalarKind<std::uint64_t> = ActionValueKind::UInt64;
        template <> inline constexpr auto ScalarKind<float> = ActionValueKind::Float32;
        template <> inline constexpr auto ScalarKind<double> = ActionValueKind::Float64;
        template <> inline constexpr auto ScalarKind<std::string> = ActionValueKind::Utf8String;
        template <> inline constexpr auto ScalarKind<std::filesystem::path> = ActionValueKind::Path;

        template <typename T> consteval ActionValueKind CodecKind()
        {
            if constexpr (ScalarKind<T> != ActionValueKind::Invalid)
            {
                return ScalarKind<T>;
            }
            else if constexpr (std::is_enum_v<T> && requires {
                                   ActionEnumTraits<T>::Id;
                                   ActionEnumTraits<T>::Symbols;
                               })
            {
                return ActionValueKind::Enum;
            }
            else if constexpr (std::is_class_v<T> && requires {
                                   ActionRecordTraits<T>::Id;
                                   ActionRecordTraits<T>::Fields;
                               })
            {
                return ActionValueKind::Record;
            }
            else
            {
                return ActionElement<T>::Kind;
            }
        }

        template <std::size_t Size>
        constexpr bool ValidNames(const std::array<std::string_view, Size>& names)
        {
            for (std::size_t i = 0; i < names.size(); ++i)
            {
                const auto name = names[i];
                if (name.empty() || name.find('\0') != std::string_view::npos || !IsValidUtf8(name))
                {
                    return false;
                }
                for (std::size_t earlier = 0; earlier < i; ++earlier)
                {
                    if (names[earlier] == name)
                    {
                        return false;
                    }
                }
            }
            return true;
        }

        template <typename L, typename R> constexpr bool SameMember(const L& left, const R& right)
        {
            if constexpr (std::is_same_v<decltype(left.member), decltype(right.member)>)
            {
                return left.member == right.member;
            }
            return false;
        }

        template <std::size_t I, typename Tuple, std::size_t... J>
        consteval bool UniqueMember(const Tuple& fields, std::index_sequence<J...>)
        {
            return ((!SameMember(std::get<I>(fields), std::get<I + 1 + J>(fields))) && ...);
        }

        template <typename Tuple, std::size_t... I>
        consteval bool UniqueMembers(const Tuple& fields, std::index_sequence<I...>)
        {
            return (UniqueMember<I>(fields, std::make_index_sequence<sizeof...(I) - I - 1>{}) &&
                    ...);
        }

        template <typename T, std::size_t Depth = 1> consteval bool SupportsCodec()
        {
            using Kind = ActionValueKind;
            constexpr auto kind = CodecKind<T>();
            if constexpr (Depth > ActionCodecLimits::MaxDepth || kind == Kind::Invalid)
            {
                return false;
            }
            else if constexpr (kind == Kind::Optional || kind == Kind::List)
            {
                using Element = typename ActionElement<T>::Type;
                return (kind != Kind::Optional || CodecKind<Element>() != Kind::Optional) &&
                       SupportsCodec<Element, Depth + 1>();
            }
            else if constexpr (kind == Kind::Enum)
            {
                constexpr auto& symbols = ActionEnumTraits<T>::Symbols;
                constexpr auto size = symbols.size();
                if (!std::is_same_v<decltype(symbols[0].value), T> || size == 0 ||
                    size > ActionCodecLimits::MaxEntries ||
                    !IsQualifiedActionId(ActionEnumTraits<T>::Id, 64, false))
                {
                    return false;
                }
                std::array<std::string_view, size> names{};
                for (std::size_t i = 0; i < size; ++i)
                {
                    names[i] = symbols[i].name;
                    for (std::size_t earlier = 0; earlier < i; ++earlier)
                    {
                        if (symbols[earlier].value == symbols[i].value)
                        {
                            return false;
                        }
                    }
                }
                return ValidNames(names);
            }
            else if constexpr (kind == Kind::Record)
            {
                constexpr auto& fields = ActionRecordTraits<T>::Fields;
                constexpr auto size = std::tuple_size_v<std::remove_cvref_t<decltype(fields)>>;
                if constexpr (size > ActionCodecLimits::MaxEntries ||
                              !std::is_default_constructible_v<T> ||
                              !std::is_move_constructible_v<T>)
                {
                    return false;
                }
                else
                {
                    return IsQualifiedActionId(ActionRecordTraits<T>::Id, 64, false) &&
                           UniqueMembers(fields, std::make_index_sequence<size>{}) &&
                           std::apply(
                               []<typename... F>(const F&... field)
                               {
                                   return ValidNames(
                                              std::array<std::string_view, size>{field.name...}) &&
                                          ((std::is_same_v<T, typename F::Record> && field.member &&
                                            std::is_move_assignable_v<typename F::Type> &&
                                            SupportsCodec<typename F::Type, Depth + 1>()) &&
                                           ...);
                               },
                               fields);
                }
            }
            else
            {
                return true;
            }
        }

        class ActionCodecBudget
        {
        public:
            [[nodiscard]] bool Enter(std::size_t depth) noexcept
            {
                if (depth > ActionCodecLimits::MaxDepth || nodes_ == 0)
                {
                    return false;
                }
                --nodes_;
                return true;
            }

            [[nodiscard]] bool CanEnterChildren(std::size_t size, std::size_t depth) const noexcept
            {
                return size <= ActionCodecLimits::MaxEntries && size <= nodes_ &&
                       (size == 0 || depth < ActionCodecLimits::MaxDepth);
            }

            [[nodiscard]] bool CanTakeText(std::size_t size) const noexcept
            {
                return size <= textBytes_;
            }

            [[nodiscard]] PARITY_ACTIONS_API bool TakeText(std::string_view text) noexcept;

        private:
            std::size_t nodes_ = ActionCodecLimits::MaxNodes;
            std::size_t textBytes_ = ActionCodecLimits::MaxTextBytes;
        };

        template <typename T>
        std::optional<ActionTypeSchema> DescribeCodec(ActionCodecBudget& budget, std::size_t depth)
        {
            using Kind = ActionValueKind;
            constexpr auto kind = CodecKind<T>();
            if (!budget.Enter(depth))
            {
                return std::nullopt;
            }
            ActionTypeSchema schema{kind};
            if constexpr (kind == Kind::Optional || kind == Kind::List)
            {
                auto child = DescribeCodec<typename ActionElement<T>::Type>(budget, depth + 1);
                if (!child)
                {
                    return std::nullopt;
                }
                schema.children.push_back(std::move(*child));
            }
            else if constexpr (kind == Kind::Enum)
            {
                if (!budget.TakeText(ActionEnumTraits<T>::Id))
                {
                    return std::nullopt;
                }
                schema.typeId = ActionEnumTraits<T>::Id;
                for (const auto& symbol : ActionEnumTraits<T>::Symbols)
                {
                    if (!budget.TakeText(symbol.name))
                    {
                        return std::nullopt;
                    }
                    schema.names.emplace_back(symbol.name);
                }
            }
            else if constexpr (kind == Kind::Record)
            {
                if (!budget.TakeText(ActionRecordTraits<T>::Id))
                {
                    return std::nullopt;
                }
                schema.typeId = ActionRecordTraits<T>::Id;
                const auto add = [&](const auto& field)
                {
                    if (!budget.TakeText(field.name))
                    {
                        return false;
                    }
                    using Member = typename std::remove_cvref_t<decltype(field)>::Type;
                    auto child = DescribeCodec<Member>(budget, depth + 1);
                    if (!child)
                    {
                        return false;
                    }
                    schema.names.emplace_back(field.name);
                    schema.children.push_back(std::move(*child));
                    return true;
                };
                if (!std::apply(
                        [&](const auto&... fields)
                        {
                            return (add(fields) && ...);
                        },
                        ActionRecordTraits<T>::Fields))
                {
                    return std::nullopt;
                }
            }
            return schema;
        }

        template <typename T>
        bool MatchesCodec(ActionValueKind kind, const std::optional<ActionTypeSchema>& details)
        {
            using Kind = ActionValueKind;
            if constexpr (std::is_void_v<T>)
            {
                return kind == Kind::Void && !details;
            }
            else if constexpr (SupportsCodec<T>())
            {
                constexpr auto expected = CodecKind<T>();
                if (kind != expected)
                {
                    return false;
                }
                if constexpr (ScalarKind<T> != Kind::Invalid)
                {
                    return !details;
                }
                else
                {
                    if (!details || details->kind != expected)
                    {
                        return false;
                    }
                    ActionCodecBudget budget;
                    const auto schema = DescribeCodec<T>(budget, 1);
                    return schema && *schema == *details;
                }
            }
            else
            {
                return false;
            }
        }

        template <typename T, typename Convert> Result<T> RunCodec(Convert convert)
        {
            try
            {
                ActionCodecBudget budget;
                if (auto result = convert(budget))
                {
                    return Result<T>::Success(std::move(*result));
                }
                return Result<T>::Failure({ErrorCode::InvalidArguments, {}, {}});
            }
            catch (const std::bad_alloc&)
            {
                return Result<T>::Failure({ErrorCode::Unavailable, {}, {}});
            }
            catch (const std::filesystem::filesystem_error&)
            {
                return Result<T>::Failure({ErrorCode::InvalidArguments, {}, {}});
            }
            catch (...)
            {
                return Result<T>::Failure({ErrorCode::InternalError, {}, {}});
            }
        }
    } // namespace Detail

    template <typename T>
    concept ActionCodecType = Detail::SupportsCodec<T>();

    template <ActionCodecType T> [[nodiscard]] Result<ActionTypeSchema> DescribeActionType()
    {
        return Detail::RunCodec<ActionTypeSchema>(
            [](auto& budget)
            {
                return Detail::DescribeCodec<T>(budget, 1);
            });
    }
} // namespace Parity

#endif
