#include "CliInput.h"

#include <Parity/Application/Application.h>
#include <Parity/Core/Detail/Utf8.h>

#include <algorithm>
#include <array>
#include <string>
#include <utility>

namespace Parity::Cli::Detail
{
    namespace
    {
        using Parity::Detail::ActionCodecBudget;

        constexpr std::string_view revisionOption = "parity-if-revision";
        constexpr std::string_view jsonOption = "parity-args-json";

        bool IsOptionName(std::string_view name) noexcept
        {
            const auto first = [](char c)
            {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
            };
            return !name.empty() && first(name.front()) &&
                   std::ranges::all_of(name.substr(1),
                                       [&](char c)
                                       {
                                           return first(c) || (c >= '0' && c <= '9') || c == '-';
                                       });
        }

        bool IsReserved(std::string_view name) noexcept
        {
            return name == "help" || name == "version" || name == "headless" ||
                   name == "interactive" || name.starts_with("parity-");
        }

        struct Option
        {
            std::string_view name;
            std::string_view value;
            std::size_t index;
            std::size_t valueIndex;
        };

        Result<Option> ReadOption(std::span<const std::string_view> tokens, std::size_t& next)
        {
            const auto index = next++;
            auto option = tokens[index];
            if (!option.starts_with("--"))
            {
                return Result<Option>::Failure(
                    InputError("cli_expected_option", "Expected a named option or --", index));
            }
            option.remove_prefix(2);
            const auto split = option.find('=');
            const auto name = option.substr(0, split);
            if (!IsOptionName(name))
            {
                return Result<Option>::Failure(
                    InputError("cli_invalid_option", "Invalid option name", index));
            }
            if (IsReserved(name) && name != revisionOption && name != jsonOption)
            {
                return Result<Option>::Failure(InputError(
                    "cli_reserved_option", "Reserved CLI option in an invocation", index));
            }
            if (split != std::string_view::npos)
            {
                return Result<Option>::Success(
                    Option{name, option.substr(split + 1), index, index});
            }
            if (next == tokens.size() || tokens[next].starts_with("--"))
            {
                return Result<Option>::Failure(
                    InputError("cli_missing_value", "Missing option value", index));
            }
            const auto valueIndex = next++;
            return Result<Option>::Success(Option{name, tokens[valueIndex], index, valueIndex});
        }

        template <typename T> std::optional<ActionValue> NumericValue(std::string_view text)
        {
            const auto value = ReadNumber<T>(text);
            if (value)
            {
                return ActionValue{*value};
            }
            return std::nullopt;
        }

        ActionValueKind ScalarKind(const ActionArgumentSchema& schema) noexcept
        {
            if (schema.kind != ActionValueKind::Optional)
            {
                return schema.kind;
            }
            return schema.typeDetails && schema.typeDetails->children.size() == 1
                       ? schema.typeDetails->children.front().kind
                       : ActionValueKind::Invalid;
        }

        std::optional<ActionValue> ReadScalar(ActionValueKind kind, std::string_view text)
        {
            switch (kind)
            {
            case ActionValueKind::Bool:
                if (text == "true" || text == "false")
                {
                    return ActionValue{text == "true"};
                }
                return std::nullopt;
            case ActionValueKind::Int8:
            case ActionValueKind::Int16:
            case ActionValueKind::Int32:
            case ActionValueKind::Int64:
                return NumericValue<std::int64_t>(text);
            case ActionValueKind::UInt8:
            case ActionValueKind::UInt16:
            case ActionValueKind::UInt32:
            case ActionValueKind::UInt64:
                return NumericValue<std::uint64_t>(text);
            case ActionValueKind::Float32:
            case ActionValueKind::Float64:
                return NumericValue<double>(text);
            case ActionValueKind::Utf8String:
            case ActionValueKind::Path:
            case ActionValueKind::Enum:
                return ActionValue{std::string(text)};
            default:
                return std::nullopt;
            }
        }

        Result<void> AppendScalar(ActionValue::Record& record, const ActionArgumentSchema& schema,
                                  std::string_view text, std::size_t token,
                                  ActionCodecBudget& budget)
        {
            if (std::ranges::find(record, schema.name, &ActionValueField::name) != record.end())
            {
                return Result<void>::Failure(
                    InputError("cli_duplicate_argument", "Duplicate argument", token));
            }
            const auto kind = ScalarKind(schema);
            if (kind == ActionValueKind::Record || kind == ActionValueKind::List)
            {
                return Result<void>::Failure(
                    InputError("cli_structured_argument",
                               "Compound arguments require --parity-args-json", token));
            }
            const bool isText = kind == ActionValueKind::Utf8String ||
                                kind == ActionValueKind::Path || kind == ActionValueKind::Enum;
            if (!budget.Enter(1) || !budget.TakeText(schema.name) ||
                (isText && !budget.TakeText(text)))
            {
                return Result<void>::Failure(
                    InputError("cli_codec_budget", "Argument exceeds the codec budget", token));
            }
            auto value = ReadScalar(kind, text);
            if (!value)
            {
                return Result<void>::Failure(
                    InputError("cli_invalid_scalar", "Invalid scalar argument", token));
            }
            record.push_back({schema.name, std::move(*value)});
            return Result<void>::Success();
        }

        Result<void> CompleteArguments(const ActionDescriptor& descriptor,
                                       ActionValue::Record& record, ActionCodecBudget& budget)
        {
            for (const auto& schema : descriptor.arguments)
            {
                if (std::ranges::find(record, schema.name, &ActionValueField::name) != record.end())
                {
                    continue;
                }
                const auto name =
                    schema.name.size() <= ActionId::MaxLength && IsOptionName(schema.name)
                        ? std::optional<std::string_view>(schema.name)
                        : std::nullopt;
                if (schema.kind != ActionValueKind::Optional)
                {
                    return Result<void>::Failure({ErrorCode::InvalidArguments,
                                                  "Missing required argument", name,
                                                  "cli_missing_argument"});
                }
                if (!budget.Enter(1) || !budget.TakeText(schema.name))
                {
                    return Result<void>::Failure({ErrorCode::InvalidArguments,
                                                  "Argument budget exceeded", name,
                                                  "cli_codec_budget"});
                }
                record.push_back({schema.name, ActionValue{}});
            }
            return Result<void>::Success();
        }
    } // namespace

    Error InputError(std::string_view reason, std::string_view message, std::size_t token)
    {
        std::array<char, 24> index{};
        const auto written = std::to_chars(index.data(), index.data() + index.size(), token + 1);
        return {
            ErrorCode::InvalidArguments, message,
            std::string_view(index.data(), static_cast<std::size_t>(written.ptr - index.data())),
            reason};
    }

    bool CanUsePosition(const ActionArgumentSchema& argument) noexcept
    {
        const auto kind = ScalarKind(argument);
        return kind != ActionValueKind::Record && kind != ActionValueKind::List;
    }

    bool CanUseNamedOption(const ActionArgumentSchema& argument) noexcept
    {
        return CanUsePosition(argument) && IsOptionName(argument.name) &&
               !IsReserved(argument.name);
    }

    Result<CommandPath> ParsePath(std::span<const std::string_view> tokens)
    {
        using Out = Result<CommandPath>;
        if (tokens.empty() || tokens.size() > ApplicationArgumentLimits::Count)
        {
            return Out::Failure({ErrorCode::InvalidArguments,
                                 "Invalid command token count",
                                 {},
                                 "cli_token_count"});
        }
        auto remaining = ApplicationArgumentLimits::TotalBytes;
        for (std::size_t i = 0; i < tokens.size(); ++i)
        {
            const auto token = tokens[i];
            if (token.size() > ApplicationArgumentLimits::BytesPerArgument ||
                token.size() > remaining)
            {
                return Out::Failure(
                    InputError("cli_token_bytes", "Command input exceeds its byte limit", i));
            }
            if (token.find('\0') != std::string_view::npos || !Parity::Detail::IsValidUtf8(token))
            {
                return Out::Failure(
                    InputError("cli_token_text", "Expected UTF-8 command input", i));
            }
            remaining -= token.size();
        }

        std::array<char, ActionId::MaxLength> path{};
        std::size_t size = 0;
        std::size_t words = 0;
        for (; words < tokens.size() && !tokens[words].starts_with("--"); ++words)
        {
            const auto word = tokens[words];
            const auto separator = words == 0 ? 0U : 1U;
            if (word.empty() || word.find('.') != std::string_view::npos ||
                separator + word.size() > path.size() - size)
            {
                return Out::Failure(InputError("cli_command_path", "Invalid command path", words));
            }
            if (separator != 0)
            {
                path[size++] = '.';
            }
            std::ranges::copy(word, path.data() + size);
            size += word.size();
        }
        auto id = ActionId::Parse(std::string_view(path.data(), size));
        if (!id)
        {
            const auto& error = id.GetError();
            return Out::Failure(
                error.Code() == ErrorCode::InvalidArguments
                    ? InputError("cli_command_path", "Expected a qualified command path", 0)
                    : error);
        }
        return Out::Success(CommandPath{std::move(id).TakeValue(), words});
    }

    Result<Arguments> ParseArguments(const ActionDescriptor& descriptor,
                                     std::span<const std::string_view> tokens, std::size_t words)
    {
        using Out = Result<Arguments>;
        Arguments arguments{};
        bool json = false;
        ActionCodecBudget budget;
        if (!budget.Enter(0))
        {
            return Out::Failure(Error::Builtin(ErrorCode::InternalError));
        }
        for (auto next = words; next < tokens.size();)
        {
            if (tokens[next] == "--")
            {
                if (json || !arguments.values.empty())
                {
                    return Out::Failure(
                        InputError("cli_mixed_arguments", "Choose one argument form", next));
                }
                for (std::size_t field = 0; ++next < tokens.size(); ++field)
                {
                    if (field >= descriptor.arguments.size())
                    {
                        return Out::Failure(InputError("cli_extra_argument",
                                                       "Unexpected positional argument", next));
                    }
                    const auto added = AppendScalar(arguments.values, descriptor.arguments[field],
                                                    tokens[next], next, budget);
                    if (!added)
                    {
                        return Out::Failure(added.GetError());
                    }
                }
                break;
            }

            const auto option = ReadOption(tokens, next);
            if (!option)
            {
                return Out::Failure(option.GetError());
            }
            if (option->name == revisionOption)
            {
                if (arguments.expectedRevision)
                {
                    return Out::Failure(InputError("cli_duplicate_option",
                                                   "Repeated revision option", option->index));
                }
                arguments.expectedRevision = ReadNumber<std::uint64_t>(option->value);
                if (!arguments.expectedRevision)
                {
                    return Out::Failure(InputError("cli_invalid_revision",
                                                   "Expected an unsigned revision",
                                                   option->valueIndex));
                }
                continue;
            }
            if (option->name == jsonOption)
            {
                if (json)
                {
                    return Out::Failure(InputError("cli_duplicate_option",
                                                   "Repeated JSON argument option", option->index));
                }
                if (!arguments.values.empty())
                {
                    return Out::Failure(InputError("cli_mixed_arguments",
                                                   "Choose one argument form", option->index));
                }
                auto parsed = ParseJsonArguments(option->value, option->valueIndex, budget);
                if (!parsed)
                {
                    return Out::Failure(parsed.GetError());
                }
                arguments.values = std::move(parsed).TakeValue();
                for (const auto& field : arguments.values)
                {
                    if (std::ranges::find(descriptor.arguments, field.name,
                                          &ActionArgumentSchema::name) ==
                        descriptor.arguments.end())
                    {
                        return Out::Failure(InputError(
                            "cli_unknown_argument", "Unknown JSON argument", option->valueIndex));
                    }
                }
                json = true;
                continue;
            }
            if (json)
            {
                return Out::Failure(
                    InputError("cli_mixed_arguments", "Choose one argument form", option->index));
            }
            const auto schema =
                std::ranges::find(descriptor.arguments, option->name, &ActionArgumentSchema::name);
            if (schema == descriptor.arguments.end())
            {
                return Out::Failure(
                    InputError("cli_unknown_argument", "Unknown named argument", option->index));
            }
            const auto added =
                AppendScalar(arguments.values, *schema, option->value, option->valueIndex, budget);
            if (!added)
            {
                return Out::Failure(added.GetError());
            }
        }
        const auto complete = CompleteArguments(descriptor, arguments.values, budget);
        return complete ? Out::Success(std::move(arguments)) : Out::Failure(complete.GetError());
    }
} // namespace Parity::Cli::Detail
