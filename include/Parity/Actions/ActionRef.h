#ifndef PARITY_ACTIONS_ACTION_REF_H
#define PARITY_ACTIONS_ACTION_REF_H

#include <Parity/Actions/ActionAudit.h>
#include <Parity/Actions/ActionCodec.h>
#include <Parity/Actions/ActionDescriptor.h>
#include <Parity/Actions/ActionValue.h>
#include <Parity/Actions/CommandDispatcher.h>
#include <Parity/Core/Assert.h>
#include <Parity/Core/Delegate.h>
#include <Parity/Core/Result.h>

#include <cmath>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <new>
#include <optional>
#include <stop_token>
#include <thread>
#include <tuple>
#include <type_traits>
#include <typeindex>
#include <typeinfo>
#include <utility>
#include <variant>

namespace Parity
{
    class ActionRegistry;
    class ActionScope;
    class ActionAuthority;
    class ActionRuntime;
    class NamedActionRef;

    namespace Detail
    {
        struct ActionRecord;

        struct ActionRevisionStamp
        {
            std::optional<std::uint64_t> previous;
            std::optional<std::uint64_t> current;
            bool observeCompletion = false;
            bool actionCompleted = false;
        };

        struct DescribedAction
        {
            using NamedHandler = Result<ActionValue> (*)(const ActionRecord&,
                                                         const InvocationContext&, std::stop_token,
                                                         const ActionValue::Record&,
                                                         ActionRevisionStamp*);
            const ActionDescriptor descriptor;
            const ActionAvailability availability;
            const ActionRevision revision;
            const NamedHandler namedHandler;
            bool checkingAvailability = false;
        };

        struct ActionRecord
        {
            using Identity = std::variant<ActionId, std::unique_ptr<DescribedAction>>;

            ActionRecord(Identity action, std::type_index actionSignature) noexcept
                : signature(actionSignature), identity(std::move(action))
            {
            }

            [[nodiscard]] const ActionId& Id() const noexcept
            {
                const auto* described = Description();
                return described ? described->descriptor.id : std::get<ActionId>(identity);
            }

            [[nodiscard]] static PARITY_ACTIONS_API bool
            HasValidDescriptor(const ActionDescriptor& descriptor) noexcept;

            [[nodiscard]] static bool IsDeclaredRisk(ActionRisk risk) noexcept;

            [[nodiscard]] static PARITY_ACTIONS_API Result<void>
            CheckArgumentRange(const ActionArgumentSchema& argument, const ActionNumber& value);

            [[nodiscard]] static PARITY_ACTIONS_API Result<void>
            CheckFileOpen(const ActionArgumentSchema& argument, const ActionSemantics& semantics,
                          const std::filesystem::path& path);

            [[nodiscard]] const ActionDescriptor* Metadata() const noexcept
            {
                const auto* described = Description();
                return described ? &described->descriptor : nullptr;
            }

            [[nodiscard]] static PARITY_ACTIONS_API Result<ActionDescriptor>
            CopyDescriptor(const std::weak_ptr<ActionRecord>& reference);

            [[nodiscard]] static PARITY_ACTIONS_API Result<void>
            CheckAvailability(const std::weak_ptr<ActionRecord>& reference,
                              const InvocationContext& context);
            [[nodiscard]] PARITY_ACTIONS_API Result<void>
            CheckDispatch(const InvocationContext& context, std::stop_token stop) const;
            [[nodiscard]] PARITY_ACTIONS_API Result<void>
            CheckPolicy(const InvocationContext& context, std::stop_token stop) const;
            [[nodiscard]] PARITY_ACTIONS_API Result<void>
            CheckBeforeHandler(const InvocationContext& context, std::stop_token stop,
                               ActionRevisionStamp* stamp) const;
            [[nodiscard]] PARITY_ACTIONS_API Result<void>
            CaptureOutcomeRevision(ActionRevisionStamp& stamp) const;
            [[nodiscard]] PARITY_ACTIONS_API Result<ActionValue>
            DispatchNamed(const InvocationContext& context, std::stop_token stop,
                          const ActionValue::Record& arguments,
                          ActionRevisionStamp* stamp = nullptr) const;

            const std::type_index signature;
            bool active = true;
            std::uint64_t incarnation = 0;
            std::shared_ptr<ActionAuthority> authority;
            std::shared_ptr<const ActionAuditTag> audit;

        private:
            [[nodiscard]] Result<void> Available(const InvocationContext& context) const;
            [[nodiscard]] static std::shared_ptr<ActionRecord>
            PinDescription(const std::weak_ptr<ActionRecord>& reference) noexcept;

            [[nodiscard]] DescribedAction* Description() const noexcept
            {
                const auto* described = std::get_if<std::unique_ptr<DescribedAction>>(&identity);
                return described ? described->get() : nullptr;
            }

            const Identity identity;
        };

        template <typename Signature> struct TypedActionRecord;

        template <typename R, typename... Args>
        struct TypedActionRecord<R(Args...)> final : ActionRecord
        {
            using Handler =
                Delegate<Result<R>(const InvocationContext&, std::stop_token, Args&&...)>;
            using Validator = Delegate<Result<void>(const InvocationContext&, const Args&...)>;

            TypedActionRecord(Identity action, Handler handleRequest, Validator validateRequest)
                : ActionRecord(std::move(action), typeid(R(Args...))),
                  handler(std::move(handleRequest)), validator(std::move(validateRequest))
            {
            }

            [[nodiscard]] static bool Matches(const ActionDescriptor& descriptor)
            {
                if (descriptor.arguments.size() != sizeof...(Args) ||
                    !MatchesCodec<R>(descriptor.result, descriptor.resultDetails))
                {
                    return false;
                }
                return [&]<std::size_t... I>(std::index_sequence<I...>)
                {
                    return (MatchesCodec<Args>(descriptor.arguments[I].kind,
                                               descriptor.arguments[I].typeDetails) &&
                            ...);
                }(std::index_sequence_for<Args...>{});
            }

            template <typename T>
            [[nodiscard]] static Result<void> CheckArgument(const ActionArgumentSchema& argument,
                                                            const ActionSemantics& semantics,
                                                            const T& value, bool native)
            {
                if constexpr (ActionCodecType<T> && !std::is_arithmetic_v<T>)
                {
                    if (native)
                    {
                        ActionCodecBudget budget;
                        ActionCodecDiagnostic diagnostic;
                        if (!EncodeCodec<false>(value, budget, 1, &diagnostic))
                        {
                            diagnostic.Field(argument.name);
                            return Result<void>::Failure(diagnostic.ToError());
                        }
                    }
                }
                if constexpr (std::same_as<T, std::filesystem::path>)
                {
                    if (semantics.kind == ActionSemanticKind::FileOpen)
                    {
                        return CheckFileOpen(argument, semantics, value);
                    }
                }
                if constexpr (std::floating_point<T>)
                {
                    if (!std::isfinite(value))
                    {
                        ActionCodecDiagnostic diagnostic;
                        diagnostic.expected = argument.kind;
                        diagnostic.actual = argument.kind;
                        diagnostic.reason = "nonfinite_number";
                        diagnostic.Field(argument.name);
                        return Result<void>::Failure(diagnostic.ToError());
                    }
                }
                if constexpr (std::floating_point<T> ||
                              (std::integral<T> && !std::same_as<T, bool>))
                {
                    if (argument.range)
                    {
                        using Numeric = std::conditional_t<
                            std::floating_point<T>, double,
                            std::conditional_t<std::is_signed_v<T>, std::int64_t, std::uint64_t>>;
                        return CheckArgumentRange(argument, static_cast<Numeric>(value));
                    }
                }
                return Result<void>::Success();
            }

            [[nodiscard]] Result<void> ValidateArguments(bool native, const Args&... args) const
            {
                if constexpr (sizeof...(Args) == 0)
                {
                    return Result<void>::Success();
                }
                else
                {
                    const auto* descriptor = Metadata();
                    if (!descriptor)
                    {
                        return Result<void>::Success();
                    }
                    std::size_t index = 0;
                    std::optional<Error> error;
                    const auto check = [&](const auto& value)
                    {
                        const auto valid = CheckArgument(descriptor->arguments[index++],
                                                         descriptor->semantics, value, native);
                        if (const auto* failure = valid.TryError())
                        {
                            error.emplace(*failure);
                            return false;
                        }
                        return true;
                    };
                    static_cast<void>((check(args) && ...));
                    return error ? Result<void>::Failure(*error) : Result<void>::Success();
                }
            }

            [[nodiscard]] Result<R> Execute(const InvocationContext& context, std::stop_token stop,
                                            bool native, ActionRevisionStamp* stamp,
                                            Args&... args) const
            {
                const auto constraints = ValidateArguments(native, args...);
                if (const auto* error = constraints.TryError())
                {
                    return Result<R>::Failure(*error);
                }
                if (validator)
                {
                    const auto valid = validator(context, args...);
                    if (const auto* error = valid.TryError())
                    {
                        return Result<R>::Failure(*error);
                    }
                }
                const auto ready = CheckBeforeHandler(context, stop, stamp);
                if (const auto* error = ready.TryError())
                {
                    return Result<R>::Failure(*error);
                }
                const auto run = [&](const InvocationContext& request) -> Result<R>
                {
                    if (!stamp || !stamp->previous)
                    {
                        return handler(request, std::move(stop), std::move(args)...);
                    }
                    auto outcome = handler(request, std::move(stop), std::move(args)...);
                    if (outcome)
                    {
                        const auto revision = CaptureOutcomeRevision(*stamp);
                        if (const auto* error = revision.TryError())
                        {
                            return Result<R>::Failure(*error);
                        }
                    }
                    return outcome;
                };
                if (context.progress.Observed())
                {
                    const Detail::ProgressDispatch progress(context);
                    const auto readyToRun = CheckDispatch(context, stop);
                    if (const auto* error = readyToRun.TryError())
                    {
                        return Result<R>::Failure(*error);
                    }
                    return run(progress.context);
                }
                return run(context);
            }

            const Handler handler;
            const Validator validator;
        };
    } // namespace Detail

    template <typename R, typename... Args> class ActionRef<R(Args...)> final
    {
        static_assert(std::is_void_v<R> || std::is_object_v<R>);
        static_assert((... && (std::is_object_v<Args> && std::is_move_constructible_v<Args>)),
                      "Action parameters must be movable values");

        using Record = Detail::TypedActionRecord<R(Args...)>;

    public:
        using Handler = typename Record::Handler;
        using Validator = typename Record::Validator;

        ActionRef() noexcept = default;

        // Owner-thread queries on the exact live registration. A descriptor snapshot owns its
        // data independently of the registration and its callbacks.
        [[nodiscard]] Result<ActionDescriptor> CopyDescriptor() const
        {
            if (const auto error = CheckDescriptionOwner())
            {
                return Result<ActionDescriptor>::Failure({*error, {}, {}});
            }
            return Detail::ActionRecord::CopyDescriptor(record_);
        }

        [[nodiscard]] Result<void> CheckAvailability(const InvocationContext& context) const
        {
            if (const auto error = CheckDescriptionOwner())
            {
                return Result<void>::Failure({*error, {}, {}});
            }
            return Detail::ActionRecord::CheckAvailability(record_, context);
        }

        [[nodiscard]] Result<R> Invoke(CommandDispatcher& dispatcher,
                                       const InvocationContext& context, Args... args,
                                       std::stop_token cancellation = {}) const
        {
            if (const auto error = CheckDispatcher(dispatcher))
            {
                return Result<R>::Failure(
                    {*error,
                     *error == ErrorCode::NotFound ? "Action expired" : "Wrong dispatcher",
                     {}});
            }
            return dispatcher.Invoke<R>(
                context,
                Detail::AuditedAction{audit_,
                                      [record = record_, &args...](const InvocationContext& request,
                                                                   std::stop_token stop)
                                      {
                                          return Dispatch(record, request, stop, args...);
                                      }},
                std::move(cancellation));
        }

        // The queued command owns its argument values. Keep data borrowed by a value, such as
        // a view, alive until completion. Producers never acquire a strong registration ref.
        [[nodiscard]] Result<CommandTicket<R>> Submit(CommandDispatcher& dispatcher,
                                                      InvocationContext context, Args... args) const
        {
            using Admission = Result<CommandTicket<R>>;
            if (const auto error = CheckDispatcher(dispatcher))
            {
                return Admission::Failure(
                    {*error,
                     *error == ErrorCode::NotFound ? "Action expired" : "Wrong dispatcher",
                     {}});
            }
            return Detail::GuardResult(
                [&]()
                {
                    return dispatcher.Submit<R>(std::move(context), QueuedCallback(args...));
                });
        }

        template <typename Completion>
        [[nodiscard]] Result<CommandCancellation>
        SubmitWithCompletion(CommandDispatcher& dispatcher, InvocationContext context,
                             Completion&& completion, Args... args) const
        {
            using Admission = Result<CommandCancellation>;
            if (const auto error = CheckDispatcher(dispatcher))
            {
                return Admission::Failure(
                    {*error,
                     *error == ErrorCode::NotFound ? "Action expired" : "Wrong dispatcher",
                     {}});
            }
            return Detail::GuardResult(
                [&]()
                {
                    return dispatcher.SubmitWithCompletion<R>(std::move(context),
                                                              QueuedCallback(args...),
                                                              std::forward<Completion>(completion));
                });
        }

    private:
        friend class ActionRegistry;
        friend class ActionScope;
        friend class ActionEventBinding;

        ActionRef(const std::shared_ptr<Record>& record, std::thread::id owner) noexcept
            : record_(record), audit_(record->audit), owner_(owner)
        {
        }

        [[nodiscard]] auto QueuedCallback(Args&... args) const
        {
            return Detail::AuditedAction{
                audit_, [record = record_, values = std::tuple<Args...>(std::move(args)...)](
                            const InvocationContext& request, std::stop_token stop) mutable
                {
                    return std::apply(
                        [&](Args&... captured)
                        {
                            return Dispatch(record, request, stop, captured...);
                        },
                        values);
                }};
        }

        [[nodiscard]] std::optional<ErrorCode> CheckDescriptionOwner() const noexcept
        {
            if (owner_ == std::thread::id{})
            {
                return ErrorCode::NotFound;
            }
            const bool owner = owner_ == std::this_thread::get_id();
            PARITY_ASSERT(owner);
            if (!owner)
            {
                return ErrorCode::Conflict;
            }
            return std::nullopt;
        }

        [[nodiscard]] std::optional<ErrorCode>
        CheckDispatcher(const CommandDispatcher& dispatcher) const noexcept
        {
            if (record_.expired())
            {
                return ErrorCode::NotFound;
            }
            if (owner_ != dispatcher.owner_)
            {
                return ErrorCode::Conflict;
            }
            return std::nullopt;
        }

        static Result<R> Dispatch(const std::weak_ptr<Record>& reference,
                                  const InvocationContext& context, std::stop_token stop,
                                  Args&... args)
        {
            const auto record = reference.lock();
            if (!record || !record->active)
            {
                return Result<R>::Failure({ErrorCode::NotFound, "Action expired", {}});
            }
            const auto allowed = record->CheckPolicy(context, stop);
            if (const auto* error = allowed.TryError())
            {
                return Result<R>::Failure(*error);
            }
            return record->Execute(context, std::move(stop), true, nullptr, args...);
        }

        std::weak_ptr<Record> record_;
        std::shared_ptr<const Detail::ActionAuditTag> audit_;
        std::thread::id owner_;
    };

    // Owner-thread lookup produces a weak reference to one described registration.
    class NamedActionRef final
    {
    public:
        [[nodiscard]] PARITY_ACTIONS_API Result<ActionValue>
        Invoke(CommandDispatcher& dispatcher, const InvocationContext& context,
               const ActionValue::Record& arguments, std::stop_token stop = {}) const;
        // Reports a successful handler outcome even if encoding the returned value fails.
        // The flag belongs to the synchronous caller and is reset on every invocation attempt.
        [[nodiscard]] PARITY_ACTIONS_API Result<ActionValue>
        InvokeObserved(CommandDispatcher& dispatcher, const InvocationContext& context,
                       const ActionValue::Record& arguments, bool& actionCompleted,
                       std::stop_token stop = {}) const;
        // The owner keeps actionCompleted alive until the terminal observer returns.
        // Session stop is relayed to the active command in addition to ticket cancellation.
        [[nodiscard]] PARITY_ACTIONS_API Result<CommandCancellation>
        SubmitObserved(CommandDispatcher& dispatcher, InvocationContext context,
                       ActionValue::Record arguments, bool& actionCompleted, std::stop_token stop,
                       Delegate<void(CommandOutcome<ActionValue>&)> completion) const;
        [[nodiscard]] PARITY_ACTIONS_API Result<CommandTicket<ActionValue>>
        Submit(CommandDispatcher& dispatcher, InvocationContext context,
               ActionValue::Record arguments) const;

        template <typename Completion>
        [[nodiscard]] Result<CommandCancellation>
        SubmitWithCompletion(CommandDispatcher& dispatcher, InvocationContext context,
                             ActionValue::Record arguments, Completion&& completion) const;

    private:
        friend class ActionRegistry;
        friend class ActionRuntime;
        NamedActionRef(const std::shared_ptr<Detail::ActionRecord>& record,
                       std::thread::id owner) noexcept
            : record_(record), audit_(record->audit), owner_(owner)
        {
        }

        [[nodiscard]] PARITY_ACTIONS_API std::optional<Error>
        CheckDispatcher(const CommandDispatcher& dispatcher) const noexcept;
        [[nodiscard]] static PARITY_ACTIONS_API Result<ActionValue>
        Dispatch(const std::weak_ptr<Detail::ActionRecord>& reference,
                 const InvocationContext& context, std::stop_token stop,
                 const ActionValue::Record& arguments);
        [[nodiscard]] static Result<ActionValue>
        DispatchObserved(const std::weak_ptr<Detail::ActionRecord>& reference,
                         const InvocationContext& context, std::stop_token stop,
                         const ActionValue::Record& arguments, bool& actionCompleted);
        Result<ActionValue> InvokeImpl(CommandDispatcher& dispatcher,
                                       const InvocationContext& context,
                                       const ActionValue::Record& arguments, std::stop_token stop,
                                       bool* actionCompleted) const;

        [[nodiscard]] auto QueuedCallback(ActionValue::Record arguments) const
        {
            return Detail::AuditedAction{
                audit_, [record = record_, arguments = std::move(arguments)](
                            const InvocationContext& request, std::stop_token stop)
                {
                    return Dispatch(record, request, std::move(stop), arguments);
                }};
        }

        std::weak_ptr<Detail::ActionRecord> record_;
        std::shared_ptr<const Detail::ActionAuditTag> audit_;
        std::thread::id owner_;
    };

    template <typename Completion>
    Result<CommandCancellation> NamedActionRef::SubmitWithCompletion(CommandDispatcher& dispatcher,
                                                                     InvocationContext context,
                                                                     ActionValue::Record arguments,
                                                                     Completion&& completion) const
    {
        if (const auto error = CheckDispatcher(dispatcher))
        {
            return Result<CommandCancellation>::Failure(*error);
        }
        return dispatcher.SubmitWithCompletion<ActionValue>(std::move(context),
                                                            QueuedCallback(std::move(arguments)),
                                                            std::forward<Completion>(completion));
    }
} // namespace Parity

#endif
