#include "CliHelp.h"

#include <Parity/Core/Detail/Utf8.h>

#include "CliInput.h"
#include "CliOutput.h"
#include <array>
#include <utility>

namespace Parity::Cli
{
    namespace
    {
        using Detail::OutputText;
        using Help = Result<std::string>;

        constexpr std::string_view elided =
            "More commands are available. Run COMMAND --help for details.\n";

        Help Unavailable()
        {
            return Help::Failure(
                Error::Builtin(ErrorCode::Unavailable, ErrorReason::OutcomeUnavailable));
        }

        bool WriteCommand(OutputText& out, std::string_view id)
        {
            while (!id.empty())
            {
                const auto dot = id.find('.');
                if (!out.Append(id.substr(0, dot)))
                {
                    return false;
                }
                if (dot == std::string_view::npos)
                {
                    return true;
                }
                if (!out.Append(" "))
                {
                    return false;
                }
                id.remove_prefix(dot + 1);
            }
            return true;
        }

        std::string_view TypeName(ActionValueKind kind) noexcept
        {
            constexpr std::array<std::string_view, 18> names{
                "invalid", "void",         "bool",   "int8",  "uint8",    "int16",
                "uint16",  "int32",        "uint32", "int64", "uint64",   "float32",
                "float64", "UTF-8 string", "path",   "enum",  "optional", "list"};
            if (kind == ActionValueKind::Record)
            {
                return "record";
            }
            const auto index = static_cast<std::size_t>(kind);
            return index < names.size() ? names[index] : names.front();
        }

        std::string_view RiskName(ActionRisk risk) noexcept
        {
            switch (risk)
            {
            case ActionRisk::Read:
                return "read";
            case ActionRisk::MutateReversible:
                return "reversible mutation";
            case ActionRisk::MutateDestructive:
                return "destructive mutation";
            case ActionRisk::ExternalEffect:
                return "external effect";
            default:
                return "unspecified";
            }
        }

        bool WriteType(OutputText& out, ActionValueKind kind, const ActionTypeSchema* detail)
        {
            if (!out.Append(TypeName(kind)))
            {
                return false;
            }
            if (!detail)
            {
                return true;
            }
            if (kind == ActionValueKind::Optional || kind == ActionValueKind::List)
            {
                const auto& child = detail->children.front();
                return out.Append("<") && WriteType(out, child.kind, &child) && out.Append(">");
            }
            if (kind != ActionValueKind::Enum && kind != ActionValueKind::Record)
            {
                return true;
            }
            if (!out.Append("{"))
            {
                return false;
            }
            for (std::size_t i = 0; i < detail->names.size(); ++i)
            {
                if ((i != 0 && !out.Append(", ")) || !out.Quote(detail->names[i]))
                {
                    return false;
                }
                if (kind == ActionValueKind::Record)
                {
                    const auto& child = detail->children[i];
                    if (!out.Append(": ") || !WriteType(out, child.kind, &child))
                    {
                        return false;
                    }
                }
            }
            return out.Append("}");
        }

        bool WriteArgument(OutputText& out, const ActionArgumentSchema& arg, bool named,
                           bool positional)
        {
            if (!out.Append("  ") || !out.Quote(arg.name) ||
                !out.Append(arg.kind == ActionValueKind::Optional ? " (optional, omitted is null): "
                                                                  : " (required): ") ||
                !WriteType(out, arg.kind, arg.typeDetails ? &*arg.typeDetails : nullptr))
            {
                return false;
            }
            if (arg.range)
            {
                const auto number = [&](auto value)
                {
                    return out.Number(value);
                };
                if (!out.Append(" [") || !std::visit(number, arg.range->minimum) ||
                    !out.Append(", ") || !std::visit(number, arg.range->maximum) ||
                    !out.Append("]"))
                {
                    return false;
                }
            }
            return out.Append(named && Detail::CanUseNamedOption(arg) ? " [named, " : " [") &&
                   out.Append(positional ? "positional, JSON]\n" : "JSON]\n");
        }

        struct ArgumentForms
        {
            bool named = true;
            std::size_t requiredPositions = 0;
            std::size_t positions = 0;
        };

        ArgumentForms DescribeForms(const ActionDescriptor& action)
        {
            ArgumentForms forms;
            for (std::size_t i = 0; i < action.arguments.size(); ++i)
            {
                const auto& arg = action.arguments[i];
                if (arg.kind != ActionValueKind::Optional)
                {
                    forms.requiredPositions = i + 1;
                    forms.named = forms.named && Detail::CanUseNamedOption(arg);
                }
                if (i == forms.positions && Detail::CanUsePosition(arg))
                {
                    ++forms.positions;
                }
            }
            if (forms.positions < forms.requiredPositions)
            {
                forms.positions = 0;
            }
            return forms;
        }

        bool WriteExamples(OutputText& out, const ActionDescriptor& action,
                           std::string_view program, const ArgumentForms& forms)
        {
            const auto start = [&]
            {
                return out.Append("  ") &&
                       (program.empty() || (out.Append(program) && out.Append(" "))) &&
                       WriteCommand(out, action.id.Text());
            };
            if (action.arguments.empty())
            {
                return start() && out.Append("\n");
            }
            if (forms.named)
            {
                if (!start())
                {
                    return false;
                }
                for (const auto& arg : action.arguments)
                {
                    if (Detail::CanUseNamedOption(arg) &&
                        (!out.Append(arg.kind == ActionValueKind::Optional ? " [--" : " --") ||
                         !out.Append(arg.name) ||
                         !out.Append(arg.kind == ActionValueKind::Optional ? " <value>]"
                                                                           : " <value>")))
                    {
                        return false;
                    }
                }
                if (!out.Append("\n"))
                {
                    return false;
                }
            }
            if (forms.positions > 0)
            {
                if (!start() || !out.Append(" --"))
                {
                    return false;
                }
                for (std::size_t i = 0; i < forms.positions; ++i)
                {
                    if (!out.Append(i < forms.requiredPositions ? " <value>" : " [<value>]"))
                    {
                        return false;
                    }
                }
                if (!out.Append("\n"))
                {
                    return false;
                }
            }
            return start() && out.Append(" --parity-args-json <JSON object>\n");
        }

        bool WriteExtensions(OutputText& out, const ActionSemantics& semantics)
        {
            if (semantics.fileExtensions.empty())
            {
                return true;
            }
            if (!out.Append("File extensions:"))
            {
                return false;
            }
            for (const auto& extension : semantics.fileExtensions)
            {
                if (!out.Append(" ") || !out.Quote(extension))
                {
                    return false;
                }
            }
            return out.Append("\n");
        }

        Help List(const ActionRegistry& registry, const InvocationContext& context,
                  std::string_view program, bool interactive)
        {
            OutputText out;
            if (interactive
                    ? !out.Append("Usage: COMMAND [ARGUMENTS]\n"
                                  "       COMMAND --help for command details\n"
                                  ":help lists commands. :quit closes the session.\nCommands:\n")
                    : (!out.Append("Usage: ") || !out.Append(program) ||
                       !out.Append(" [--parity-output=json] COMMAND [ARGUMENTS]\n"
                                   "       COMMAND --help for command details\nCommands:\n")))
            {
                return Unavailable();
            }
            OutputText row(MaxOutputBytes - elided.size());
            std::optional<ActionQueryCursor> next;
            do
            {
                auto page = registry.Query({}, next);
                if (!page)
                {
                    return Help::Failure(page.GetError());
                }
                for (const auto& action : page->actions)
                {
                    if (!registry.IsDiscoverable(action.id, context, false))
                    {
                        continue;
                    }
                    if (!Parity::Detail::IsValidUtf8(action.description))
                    {
                        return Unavailable();
                    }
                    row.Clear();
                    if (!row.Append("  ") || !WriteCommand(row, action.id.Text()) ||
                        !row.Append("  ") || !row.Quote(action.description) || !row.Append("\n") ||
                        row.View().size() > out.Remaining() - elided.size())
                    {
                        if (!out.Append(elided))
                        {
                            return Unavailable();
                        }
                        return Help::Success(std::move(out).Take());
                    }
                    if (!out.Append(row.View()))
                    {
                        return Unavailable();
                    }
                }
                next = std::move(page->next);
            } while (next);
            return Help::Success(std::move(out).Take());
        }

        Help Describe(const ActionRegistry& registry, const InvocationContext& context,
                      std::string_view program, std::span<const std::string_view> command)
        {
            const auto parsed = Detail::ParsePath(command);
            if (!parsed)
            {
                return Help::Failure(parsed.GetError());
            }
            if (parsed->words != command.size())
            {
                return Help::Failure(Error::Builtin(ErrorCode::InvalidArguments));
            }
            const auto revision = registry.CatalogRevision();
            const auto resolved = registry.FindNamedForCaller(parsed->id, context.principal);
            if (!resolved)
            {
                const auto& failure = resolved.GetError();
                return Help::Failure(failure.Code() == ErrorCode::PermissionDenied
                                         ? Error::Builtin(ErrorCode::NotFound)
                                         : failure);
            }
            const auto& action = resolved->descriptor;
            const bool available = registry.IsDiscoverable(action.id, context);
            if (!registry.IsDiscoverable(action.id, context, false))
            {
                return Help::Failure(Error::Builtin(ErrorCode::NotFound));
            }
            if (registry.CatalogRevision() != revision)
            {
                return Help::Failure(Error::Builtin(ErrorCode::Conflict));
            }
            OutputText out;
            const auto forms = DescribeForms(action);
            if (!WriteCommand(out, action.id.Text()) || !out.Append("\n") ||
                !out.Quote(action.description) || !out.Append("\nSchema revision: ") ||
                !out.Number(action.schemaRevision) || !out.Append("\nRisk: ") ||
                !out.Append(RiskName(action.risk)) || !out.Append("\nAvailability (advisory): ") ||
                !out.Append(available ? "available\n" : "unavailable\n") ||
                !out.Append("Usage:\n") || !WriteExamples(out, action, program, forms) ||
                !out.Append("Arguments:\n"))
            {
                return Unavailable();
            }
            for (std::size_t i = 0; i < action.arguments.size(); ++i)
            {
                if (!WriteArgument(out, action.arguments[i], forms.named, i < forms.positions))
                {
                    return Unavailable();
                }
            }
            if (!WriteExtensions(out, action.semantics) || !out.Append("Result: ") ||
                !WriteType(out, action.result,
                           action.resultDetails ? &*action.resultDetails : nullptr) ||
                !out.Append("\n"))
            {
                return Unavailable();
            }
            return Help::Success(std::move(out).Take());
        }
    } // namespace

    static Result<std::string> FormatHelpImpl(const ActionRegistry& registry, const Caller& caller,
                                              std::string_view program,
                                              std::span<const std::string_view> command,
                                              bool interactive)
    {
        return Parity::Detail::GuardResult(
            [&]() -> Help
            {
                if (!Parity::Detail::IsSafeActionIdentity(program) ||
                    !Parity::Detail::IsSafeActionIdentity(caller.invocationId))
                {
                    return Help::Failure(Error::Builtin(ErrorCode::InvalidArguments));
                }
                const InvocationContext context{std::string(caller.invocationId),
                                                InvocationOrigin::Human,
                                                {},
                                                {},
                                                {},
                                                caller.principal};
                return command.empty()
                           ? List(registry, context, program, interactive)
                           : Describe(registry, context, interactive ? std::string_view{} : program,
                                      command);
            });
    }

    Result<std::string> FormatHelp(const ActionRegistry& registry, const Caller& caller,
                                   std::string_view program,
                                   std::span<const std::string_view> command)
    {
        return FormatHelpImpl(registry, caller, program, command, false);
    }

    Result<std::string> Detail::FormatInteractiveHelp(const ActionRegistry& registry,
                                                      const Caller& caller,
                                                      std::string_view program,
                                                      std::span<const std::string_view> command)
    {
        return FormatHelpImpl(registry, caller, program, command, true);
    }
} // namespace Parity::Cli
