#include <Parity/Actions/ActionAuthority.h>
#include <Parity/Actions/ActionRef.h>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <new>
#include <string_view>

namespace Parity
{
    namespace Detail
    {
        namespace
        {
            template <typename N> bool InNativeRange(const ActionNumericRange& range) noexcept
            {
                using W = std::conditional_t<
                    std::floating_point<N>, double,
                    std::conditional_t<std::is_signed_v<N>, std::int64_t, std::uint64_t>>;
                const auto* minimum = std::get_if<W>(&range.minimum);
                const auto* maximum = std::get_if<W>(&range.maximum);
                return minimum && maximum && *minimum <= *maximum &&
                       static_cast<W>((std::numeric_limits<N>::lowest)()) <= *minimum &&
                       *maximum <= static_cast<W>((std::numeric_limits<N>::max)());
            }

            bool IsValidRange(const ActionArgumentSchema& argument) noexcept
            {
                const auto& range = *argument.range;
                switch (argument.kind)
                {
                case ActionValueKind::Int8:
                    return InNativeRange<std::int8_t>(range);
                case ActionValueKind::UInt8:
                    return InNativeRange<std::uint8_t>(range);
                case ActionValueKind::Int16:
                    return InNativeRange<std::int16_t>(range);
                case ActionValueKind::UInt16:
                    return InNativeRange<std::uint16_t>(range);
                case ActionValueKind::Int32:
                    return InNativeRange<std::int32_t>(range);
                case ActionValueKind::UInt32:
                    return InNativeRange<std::uint32_t>(range);
                case ActionValueKind::Int64:
                    return InNativeRange<std::int64_t>(range);
                case ActionValueKind::UInt64:
                    return InNativeRange<std::uint64_t>(range);
                case ActionValueKind::Float32:
                    return InNativeRange<float>(range);
                case ActionValueKind::Float64:
                    return InNativeRange<double>(range);
                default:
                    return false;
                }
            }

            template <typename Character> constexpr Character FoldAscii(Character value) noexcept
            {
                if (value >= 'A' && value <= 'Z')
                {
                    return static_cast<Character>(value + ('a' - 'A'));
                }
                return value;
            }

            template <typename Character>
            bool SameExtension(std::basic_string_view<Character> actual,
                               std::string_view expected) noexcept
            {
                return std::ranges::equal(actual, expected,
                                          [](Character left, char right)
                                          {
                                              return FoldAscii(left) == FoldAscii(right);
                                          });
            }

            bool ValidFileExtensions(const std::vector<std::string>& extensions) noexcept
            {
                if (extensions.size() > ActionSemantics::MaxFileExtensions)
                {
                    return false;
                }
                for (std::size_t i = 0; i < extensions.size(); ++i)
                {
                    const std::string_view extension = extensions[i];
                    if (extension.size() < 2 ||
                        extension.size() > ActionSemantics::MaxFileExtensionBytes ||
                        extension.front() != '.' ||
                        !std::ranges::all_of(extension.substr(1),
                                             [](char character)
                                             {
                                                 constexpr std::string_view excluded =
                                                     ".\\/:*?\"<>|";
                                                 return character >= '!' && character <= '~' &&
                                                        excluded.find(character) ==
                                                            std::string_view::npos;
                                             }))
                    {
                        return false;
                    }
                    for (std::size_t previous = 0; previous < i; ++previous)
                    {
                        if (SameExtension(extension, extensions[previous]))
                        {
                            return false;
                        }
                    }
                }
                return true;
            }

            bool ValidSemantics(const ActionDescriptor& descriptor) noexcept
            {
                using Kind = ActionSemanticKind;
                using Value = ActionValueKind;
                const auto& semantic = descriptor.semantics;
                if (semantic.kind != Kind::FileOpen && !semantic.fileExtensions.empty())
                {
                    return false;
                }
                if (semantic.kind == Kind::None)
                {
                    return true;
                }
                if (semantic.kind == Kind::Query)
                {
                    return descriptor.risk == ActionRisk::Read &&
                           descriptor.result != Value::Void && descriptor.result != Value::Invalid;
                }
                if (descriptor.arguments.size() != 1)
                {
                    return false;
                }
                const auto& argument = descriptor.arguments.front();
                switch (semantic.kind)
                {
                case Kind::FileOpen:
                    return argument.kind == Value::Path &&
                           ValidFileExtensions(semantic.fileExtensions);
                case Kind::SetNumber:
                    return argument.kind >= Value::Int8 && argument.kind <= Value::Float64;
                case Kind::SetBool:
                    return argument.kind == Value::Bool;
                case Kind::SetEnum:
                    return argument.kind == Value::Enum;
                case Kind::Select:
                    return argument.kind == Value::Utf8String || argument.kind == Value::UInt64;
                default:
                    return false;
                }
            }
        } // namespace

        bool ActionRecord::IsDeclaredRisk(ActionRisk risk) noexcept
        {
            switch (risk)
            {
            case ActionRisk::Read:
            case ActionRisk::MutateReversible:
            case ActionRisk::MutateDestructive:
            case ActionRisk::ExternalEffect:
                return true;
            case ActionRisk::Unspecified:
            default:
                return false;
            }
        }

        bool ActionRecord::HasValidDescriptor(const ActionDescriptor& descriptor) noexcept
        {
            if (descriptor.id.Text().empty() || descriptor.schemaRevision == 0 ||
                descriptor.description.empty() || !IsDeclaredRisk(descriptor.risk) ||
                descriptor.arguments.size() > ActionCodecLimits::MaxEntries)
            {
                return false;
            }
            ActionCodecBudget names;
            for (std::size_t i = 0; i < descriptor.arguments.size(); ++i)
            {
                const auto& argument = descriptor.arguments[i];
                const auto& name = argument.name;
                if (name.empty() || !names.TakeText(name) ||
                    (argument.range && !IsValidRange(argument)))
                {
                    return false;
                }
                for (std::size_t previous = 0; previous < i; ++previous)
                {
                    if (descriptor.arguments[previous].name == name)
                    {
                        return false;
                    }
                }
            }
            return ValidSemantics(descriptor);
        }

        Result<void> ActionRecord::CheckFileOpen(const ActionArgumentSchema& argument,
                                                 const ActionSemantics& semantics,
                                                 const std::filesystem::path& path)
        {
            std::string_view reason;
            if (path.empty())
            {
                reason = "empty_path";
            }
            else if (!semantics.fileExtensions.empty())
            {
                const auto extension = path.extension();
                const std::basic_string_view<std::filesystem::path::value_type> suffix(
                    extension.native());
                const bool allowed = std::ranges::any_of(semantics.fileExtensions,
                                                         [&](std::string_view expected)
                                                         {
                                                             return SameExtension(suffix, expected);
                                                         });
                if (!allowed)
                {
                    reason = "file_extension_not_allowed";
                }
            }
            if (reason.empty())
            {
                return Result<void>::Success();
            }
            ActionCodecDiagnostic diagnostic;
            diagnostic.expected = argument.kind;
            diagnostic.actual = argument.kind;
            diagnostic.reason = reason;
            diagnostic.Field(argument.name);
            return Result<void>::Failure(diagnostic.ToError());
        }

        Result<void> ActionRecord::CheckArgumentRange(const ActionArgumentSchema& argument,
                                                      const ActionNumber& value)
        {
            const auto& range = *argument.range;
            const bool valid = std::visit(
                [&](auto number)
                {
                    using N = decltype(number);
                    return number >= std::get<N>(range.minimum) &&
                           number <= std::get<N>(range.maximum);
                },
                value);
            if (valid)
            {
                return Result<void>::Success();
            }
            ActionCodecDiagnostic diagnostic;
            diagnostic.expected = argument.kind;
            diagnostic.actual = argument.kind;
            diagnostic.reason = "argument_out_of_range";
            diagnostic.Field(argument.name);
            return Result<void>::Failure(diagnostic.ToError());
        }

        std::shared_ptr<ActionRecord>
        ActionRecord::PinDescription(const std::weak_ptr<ActionRecord>& reference) noexcept
        {
            auto record = reference.lock();
            if (record && record->active && record->Description())
            {
                return record;
            }
            return {};
        }

        Result<ActionDescriptor>
        ActionRecord::CopyDescriptor(const std::weak_ptr<ActionRecord>& reference)
        {
            using Snapshot = Result<ActionDescriptor>;
            const auto record = PinDescription(reference);
            if (!record)
            {
                return Snapshot::Failure({ErrorCode::NotFound, {}, {}});
            }
            try
            {
                return Snapshot::Success(record->Description()->descriptor);
            }
            catch (const std::bad_alloc&)
            {
                return Snapshot::Failure({ErrorCode::Unavailable, {}, {}});
            }
        }

        Result<void> ActionRecord::CheckAvailability(const std::weak_ptr<ActionRecord>& reference,
                                                     const InvocationContext& context)
        {
            const auto record = PinDescription(reference);
            if (!record)
            {
                return Result<void>::Failure({ErrorCode::NotFound, {}, {}});
            }
            return record->Available(context);
        }

        Result<void> ActionRecord::Available(const InvocationContext& context) const
        {
            auto* description = Description();
            if (!description || !description->availability)
            {
                return Result<void>::Success();
            }
            auto& described = *description;
            if (described.checkingAvailability)
            {
                return Result<void>::Failure({ErrorCode::Conflict, {}, {}});
            }
            described.checkingAvailability = true;
            const struct ResetAvailability
            {
                bool& checking;

                ~ResetAvailability()
                {
                    checking = false;
                }
            } reset{described.checkingAvailability};

            auto outcome = GuardResult(
                [&]()
                {
                    return described.availability(context);
                });
            if (!active)
            {
                return Result<void>::Failure({ErrorCode::NotFound, {}, {}});
            }
            return outcome;
        }

        Result<void> ActionRecord::CheckDispatch(const InvocationContext& context,
                                                 std::stop_token stop) const
        {
            if (!active)
            {
                return Result<void>::Failure({ErrorCode::NotFound, "Action expired", {}});
            }
            if (stop.stop_requested())
            {
                return Result<void>::Failure(Error::Builtin(ErrorCode::Cancelled));
            }
            if (context.deadline && std::chrono::steady_clock::now() >= *context.deadline)
            {
                return Result<void>::Failure(Error::Builtin(ErrorCode::Timeout));
            }
            const auto* descriptor = Metadata();
            if (authority &&
                (!descriptor || !authority->Allows(context.principal, descriptor->risk)))
            {
                return Result<void>::Failure(
                    {ErrorCode::PermissionDenied, "Action access denied", {}, "action_denied"});
            }
            return Result<void>::Success();
        }

        Result<void> ActionRecord::CheckPolicy(const InvocationContext& context,
                                               std::stop_token stop) const
        {
            const auto allowed = CheckDispatch(context, stop);
            if (!allowed || !authority)
            {
                return allowed;
            }
            const auto approved = authority->Approve(*Metadata(), context);
            return approved ? CheckDispatch(context, stop) : approved;
        }

        Result<void> ActionRecord::CheckBeforeHandler(const InvocationContext& context,
                                                      std::stop_token stop,
                                                      ActionRevisionStamp* stamp) const
        {
            const auto current = CheckDispatch(context, stop);
            if (!current)
            {
                return current;
            }
            const auto available = Available(context);
            if (!available)
            {
                return available;
            }
            const auto live = CheckDispatch(context, stop);
            if (!live)
            {
                return live;
            }
            if (context.expectedRevision || stamp)
            {
                const auto* described = Description();
                if (!described || !described->revision)
                {
                    return Result<void>::Failure({ErrorCode::Conflict,
                                                  "Action has no domain revision",
                                                  {},
                                                  "revision_unavailable"});
                }
                const auto revision = described->revision();
                if (const auto* error = revision.TryError())
                {
                    return Result<void>::Failure(*error);
                }
                if (context.expectedRevision && *revision.TryValue() != *context.expectedRevision)
                {
                    return Result<void>::Failure(
                        {ErrorCode::Conflict, "Domain revision changed", {}, "stale_revision"});
                }
                if (stamp)
                {
                    stamp->previous = *revision.TryValue();
                }
                return CheckDispatch(context, stop);
            }
            return live;
        }

        Result<void> ActionRecord::CaptureOutcomeRevision(ActionRevisionStamp& stamp) const
        {
            const auto unavailable = []
            {
                return Result<void>::Failure(
                    Error::Builtin(ErrorCode::Unavailable, ErrorReason::OutcomeUnavailable));
            };
            if (!active)
            {
                return unavailable();
            }
            const auto revision = GuardResult(
                [&]
                {
                    return Description()->revision();
                });
            const auto* current = revision.TryValue();
            if (!current || !active || *current < *stamp.previous)
            {
                return unavailable();
            }
            stamp.current = *current;
            return Result<void>::Success();
        }

        Result<ActionValue> ActionRecord::DispatchNamed(const InvocationContext& context,
                                                        std::stop_token stop,
                                                        const ActionValue::Record& arguments,
                                                        ActionRevisionStamp* stamp) const
        {
            const auto* described = Description();
            if (!authority || !described || !described->namedHandler)
            {
                return Result<ActionValue>::Failure({ErrorCode::PermissionDenied,
                                                     "Named dispatch requires policy",
                                                     {},
                                                     "action_denied"});
            }
            const auto allowed = CheckPolicy(context, stop);
            if (const auto* error = allowed.TryError())
            {
                return Result<ActionValue>::Failure(*error);
            }
            if (stamp && !stamp->observeCompletion &&
                described->descriptor.risk != ActionRisk::MutateReversible &&
                described->descriptor.risk != ActionRisk::MutateDestructive)
            {
                stamp = nullptr;
            }
            return described->namedHandler(*this, context, std::move(stop), arguments, stamp);
        }
    } // namespace Detail

    std::optional<Error>
    NamedActionRef::CheckDispatcher(const CommandDispatcher& dispatcher) const noexcept
    {
        if (record_.expired())
        {
            return Error::Builtin(ErrorCode::NotFound);
        }
        if (owner_ != dispatcher.owner_)
        {
            return Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread);
        }
        return std::nullopt;
    }

    Result<ActionValue>
    NamedActionRef::Dispatch(const std::weak_ptr<Detail::ActionRecord>& reference,
                             const InvocationContext& context, std::stop_token stop,
                             const ActionValue::Record& arguments)
    {
        const auto record = reference.lock();
        if (!record)
        {
            return Result<ActionValue>::Failure(Error::Builtin(ErrorCode::NotFound));
        }
        return record->DispatchNamed(context, std::move(stop), arguments);
    }

    Result<ActionValue> NamedActionRef::Invoke(CommandDispatcher& dispatcher,
                                               const InvocationContext& context,
                                               const ActionValue::Record& arguments,
                                               std::stop_token stop) const
    {
        return InvokeImpl(dispatcher, context, arguments, std::move(stop), nullptr);
    }

    Result<ActionValue>
    NamedActionRef::DispatchObserved(const std::weak_ptr<Detail::ActionRecord>& reference,
                                     const InvocationContext& context, std::stop_token stop,
                                     const ActionValue::Record& arguments, bool& actionCompleted)
    {
        const auto record = reference.lock();
        if (!record)
        {
            return Result<ActionValue>::Failure(Error::Builtin(ErrorCode::NotFound));
        }
        Detail::ActionRevisionStamp stamp;
        stamp.observeCompletion = true;
        struct SaveCompletion
        {
            const Detail::ActionRevisionStamp& stamp;
            bool& observed;
            ~SaveCompletion()
            {
                observed = stamp.actionCompleted;
            }
        } completion{stamp, actionCompleted};
        auto result = record->DispatchNamed(context, std::move(stop), arguments, &stamp);
        stamp.actionCompleted = stamp.actionCompleted || result.HasValue();
        return result;
    }

    Result<ActionValue> NamedActionRef::InvokeObserved(CommandDispatcher& dispatcher,
                                                       const InvocationContext& context,
                                                       const ActionValue::Record& arguments,
                                                       bool& actionCompleted,
                                                       std::stop_token stop) const
    {
        actionCompleted = false;
        return InvokeImpl(dispatcher, context, arguments, std::move(stop), &actionCompleted);
    }

    Result<ActionValue> NamedActionRef::InvokeImpl(CommandDispatcher& dispatcher,
                                                   const InvocationContext& context,
                                                   const ActionValue::Record& arguments,
                                                   std::stop_token stop,
                                                   bool* actionCompleted) const
    {
        if (const auto error = CheckDispatcher(dispatcher))
        {
            return Result<ActionValue>::Failure(*error);
        }
        return dispatcher.Invoke<ActionValue>(
            context,
            Detail::AuditedAction{audit_,
                                  [weak = record_, &arguments, actionCompleted](
                                      const InvocationContext& request, std::stop_token token)
                                  {
                                      if (!actionCompleted)
                                      {
                                          return Dispatch(weak, request, std::move(token),
                                                          arguments);
                                      }
                                      return DispatchObserved(weak, request, std::move(token),
                                                              arguments, *actionCompleted);
                                  }},
            std::move(stop));
    }

    Result<CommandCancellation>
    NamedActionRef::SubmitObserved(CommandDispatcher& dispatcher, InvocationContext context,
                                   ActionValue::Record arguments, bool& actionCompleted,
                                   std::stop_token stop,
                                   Delegate<void(CommandOutcome<ActionValue>&)> completion) const
    {
        actionCompleted = false;
        if (const auto error = CheckDispatcher(dispatcher))
        {
            return Result<CommandCancellation>::Failure(*error);
        }
        auto run = [weak = record_, values = std::move(arguments), stop,
                    &actionCompleted](const InvocationContext& request, std::stop_token ticket)
        {
            if (!stop.stop_possible())
            {
                return DispatchObserved(weak, request, std::move(ticket), values, actionCompleted);
            }
            std::stop_source joined;
            const auto relay = [&joined]() noexcept
            {
                joined.request_stop();
            };
            const std::stop_callback sessionStop(stop, relay);
            const std::stop_callback commandStop(ticket, relay);
            return DispatchObserved(weak, request, joined.get_token(), values, actionCompleted);
        };
        return dispatcher.SubmitWithCompletion<ActionValue>(
            std::move(context), Detail::AuditedAction{audit_, std::move(run)},
            std::move(completion));
    }

    Result<CommandTicket<ActionValue>> NamedActionRef::Submit(CommandDispatcher& dispatcher,
                                                              InvocationContext context,
                                                              ActionValue::Record arguments) const
    {
        if (const auto error = CheckDispatcher(dispatcher))
        {
            return Result<CommandTicket<ActionValue>>::Failure(*error);
        }
        return dispatcher.Submit<ActionValue>(std::move(context),
                                              QueuedCallback(std::move(arguments)));
    }
} // namespace Parity
