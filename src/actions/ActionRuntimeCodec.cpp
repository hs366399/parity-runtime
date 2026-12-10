#include "ActionRuntimeCodec.h"

#include <Parity/Core/Detail/Utf8.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <span>

namespace Parity
{
    namespace
    {
        enum class Tag : std::uint8_t
        {
            Null,
            False,
            True,
            Signed,
            Unsigned,
            Float,
            Text,
            List,
            Record,
        };

        struct Writer
        {
            explicit Writer(std::span<char> output) noexcept : bytes(output)
            {
            }

            [[nodiscard]] bool Byte(std::uint8_t value)
            {
                if (size == bytes.size())
                {
                    overflow = true;
                    return false;
                }
                bytes[size++] = static_cast<char>(value);
                return true;
            }

            [[nodiscard]] bool Word(std::uint64_t value)
            {
                for (unsigned shift = 0; shift < 64; shift += 8)
                {
                    if (!Byte(static_cast<std::uint8_t>(value >> shift)))
                    {
                        return false;
                    }
                }
                return true;
            }

            [[nodiscard]] bool Text(std::string_view text)
            {
                if (text.size() > bytes.size() - size)
                {
                    overflow = true;
                    return false;
                }
                if (!Detail::IsValidUtf8(text) || !Word(text.size()) ||
                    text.size() > bytes.size() - size)
                {
                    overflow |= text.size() > bytes.size() - size;
                    return false;
                }
                if (!text.empty())
                {
                    std::ranges::copy(text, bytes.data() + size);
                }
                size += text.size();
                return true;
            }

            [[nodiscard]] bool Record(const ActionValue::Record& record, std::size_t depth)
            {
                if (depth > ActionCodecLimits::MaxDepth ||
                    record.size() > ActionCodecLimits::MaxEntries ||
                    !Byte(static_cast<std::uint8_t>(Tag::Record)) || !Word(record.size()))
                {
                    return false;
                }
                std::array<const ActionValueField*, ActionCodecLimits::MaxEntries> ordered;
                std::size_t count = 0;
                auto remaining = bytes.size() - size;
                for (const auto& field : record)
                {
                    constexpr std::size_t lengthBytes = sizeof(std::uint64_t);
                    if (remaining < lengthBytes || field.name.size() > remaining - lengthBytes)
                    {
                        overflow = true;
                        return false;
                    }
                    remaining -= lengthBytes + field.name.size();
                    ordered[count++] = &field;
                }
                auto keys = std::span(ordered).first(count);
                std::ranges::sort(keys, {},
                                  [](const auto* field) -> std::string_view
                                  {
                                      return field->name;
                                  });
                const ActionValueField* previous = nullptr;
                for (const auto* field : keys)
                {
                    if ((previous && previous->name == field->name) || !Text(field->name) ||
                        !Value(field->value, depth + 1))
                    {
                        return false;
                    }
                    previous = field;
                }
                return true;
            }

            [[nodiscard]] bool Value(const ActionValue& value, std::size_t depth)
            {
                if (depth > ActionCodecLimits::MaxDepth || value.data.valueless_by_exception())
                {
                    return false;
                }
                const auto tag = [&](Tag kind)
                {
                    return Byte(static_cast<std::uint8_t>(kind));
                };
                return std::visit(
                    [&]<typename T>(const T& active)
                    {
                        if constexpr (std::is_same_v<T, ActionValue::Null>)
                        {
                            return tag(Tag::Null);
                        }
                        else if constexpr (std::is_same_v<T, bool>)
                        {
                            return tag(active ? Tag::True : Tag::False);
                        }
                        else if constexpr (std::is_same_v<T, std::int64_t>)
                        {
                            return tag(Tag::Signed) && Word(std::bit_cast<std::uint64_t>(active));
                        }
                        else if constexpr (std::is_same_v<T, std::uint64_t>)
                        {
                            return tag(Tag::Unsigned) && Word(active);
                        }
                        else if constexpr (std::is_same_v<T, double>)
                        {
                            return std::isfinite(active) && tag(Tag::Float) &&
                                   Word(std::bit_cast<std::uint64_t>(active));
                        }
                        else if constexpr (std::is_same_v<T, std::string>)
                        {
                            return tag(Tag::Text) && Text(active);
                        }
                        else if constexpr (std::is_same_v<T, ActionValue::List>)
                        {
                            if (active.size() > ActionCodecLimits::MaxEntries || !tag(Tag::List) ||
                                !Word(active.size()))
                            {
                                return false;
                            }
                            return std::ranges::all_of(active,
                                                       [&](const auto& item)
                                                       {
                                                           return Value(item, depth + 1);
                                                       });
                        }
                        else
                        {
                            return Record(active, depth);
                        }
                    },
                    value.data);
            }

            std::span<char> bytes;
            std::size_t size = 0;
            bool overflow = false;
        };

        struct Reader
        {
            [[nodiscard]] bool Byte(std::uint8_t& value)
            {
                if (bytes.empty())
                {
                    return false;
                }
                value = static_cast<std::uint8_t>(bytes.front());
                bytes.remove_prefix(1);
                return true;
            }

            [[nodiscard]] bool Word(std::uint64_t& value)
            {
                if (bytes.size() < 8)
                {
                    return false;
                }
                value = 0;
                for (unsigned i = 0; i < 8; ++i)
                {
                    value |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(bytes[i]))
                             << (8 * i);
                }
                bytes.remove_prefix(8);
                return true;
            }

            [[nodiscard]] bool Text(std::string& value)
            {
                std::uint64_t length;
                if (!Word(length) || length > bytes.size())
                {
                    return false;
                }
                const auto text = bytes.substr(0, static_cast<std::size_t>(length));
                if (!Detail::IsValidUtf8(text))
                {
                    return false;
                }
                value.assign(text);
                bytes.remove_prefix(text.size());
                return true;
            }

            [[nodiscard]] bool Sequence(Tag kind, ActionValue& value, std::size_t depth)
            {
                std::uint64_t count;
                if (!Word(count) || count > ActionCodecLimits::MaxEntries || count > bytes.size())
                {
                    return false;
                }
                if (kind == Tag::List)
                {
                    auto& list = value.data.emplace<ActionValue::List>();
                    list.resize(static_cast<std::size_t>(count));
                    return std::ranges::all_of(list,
                                               [&](auto& item)
                                               {
                                                   return Value(item, depth + 1);
                                               });
                }
                auto& record = value.data.emplace<ActionValue::Record>();
                record.resize(static_cast<std::size_t>(count));
                const ActionValueField* previous = nullptr;
                for (auto& field : record)
                {
                    if (!Text(field.name) || (previous && previous->name >= field.name) ||
                        !Value(field.value, depth + 1))
                    {
                        return false;
                    }
                    previous = &field;
                }
                return true;
            }

            [[nodiscard]] bool Value(ActionValue& value, std::size_t depth)
            {
                std::uint8_t raw;
                if (depth > ActionCodecLimits::MaxDepth || !Byte(raw))
                {
                    return false;
                }
                const auto kind = static_cast<Tag>(raw);
                std::uint64_t word;
                switch (kind)
                {
                case Tag::Null:
                    value.data = ActionValue::Null{};
                    return true;
                case Tag::False:
                case Tag::True:
                    value.data = kind == Tag::True;
                    return true;
                case Tag::Signed:
                    if (!Word(word))
                    {
                        return false;
                    }
                    value.data = std::bit_cast<std::int64_t>(word);
                    return true;
                case Tag::Unsigned:
                    return Word(value.data.emplace<std::uint64_t>());
                case Tag::Float:
                    if (!Word(word))
                    {
                        return false;
                    }
                    value.data = std::bit_cast<double>(word);
                    return std::isfinite(std::get<double>(value.data));
                case Tag::Text:
                    return Text(value.data.emplace<std::string>());
                case Tag::List:
                case Tag::Record:
                    return Sequence(kind, value, depth);
                }
                return false;
            }

            std::string_view bytes;
        };

        Error MissingOutcome()
        {
            return Error::Builtin(ErrorCode::Unavailable, ErrorReason::OutcomeUnavailable);
        }
    } // namespace

    Result<void> Detail::EncodeInvocationArguments(std::uint64_t incarnation,
                                                   std::optional<std::uint64_t> revision,
                                                   const ActionValue::Record& arguments,
                                                   CanonicalArguments& encoded)
    {
        Writer writer(encoded.bytes);
        if (writer.Word(incarnation) && writer.Byte(revision ? 1 : 0) &&
            (!revision || writer.Word(*revision)) && writer.Record(arguments, 0))
        {
            encoded.size = writer.size;
            return Result<void>::Success();
        }
        if (writer.overflow)
        {
            return Result<void>::Failure(
                Error::Builtin(ErrorCode::InvalidArguments, ErrorReason::PayloadTooLarge));
        }
        return Result<void>::Failure({ErrorCode::InvalidArguments,
                                      "Invalid canonical input",
                                      {},
                                      "invalid_canonical_input"});
    }

    InvocationOutcome Detail::EncodeInvocationOutcome(const ActionInvocationResult& outcome)
    {
        std::array<char, InvocationLedger::OutcomeBytes> bytes;
        Writer writer(bytes);
        const auto flags =
            static_cast<std::uint8_t>(outcome.revision ? (outcome.changed ? 3 : 1) : 0);
        if (!writer.Byte(flags) || (outcome.revision && !writer.Word(*outcome.revision)) ||
            !writer.Value(outcome.value, 1))
        {
            return InvocationOutcome::Failure(MissingOutcome());
        }
        return InvocationOutcome::Success(std::string(bytes.data(), writer.size));
    }

    Result<ActionInvocationResult> ReadActionInvocation(const InvocationReplay& outcome)
    {
        using Out = Result<ActionInvocationResult>;
        if (!outcome)
        {
            return Out::Failure(MissingOutcome());
        }
        if (const auto* error = outcome->TryError())
        {
            return Out::Failure(*error);
        }
        return Detail::GuardResult(
            [&]
            {
                Reader reader{*outcome->TryValue()};
                std::uint8_t flags;
                if (reader.bytes.size() > InvocationLedger::OutcomeBytes || !reader.Byte(flags) ||
                    (flags != 0 && flags != 1 && flags != 3))
                {
                    return Out::Failure(MissingOutcome());
                }
                ActionInvocationResult decoded;
                if (flags && !reader.Word(decoded.revision.emplace()))
                {
                    return Out::Failure(MissingOutcome());
                }
                decoded.changed = flags == 3;
                if (!reader.Value(decoded.value, 1) || !reader.bytes.empty())
                {
                    return Out::Failure(MissingOutcome());
                }
                return Out::Success(std::move(decoded));
            });
    }
} // namespace Parity
