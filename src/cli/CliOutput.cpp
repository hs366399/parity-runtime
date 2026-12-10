#include "CliOutput.h"

#include <Parity/Actions/ActionCodecSchema.h>
#include <Parity/Core/Detail/Utf8.h>

#include <algorithm>
#include <cmath>
#include <string_view>

namespace Parity::Cli
{
    namespace
    {
        constexpr std::string_view PublicReasons[]{"action_denied",
                                                   "approval_required",
                                                   "argument_out_of_range",
                                                   "busy",
                                                   "dispatcher_closed",
                                                   "empty_path",
                                                   "file_extension_not_allowed",
                                                   "incompatible_value_type",
                                                   "invalid_enum_symbol",
                                                   "missing_field",
                                                   "nested_call",
                                                   "numeric_out_of_range",
                                                   "payload_too_large",
                                                   "queue_full",
                                                   "record_shape",
                                                   "revision_unavailable",
                                                   "stale_revision",
                                                   "unknown_field"};

        constexpr std::string_view InputReasons[]{"cli_codec_budget",        "cli_command_path",
                                                  "cli_duplicate_argument",  "cli_duplicate_option",
                                                  "cli_expected_option",     "cli_extra_argument",
                                                  "cli_invalid_option",      "cli_invalid_revision",
                                                  "cli_invalid_scalar",      "cli_json",
                                                  "cli_json_number",         "cli_json_object",
                                                  "cli_missing_argument",    "cli_missing_value",
                                                  "cli_mixed_arguments",     "cli_reserved_option",
                                                  "cli_structured_argument", "cli_token_bytes",
                                                  "cli_token_count",         "cli_token_text",
                                                  "cli_unknown_argument",    "cli_usage",
                                                  "cli_line_bytes",          "cli_line_quote"};

        std::string_view CodeName(ErrorCode code) noexcept
        {
            switch (code)
            {
            case ErrorCode::InvalidArguments:
                return "invalid_arguments";
            case ErrorCode::NotFound:
                return "not_found";
            case ErrorCode::Unavailable:
                return "unavailable";
            case ErrorCode::PermissionDenied:
                return "permission_denied";
            case ErrorCode::Conflict:
                return "conflict";
            case ErrorCode::Cancelled:
                return "cancelled";
            case ErrorCode::Timeout:
                return "timeout";
            case ErrorCode::IoError:
                return "io_error";
            default:
                return "internal_error";
            }
        }

        Result<std::string> OutputUnavailable()
        {
            return Result<std::string>::Failure(
                Error::Builtin(ErrorCode::Unavailable, ErrorReason::OutcomeUnavailable));
        }

        bool WriteValue(Detail::OutputText& out, const ActionValue& value,
                        Parity::Detail::ActionCodecBudget& budget, std::size_t depth)
        {
            if (!budget.Enter(depth))
            {
                return false;
            }
            return std::visit(
                [&](const auto& item)
                {
                    using T = std::decay_t<decltype(item)>;
                    if constexpr (std::is_same_v<T, ActionValue::Null>)
                    {
                        return out.Append("null");
                    }
                    else if constexpr (std::is_same_v<T, bool>)
                    {
                        return out.Append(item ? "true" : "false");
                    }
                    else if constexpr (std::is_same_v<T, std::string>)
                    {
                        return budget.TakeText(item) && out.Quote(item);
                    }
                    else if constexpr (std::is_same_v<T, ActionValue::List> ||
                                       std::is_same_v<T, ActionValue::Record>)
                    {
                        constexpr bool record = std::is_same_v<T, ActionValue::Record>;
                        if (item.size() > ActionCodecLimits::MaxEntries ||
                            !out.Append(record ? "{" : "["))
                        {
                            return false;
                        }
                        for (auto it = item.begin(); it != item.end(); ++it)
                        {
                            if (it != item.begin() && !out.Append(","))
                            {
                                return false;
                            }
                            if constexpr (record)
                            {
                                const auto first = std::find_if(item.begin(), it,
                                                                [&](const auto& field)
                                                                {
                                                                    return field.name == it->name;
                                                                });
                                if (first != it || !budget.TakeText(it->name) ||
                                    !out.Quote(it->name) || !out.Append(":") ||
                                    !WriteValue(out, it->value, budget, depth + 1))
                                {
                                    return false;
                                }
                            }
                            else if (!WriteValue(out, *it, budget, depth + 1))
                            {
                                return false;
                            }
                        }
                        return out.Append(record ? "}" : "]");
                    }
                    else if constexpr (std::is_floating_point_v<T>)
                    {
                        return std::isfinite(item) && out.Number(item);
                    }
                    else
                    {
                        return out.Number(item);
                    }
                },
                value.data);
        }
    } // namespace

    bool Detail::OutputText::Append(std::string_view text)
    {
        if (text.size() > limit_ - text_.size())
        {
            return false;
        }
        text_.append(text);
        return true;
    }

    bool Detail::OutputText::Quote(std::string_view text)
    {
        if (text.size() > limit_ - text_.size() || !Parity::Detail::IsValidUtf8(text) ||
            !Append("\""))
        {
            return false;
        }
        constexpr std::string_view hex = "0123456789abcdef";
        std::size_t start = 0;
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            const auto ch = static_cast<unsigned char>(text[i]);
            std::string_view escaped;
            std::array<char, 6> unicode{'\\', 'u', '0', '0', '0', '0'};
            std::size_t bytes = 1;
            if (ch == '"')
            {
                escaped = "\\\"";
            }
            else if (ch == '\\')
            {
                escaped = "\\\\";
            }
            else if (ch < 0x20 || ch == 0x7f ||
                     (ch == 0xc2 && i + 1 < text.size() &&
                      static_cast<unsigned char>(text[i + 1]) <= 0x9f))
            {
                const auto code = ch == 0xc2 ? static_cast<unsigned char>(text[i + 1]) : ch;
                bytes = ch == 0xc2 ? 2 : 1;
                unicode[4] = hex[code >> 4];
                unicode[5] = hex[code & 15];
                escaped = {unicode.data(), unicode.size()};
            }
            if (!escaped.empty())
            {
                if (!Append(text.substr(start, i - start)) || !Append(escaped))
                {
                    return false;
                }
                i += bytes - 1;
                start = i + 1;
            }
        }
        return Append(text.substr(start)) && Append("\"");
    }

    Result<std::string> FormatResult(const ActionValue& value, OutputMode mode,
                                     ActionValueKind declaredKind)
    {
        return Parity::Detail::GuardResult(
            [&]() -> Result<std::string>
            {
                Detail::OutputText out;
                Parity::Detail::ActionCodecBudget budget;
                const bool json = mode == OutputMode::Json;
                const bool humanVoid = !json && declaredKind == ActionValueKind::Void &&
                                       std::holds_alternative<ActionValue::Null>(value.data);
                if ((json && !out.Append("{\"schema\":1,\"ok\":true,\"value\":")) ||
                    !(humanVoid ? out.Append("OK") : WriteValue(out, value, budget, 1)) ||
                    !out.Append(json ? "}\n" : "\n"))
                {
                    return OutputUnavailable();
                }
                return Result<std::string>::Success(std::move(out).Take());
            });
    }

    ExitStatus StatusForError(ErrorCode code) noexcept
    {
        switch (code)
        {
        case ErrorCode::InvalidArguments:
            return ExitStatus::Usage;
        case ErrorCode::PermissionDenied:
            return ExitStatus::Denied;
        case ErrorCode::Cancelled:
            return ExitStatus::Cancelled;
        default:
            return ExitStatus::Failed;
        }
    }

    Result<std::string> Detail::FormatDiagnostic(const Error& error, OutputMode mode,
                                                 FailureSource source, bool actionCompleted,
                                                 bool interactive)
    {
        return Parity::Detail::GuardResult(
            [&]() -> Result<std::string>
            {
                const bool publication = source == FailureSource::Publication;
                const bool unknown = source == FailureSource::UnknownCommand;
                const bool input = source == FailureSource::Input;
                const auto code = CodeName(publication ? ErrorCode::Unavailable : error.Code());
                const auto supplied = error.Reason().value_or(std::string_view{});
                std::string_view reason;
                if (publication)
                {
                    reason = "outcome_unavailable";
                }
                else if (unknown)
                {
                    reason = "cli_unknown_command";
                }
                else if ((input &&
                          std::ranges::find(InputReasons, supplied) != std::end(InputReasons)) ||
                         std::ranges::find(PublicReasons, supplied) != std::end(PublicReasons))
                {
                    reason = supplied;
                }

                std::string_view index;
                if (input && !reason.empty())
                {
                    const auto details = error.Details().value_or(std::string_view{});
                    if (!details.empty() && details.size() <= 2 && details.front() != '0' &&
                        std::ranges::all_of(details,
                                            [](char c)
                                            {
                                                return c >= '0' && c <= '9';
                                            }))
                    {
                        index = details;
                    }
                }
                OutputText out;
                if (mode == OutputMode::Json)
                {
                    if (!out.Append("{\"schema\":1,\"ok\":false,\"error\":{\"code\":") ||
                        !out.Quote(code) ||
                        (!reason.empty() && (!out.Append(",\"reason\":") || !out.Quote(reason))) ||
                        !out.Append(actionCompleted ? "},\"action_completed\":true}\n" : "}}\n"))
                    {
                        return OutputUnavailable();
                    }
                }
                else if (!out.Append(actionCompleted ? "Action completed. Result unavailable ("
                                                     : "Error (") ||
                         !out.Append(code) ||
                         (!reason.empty() && (!out.Append(", ") || !out.Append(reason))) ||
                         (!index.empty() && (!out.Append(", token ") || !out.Append(index))) ||
                         !out.Append(").\n") ||
                         ((unknown || error.Code() == ErrorCode::InvalidArguments ||
                           error.Code() == ErrorCode::PermissionDenied) &&
                          !out.Append(interactive ? "Run :help for command usage.\n"
                                                  : "Run --help for command usage.\n")))
                {
                    return OutputUnavailable();
                }
                return Result<std::string>::Success(std::move(out).Take());
            });
    }

    Result<std::string> FormatError(const Error& error, OutputMode mode)
    {
        return Detail::FormatDiagnostic(error, mode, Detail::FailureSource::Operation);
    }
} // namespace Parity::Cli
